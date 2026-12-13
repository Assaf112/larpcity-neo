// guarded()'s vectored handler for GCC (MinGW-w64); see larp/loader/fault_guard.h.
// MSVC builds use __try and do not compile this file's body.

#include "larp/loader/fault_guard.h"

#if !defined(_MSC_VER)

#include <windows.h>

#include <atomic>

namespace larp::loader::fault_guard_detail {

namespace {

// Only errors end a guard: informational and warning codes such as
// DBG_PRINTEXCEPTION_C (OutputDebugString) go on to their own handlers.
constexpr DWORD kSeverityError = 0xC000'0000;

LONG CALLBACK on_fault(EXCEPTION_POINTERS* info) {
  Guard* const guard = current();
  if (guard == nullptr) return EXCEPTION_CONTINUE_SEARCH;
  const DWORD code = info->ExceptionRecord->ExceptionCode;
  if ((code & kSeverityError) != kSeverityError) return EXCEPTION_CONTINUE_SEARCH;
  // Back into guarded(), which clears the slot.
  __builtin_longjmp(guard->jump, 1);
}

std::atomic<bool> g_installed{false};

// At the program's start, so the first guard does not register it while
// another thread's exception is being dispatched.
const bool g_at_start = (install(), true);

}  // namespace

Guard*& current() noexcept {
  static thread_local Guard* t_current = nullptr;
  return t_current;
}

void install() noexcept {
  if (g_installed.load(std::memory_order_acquire)) return;
  if (!g_installed.exchange(true, std::memory_order_acq_rel)) {
    // First in the chain, ahead of the crash handler and tls_watch's.
    AddVectoredExceptionHandler(1, &on_fault);
  }
}

}  // namespace larp::loader::fault_guard_detail

#endif
