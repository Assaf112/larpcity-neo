// Standing PC copy slabs adapted from larp-more-better af6892c, crates/larp-gpu/src/copyslab.rs.
// Original larp-frontier by CuddlyBlanket, GPL-3.0-or-later.
#include "larp/gpu/copyslab.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <format>
#include <mutex>
#include <new>
#include <vector>

#include "larp/core/log.h"
#include "larp/gpu/host.h"
#include "larp/gpu/host_buffers.h"
#include "larp/gpu/host_device.h"
#include "larp/gpu/host_retire.h"
#include "larp/gpu/perf_flags.h"
#include "larp/gpu/shadow_lookup.h"
#include "perf_flags_host.h"

#include <windows.h>
#include <d3d12.h>

namespace larp::gpu::copyslab {

u64 detail::bound(std::string_view mib) noexcept {
  constexpr std::string_view blanks = " \t\r\n\f\v";
  const usize start = mib.find_first_not_of(blanks);
  if (start == std::string_view::npos) return 256ull << 20;
  const char* const end = mib.data() + mib.find_last_not_of(blanks) + 1;
  u64 value = 0;
  const auto [p, ec] = std::from_chars(mib.data() + start, end, value);
  if (ec != std::errc{} || p != end) return 256ull << 20;
  return std::clamp<u64>(value, 16, 4096) << 20;
}

bool detail::may_release(const std::shared_ptr<Placement>& place, host::Retirement& queue, ID3D12Resource* resource,
                         u32 (*references)(ID3D12Resource*)) {
  auto& phase = place->phase;
  if (phase.load(std::memory_order_acquire) == Phase::Parked && references(resource) == 1) {
    phase.store(Phase::Retiring, std::memory_order_release);
    queue.retire(host::Retired(Signal(place, Phase::Retiring, Phase::Retired)));
  }
  if (phase.load(std::memory_order_acquire) != Phase::Retired) return false;
  if (references(resource) != 1) {
    phase.store(Phase::Parked, std::memory_order_release);
    return false;
  }
  phase.store(Phase::Releasing, std::memory_order_release);
  return true;
}

bool detail::may_replace(const std::shared_ptr<Placement>& place, host::Retirement& queue) {
  auto& phase = place->phase;
  if (phase.load(std::memory_order_acquire) == Phase::Destroyed) {
    phase.store(Phase::Draining, std::memory_order_release);
    queue.retire(host::Retired(Signal(place, Phase::Draining, Phase::Vacant)));
  }
  return phase.load(std::memory_order_acquire) == Phase::Vacant;
}

namespace {

using namespace detail;
constexpr GUID kPlaceKey{0x572c79b4, 0x7d26, 0x4ab7, {0xa5, 0x85, 0xbd, 0xc3, 0xed, 0x81, 0xe7, 0x93}};

struct Release {
  void operator()(IUnknown* object) const noexcept {
    if (object) object->Release();
  }
};

struct Block;
struct Piece {
  Block* block = nullptr;
  std::shared_ptr<Placement> place;
  std::unique_ptr<ID3D12Resource, Release> buffer;
  shadow::Made made;
};

struct Block {
  std::shared_ptr<ID3D12Heap> heap;
  std::vector<Piece> slots;
  usize live = 0;
  usize ready = 0;
  Clock::time_point idle_since;
};

struct Bucket {
  std::mutex lock;
  std::vector<Piece*> ready;
  bool wanted = false;
  Clock::time_point last_request;
  Clock::time_point retry_after;
  // Only the worker walks the heaps or changes their size.
  std::vector<std::unique_ptr<Block>> heaps;
};

struct Pool {
  std::unique_ptr<ID3D12Device, Release> device;
  host::BufferCalls calls;
  u64 limit;
  u64 bytes = 0;
  HANDLE wake = nullptr;
  std::atomic<bool> stopped{false};
  std::array<Bucket, kClasses> classes;
};

bool prepare(Pool& pool, Block& block, Piece& piece, u64 offset, u64 width) {
  D3D12_RESOURCE_DESC desc{};
  desc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  desc.Width = width;
  desc.Height = 1;
  desc.DepthOrArraySize = 1;
  desc.MipLevels = 1;
  desc.SampleDesc.Count = 1;
  desc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  desc.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
  ID3D12Resource* raw = nullptr;
  const i32 placed =
      pool.calls.create_placed(pool.device.get(), block.heap.get(), offset, desc, D3D12_RESOURCE_STATE_COMMON, &raw);
  std::unique_ptr<ID3D12Resource, Release> buffer(raw);
  if (placed < 0 || !buffer) return false;
  void* data = nullptr;
  if (pool.calls.map(raw, &data) < 0 || !data) return false;

  auto place = std::make_shared<Placement>();
  place->heap = block.heap;
  if (!shadow::com::ComHold<Signal>::hold(Signal(place, Phase::Releasing, Phase::Destroyed), [&](void* tag) {
        return SUCCEEDED(raw->SetPrivateDataInterface(kPlaceKey, static_cast<IUnknown*>(tag)));
      }))
    return false;

  // Fresh and recycled ranges both have committed-buffer semantics, even on a partial first upload.
  std::memset(data, 0, static_cast<usize>(width));
  auto owner = std::make_shared<Signal>(place, Phase::Held, Phase::Parked);
  piece.block = &block;
  piece.place = std::move(place);
  piece.buffer = std::move(buffer);
  piece.made = {shadow::HostRef(std::move(owner), raw), static_cast<u8*>(data)};
  return true;
}

void publish(Bucket& bucket, Piece& piece) {
  bucket.ready.push_back(&piece);
  Block& block = *piece.block;
  if (++block.ready == block.live) block.idle_since = Clock::now();
}

bool grow(Pool& pool, Bucket& bucket, u64 width) {
  const usize count = pieces(width);
  const u64 bytes = width * count;
  D3D12_HEAP_DESC desc{};
  desc.SizeInBytes = bytes;
  desc.Properties.Type = D3D12_HEAP_TYPE_CUSTOM;
  desc.Properties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_WRITE_BACK;
  desc.Properties.MemoryPoolPreference = D3D12_MEMORY_POOL_L0;
  desc.Flags = D3D12_HEAP_FLAG_ALLOW_ONLY_BUFFERS;
  auto block = std::make_unique<Block>();
  ID3D12Heap* raw = nullptr;
  const i32 made = pool.calls.create_heap(pool.device.get(), desc, &raw);
  block->heap = std::shared_ptr<ID3D12Heap>(raw, Release{});
  if (made < 0 || !raw) return false;
  pool.calls.heap_counted(hostmem::Pool::Copies, raw);
  pool.calls.set_heap(pool.device.get(), raw, residency::Priority::Low);
  host::name(raw, [width] { return std::format("copy slabs, class {} KiB", width >> 10); });

  block->slots.resize(count);
  for (usize i = 0; i < count; ++i) {
    if (!prepare(pool, *block, block->slots[i], width * i, width)) break;
    ++block->live;
  }
  if (!block->live) return false;
  block->slots.resize(block->live);
  pool.bytes += bytes;
  bucket.heaps.push_back(std::move(block));
  const std::lock_guard guard(bucket.lock);
  for (Piece& piece : bucket.heaps.back()->slots) publish(bucket, piece);
  return true;
}

u32 references(ID3D12Resource* resource) {
  resource->AddRef();
  return resource->Release();
}

// Keep our COM reference through retirement. A descriptor can outlive the HostRef, so sample before and
// after the submission window. The range itself waits for actual COM destruction and a final retirement.
void recycle(Pool& pool, Bucket& bucket, Block& block, u64 width) {
  for (usize i = 0; i < block.slots.size(); ++i) {
    Piece& piece = block.slots[i];
    if (!piece.place || piece.place->phase.load(std::memory_order_acquire) == Phase::Held) continue;
    auto& queue = host::retirement();
    if (piece.buffer) {
      if (!may_release(piece.place, queue, piece.buffer.get(), references)) continue;
      piece.buffer.reset();
    }
    if (!may_replace(piece.place, queue)) continue;
    if (prepare(pool, block, piece, width * i, width)) {
      const std::lock_guard guard(bucket.lock);
      publish(bucket, piece);
    } else {
      piece.place.reset();
      const std::lock_guard guard(bucket.lock);
      if (--block.live == block.ready) block.idle_since = Clock::now();
    }
  }
}

void maintain(Pool& pool, Bucket& bucket, u64 width) {
  const usize count = pieces(width);
  for (auto it = bucket.heaps.begin(); it != bucket.heaps.end();) {
    Block& block = **it;
    recycle(pool, bucket, block, width);
    {
      const std::lock_guard guard(bucket.lock);
      const auto now = Clock::now();
      if (block.live && !surplus(block.live, block.ready, bucket.ready.size(), count, now - block.idle_since,
                                 now - bucket.last_request >= std::chrono::seconds(60))) {
        ++it;
        continue;
      }
      std::erase_if(bucket.ready, [&](const Piece* p) { return p->block == &block; });
    }
    it = bucket.heaps.erase(it);  // Release resources before their heap, outside the stock lock.
    pool.bytes -= width * count;
  }
  {
    const std::lock_guard guard(bucket.lock);
    if (!bucket.wanted) return;
    if (bucket.ready.size() > count / 4 || Clock::now() - bucket.last_request >= std::chrono::seconds(60)) {
      bucket.wanted = false;
      return;
    }
    // Leave the request pending while capped so repeated misses do not signal the worker.
    if (width * count > pool.limit - pool.bytes || Clock::now() < bucket.retry_after) return;
    bucket.wanted = false;
  }
  if (!grow(pool, bucket, width)) {
    {
      const std::lock_guard guard(bucket.lock);
      bucket.retry_after = Clock::now() + std::chrono::seconds(1);
      bucket.wanted = true;
    }
    LARP_LOG_ONCE(Warn, "gpu", "copy slab creation failed, using committed buffers", log_arg("size", width));
  }
}

DWORD WINAPI worker(void* context) {
  Pool& pool = *static_cast<Pool*>(context);
  SetThreadDescription(GetCurrentThread(), L"larp-copy-slabs");
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  try {
    bool pending = false;
    for (;;) {
      const DWORD result = WaitForSingleObject(pool.wake, pool.bytes ? 50 : pending ? 1000 : INFINITE);
      if (result == WAIT_FAILED) break;
      pending = false;
      for (usize i = 0; i < kClasses; ++i) {
        auto& bucket = pool.classes[i];
        maintain(pool, bucket, (i + 1) * kStep);
        // A later bucket may release the last heap, switching the next wait to idle.
        const std::lock_guard guard(bucket.lock);
        pending |= bucket.wanted;
      }
    }
  } catch (const std::bad_alloc&) {
    // An interrupted retirement cannot be made reusable. Leave its backing with the process host.
  }
  pool.stopped.store(true, std::memory_order_release);
  log_text(Level::Warn, "gpu", "copy slab worker stopped, using committed buffers");
  return 0;
}

// Like the host and the retirement queue, the worker and its stock live for the process.
Pool* start(ID3D12Device* device) {
  auto pool = std::unique_ptr<Pool>(new (std::nothrow) Pool{});
  if (!pool) return nullptr;
  device->AddRef();
  pool->device.reset(device);
  pool->calls = host::buffer_calls();
  pool->limit = bound(perf_flags::host::environment("LARP_COPY_SLABS_MB").value_or(""));
  pool->wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  if (!pool->wake) return nullptr;
  HANDLE thread = CreateThread(nullptr, 0, worker, pool.get(), 0, nullptr);
  if (!thread) {
    CloseHandle(pool->wake);
    return nullptr;
  }
  CloseHandle(thread);
  Pool* const started = pool.release();
  log_text(Level::Info, "gpu", std::format("standing PC copy slabs enabled, limit {} MiB", started->limit >> 20));
  return started;
}

bool native(const host::Host& h) {
  if (!h.device || !h.queues[0] || !h.fences[0]) return false;
  static const auto real = host::real_buffer_calls();
  static const auto release = host::real_device_calls().release;
  const auto& c = host::buffer_calls();
  return host::device_calls().release == release && c.create_committed == real.create_committed &&
         c.create_heap == real.create_heap && c.create_placed == real.create_placed && c.map == real.map &&
         c.heap_counted == real.heap_counted && c.set_heap == real.set_heap;
}

}  // namespace

shadow::Made take(const host::Host& h, u64 size) {
  if (!eligible(size)) return {};
  static const bool enabled = perf_flags::opted_in(perf_flags::host::environment("LARP_COPY_SLABS"));
  if (!enabled || !native(h)) return {};
  static Pool* const pool = start(h.device);
  if (!pool || pool->device.get() != h.device || pool->stopped.load(std::memory_order_acquire)) return {};

  Bucket& bucket = pool->classes[size / kStep - 1];
  shadow::Made made;
  bool wake = false;
  {
    const std::lock_guard guard(bucket.lock);
    bucket.last_request = Clock::now();
    if (!bucket.ready.empty()) {
      Piece* const piece = bucket.ready.back();
      bucket.ready.pop_back();
      --piece->block->ready;
      made = std::move(piece->made);
    }
    if (bucket.ready.size() <= pieces(size) / 4) wake = !std::exchange(bucket.wanted, true);
  }
  if (wake) SetEvent(pool->wake);
  return made;
}

}  // namespace larp::gpu::copyslab
