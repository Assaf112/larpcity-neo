// The platform-neutral part of placement (placement.cpp), shared by placement_win.cpp and placement_posix.cpp.
#pragma once

#include <array>
#include <expected>
#include <optional>
#include <string>

#include "larp/core/base.h"
#include "larp/hle/modules/placement.h"

namespace larp::hle::placement {

// Why the host has no core for each console processor.
struct NoCores {
  enum Kind : u8 {
    NotTold,  // the host would not describe its cores
    Groups,   // its processors are in more than one group: a thread's mask names processors of one group only
    Few,      // it has `cores` cores of its fastest kind, fewer than the console has processors
  };
  Kind kind;
  usize cores = 0;
};

using Cores = std::expected<std::array<u64, kConsoleProcessors>, NoCores>;

// What the layer does with a mask the title places a thread with, in `title`.
struct Placed {
  enum Kind : u8 {
    Host,     // a mask of console processors: these host processors
    Dropped,  // a mask of console processors on a host with no core for each: the thread is not placed
    AsItIs,   // not console processors (none, or one past the console's: the title's mask of "all"): to the host as it
              // is
  };
  Kind kind;
  u64 mask = 0;
};

// The processors of `mask` as text: "8-12", "0-7, 13".
std::string listed(u64 mask);

// What a mask the title places a thread with comes to, by `mode` (the decision of SetThreadGroupAffinity):
// in `title` a mask of console processors is translated by `cores` (asked only then, and only for such a mask);
// in any other mode every mask is dropped.
Placed place_group(Mode mode, u64 mask, const Cores& (*cores)());
// The translation alone (the `title` mode's).
Placed place(u64 mask, const Cores& (*cores)());

// Says each mask of console processors the title places threads with once, with what became of it.
void said(u64 mask, std::optional<u64> host, bool done);

}  // namespace larp::hle::placement
