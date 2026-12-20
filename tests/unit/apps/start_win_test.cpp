// apps/larp start_win.cpp: the watchdog worker's name and byte, and the first card against DXGI's own list.
#include <windows.h>

#include <dxgi1_6.h>

#include <bit>
#include <cstdio>
#include <optional>
#include <string_view>
#include <thread>

#include "check.h"
#include "../../../apps/larp/start.h"
#include "../../../apps/larp/start_platform.h"

using namespace larp;
namespace start = larp::app::start;

TEST(start_flag_bit_is_set_and_nothing_else_is_touched) {
  // Every place in a word: the byte alone changes, its other bits stay.
  for (usize at = 0; at < 8; ++at) {
    alignas(8) unsigned char bytes[8] = {0xA0, 0xA0, 0xA0, 0xA0, 0xA0, 0xA0, 0xA0, 0xA0};
    start::platform::set_flag_bit(reinterpret_cast<uptr>(&bytes[at]));
    start::platform::set_flag_bit(reinterpret_cast<uptr>(&bytes[at]));
    for (usize i = 0; i < 8; ++i) CHECK(bytes[i] == (i == at ? 0xA1 : 0xA0));
  }
}

TEST(start_watchdog_thread_has_its_name) {
  bool named = false;
  std::thread([&named] {
    start::platform::name_watchdog_thread();
    PWSTR name = nullptr;
    if (SUCCEEDED(GetThreadDescription(GetCurrentThread(), &name)) && name != nullptr) {
      named = std::wstring_view(name) == L"larp-watchdog-off";
      LocalFree(name);
    }
  }).join();
  CHECK(named);
}

// The first card that is no software adapter, in DXGI's order by performance. None on a PC without one, which is
// compared as well.
TEST(start_first_card_is_the_first_hardware_adapter_by_preference) {
  IDXGIFactory6* factory = nullptr;
  if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory6), reinterpret_cast<void**>(&factory))) || factory == nullptr) {
    std::printf("  no IDXGIFactory6 here: not tested\n");
    return;
  }
  std::optional<DXGI_ADAPTER_DESC1> expected;
  bool budget = false;  // the system says how much of it this process may use
  IDXGIAdapter1* adapter = nullptr;
  for (UINT i = 0; !expected && SUCCEEDED(factory->EnumAdapterByGpuPreference(
                                    i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, __uuidof(IDXGIAdapter1),
                                    reinterpret_cast<void**>(&adapter)));
       ++i) {
    DXGI_ADAPTER_DESC1 desc{};
    if (SUCCEEDED(adapter->GetDesc1(&desc)) && (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) == 0) {
      expected = desc;
      IDXGIAdapter3* newer = nullptr;
      if (SUCCEEDED(adapter->QueryInterface(__uuidof(IDXGIAdapter3), reinterpret_cast<void**>(&newer))) &&
          newer != nullptr) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        budget = SUCCEEDED(newer->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)) && info.Budget != 0;
        newer->Release();
      }
    }
    adapter->Release();
  }
  factory->Release();
  const std::optional<start::Card> card = start::first_card();
  REQUIRE(card.has_value() == expected.has_value());
  if (!card) return;
  CHECK(card->vendor == expected->VendorId);
  CHECK(card->luid == std::bit_cast<u64>(expected->AdapterLuid));
  CHECK(card->dedicated_bytes == expected->DedicatedVideoMemory);
  CHECK((card->budget_bytes != 0) == budget);  // its amount moves with the other programs
  CHECK(!card->name.empty());
}
