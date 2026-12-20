// apps/larp neo_switches.h: this_machine() against Windows' own answers. A file of its own for <windows.h>, whose
// macros take the pad names neo_switches_test.cpp uses.
#include <windows.h>

#include <psapi.h>

#include "check.h"
#include "../../../apps/larp/neo_switches.h"

using namespace larp;

TEST(neo_this_machine_is_windows_answer_in_whole_gibibytes) {
  MEMORYSTATUSEX mem{};
  mem.dwLength = sizeof mem;
  REQUIRE(GlobalMemoryStatusEx(&mem) != 0);
  const auto headroom = [] {
    PERFORMANCE_INFORMATION info{};
    info.cb = sizeof info;
    if (K32GetPerformanceInfo(&info, sizeof info) == 0 || info.CommitLimit <= info.CommitTotal) return u64{0};
    return (static_cast<u64>(info.CommitLimit - info.CommitTotal) * info.PageSize) >> 30;
  };
  // Other programs take and give back memory all the time: the answer lies between one before and one after it, with
  // some room. Asked again if the PC moved too much in between.
  bool agrees = false;
  for (int attempt = 0; attempt < 5 && !agrees; ++attempt) {
    const u64 before = headroom();
    const app::neo::Machine pc = app::neo::this_machine();
    const u64 after = headroom();
    CHECK(pc.ram_gib == mem.ullTotalPhys >> 30);
    agrees = pc.commit_headroom_gib + 1 >= (before < after ? before : after) &&
             pc.commit_headroom_gib <= (before < after ? after : before) + 1;
  }
  CHECK(agrees);
}
