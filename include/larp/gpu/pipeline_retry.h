#pragma once

#include <atomic>
#include <utility>

#include "larp/core/base.h"

namespace larp::gpu::pipeline::retry {

// A run-wide cap keeps repeated driver refusals from creating an unbounded
// queue of work. The count records admitted pipelines, including retries that
// later fail.
class Admissions {
 public:
  explicit Admissions(u64 limit = 64) : limit_(limit) {}

  [[nodiscard]] bool take() noexcept {
    u64 current = used_.load(std::memory_order_relaxed);
    while (current < limit_) {
      if (used_.compare_exchange_weak(current, current + 1, std::memory_order_relaxed)) return true;
    }
    return false;
  }

  [[nodiscard]] u64 used() const noexcept { return used_.load(std::memory_order_relaxed); }

 private:
  const u64 limit_;
  std::atomic<u64> used_{0};
};

// Reattempt only a live-device OOM. Room and liveness are checked before each
// retry, and wait is supplied by the platform caller so policy stays testable.
template <class Result, class IsOom, class Make, class Live, class Room, class Wait>
[[nodiscard]] Result after_oom(Result first, IsOom&& is_oom, Make&& make, Live&& live, Room&& room, Wait&& wait,
                               Admissions& admissions, u32 attempts = 3) {
  if (!is_oom(first) || attempts == 0 || !live() || !admissions.take()) return first;
  u32 waits_left = 20;
  for (u32 attempt = 0; attempt < attempts; ++attempt) {
    bool ready = room();
    while (!ready && waits_left != 0 && live()) {
      wait();
      --waits_left;
      ready = room();
    }
    if (!live() || !ready) return first;
    Result result = make();
    if (!is_oom(result)) return result;
    first = result;
  }
  return first;
}

}  // namespace larp::gpu::pipeline::retry
