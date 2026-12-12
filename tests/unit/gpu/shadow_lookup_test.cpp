// The lookup of title buffers' host copies (gpu/shadow_lookup.h) with
// stand-ins for the host's buffers; the refdiff mode gpu-shadow-lookup runs it
// against the Rust's lines.
#include "larp/gpu/shadow_lookup.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <optional>
#include <vector>

#include "check.h"
#include "larp/gpu/ownedslab.h"
#include "larp/gpu/poolheap.h"

#if defined(_WIN32)
#include <d3d12.h>
#include <windows.h>
#undef small
#undef near
#undef far
#endif

using namespace larp;
namespace os = larp::gpu::ownedslab;
namespace sh = larp::gpu::shadow;
namespace st = larp::gpu::staging;

#define CK(...) CHECK((__VA_ARGS__))

namespace {

// Host memory the stand-ins hand out, let go at the next fresh().
std::vector<std::unique_ptr<u8[]>> g_memory;
u8* memory(u64 bytes) {
  g_memory.push_back(std::make_unique<u8[]>(static_cast<usize>(bytes)));
  return g_memory.back().get();
}

void fresh() {
  sh::detail::lookup_reset();
  sh::detail::reset();
  sh::detail::copy_reset();
  sh::LookupHooks h;
  h.shared_buffer = [](u64 size) { return sh::Made{std::make_shared<int>(1), memory(size)}; };
  h.uav_buffer = [](u64) -> sh::HostRef { return std::make_shared<int>(2); };
  h.card_ready = [] { return true; };
  h.host_ram_ok = [] { return true; };
  h.may_place = [](u64) { return true; };
  h.long_ago = [](u64, u64, u64) { return true; };
  h.references = [](const sh::HostRef&) { return u32{1}; };
  h.read_title = [](u64, std::span<u8> into) {
    for (u8& b : into) b = 0x5a;
    return true;
  };
  h.owned = [](usize, usize) { return true; };
  h.owned_title_buffer = [](u64, void*, u64) -> sh::HostRef { return std::make_shared<int>(3); };
  sh::set_lookup_hooks(h);
  st::StagingHooks s;
  s.host_upload_buffer = [](u64 bytes, ID3D12Resource** buffer, u8** data) {
    *buffer = nullptr;
    *data = memory(bytes);
    return true;
  };
  st::set_staging_hooks(s);
}

void done() {
  sh::detail::lookup_reset();
  sh::detail::reset();
  sh::detail::copy_reset();
  st::set_staging_hooks({});
  g_memory.clear();
}

}  // namespace

TEST(gpu_shadow_lookup_null_page_ask_gets_none_and_counts) {
  fresh();
  CK(sh::find(0x100, 16) == nullptr);
  CK(sh::null_asks() == 1);
  CK(sh::windows_alive().empty());
  done();
}

