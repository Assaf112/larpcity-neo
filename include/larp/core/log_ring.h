// larp core: the last lines the log wrote, kept for crash reports.
//
// A fixed array of fixed-size slots and one atomic counter. A writer takes
// the next number, which names its slot, and copies its line there: no lock,
// no allocation, one atomic add and one copy of at most kText bytes. Each
// slot carries a sequence word (odd while it is written, `2 * number + 2`
// once whole), so a reader, which a crash report is, takes only whole lines
// and tells which line of the run a slot holds. A line longer than a slot
// is cut.
//
// Writers on several threads never wait for each other. Two of them come to
// one slot only when one is kLines lines ahead of the other while that one
// is still copying (it was taken off its processor in the middle): the
// later one finds the slot's word odd and lets its line go, so a slot has
// one writer at a time and a reader never takes a mix of two lines.
#pragma once

#include <atomic>
#include <cstring>
#include <string_view>

#include "larp/core/base.h"

namespace larp {

namespace log_ring_detail {
struct TestAccess;
}

class LogRing {
 public:
  static constexpr usize kLines = 256;
  static constexpr usize kSlotBytes = 512;
  static constexpr usize kText = kSlotBytes - sizeof(std::atomic<u64>) - sizeof(u32);

  constexpr LogRing() noexcept = default;
  LogRing(const LogRing&) = delete;
  LogRing& operator=(const LogRing&) = delete;

  // Keeps `line` (its line end, if it has one, is left out). Never waits and
  // never allocates.
  void note(std::string_view line) noexcept {
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
    write_number(next_.fetch_add(1, std::memory_order_relaxed), line);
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
      const Slot& slot = slots_[number % kLines];
      const u64 whole = 2 * number + 2;
      if (slot.seq.load(std::memory_order_acquire) != whole) continue;
      const usize n = slot.len < kText ? slot.len : kText;
      std::memcpy(copy, slot.text, n);
      if (slot.seq.load(std::memory_order_acquire) != whole) continue;
      each(number, std::string_view(copy, n));
      ++given;
    }
    return given;
  }

 private:
  friend struct log_ring_detail::TestAccess;

  // Writes the line for `number`, already taken from next_. A line from an
  // older generation leaves a newer one that has since taken the slot.
  void write_number(u64 number, std::string_view line) noexcept {
    Slot& slot = slots_[number % kLines];
    // Claims the slot: its word goes from even (whole, or never used) to odd.
    u64 seen = slot.seq.load(std::memory_order_relaxed);
    if ((seen & 1) != 0 || seen > 2 * number ||
        !slot.seq.compare_exchange_strong(seen, 2 * number + 1, std::memory_order_acquire, std::memory_order_relaxed)) {
      return;
    }
    const usize n = line.size() < kText ? line.size() : kText;
    std::memcpy(slot.text, line.data(), n);
    slot.len = static_cast<u32>(n);
    slot.seq.store(2 * number + 2, std::memory_order_release);
  }

  struct Slot {
    std::atomic<u64> seq{0};
    u32 len = 0;
    char text[kText] = {};
  };
  static_assert(sizeof(Slot) == kSlotBytes);

  alignas(64) std::atomic<u64> next_{0};
  alignas(64) Slot slots_[kLines];
};

// The log's own ring: every line the log writes (log.h), whether or not the
// log was started.
[[nodiscard]] LogRing& log_ring() noexcept;

}  // namespace larp
