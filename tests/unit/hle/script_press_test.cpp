#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include "check.h"
#include "larp/hle/modules/gameinput/script.h"
using namespace larp;
using namespace larp::hle::gameinput;
using namespace std::chrono;
TEST(input_script_overlapping_presses_keep_button_held) {
  script::Script input;
  const auto start = input.started;
  input.pending = *script::parse("0s press A 1000\n0.5s press A 1000\n");
  input.advance(start, 0);
  CHECK((input.buttons & A) != 0);
  input.advance(start + milliseconds(500), 0);
  input.advance(start + milliseconds(1000), 0);
  CHECK((input.buttons & A) != 0);
  input.advance(start + milliseconds(1499), 0);
  CHECK((input.buttons & A) != 0);
  input.advance(start + milliseconds(1500), 0);
  CHECK((input.buttons & A) == 0);
  CHECK(input.releases.empty());
}

TEST(input_script_holds_keys) {
  const auto steps = script::parse("1s key-down u\n1s key-down U\n1s key-down 0x1B\n2s key-up U\n3s key-up 7\n");
  REQUIRE(steps.has_value());
  CHECK(script::to_string((*steps)[0].what) == "key-down 0x55");
  CHECK(script::to_string((*steps)[3].what) == "key-up 0x55");
  script::Script input;
  input.pending = *steps;
  const auto at = [&, start = input.started](int s) { input.advance(start + seconds(s), 0); };
  at(0);
  CHECK(input.keys.empty());
  at(1);
  CHECK(input.keys == (std::vector<u8>{'U', 0x1B}));  // down twice is held once
  at(2);
  CHECK(input.keys == std::vector<u8>{0x1B});
  at(3);  // a key that is not down comes up: nothing
  CHECK(input.keys == std::vector<u8>{0x1B} && input.buttons == 0);
  CHECK(script::parse("1s key-down 0xFE").has_value() && script::parse("1s key-down 0x1").has_value());
  for (const char* bad : {"1s key-down", "1s key-down UU", "1s key-down 0x", "1s key-down 0xFF", "1s key-down 0xFFF",
                          "1s key-up 0x0", "1s key-down 0x1G", "1s key-down -", "1s key-up A B"})
    CHECK(!script::parse(bad).has_value());
}

namespace {

// A host that holds W.
struct HoldsW final : Source {
  std::optional<PadState> pad(usize) override { return std::nullopt; }
  std::vector<KeyState> keys() override {
    const std::vector<u8> held{'W'};
    return host::key_states(held);
  }
  Rumbler rumbler() const override {
    return [](usize, u16, u16) {};
  }
};

// The keys held with HoldsW as the host and `text` as the script.
std::vector<u8> held_with(const char* text) {
  std::wstring saved;
  if (const wchar_t* const v = _wgetenv(L"LARP_INPUT_SCRIPT")) saved = v;
  const std::filesystem::path file = check::temp_dir() / "keys.txt";
  std::ofstream(file, std::ios::binary) << text;
  _wputenv_s(L"LARP_INPUT_SCRIPT", file.wstring().c_str());
  const std::unique_ptr<Source> source = script::wrap(std::make_unique<HoldsW>());
  _wputenv_s(L"LARP_INPUT_SCRIPT", saved.c_str());
  (void)source->pad(0);
  std::vector<u8> held;
  for (const KeyState& k : source->keys()) held.push_back(k.virtual_key);
  return held;
}

}  // namespace

// The script's keys come on top of the host's, each once, and leave the host's alone when they come up.
TEST(input_script_keys_are_held_on_top_of_the_hosts) {
  CHECK(held_with("0s key-down W\n0s key-down A\n0s key-down B\n0s key-up B\n0s key-up W\n") ==
        (std::vector<u8>{'W', 'A'}));
  CHECK(held_with("0s key-down W\n0s key-down A\n") == (std::vector<u8>{'W', 'A'}));  // W by both: once
}
