// Process-wide state the implementations need (port of larp-hle runtime.rs).
#include "larp/hle/runtime.h"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <system_error>
#include <utility>
#include <vector>

#include <windows.h>

#include "larp/core/log.h"
#include "larp/loader/crash.h"

#ifndef PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

namespace larp::hle::runtime {

void hook_return_lost(std::string_view hook) {
  // The thread's name, as it was set (`SetThreadDescription`).
  std::optional<std::string> name;
  if (PWSTR wide = nullptr; SUCCEEDED(::GetThreadDescription(::GetCurrentThread(), &wide)) && wide != nullptr) {
    if (wide[0] != L'\0') {
      const int n = ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
      if (n > 1) {
        std::string utf8(static_cast<usize>(n - 1), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), n, nullptr, nullptr);
        name = std::move(utf8);
      }
    }
    ::LocalFree(wide);
  }
  const std::string text = hook_return_lost_text(hook, name ? std::optional<std::string_view>(*name) : std::nullopt);
  log_text(Level::Error, "larp_hle", text);
  crash::log_crash(text);
  std::abort();
}

namespace {

using SetResolution = LONG(NTAPI*)(ULONG, BOOLEAN, PULONG);
using QueryResolution = LONG(NTAPI*)(PULONG, PULONG, PULONG);

FARPROC ntdll_function(const char* name) noexcept {
  const HMODULE ntdll = ::GetModuleHandleW(L"ntdll.dll");
  return ntdll == nullptr ? nullptr : ::GetProcAddress(ntdll, name);
}

}  // namespace

u32 timer_resolution_100ns() noexcept {
  const auto query = reinterpret_cast<QueryResolution>(ntdll_function("NtQueryTimerResolution"));
  ULONG coarsest = 0;
  ULONG finest = 0;
  ULONG current = 0;
  if (query == nullptr || query(&coarsest, &finest, &current) < 0) return 0;
  return current;
}

ConsoleTimers use_console_timers() noexcept {
  ConsoleTimers made;
  PROCESS_POWER_THROTTLING_STATE keep{};
  keep.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  keep.ControlMask = PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
  keep.StateMask = 0;
  ::SetProcessInformation(::GetCurrentProcess(), ProcessPowerThrottling, &keep, sizeof keep);
  // As the Rust: winmm's timeBeginPeriod(1), never ended. It has to be
  // winmm's and not ntdll's NtSetTimerResolution alone (what this port did
  // first): a process has ONE request in the kernel and winmm counts the
  // callers of timeBeginPeriod on top of it. A request made behind winmm's
  // back is not in that count, so the first timeBeginPeriod/timeEndPeriod
  // pair of anything else in the process (a graphics driver, a frame
  // generation or low-latency runtime, an audio stack, an overlay, the
  // title) ends with winmm taking the process's request away, and every
  // Sleep and timed wait is back at 15.6 ms ticks for the rest of the run:
  // generated frames shown a tick late, the title's short sleeps a tick
  // long (larpcity-neo#14: the same frame rate as the Rust release with the
  // change between present intervals at 35 ms against 9). winmm is loaded
  // here from the system's folder (the program does not link it), and stays
  // loaded.
  if (const HMODULE winmm = ::LoadLibraryExW(L"winmm.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32)) {
    using BeginPeriod = UINT(WINAPI*)(UINT);
    if (const auto begin = reinterpret_cast<BeginPeriod>(::GetProcAddress(winmm, "timeBeginPeriod"))) {
      made.by_winmm = begin(1) == 0;  // TIMERR_NOERROR
    }
  }
  // Without winmm (not there, or it refused): the request itself, 1 ms in
  // 100 ns units. Better than 15.6 ms ticks from the start.
  if (!made.by_winmm) {
    if (const auto set = reinterpret_cast<SetResolution>(ntdll_function("NtSetTimerResolution"))) {
      ULONG actual = 0;
      made.by_ntdll = set(10'000, TRUE, &actual) >= 0;
    }
  }
  made.resolution_100ns = timer_resolution_100ns();
  log_text(made.by_winmm ? Level::Info : Level::Warn, "larp_hle::runtime",
           std::format("timers: the console's millisecond timers asked for: by winmm (counted with every other "
                       "caller's)={}, by ntdll alone={}, the system's interval now {} us",
                       made.by_winmm, made.by_ntdll, made.resolution_100ns / 10));
  return made;
}

}  // namespace larp::hle::runtime
