// Standing PC copy slabs adapted from larp-more-better af6892c, crates/larp-gpu/src/copyslab.rs.
// Original larp-frontier by CuddlyBlanket, GPL-3.0-or-later.
#pragma once

#include <atomic>
#include <chrono>
#include <memory>
#include <string_view>
#include <utility>

#include "larp/core/base.h"

struct ID3D12Heap;
struct ID3D12Resource;

namespace larp::gpu {
namespace host {
struct Host;
class Retirement;
}  // namespace host
namespace shadow {
struct Made;
}

namespace copyslab {

// LARP_COPY_SLABS=1/on. Empty on a miss, including the first request while the worker starts.
[[nodiscard]] shadow::Made take(const host::Host& host, u64 size);

namespace detail {

inline constexpr u64 kStep = 64 << 10;
inline constexpr usize kClasses = 15;
inline constexpr u64 kTarget = 4 << 20;
using Clock = std::chrono::steady_clock;

[[nodiscard]] constexpr bool eligible(u64 bytes) noexcept {
  return bytes != 0 && bytes <= kClasses * kStep && bytes % kStep == 0;
}

[[nodiscard]] constexpr usize pieces(u64 bytes) noexcept {
  return eligible(bytes) ? static_cast<usize>(kTarget / bytes) : 0;
}

[[nodiscard]] u64 bound(std::string_view mib) noexcept;

// Keep enough stock for two refills while this class is in demand. The last return starts the idle hold.
[[nodiscard]] constexpr bool surplus(usize total, usize ready, usize stock, usize per_heap, Clock::duration idle,
                                     bool cold) noexcept {
  return ready == total && idle >= std::chrono::seconds(60) && (cold || stock >= ready + 2 * (per_heap / 4 + 1));
}

// Only the worker advances a returned piece. The HostRef, COM private data and submission retirement
// callbacks only publish completion. Even an inaccurate COM count cannot authorize a new placement.
enum class Phase : u8 { Held, Parked, Retiring, Retired, Releasing, Destroyed, Draining, Vacant };
struct Placement {
  std::shared_ptr<ID3D12Heap> heap;
  std::atomic<Phase> phase{Phase::Held};
};

struct Signal {
  std::shared_ptr<Placement> place;
  Phase from, to;

  Signal(std::shared_ptr<Placement> p, Phase before, Phase after) noexcept
      : place(std::move(p)), from(before), to(after) {}
  Signal(Signal&&) noexcept = default;
  ~Signal() {
    if (place) place->phase.compare_exchange_strong(from, to, std::memory_order_release);
  }
};

// A descriptor may have retained a reference while the submission was pending.
[[nodiscard]] bool may_release(const std::shared_ptr<Placement>& place, host::Retirement& queue,
                               ID3D12Resource* resource, u32 (*references)(ID3D12Resource*));
[[nodiscard]] bool may_replace(const std::shared_ptr<Placement>& place, host::Retirement& queue);

}  // namespace detail
}  // namespace copyslab
}  // namespace larp::gpu
