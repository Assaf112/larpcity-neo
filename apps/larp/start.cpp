#include "start.h"

#include <array>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

#include "cli.h"
#include "larp/core/log.h"
#include "larp/hle/perf_switch.h"
#include "larp/hle/runtime.h"
#include "larp/hle/settings.h"
#include "start_platform.h"

namespace larp::app::start {

namespace {

// A line on stdout, written at once (as run.cpp's).
template <class... A>
void say(std::format_string<A...> fmt, A&&... a) {
  const std::string line = std::format(fmt, std::forward<A>(a)...);
  std::fwrite(line.data(), 1, line.size(), stdout);
  std::fputc('\n', stdout);
  std::fflush(stdout);
}

std::string utf8(const Path& p) {
  const std::u8string s = p.u8string();
  return std::string(s.begin(), s.end());
}

std::string utf8(std::wstring_view w) { return utf8(Path(w)); }

std::string why(const Error& e) {
  if (e.hr != 0) return std::format("{} ({:#x})", errc_text(e.code), static_cast<u32>(e.hr));
  return std::string(errc_text(e.code));
}

std::wstring_view trimmed(std::wstring_view v) {
  const auto space = [](wchar_t c) { return c == L' ' || (c >= 9 && c <= 13) || c == 0x85 || c == 0xa0; };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  return v;
}

std::string_view trimmed(std::string_view v) {
  const auto space = [](char c) { return c == ' ' || (c >= 9 && c <= 13); };
  while (!v.empty() && space(v.front())) v.remove_prefix(1);
  while (!v.empty() && space(v.back())) v.remove_suffix(1);
  return v;
}

using Pair = std::pair<std::string_view, std::string_view>;

constexpr Pair kControls[] = {{"mnk", "mnk"}, {"pad", "pad"}};
constexpr Pair kPrompts[] = {{"xbox", "xbox"}, {"playstation", "playstation"}, {"keys", "keys"}};
constexpr Pair kZeroOne[] = {{"0", "0"}, {"1", "1"}};
constexpr Pair kTriggerStrength[] = {{"medium", "medium"}, {"weak", "weak"}, {"off", "off"}};
constexpr Pair kLightbar[] = {{"off", "off"},     {"blue", "blue"},       {"red", "red"},
                              {"amber", "amber"}, {"magenta", "magenta"}, {"white", "white"}};
constexpr Pair kHapticsGain[] = {{"0", "0"},   {"4", "4"},   {"6", "6"},  {"8", "8"},
                                 {"10", "10"}, {"12", "12"}, {"14", "14"}};
constexpr Pair kOne[] = {{"1", "1"}};
constexpr Pair kFgBackend[] = {{"streamline", "streamline"}};
constexpr Pair kPerfOverlay[] = {{"mini", "mini"}, {"1", "medium"}, {"medium", "medium"}};
// The menu's "advisor off" is the variable that turns it off.
constexpr Pair kAdvisor[] = {{"0", "1"}};
constexpr Pair kDisplayMode[] = {{"borderless", "borderless"}};
constexpr Pair kPanelCorner[] = {{"top-right", "top-right"},
                                 {"bottom-left", "bottom-left"},
                                 {"bottom-right", "bottom-right"}};
constexpr Pair kPanelOpacity[] = {{"0", "0"}, {"25", "25"}, {"75", "75"}, {"100", "100"}};
constexpr Pair kZero[] = {{"0", "0"}};
constexpr Pair kPanelScale[] = {{"50", "50"},   {"60", "60"},   {"70", "70"},   {"80", "80"},   {"90", "90"},
                                {"110", "110"}, {"120", "120"}, {"130", "130"}, {"140", "140"}, {"150", "150"}};
constexpr Pair kPanelColor[] = {{"plum", "plum"},     {"graphite", "graphite"}, {"navy", "navy"},
                                {"petrol", "petrol"}, {"forest", "forest"},     {"wine", "wine"},
                                {"violet", "violet"}, {"brown", "brown"},       {"midnight", "midnight"}};

constexpr MenuVar kMenuVars[] = {
    {"controls", "LARP_CONTROLS", kControls},
    {"prompts", "LARP_PROMPTS", kPrompts},
    {"ds_triggers", "LARP_DS_TRIGGERS", kZeroOne},
    {"ds_trigger_strength", "LARP_DS_TRIGGER_STRENGTH", kTriggerStrength},
    {"ds_lightbar", "LARP_DS_LIGHTBAR", kLightbar},
    {"ds_haptics", "LARP_DS_HAPTICS", kZeroOne},
    {"haptics_gain", "LARP_HAPTICS_GAIN_DB", kHapticsGain},
    {"mfg_unlocker", "LARP_MFG_UNLOCKER", kOne},
    {"fg_backend", "LARP_FG_BACKEND", kFgBackend},
    {"perf_overlay", "LARP_PERF_OVERLAY", kPerfOverlay},
    {"advisor", "LARP_NO_ADVISOR", kAdvisor},
    {"stretch", "LARP_STRETCH", kOne},
    {"display_mode", "LARP_DISPLAY_MODE", kDisplayMode},
    {"panel_corner", "LARP_PANEL_CORNER", kPanelCorner},
    {"panel_opacity", "LARP_PANEL_OPACITY", kPanelOpacity},
    {"panel_small_detail", "LARP_PANEL_SMALL_DETAIL", kZero},
    {"panel_scale", "LARP_PANEL_SCALE", kPanelScale},
    {"panel_color", "LARP_PANEL_COLOR", kPanelColor},
};

}  // namespace

bool keep_graphics_pipelines(std::optional<std::wstring_view> env, std::optional<std::string_view> setting) {
  if (!env) return setting == std::string_view("on");
  const std::wstring_view value = trimmed(*env);
  if (value == L"1") return true;
  if (value == L"0") return false;
  log_text(Level::Warn, "larp::run",
           std::format("LARP_KEEP_GRAPHICS_PIPELINES: not 0 or 1, graphics pipelines are not kept resident value=\"{}\"",
                       utf8(*env)));
  return false;
}

Result<Path> pipelines_dir(const Config& cfg, const Path& settings) {
  const std::optional<std::string> setting = hle::settings::layer_value(settings, "pipeline_cache_dir");
  const wchar_t* const env = _wgetenv(L"LARP_PIPELINE_CACHE_DIR");
  const std::optional<std::wstring_view> env_value = env ? std::optional<std::wstring_view>(env) : std::nullopt;
  const std::optional<std::string_view> setting_value =
      setting ? std::optional<std::string_view>(*setting) : std::nullopt;
  if (const std::optional<PipelinesOverride> asked = pipelines_override(env_value, setting_value)) {
    const std::string by = asked->from == PipelinesFrom::Env
                               ? std::string("LARP_PIPELINE_CACHE_DIR")
                               : std::format("pipeline_cache_dir in {}", utf8(settings));
    if (const Result<Path> dir = cache_dir_at(asked->dir)) {
      const bool fixed =
          asked->from == PipelinesFrom::Env && pipelines_override(std::nullopt, setting_value).has_value();
      say("pipelines      kept in {} (from {}){}", utf8(*dir), by,
          fixed ? "; fixed by the environment: pipeline_cache_dir (LARP_PIPELINE_CACHE_DIR)" : "");
      return *dir;
    } else {
      log_text(Level::Warn, "larp::run",
               std::format("pipeline cache: {} (from {}) cannot be used ({}); the cache's pipelines folder is used",
                           utf8(asked->dir), by, why(dir.error())));
    }
  }
  return cfg.cache_subdir("pipelines");
}

std::span<const MenuVar> menu_vars() noexcept { return kMenuVars; }

bool env_chooses(const wchar_t* value) noexcept {
  if (value == nullptr) return false;
  // Unicode's White_Space, every one of them in UTF-16's first plane.
  const auto space = [](wchar_t c) {
    return c == L' ' || (c >= 0x09 && c <= 0x0D) || c == 0x85 || c == 0xA0 || c == 0x1680 ||
           (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F || c == 0x3000;
  };
  for (const wchar_t* at = value; *at != L'\0'; ++at)
    if (!space(*at)) return true;
  return false;
}

std::optional<std::string_view> menu_var_value(const MenuVar& option, std::string_view value) noexcept {
  for (const auto& [from, to] : option.values)
    if (from == value) return to;
  return std::nullopt;
}

std::pair<std::optional<u64>, std::optional<u64>> menu_choices_at(const Path& settings, std::optional<u64> stream,
                                                                  std::optional<u64> card) {
  const hle::settings::MenuFile menu = hle::settings::read_menu(settings);
  for (const MenuVar& option : kMenuVars) {
    const std::wstring var(option.var.begin(), option.var.end());
    if (env_chooses(_wgetenv(var.c_str()))) continue;
    const std::optional<std::string> value = menu.value(option.key);
    if (!value) continue;
    const std::optional<std::string_view> to = menu_var_value(option, *value);
    if (!to) continue;
    // At the start, before any thread of ours reads the environment.
    _wputenv_s(var.c_str(), std::wstring(to->begin(), to->end()).c_str());
    hle::settings::set_by_menu(option.var);
    say("settings       menu: {}={}", option.var, *to);
  }
  const auto budget = [&](std::string_view key) -> std::optional<u64> {
    const std::optional<std::string> value = menu.value(key);
    return value ? parse_budget_mb(*value) : std::nullopt;
  };
  if (!stream) stream = budget("stream_budget");
  if (!card) card = budget("card_budget");
  return {stream, card};
}

ResidencyDecision residency_by_card(bool switch_on, std::optional<std::wstring_view> user,
                                    std::optional<u64> dedicated_bytes) noexcept {
  // A value of blanks only is "not set", as the layer's own reader takes it.
  if (user && !trimmed(*user).empty()) return {ResidencyChoice::UserSet, false};
  if (!dedicated_bytes) return {ResidencyChoice::UnknownCard, false};
  const bool low = *dedicated_bytes < kResidencyCardBytes;
  if (!switch_on) return {ResidencyChoice::SwitchOff, false};
  return low ? ResidencyDecision{ResidencyChoice::LowMemoryOff, true} : ResidencyDecision{ResidencyChoice::Left, false};
}

void choose_residency_priority() {
  const bool on = hle::perfsw::residency_by_card.on();
  const wchar_t* const env = _wgetenv(L"LARP_RESIDENCY_PRIORITY");
  const std::optional<Card> card = first_card();
  const ResidencyDecision decision =
      residency_by_card(on, env ? std::optional<std::wstring_view>(env) : std::nullopt,
                        card ? std::optional<u64>(card->dedicated_bytes) : std::nullopt);
  // At the start, before the layer reads the variable (it reads it once).
  if (decision.set_off) _wputenv_s(L"LARP_RESIDENCY_PRIORITY", L"0");
  std::string_view what;
  switch (decision.choice) {
    case ResidencyChoice::UserSet: what = "LARP_RESIDENCY_PRIORITY is set by the user and left as it is"; break;
    case ResidencyChoice::UnknownCard: what = "the card's memory is not known; the layer's default is left"; break;
    case ResidencyChoice::SwitchOff:
      what = card && card->dedicated_bytes < kResidencyCardBytes
                 ? "LARP_RESIDENCY_BY_CARD is off; the layer's default is left (with it on, LARP_RESIDENCY_PRIORITY=0 "
                   "would be set: under 7 GiB)"
                 : "LARP_RESIDENCY_BY_CARD is off; the layer's default is left (with it on, the same: 7 GiB or more)";
      break;
    case ResidencyChoice::LowMemoryOff: what = "under 7 GiB: LARP_RESIDENCY_PRIORITY=0 set for the layer"; break;
    case ResidencyChoice::Left: what = "7 GiB or more: the layer's default (priorities on) is left"; break;
  }
  const std::string line =
      card ? std::format("residency priority by card size: {}; card \"{}\" vendor {:#06x}, {} MiB dedicated, {} MiB "
                         "of budget now",
                         what, card->name, card->vendor, card->dedicated_bytes >> 20, card->budget_bytes >> 20)
           : std::format("residency priority by card size: {}", what);
  say("residency      {}", line);
  log_text(Level::Info, "larp::run", line);
}

std::pair<std::optional<u64>, std::optional<u64>> menu_choices(const Path& exe, std::optional<u64> stream,
                                                               std::optional<u64> card) {
  // After the menu's variables below would be too late only for a variable
  // the menu sets, and it sets none of these two; before anything of the
  // layer runs either way.
  choose_residency_priority();
  const Result<Config> cfg = Config::load();
  if (!cfg) return {stream, card};
  const Path title_dir = exe.has_parent_path() ? exe.parent_path() : Path(".");
  std::string manifest;
  if (std::ifstream in(title_dir / "MicrosoftGame.config", std::ios::binary); in)
    manifest.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  const hle::runtime::Title title = hle::runtime::Title::from_manifest(manifest);
  const Result<Path> storage = cfg->data_subdir(std::format("{:08X}/storage", title.id));
  if (!storage) return {stream, card};
  return menu_choices_at(storage->parent_path() / "settings.ini", stream, card);
}

std::string describe_game_dir(const std::optional<Path>& path) {
  if (!path) return "(not set)";
  std::error_code ec;
  if (std::filesystem::is_directory(*path, ec)) return utf8(*path);
  if (std::filesystem::is_regular_file(*path, ec)) return utf8(*path) + "  (expected a directory, got a file)";
  return utf8(*path) + "  (does not exist)";
}

QuietTitleWatchdog::QuietTitleWatchdog(uptr flag) {
  worker_ = std::thread([this, flag] {
    platform::name_watchdog_thread();
    // The guard joins this worker before the mapped image is dropped, so the
    // writable byte stays valid for the worker's life.
    std::unique_lock lock(mu_);
    while (!stop_) {
      platform::set_flag_bit(flag);
      wake_.wait_for(lock, std::chrono::milliseconds(500), [this] { return stop_; });
    }
  });
}

QuietTitleWatchdog::~QuietTitleWatchdog() {
  {
    std::lock_guard lock(mu_);
    stop_ = true;
  }
  // Wake the worker at once; joining guarantees it can no longer touch the
  // mapped image.
  wake_.notify_all();
  if (worker_.joinable()) worker_.join();
}

bool title_watchdog_off(std::optional<std::string_view> value) noexcept { return value && trimmed(*value) == "0"; }

}  // namespace larp::app::start
