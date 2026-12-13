#pragma once

// guarded(f): runs f; a fault in it (an access violation, a bad read of
// memory that may be gone) ends it there, as `__try { f(); }
// __except (EXCEPTION_EXECUTE_HANDLER) {}` does. True if f ran to its end.
//
// MSVC: that __try itself. GCC (MinGW-w64), which has no __try: a vectored
// handler (fault_guard_win.cpp) sees the fault first and jumps back to the
// guard's __builtin_setjmp. In both, no destructor of f's frames runs (as
// MSVC's /EHsc); f must not leave locks or other state half-done behind.

#if defined(_MSC_VER)
#include <windows.h>
#endif

namespace larp::loader {

#if defined(_MSC_VER)

template <class F>
bool guarded(F&& f) noexcept {
  __try {
    f();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return false;
  }
  return true;
}

#else

namespace fault_guard_detail {
struct Guard {
  void* jump[5];  // __builtin_setjmp's buffer
  Guard* outer;
};
// The innermost guard of this thread, or null.
Guard*& current() noexcept;
// Registers the vectored handler (once; also done at the program's start).
void install() noexcept;
}  // namespace fault_guard_detail

template <class F>
[[gnu::noinline]] bool guarded(F&& f) noexcept {
  using namespace fault_guard_detail;
  install();
  Guard guard{};
  Guard*& slot = current();
  guard.outer = slot;
  if (__builtin_setjmp(guard.jump) == 0) {
    slot = &guard;
    f();
    current() = guard.outer;
    return true;
  }
  current() = guard.outer;
  return false;
}

#endif

}  // namespace larp::loader
