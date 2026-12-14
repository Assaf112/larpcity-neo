#pragma once

#include <atomic>
#include <mutex>
#include <thread>

#include "larp/core/base.h"

namespace larp::gpu {

// Asymmetric mutex for single-owner command-list recording.
//
// Ownership & handoff invariant:
//   - At most one thread at a time owns an open command list for recording,
//     identified by `owner_tid` (set on create/open/reset, cleared to 0 on
//     close/release/clear).
//   - While `owner_tid == this_thread_token()`, recording methods enter
//     `OwnerGuard` without acquiring `mu_`: they publish `owner_in_ = 1`
//     (`seq_cst`) and verify `external_waiters_ == 0` (`seq_cst`).
//   - All other callers — including cross-thread readers (`list::state_of`,
//     `HostList::wrote`, submission/flight inspection) and lifecycle transitions
//     (`close`, `reset`, `release`, `clear`) — acquire `OwnerMutex` via standard
//     `lock()` / `unlock()` (`std::lock_guard` / `std::unique_lock`). `lock()`
//     acquires `mu_`, publishes `external_waiters_ = 1` (`seq_cst`), and waits
//     until `owner_in_ == 0` (`seq_cst`) before entering the critical section.
//   - If an owner entering `OwnerGuard` observes `external_waiters_ != 0`, it
//     clears `owner_in_ = 0` (`release`) before calling `lock()`, preventing
//     deadlock with an external caller that already holds `mu_`.
//   - Non-owner callers entering `OwnerGuard` also fall back to `lock()`, so
//     they are mutually excluded from both the owner fast path and other
//     external callers.
//
// Dekker mutual exclusion & happens-before:
//   - Owner fast -> External: `owner_in_.store(0, release)` synchronizes-with
//     `owner_in_.load(seq_cst) == 0`.
//   - External -> Owner fast: `external_waiters_.store(0, release)`
//     synchronizes-with `external_waiters_.load(seq_cst) == 0`.
//   - Fallback / External <-> External: synchronized by `mu_`.
//
// Non-reentrant (same contract as `std::mutex`).
class OwnerMutex {
 public:
  OwnerMutex() = default;
  OwnerMutex(const OwnerMutex&) = delete;
  OwnerMutex& operator=(const OwnerMutex&) = delete;

  static u64 this_thread_token() noexcept {
    thread_local const u64 token = [] {
      static std::atomic<u64> next{1};
      return next.fetch_add(1, std::memory_order_relaxed);
    }();
    return token;
  }

  void lock() {
    mu_.lock();
    external_waiters_.store(1, std::memory_order_seq_cst);
    while (owner_in_.load(std::memory_order_seq_cst) != 0) {
      std::this_thread::yield();
    }
  }

  void unlock() noexcept {
    external_waiters_.store(0, std::memory_order_release);
    mu_.unlock();
  }

  class OwnerGuard {
   public:
    OwnerGuard(const std::atomic<u64>& owner_tid, OwnerMutex& m) : m_(m) {
      if (owner_tid.load(std::memory_order_relaxed) == this_thread_token()) {
        m_.owner_in_.store(1, std::memory_order_seq_cst);
        if (m_.external_waiters_.load(std::memory_order_seq_cst) == 0) {
          fast_ = true;
          return;
        }
        m_.owner_in_.store(0, std::memory_order_release);
      }
      m_.lock();
    }

    ~OwnerGuard() {
      if (fast_) {
        m_.owner_in_.store(0, std::memory_order_release);
      } else {
        m_.unlock();
      }
    }

    OwnerGuard(const OwnerGuard&) = delete;
    OwnerGuard& operator=(const OwnerGuard&) = delete;

   private:
    OwnerMutex& m_;
    bool fast_ = false;
  };

 private:
  std::mutex mu_;
  std::atomic<u32> owner_in_{0};
  std::atomic<u32> external_waiters_{0};
};

}  // namespace larp::gpu
