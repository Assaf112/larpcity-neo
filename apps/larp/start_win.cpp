// The Windows part of start.cpp (start_platform.h): the first card by DXGI, the console's notices, the watchdog
// worker's name and its interlocked byte.
#include "start.h"

#include <windows.h>

#include <dxgi1_6.h>

#include <bit>
#include <format>
#include <iterator>
#include <string>
#include <string_view>

#include "larp/core/log.h"
#include "start_platform.h"

// (larp/hle/modules/gameinput.h is not for a file that has <windows.h>: its pad names are macros there.)
namespace larp::hle::gameinput {
void shutdown();
}

// first_card() asks DXGI; nothing else of the start does.
#pragma comment(lib, "dxgi.lib")

namespace larp::app::start {

namespace {

// As start.cpp's.
std::string utf8(std::wstring_view w) {
  const std::u8string s = Path(w).u8string();
  return std::string(s.begin(), s.end());
}

}  // namespace

std::optional<Card> first_card() {
  IDXGIFactory1* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || factory == nullptr)
    return std::nullopt;
  // Prefer the high-performance adapter. The renderer may skip it if device creation fails.
  IDXGIFactory6* by_preference = nullptr;
  if (FAILED(factory->QueryInterface(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&by_preference))))
    by_preference = nullptr;
  const auto next = [&](UINT i, IDXGIAdapter1** adapter) {
    return by_preference != nullptr
               ? by_preference->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                           __uuidof(IDXGIAdapter1), reinterpret_cast<void**>(adapter))
               : factory->EnumAdapters1(i, adapter);
  };
  std::optional<Card> found;
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; !found && next(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
    if (adapter == nullptr) break;
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
      Card card;
      card.name = utf8(std::wstring_view(desc.Description, wcsnlen(desc.Description, std::size(desc.Description))));
      card.vendor = desc.VendorId;
      card.luid = std::bit_cast<u64>(desc.AdapterLuid);
      card.dedicated_bytes = desc.DedicatedVideoMemory;
      // What the host lets this process use of it now, for the log: an 8 GiB
      // card can have less than 7 GiB of budget (why upstream closed #3764).
      IDXGIAdapter3* newer = nullptr;
      if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&newer))) &&
          newer != nullptr) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(newer->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
          card.budget_bytes = info.Budget;
        newer->Release();
      }
      found = std::move(card);
    }
    adapter->Release();
    adapter = nullptr;
  }
  if (by_preference != nullptr) by_preference->Release();
  factory->Release();
  return found;
}

namespace {

BOOL WINAPI console_notice(DWORD kind) {
  static constexpr std::string_view kWhat[] = {"Ctrl+C", "Ctrl+Break", "the console window was closed"};
  const std::string_view what = kind < std::size(kWhat)        ? kWhat[kind]
                                : kind == CTRL_LOGOFF_EVENT   ? std::string_view("the user logged off")
                                : kind == CTRL_SHUTDOWN_EVENT ? std::string_view("Windows is shutting down")
                                                              : std::string_view("a console notice");
  hle::gameinput::shutdown();
  log_text(Level::Warn, "larp::run", std::format("ending: {} (the system ends the process now; no crash)", what));
  log_flush();
  return FALSE;  // on to the default handler, which ends the process
}

}  // namespace

void report_console_notices() { SetConsoleCtrlHandler(&console_notice, TRUE); }

namespace platform {

void name_watchdog_thread() noexcept { SetThreadDescription(GetCurrentThread(), L"larp-watchdog-off"); }

void set_flag_bit(uptr flag) noexcept { InterlockedOr8(reinterpret_cast<char*>(flag), 1); }

}  // namespace platform

}  // namespace larp::app::start
