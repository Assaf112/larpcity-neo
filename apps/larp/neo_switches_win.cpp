// This PC's memory and commit headroom (neo_switches.h's this_machine).
#include "neo_switches.h"

#include <windows.h>

#include <psapi.h>

namespace larp::app::neo {

Machine this_machine() {
  Machine pc;
  MEMORYSTATUSEX mem{};
  mem.dwLength = sizeof mem;
  if (GlobalMemoryStatusEx(&mem) != 0) pc.ram_gib = mem.ullTotalPhys >> 30;
  PERFORMANCE_INFORMATION info{};
  info.cb = sizeof info;
  if (K32GetPerformanceInfo(&info, sizeof info) != 0 && info.CommitLimit > info.CommitTotal)
    pc.commit_headroom_gib = (static_cast<u64>(info.CommitLimit - info.CommitTotal) * info.PageSize) >> 30;
  return pc;
}

}  // namespace larp::app::neo
