// The title's `Sleep` and waits over the host's kernel32 (port of larp-hle
// modules/waits.rs); the neutral part is waits.cpp.
#include "larp/hle/modules/waits.h"

#include <windows.h>

#if defined(_MSC_VER)
#include <intrin.h>
#define LARP_HLE_NOINLINE __declspec(noinline)
#define LARP_HLE_RETURN_ADDRESS() reinterpret_cast<::larp::uptr>(_ReturnAddress())
#else
#define LARP_HLE_NOINLINE [[gnu::noinline]]
#define LARP_HLE_RETURN_ADDRESS() reinterpret_cast<::larp::uptr>(__builtin_return_address(0))
#endif

namespace larp::hle::waits {

namespace {

void host_sleep(u32 ms) { ::Sleep(ms); }

}  // namespace

u32 WaitForSingleObject(void* handle, u32 timeout_ms) {
  return wait_with_spin(timeout_ms, detail::wait_spin_us(),
                        [&](u32 timeout) -> u32 { return ::WaitForSingleObject(handle, timeout); });
}

u32 WaitForSingleObjectEx(void* handle, u32 timeout_ms, i32 alertable) {
  return wait_ex_with_spin(timeout_ms, detail::wait_spin_us(), alertable, [&](u32 timeout, i32 alert) -> u32 {
    return ::WaitForSingleObjectEx(handle, timeout, alert);
  });
}

// The Rust is a naked function that reads the return address off the stack
// before any frame of ours; here the compiler hands it over. Never inlined,
// so the address is always the title's call site.
LARP_HLE_NOINLINE void Sleep(u32 ms) { detail::sleep_from(ms, LARP_HLE_RETURN_ADDRESS(), &host_sleep); }

}  // namespace larp::hle::waits