TEST(gpu_shadow_lookup_two_asks_in_one_window_share_it) {
  fresh();
  auto h = sh::lookup_hooks();
  h.owned = nullptr;
  sh::set_lookup_hooks(h);
  const sh::ShadowRef a = sh::find(0x1000'0010, 16);
  const sh::ShadowRef b = sh::find(0x1000'1000, 64);
  CK(a != nullptr);
  CK(a == b);
  CK(a->window);
  CK(a->start == 0x1000'0000 && a->len == sh::kWindow);
  CK(sh::windows_alive().size() == 1);
  CK(sh::windows_over(0x1000'0000, 0x1000'0001) == 1);
  done();
}

TEST(gpu_shadow_lookup_let_go_idle_only_what_nothing_names) {
  fresh();
  auto h = sh::lookup_hooks();
  h.owned = nullptr;
  sh::set_lookup_hooks(h);
  sh::ShadowRef held = sh::find(0x2000'0000, 256);
  CK(held != nullptr);
  sh::let_go_idle();
  CK(sh::windows_alive().size() == 1);
  CK(sh::let_go()[0] == 0);
  held.reset();
  sh::let_go_idle();
  CK(sh::windows_alive().empty());
  CK(sh::let_go()[0] == 1 && sh::let_go()[1] == sh::kWindow);
  done();
}

TEST(gpu_shadow_lookup_mirrored_copy_goes_on_the_card) {
  fresh();
  auto h = sh::lookup_hooks();
  h.owned = nullptr;
  sh::set_lookup_hooks(h);
  constexpr u64 kStart = 0x3000'0000, kLen = u64{2} << 20;
  sh::register_buffer(1, kStart, kLen);
  const sh::ShadowRef s = sh::find(kStart + 0x100, 16);
  CK(s != nullptr);
  CK(!s->window);
  CK(s->card != nullptr);
  CK(s->card && s->card->size == kLen);
  CK(sh::counters().card_bytes[0].load() == kLen);
  CK(sh::find(kStart + 0x200, 16) == s);
  done();
}

TEST(gpu_shadow_lookup_owned_upload_queues_one_send) {
  fresh();
  constexpr u64 kStart = 0x4000'0000, kLen = 0x3000;
  sh::register_buffer(1, kStart, kLen);
  const sh::ShadowRef s = sh::find(kStart, 16);
  CK(s != nullptr);
  CK(s->owned_memory);
  CK(!sh::owned_sends_waiting());
  sh::owned_upload(s, sh::Upload::Written);
  CK(sh::owned_sends_waiting());
  const auto sends = sh::owned_sends(1);
  CK(sends.size() == 1);
  CK(sends.size() == 1 && sends[0].copy == s && sends[0].len == kLen);
  CK(sh::owned_uploads()[2] == 1 && sh::owned_uploads()[3] == kLen);
  CK(!sh::owned_sends_waiting());
  done();
}

namespace {
int g_refused = 0;
bool g_host = false;
}  // namespace

// shadow.rs's owned_copy: the title-buffer pool's buffer refused (poolheap::refused) only when there is a host that
// did not make it; with none the Rust's closure returns at `host()?` first.
TEST(gpu_shadow_lookup_owned_pool_refused_only_with_a_host) {
  for (const int hosted : {0, 1, 2}) {
    fresh();
    auto h = sh::lookup_hooks();
    g_refused = 0;
    g_host = hosted == 1;
    h.pool_buffer = [](usize, u64, void** heap, u64* offset) {
      *heap = nullptr;
      *offset = 0;
      return true;
    };
    h.owned_title_buffer = [](u64, void*, u64) -> sh::HostRef { return nullptr; };
    h.pool_refused = [] { ++g_refused; };
    if (hosted != 2) h.host_present = [] { return g_host; };
    sh::set_lookup_hooks(h);
    constexpr u64 kStart = 0x5000'0000, kLen = 0x3000;
    sh::register_buffer(1, kStart, kLen);
    CK(sh::find(kStart, 16) == nullptr);
    // No host: not refused; a host (or no answer, as before): refused once.
    CK(g_refused == (hosted == 0 ? 0 : 1));
    done();
  }
}

namespace {

struct MockHeap {
  std::atomic<int> refs{1};
  std::atomic<int>* live_heaps = nullptr;
  explicit MockHeap(std::atomic<int>* live) noexcept : live_heaps(live) {
    live_heaps->fetch_add(1, std::memory_order_relaxed);
  }
  void add_ref() noexcept { refs.fetch_add(1, std::memory_order_relaxed); }
  void release() noexcept {
    if (refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
      live_heaps->fetch_sub(1, std::memory_order_relaxed);
      delete this;
    }
  }
};

class MockHeapRef {
 public:
  explicit MockHeapRef(MockHeap* owned) noexcept : heap_(owned) {}
  MockHeapRef(const MockHeapRef& other) noexcept : heap_(other.heap_) {
    if (heap_ != nullptr) heap_->add_ref();
  }
  MockHeapRef(MockHeapRef&& other) noexcept : heap_(std::exchange(other.heap_, nullptr)) {}
  MockHeapRef& operator=(MockHeapRef other) noexcept {
    std::swap(heap_, other.heap_);
    return *this;
  }
  ~MockHeapRef() {
    if (heap_ != nullptr) heap_->release();
  }
  [[nodiscard]] MockHeap* take() noexcept { return std::exchange(heap_, nullptr); }

 private:
  MockHeap* heap_ = nullptr;
};

struct MockResource {
  bool placed = false;
  std::atomic<int>* live_placed = nullptr;
  MockHeap* held_heap = nullptr;
  void* held_place = nullptr;

  MockResource(bool is_placed, std::atomic<int>* placed_counter) noexcept
      : placed(is_placed), live_placed(placed_counter) {
    if (placed && live_placed != nullptr) live_placed->fetch_add(1, std::memory_order_relaxed);
  }
  MockResource(const MockResource&) = delete;
  MockResource& operator=(const MockResource&) = delete;
  ~MockResource() {
    if (held_place != nullptr) {
      (*static_cast<const sh::com::UnknownVtbl* const*>(held_place))->release(held_place);
    }
    if (held_heap != nullptr) held_heap->release();
    if (placed && live_placed != nullptr) live_placed->fetch_sub(1, std::memory_order_relaxed);
  }
};

struct SlabStandIn {
  os::detail::Counts counts;
  os::detail::Slabs<MockHeapRef> slabs{&counts, std::nullopt};
  std::atomic<int> live_heaps{0};
  std::atomic<int> live_placed_buffers{0};
  int committed_buffers = 0;
  bool fail_placed_create = false;
  bool fail_pool_hold = false;
  bool fail_slab_hold = false;
};

SlabStandIn* g_slab_env = nullptr;

void install_slab_stand_in(SlabStandIn* env) {
  g_slab_env = env;
  auto h = sh::lookup_hooks();
  h.slab_place = [](u64 size, void** heap, u64* at, os::Placed* placed) {
    auto p = g_slab_env->slabs.place(
        size, []() -> std::optional<MockHeapRef> { return MockHeapRef(new MockHeap(&g_slab_env->live_heaps)); });
    if (!p) return false;
    *heap = p->heap.take();
    *at = p->at;
    *placed = std::move(p->placed);
    return true;
  };
  h.owned_title_buffer = [](u64, void* heap, u64) -> sh::HostRef {
    if (heap != nullptr) {
      if (g_slab_env->fail_placed_create) return nullptr;
      return std::make_shared<MockResource>(true, &g_slab_env->live_placed_buffers);
    }
    ++g_slab_env->committed_buffers;
    return std::make_shared<MockResource>(false, &g_slab_env->live_placed_buffers);
  };
  h.pool_hold = [](const sh::HostRef& buffer, void* heap) {
    if (g_slab_env->fail_pool_hold || !buffer || heap == nullptr) return false;
    auto* const h_ptr = static_cast<MockHeap*>(heap);
    h_ptr->add_ref();
    std::static_pointer_cast<MockResource>(buffer)->held_heap = h_ptr;
    return true;
  };
  h.slab_hold = [](const sh::HostRef& buffer, void* unknown) {
    if (g_slab_env->fail_slab_hold || !buffer || unknown == nullptr) return false;
    (*static_cast<const sh::com::UnknownVtbl* const*>(unknown))->add_ref(unknown);
    std::static_pointer_cast<MockResource>(buffer)->held_place = unknown;
    return true;
  };
  h.heap_release = [](void* heap) {
    if (heap != nullptr) static_cast<MockHeap*>(heap)->release();
  };
  sh::set_lookup_hooks(h);
}

}  // namespace

// Regression test for larp#3285: when a `Shadow` drops while descriptor tables, command lists or retire queues still
// retain a reference to its host buffer, `ownedslab::Placed` must live with the buffer rather than dropping with
// `Shadow`, so `ownedslab` `live` and `kept` stay exact and enforce `2 * live + kSlack`.
TEST(gpu_shadow_lookup_owned_slab_lifetime_follows_retained_buffer) {
  fresh();
  SlabStandIn env;
  install_slab_stand_in(&env);

  // 1. Single buffer retained past Shadow destruction.
  sh::HostRef retained_first;
  {
    constexpr u64 kStart = 0x6000'0000, kLen = os::kAlign;
    sh::register_buffer(1, kStart, kLen);
    sh::ShadowRef s = sh::find(kStart, 16);
    REQUIRE(s != nullptr);
    CK(env.live_placed_buffers.load() == 1 && env.committed_buffers == 0);
    CK(env.counts.live.load() == os::kAlign && env.counts.kept.load() == os::kHeap);
    // Simulate descriptor stage / command list holding a COM ref on ID3D12Resource, then unregistering and dropping
    // Shadow + rotating slabs.now away from the first heap.
    retained_first = s->buffer;
    sh::unregister(1, kStart);
    s.reset();
    env.slabs.now.reset();
  }
  CK(sh::counters().owned_live[0].load() == 0);
  // Shadow is gone and slabs.now is gone, yet the retained buffer still pins the 16 MiB heap and its Placed!
  CK(env.live_heaps.load() == 1);
  CK(env.counts.live.load() == os::kAlign);
  CK(env.counts.kept.load() == os::kHeap);

  retained_first.reset();
  CK(env.live_heaps.load() == 0);
  CK(env.counts.live.load() == 0);
  CK(env.counts.kept.load() == 0);

  // 2. Pinning one 1 MiB buffer per 16 MiB heap across 20 heaps (20 MiB retained buffers) while dropping every Shadow:
  // because Placed stays attached to the retained buffers, `kept` never exceeds `2 * retained_bytes + kSlack + kHeap`
  // (instead of undercounting live=0/kept=0 and pinning all 20 * 16 MiB = 320 MiB in Pool::Copies).
  std::vector<sh::HostRef> retained;
  for (u64 h_idx = 0; h_idx < 20; ++h_idx) {
    for (u64 slot = 0; slot < 16; ++slot) {
      const u64 addr = 0x6100'0000 + (h_idx * 16 + slot) * os::kLargest;
      sh::register_buffer(1, addr, os::kLargest);
      sh::ShadowRef s = sh::find(addr, 16);
      REQUIRE(s != nullptr);
      if (slot == 0) retained.push_back(s->buffer);
      sh::unregister(1, addr);
    }
  }
  CK(sh::counters().owned_live[0].load() == 0);
  const u64 live_now = env.counts.live.load();
  const u64 kept_now = env.counts.kept.load();
  const u64 pinned_heaps = static_cast<u64>(env.live_heaps.load());
  CK(kept_now == pinned_heaps * os::kHeap);
  CK(kept_now <= 2 * live_now + os::kSlack + os::kHeap);
  CK(kept_now < u64{320} << 20);
  CK(env.committed_buffers > 0);

  retained.clear();
  env.slabs.now.reset();
  CK(env.counts.live.load() == 0 && env.counts.kept.load() == 0 && env.live_heaps.load() == 0);
  g_slab_env = nullptr;
  done();
}

TEST(gpu_shadow_lookup_owned_slab_hold_failures_fall_back_without_leak) {
  for (const int failure : {0, 1, 2}) {
    fresh();
    SlabStandIn env;
    env.fail_placed_create = failure == 0;
    env.fail_pool_hold = failure == 1;
    env.fail_slab_hold = failure == 2;
    install_slab_stand_in(&env);

    constexpr u64 kStart = 0x6800'0000, kLen = os::kAlign;
    sh::register_buffer(1, kStart, kLen);
    sh::ShadowRef s = sh::find(kStart, 16);
    REQUIRE(s != nullptr);
    // Fell back cleanly to a committed buffer, and neither Placed nor the placed buffer nor an extra heap ref leaked.
    CK(env.committed_buffers == 1);
    CK(env.live_placed_buffers.load() == 0);
    CK(env.counts.live.load() == 0);
    env.slabs.now.reset();
    CK(env.counts.kept.load() == 0);
    CK(env.live_heaps.load() == 0);

    sh::unregister(1, kStart);
    s.reset();
    g_slab_env = nullptr;
    done();
  }
}

#if defined(_WIN32)
namespace {
ID3D12Device* g_d3d_device = nullptr;
}  // namespace

TEST(gpu_shadow_lookup_real_d3d12_resource_holds_placed_until_last_com_release) {
  const HMODULE d3d12 = LoadLibraryExW(L"d3d12.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  REQUIRE(d3d12 != nullptr);
  using Create = HRESULT(WINAPI*)(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);
  const auto create = reinterpret_cast<Create>(reinterpret_cast<void*>(GetProcAddress(d3d12, "D3D12CreateDevice")));
  REQUIRE(create != nullptr);
  if (FAILED(
          create(nullptr, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), reinterpret_cast<void**>(&g_d3d_device))) ||
      g_d3d_device == nullptr) {
    std::printf("  (no host D3D12 device: SetPrivateDataInterface lifetime not tested on hardware)\n");
    return;
  }

  fresh();
  os::OwnedslabHooks oh;
  oh.host_device = [] { return g_d3d_device; };
  os::set_ownedslab_hooks(oh);

  auto h = sh::lookup_hooks();
  h.slab_place = [](u64 size, void** heap, u64* at, os::Placed* placed) {
    auto p = os::place(size);
    if (!p) return false;
    *heap = p->heap;
    *at = p->at;
    *placed = std::move(p->placed);
    return true;
  };
  h.owned_title_buffer = [](u64 size, void* heap, u64 offset) -> sh::HostRef {
    D3D12_RESOURCE_DESC desc{};
    larp::gpu::poolheap::buffer_desc(size, &desc);
    ID3D12Resource* buffer = nullptr;
    HRESULT hr = E_FAIL;
    if (heap != nullptr) {
      hr =
          g_d3d_device->CreatePlacedResource(static_cast<ID3D12Heap*>(heap), offset, &desc, D3D12_RESOURCE_STATE_COMMON,
                                             nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&buffer));
    } else {
      D3D12_HEAP_PROPERTIES props{};
      props.Type = D3D12_HEAP_TYPE_DEFAULT;
      hr = g_d3d_device->CreateCommittedResource(&props, D3D12_HEAP_FLAG_NONE, &desc, D3D12_RESOURCE_STATE_COMMON,
                                                 nullptr, __uuidof(ID3D12Resource), reinterpret_cast<void**>(&buffer));
    }
    if (FAILED(hr) || buffer == nullptr) return nullptr;
    return sh::HostRef(buffer, [](void* p) { static_cast<ID3D12Resource*>(p)->Release(); });
  };
  h.pool_hold = [](const sh::HostRef& buffer, void* heap) {
    return buffer != nullptr &&
           larp::gpu::poolheap::hold(static_cast<ID3D12Resource*>(buffer.get()), static_cast<ID3D12Heap*>(heap));
  };
  h.slab_hold = [](const sh::HostRef& buffer, void* unknown) {
    static constexpr GUID kKey = {0xa3a1cfd4, 0x3be4, 0x4344, {0x8a, 0x6d, 0xb8, 0xb3, 0x6d, 0xe3, 0x9f, 0x24}};
    return buffer != nullptr && unknown != nullptr &&
           SUCCEEDED(static_cast<ID3D12Resource*>(buffer.get())
                         ->SetPrivateDataInterface(kKey, static_cast<IUnknown*>(unknown)));
  };
  h.heap_release = [](void* heap) {
    if (heap != nullptr) static_cast<ID3D12Heap*>(heap)->Release();
  };
  sh::set_lookup_hooks(h);

  const auto before = os::counts();
  constexpr u64 kStart = 0x7000'0000, kLen = os::kAlign;
  sh::register_buffer(1, kStart, kLen);
  sh::ShadowRef s = sh::find(kStart, 16);
  REQUIRE(s != nullptr && s->buffer != nullptr);
  CK(os::counts().first == before.first + os::kAlign);

  // Retain raw COM reference on ID3D12Resource across Shadow teardown.
  auto* const raw = static_cast<ID3D12Resource*>(s->buffer.get());
  raw->AddRef();
  sh::unregister(1, kStart);
  s.reset();
  CK(sh::counters().owned_live[0].load() == 0);
  CK(os::counts().first == before.first + os::kAlign);

  // Last COM Release on ID3D12Resource destroys private-data ComHold<Placed> and decrements ownedslab::counts().first.
  CK(raw->Release() == 0);
  CK(os::counts().first == before.first);

  os::set_ownedslab_hooks({});
  done();
  g_d3d_device->Release();
  g_d3d_device = nullptr;
}
#endif
