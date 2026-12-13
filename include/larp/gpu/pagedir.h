// Two-level sparse radix dirty map over the 40-bit console virtual address
// space at 64 KiB page granularity (design/ARCHITECTURE.md section 4.1).
//
// The 40-bit address space (1 TiB) holds 2^24 = 16,777,216 pages of 64 KiB:
//   - L1: 1,024 atomic pointers to 1 GiB leaves, plus a 16-word non-empty
//     summary bitmap so clean 1 GiB spans skip in one bit scan.
//   - L2 (Leaf): allocated lazily on first write to its 1 GiB span; holds a
//     256-word (2 KiB) non-empty summary bitmap (one 64-bit word per 4 MiB
//     chunk) and 16,384 atomic 64-bit PageEntry records.
//
// Writers stamp dirty epochs with lock-free atomic max updates; readers query
// arbitrary page intervals lock-free via std::countr_zero over the summary
// bitmaps without std::shared_mutex contention or tree pointer chasing.
#pragma once

#include <atomic>
#include <bit>
#include <utility>
#include <vector>

#include "larp/core/base.h"

namespace larp::gpu::watch {

enum PageFlags : u8 {
  kPageFlagNone = 0,
  kPageFlagDirty = 1u << 0,
  kPageFlagHot = 1u << 1,
  kPageFlagGuarded = 1u << 2,
  kPageFlagCommitted = 1u << 3,
};

struct PageEntry {
  u32 last_written_epoch = 0;
  u16 hot_streak = 0;
  u8 flags = 0;
  u8 reserved = 0;

  [[nodiscard]] static constexpr u64 pack(PageEntry e) noexcept {
    return static_cast<u64>(e.last_written_epoch) | (static_cast<u64>(e.hot_streak) << 32) |
           (static_cast<u64>(e.flags) << 48) | (static_cast<u64>(e.reserved) << 56);
  }

  [[nodiscard]] static constexpr PageEntry unpack(u64 raw) noexcept {
    return PageEntry{
        .last_written_epoch = static_cast<u32>(raw & 0xFFFF'FFFFull),
        .hot_streak = static_cast<u16>((raw >> 32) & 0xFFFFull),
        .flags = static_cast<u8>((raw >> 48) & 0xFFull),
        .reserved = static_cast<u8>((raw >> 56) & 0xFFull),
    };
  }

  friend constexpr bool operator==(const PageEntry&, const PageEntry&) = default;
};
static_assert(sizeof(PageEntry) == sizeof(u64));

class PageDir {
 public:
  static constexpr usize kVaBits = 40;
  static constexpr usize kPageShift = 16;
  static constexpr usize kPageBytes = usize{1} << kPageShift;
  static constexpr usize kPageIndexBits = kVaBits - kPageShift;
  static constexpr usize kMaxPages = usize{1} << kPageIndexBits;
  static constexpr usize kL1Bits = 10;
  static constexpr usize kL2Bits = 14;
  static constexpr usize kL1Count = usize{1} << kL1Bits;
  static constexpr usize kL2Count = usize{1} << kL2Bits;
  static constexpr usize kL1SummaryWords = kL1Count / 64;
  static constexpr usize kLeafSummaryWords = kL2Count / 64;
  static constexpr u16 kHotThreshold = 8;

  static_assert(kL1Bits + kL2Bits == kPageIndexBits);
  static_assert(kL1SummaryWords * 64 == kL1Count);
  static_assert(kLeafSummaryWords * 64 == kL2Count);

  struct Leaf {
    std::atomic<u64> present[kLeafSummaryWords]{};
    std::atomic<u64> entries[kL2Count]{};
  };

  PageDir() noexcept = default;
  ~PageDir() noexcept { clear(); }

  PageDir(const PageDir&) = delete;
  PageDir& operator=(const PageDir&) = delete;
  PageDir(PageDir&&) = delete;
  PageDir& operator=(PageDir&&) = delete;

  [[nodiscard]] static constexpr bool in_range(usize page) noexcept { return page < kMaxPages; }

