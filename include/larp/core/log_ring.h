// larp core: the last lines the log wrote, kept for crash reports.
//
// A fixed array of fixed-size slots and one atomic counter. A writer takes
// the next number, which names its slot, and copies its line there: no lock,
// no allocation, one atomic add and one copy of at most kText bytes. Each
// slot carries a sequence word (odd while it is written or copied out,
// `2 * number + 2` once whole), so a reader, which a crash report is, takes
// only whole lines and tells which line of the run a slot holds. A reader
// marks the word odd itself while it copies a line out, keeping concurrent
// writers off the slot without a lock. A line longer than a slot is cut.
//
// Writers on several threads never wait for each other. Two of them come to
// one slot only when one is kLines lines ahead of the other while that one
// is still copying (it was taken off its processor in the middle): the
// later one finds the slot's word odd and lets its line go (as does a
// writer that meets a reader copying the slot), so a slot has one writer
// at a time and a reader never takes a mix of two lines.
#pragma once

#include <atomic>
#include <cstring>
#include <string_view>

#include "larp/core/base.h"

namespace larp {

class LogRing {
 public:
  static constexpr usize kLines = 256;
  static constexpr usize kSlotBytes = 512;
  static constexpr usize kText = kSlotBytes - sizeof(std::atomic<u64>) - sizeof(u32);

  constexpr LogRing() noexcept = default;
  LogRing(const LogRing&) = delete;
  LogRing& operator=(const LogRing&) = delete;

  // Called by read() after it claims a slot and before it copies the line
  // out, when set: lets a test hold a reader in that window.
  inline static void (*read_claim_for_tests)(u64 number) = nullptr;

  // Keeps `line` (its line end, if it has one, is left out). Never waits and
  // never allocates.
  void note(std::string_view line) noexcept {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
    const u64 number = next_.fetch_add(1, std::memory_order_relaxed);
    Slot& slot = slots_[number % kLines];
    // Claims the slot: its word goes from even (whole, or never used) to odd.
    u64 seen = slot.seq.load(std::memory_order_relaxed);
    if ((seen & 1) != 0 ||
        !slot.seq.compare_exchange_strong(seen, 2 * number + 1, std::memory_order_acquire, std::memory_order_relaxed)) {
      return;
    }
    const usize n = line.size() < kText ? line.size() : kText;
    std::memcpy(slot.text, line.data(), n);
    slot.len = static_cast<u32>(n);
    slot.seq.store(2 * number + 2, std::memory_order_release);
  }

  // How many lines were ever noted.
  [[nodiscard]] u64 noted() const noexcept { return next_.load(std::memory_order_acquire); }

  // Calls `each(number, line)` for the last `last` lines still held, oldest
  // first; a line being written, or written over meanwhile, is left out.
  // `line` is a copy on this function's stack. Returns how many it gave.
  template <class Each>
  usize read(Each&& each, usize last = kLines) const {
    if (last > kLines) last = kLines;
    const u64 end = next_.load(std::memory_order_acquire);
    usize given = 0;
    char copy[kText];
    for (u64 number = end > last ? end - last : 0; number < end; ++number) {
      Slot& slot = slots_[number % kLines];
      const u64 whole = 2 * number + 2;
      // Claim the slot: its word goes from whole to odd, so a writer for
      // this slot drops its line instead of changing the text under us.
      u64 seen = whole;
      if (!slot.seq.compare_exchange_strong(seen, whole | 1, std::memory_order_acquire, std::memory_order_relaxed))
        continue;
      if (read_claim_for_tests != nullptr) read_claim_for_tests(number);
      const usize n = slot.len < kText ? slot.len : kText;
      std::memcpy(copy, slot.text, n);
      slot.seq.store(whole, std::memory_order_release);
      each(number, std::string_view(copy, n));
      ++given;
    }
    return given;
  }

 private:
  struct Slot {
    std::atomic<u64> seq{0};
    u32 len = 0;
    char text[kText] = {};
  };
  static_assert(sizeof(Slot) == kSlotBytes);

  alignas(64) std::atomic<u64> next_{0};
  // Mutable because read() claims a slot (an odd sequence word) while it
  // copies a line out; the logical value of the ring does not change.
  alignas(64) mutable Slot slots_[kLines];
};

// The log's own ring: every line the log writes (log.h), whether or not the
// log was started.
[[nodiscard]] LogRing& log_ring() noexcept;

}  // namespace larp
