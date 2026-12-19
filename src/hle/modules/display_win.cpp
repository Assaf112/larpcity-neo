// Keeping the display on for a deferral, on Windows: a power request (see
// display.cpp).
#include "larp/hle/modules/display.h"

#include "larp/hle/modules/xasync.h"

#include <windows.h>

namespace larp::hle::display::detail {

namespace {

Hresult last_error() {
  const DWORD code = ::GetLastError();
  return static_cast<Hresult>(0x80070000u | (code & 0xffffu));
}

}  // namespace

// The handle is a power request.
Hresult keep_display_on(void** out) {
  wchar_t reason[] = L"Title display deferral";
  REASON_CONTEXT context{};
  context.Flags = POWER_REQUEST_CONTEXT_SIMPLE_STRING;
  context.Reason.SimpleReasonString = reason;
  // A valid context; the string is copied by the call.
  const HANDLE request = ::PowerCreateRequest(&context);
  if (request == INVALID_HANDLE_VALUE) return last_error();
  if (::PowerSetRequest(request, PowerRequestDisplayRequired) == 0) {
    const Hresult hr = last_error();
    ::CloseHandle(request);  // not handed out
    return hr;
  }
  return xgameruntime::put(out, request);
}

// A request from `keep_display_on`.
void let_display_off(void* handle) {
  ::PowerClearRequest(handle, PowerRequestDisplayRequired);
  ::CloseHandle(handle);
}

}  // namespace larp::hle::display::detail
