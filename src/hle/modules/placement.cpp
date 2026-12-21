// The platform-neutral part of placement: the mode words, the switch, the cache choice and the decision a thread's
// placement comes to (port of larp-hle modules/placement.rs). The host's side is placement_win.cpp.
#include "placement_internal.h"

#include <algorithm>
#include <bit>
#include <format>
#include <mutex>
#include <vector>

#include "larp/core/log.h"
#include "larp/core/switch.h"
#include "larp/hle/perf_switch.h"

namespace larp::hle::placement {

// The processors of `mask` as text: "8-12", "0-7, 13".
std::string listed(u64 mask) {
  std::string out;
  u32 n = 0;
  while (n < 64) {
    if (((mask >> n) & 1) == 0) {
      ++n;
      continue;
    }
    const u32 first = n;
    while (n < 64 && ((mask >> n) & 1) == 1) ++n;
    if (!out.empty()) out += ", ";
    out += (n - 1 == first) ? std::format("{}", first) : std::format("{}-{}", first, n - 1);
  }
  return out;
}

Placed place(u64 mask, const Cores& (*cores)()) {
  if (mask == 0 || (mask >> kConsoleProcessors) != 0) return Placed{Placed::AsItIs};
  const Cores& all = cores();
  if (!all) return Placed{Placed::Dropped};
  u64 host = 0;
  for (usize k = 0; k < kConsoleProcessors; ++k) {
    if (((mask >> k) & 1) == 1) host |= (*all)[k];
  }
  return Placed{Placed::Host, host};
}

Placed place_group(Mode mode, u64 mask, const Cores& (*cores)()) {
  return mode == Mode::Title ? place(mask, cores) : Placed{Placed::Dropped};
}

// Says each mask of console processors the title places threads with once,
// with what became of it.
void said(u64 mask, std::optional<u64> host, bool done) {
  struct Said {
    std::mutex lock;
    std::vector<u64> masks;
  };
  static Said* const told = new Said;
  const std::scoped_lock lock(told->lock);
  if (std::find(told->masks.begin(), told->masks.end(), mask) != told->masks.end()) return;
  told->masks.push_back(mask);
  const std::string console = listed(mask);
  if (host) {
    const std::string host_text = listed(*host);
    LARP_LOG(Debug, "hle.placement",
             "thread placement: the title places a thread on console processors; it runs on the host's",
             log_arg("console", console), log_arg("host", host_text), log_arg("accepted", done));
  } else {
    LARP_LOG(Debug, "hle.placement",
             "thread placement: the title places a thread on console processors; not passed on",
             log_arg("console", console));
  }
}

Mode parse_mode(std::optional<std::string_view> value, bool amd) {
  static constexpr std::string_view kWords[] = {"fast", "title", "free"};
  static constexpr std::string_view kAmdWords[] = {"fast", "ccd", "title", "free"};
  const std::optional<std::string_view> word =
      switches::word_in("LARP_CORES", value, amd ? std::span<const std::string_view>(kAmdWords) : std::span<const std::string_view>(kWords));
  if (word == "ccd") return Mode::Ccd;
  if (word == "title") return Mode::Title;
  if (word == "free") return Mode::Free;
  return Mode::Fast;
}

std::optional<bool> parse_ccd_pin(std::optional<std::string_view> value) {
  bool unknown = false;
  const std::optional<bool> pin = perfsw::switch_value(value, &unknown);
  if (unknown)
    log_text(Level::Warn, "hle.placement",
             std::format("LARP_CCD_PIN: \"{}\" is none of 1, on, true, yes, 0, off, false, no; ignored", *value));
  return pin;
}

usize largest_cache_domains(std::span<const std::pair<u64, u64>> caches, u64 fast) {
  std::optional<u64> largest;
  for (const auto& [size, mask] : caches) {
    if ((mask & fast) != 0 && (!largest || size > *largest)) largest = size;
  }
  if (!largest) return 0;
  std::vector<u64> masks;
  for (const auto& [size, mask] : caches) {
    if (size == *largest && (mask & fast) != 0) masks.push_back(mask & fast);
  }
  std::sort(masks.begin(), masks.end());
  masks.erase(std::unique(masks.begin(), masks.end()), masks.end());
  return masks.size();
}

u64 largest_cache_mask(std::span<const std::pair<u64, u64>> caches, u64 fast, bool one_domain) {
  std::optional<u64> largest;
  for (const auto& [size, mask] : caches) {
    if ((mask & fast) != 0 && (!largest || size > *largest)) largest = size;
  }
  if (!largest) return 0;
  std::vector<u64> masks;
  for (const auto& [size, mask] : caches) {
    if (size == *largest && (mask & fast) != 0) masks.push_back(mask & fast);
  }
  std::sort(masks.begin(), masks.end());
  masks.erase(std::unique(masks.begin(), masks.end()), masks.end());
  std::stable_sort(masks.begin(), masks.end(),
                   [](u64 a, u64 b) { return std::countr_zero(a) < std::countr_zero(b); });
  if (one_domain && masks.size() > 1) {
    for (const u64 mask : masks) {
      if (static_cast<usize>(std::popcount(mask)) >= kConsoleProcessors) return mask;
    }
  }
  u64 all = 0;
  for (const u64 mask : masks) all |= mask;
  return all;
}

// Of the fastest class, every allowed processor (Fast) or one per core (Primary); see placement.h.
std::optional<u64> audio_affinity_mask(std::span<const std::pair<u8, u64>> cores, u64 allowed,
                                       AudioCores policy) noexcept {
  if (policy == AudioCores::All || allowed == 0 || cores.empty()) return std::nullopt;
  u8 fastest = 0;
  for (const auto& [efficiency, mask] : cores) {
    if (mask != 0) fastest = std::max(fastest, efficiency);
  }
  u64 selected = 0;
  for (const auto& [efficiency, mask] : cores) {
    if (efficiency != fastest) continue;
    const u64 available = mask & allowed;
    if (policy == AudioCores::Fast) {
      selected |= available;
    } else if (available != 0) {
      selected |= u64{1} << std::countr_zero(available);
    }
  }
  if (selected == 0 || selected == allowed) return std::nullopt;
  return selected;
}

}  // namespace larp::hle::placement