  // Stamps `page` with `max(existing_epoch, epoch)` and `add_flags`. Allocates
  // the 1 GiB L2 leaf lazily on first write. Returns false if `page` lies
  // outside the 40-bit console VA space or `epoch == 0`.
  bool stamp(usize page, u64 epoch, u8 add_flags = kPageFlagDirty) {
    if (page >= kMaxPages || epoch == 0) return false;
    const usize l1 = page >> kL2Bits;
    const usize l2 = page & (kL2Count - 1);
    Leaf* leaf = ensure_leaf(l1);

    const u32 target = epoch > 0xFFFF'FFFFull ? 0xFFFF'FFFFu : static_cast<u32>(epoch);
    u64 old_raw = leaf->entries[l2].load(std::memory_order_relaxed);
    for (;;) {
      const PageEntry old = PageEntry::unpack(old_raw);
      u16 streak = old.hot_streak;
      u32 next_epoch = old.last_written_epoch;
      if (target > old.last_written_epoch) {
        next_epoch = target;
        if (old.last_written_epoch != 0 && target == old.last_written_epoch + 1u) {
          streak = old.hot_streak < 0xFFFFu ? static_cast<u16>(old.hot_streak + 1u) : u16{0xFFFFu};
        } else {
          streak = 1u;
        }
      }
      u8 next_flags = static_cast<u8>(old.flags | add_flags);
      if (streak >= kHotThreshold) next_flags = static_cast<u8>(next_flags | kPageFlagHot);
      const PageEntry next{
          .last_written_epoch = next_epoch,
          .hot_streak = streak,
          .flags = next_flags,
          .reserved = old.reserved,
      };
      const u64 next_raw = PageEntry::pack(next);
      if (next_raw == old_raw) break;
      if (leaf->entries[l2].compare_exchange_weak(old_raw, next_raw, std::memory_order_release,
                                                  std::memory_order_relaxed)) {
        break;
      }
    }

    const usize word_idx = l2 >> 6;
    const u64 bit = u64{1} << (l2 & 63);
    if ((leaf->present[word_idx].load(std::memory_order_relaxed) & bit) == 0) {
      leaf->present[word_idx].fetch_or(bit, std::memory_order_release);
    }
    const usize l1_word = l1 >> 6;
    const u64 l1_bit = u64{1} << (l1 & 63);
    if ((l1_present_[l1_word].load(std::memory_order_relaxed) & l1_bit) == 0) {
      l1_present_[l1_word].fetch_or(l1_bit, std::memory_order_release);
    }
    return true;
  }

  [[nodiscard]] PageEntry entry(usize page) const noexcept {
    if (page >= kMaxPages) return {};
    const Leaf* leaf = l1_[page >> kL2Bits].load(std::memory_order_acquire);
    if (leaf == nullptr) return {};
    return PageEntry::unpack(leaf->entries[page & (kL2Count - 1)].load(std::memory_order_acquire));
  }

  [[nodiscard]] u64 epoch_of(usize page) const noexcept { return entry(page).last_written_epoch; }

  // Appends `(page, last_written_epoch)` in strictly ascending `page` order
  // for all dirty pages in `[first, min(last, kMaxPages))`, skipping clean
  // 1 GiB leaves and clean 4 MiB chunks via std::countr_zero.
  void append_range(usize first, usize last, std::vector<std::pair<usize, u64>>& out) const {
    if (first >= last || first >= kMaxPages) return;
    if (last > kMaxPages) last = kMaxPages;

    const usize l1_first = first >> kL2Bits;
    const usize l1_last = (last - 1) >> kL2Bits;
    const usize l1_w_first = l1_first >> 6;
    const usize l1_w_last = l1_last >> 6;
    bool reserved = false;

    for (usize lw = l1_w_first; lw <= l1_w_last; ++lw) {
      u64 l1_word = l1_present_[lw].load(std::memory_order_acquire);
      if (lw == l1_w_first) l1_word &= (~u64{0} << (l1_first & 63));
      if (lw == l1_w_last) l1_word &= (~u64{0} >> (63 - (l1_last & 63)));
      while (l1_word != 0) {
        const usize l1_bit = static_cast<usize>(std::countr_zero(l1_word));
        l1_word &= l1_word - 1;
        const usize l1 = (lw << 6) + l1_bit;
        const Leaf* leaf = l1_[l1].load(std::memory_order_acquire);
        if (leaf == nullptr) continue;

        const usize l2_lo = (l1 == l1_first) ? (first & (kL2Count - 1)) : 0;
        const usize l2_hi = (l1 == l1_last) ? (((last - 1) & (kL2Count - 1)) + 1) : kL2Count;
        const usize w_first = l2_lo >> 6;
        const usize w_last = (l2_hi - 1) >> 6;

        for (usize w = w_first; w <= w_last; ++w) {
          u64 word = leaf->present[w].load(std::memory_order_acquire);
          if (w == w_first) word &= (~u64{0} << (l2_lo & 63));
          if (w == w_last) word &= (~u64{0} >> (63 - ((l2_hi - 1) & 63)));
          if (word != 0 && !reserved) {
            reserved = true;
            const usize est = count_dirty_from(first, last, lw, l1_bit, l1_word, w, word);
            out.reserve(out.size() + est);
          }
          while (word != 0) {
            const usize b = static_cast<usize>(std::countr_zero(word));
            word &= word - 1;
            const usize l2 = (w << 6) + b;
            const PageEntry e = PageEntry::unpack(leaf->entries[l2].load(std::memory_order_acquire));
            if (e.last_written_epoch != 0) {
              out.emplace_back((l1 << kL2Bits) | l2, static_cast<u64>(e.last_written_epoch));
            }
          }
        }
      }
    }
  }

  [[nodiscard]] std::vector<std::pair<usize, u64>> query_range(usize first, usize last) const {
    std::vector<std::pair<usize, u64>> out;
    append_range(first, last, out);
    return out;
  }

  // Releases all lazily allocated L2 leaves. Call only when no concurrent
  // readers or writers are active (destructor or reset_for_tests).
  void clear() noexcept {
    for (auto& w : l1_present_) w.store(0, std::memory_order_release);
    for (auto& slot : l1_) {
      Leaf* leaf = slot.exchange(nullptr, std::memory_order_acq_rel);
      delete leaf;
    }
    allocated_leaves_.store(0, std::memory_order_release);
  }

  [[nodiscard]] usize allocated_leaves() const noexcept { return allocated_leaves_.load(std::memory_order_acquire); }

  [[nodiscard]] usize resident_bytes() const noexcept { return sizeof(*this) + allocated_leaves() * sizeof(Leaf); }

 private:
  usize count_dirty_from(usize first, usize last, usize cur_lw, usize cur_l1_bit, u64 rem_l1_word, usize cur_w,
                         u64 cur_word) const noexcept {
    const usize l1_first = first >> kL2Bits;
    const usize l1_last = (last - 1) >> kL2Bits;
    const usize l1_w_last = l1_last >> 6;
    usize total = static_cast<usize>(std::popcount(cur_word));

    const auto count_leaf_words = [&](const Leaf* leaf, usize l1, usize w_start) noexcept {
      const usize l2_lo = (l1 == l1_first) ? (first & (kL2Count - 1)) : 0;
      const usize l2_hi = (l1 == l1_last) ? (((last - 1) & (kL2Count - 1)) + 1) : kL2Count;
      const usize w_first = l2_lo >> 6;
      const usize w_last = (l2_hi - 1) >> 6;
      for (usize w = w_start; w <= w_last; ++w) {
        u64 word = leaf->present[w].load(std::memory_order_relaxed);
        if (w == w_first) word &= (~u64{0} << (l2_lo & 63));
        if (w == w_last) word &= (~u64{0} >> (63 - ((l2_hi - 1) & 63)));
        total += static_cast<usize>(std::popcount(word));
      }
    };

    const usize cur_l1 = (cur_lw << 6) + cur_l1_bit;
    if (const Leaf* cur_leaf = l1_[cur_l1].load(std::memory_order_acquire)) {
      count_leaf_words(cur_leaf, cur_l1, cur_w + 1);
    }
    while (rem_l1_word != 0) {
      const usize b = static_cast<usize>(std::countr_zero(rem_l1_word));
      rem_l1_word &= rem_l1_word - 1;
      const usize l1 = (cur_lw << 6) + b;
      if (const Leaf* leaf = l1_[l1].load(std::memory_order_acquire)) {
        const usize l2_lo = (l1 == l1_first) ? (first & (kL2Count - 1)) : 0;
        count_leaf_words(leaf, l1, l2_lo >> 6);
      }
    }
    for (usize lw = cur_lw + 1; lw <= l1_w_last; ++lw) {
      u64 l1_word = l1_present_[lw].load(std::memory_order_relaxed);
      if (lw == l1_w_last) l1_word &= (~u64{0} >> (63 - (l1_last & 63)));
      while (l1_word != 0) {
        const usize b = static_cast<usize>(std::countr_zero(l1_word));
        l1_word &= l1_word - 1;
        const usize l1 = (lw << 6) + b;
        if (const Leaf* leaf = l1_[l1].load(std::memory_order_acquire)) {
          const usize l2_lo = (l1 == l1_first) ? (first & (kL2Count - 1)) : 0;
          count_leaf_words(leaf, l1, l2_lo >> 6);
        }
      }
    }
    return total;
  }

  Leaf* ensure_leaf(usize l1) {
    Leaf* leaf = l1_[l1].load(std::memory_order_acquire);
    if (leaf != nullptr) return leaf;
    auto* candidate = new Leaf{};
    Leaf* expected = nullptr;
    if (l1_[l1].compare_exchange_strong(expected, candidate, std::memory_order_release, std::memory_order_acquire)) {
      allocated_leaves_.fetch_add(1, std::memory_order_relaxed);
      return candidate;
    }
    delete candidate;
    return expected;
  }

  std::atomic<u64> l1_present_[kL1SummaryWords]{};
  std::atomic<Leaf*> l1_[kL1Count]{};
  std::atomic<usize> allocated_leaves_{0};
};

namespace detail {
// Runtime adherence probes for `LARP_NEO_EPOCH_WATCH` in unit tests.
[[nodiscard]] bool epoch_watch_enabled();
[[nodiscard]] usize epoch_watch_leaves() noexcept;
}  // namespace detail

}  // namespace larp::gpu::watch
