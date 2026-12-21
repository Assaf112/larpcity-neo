#include <cstdlib>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "check.h"
#include "larp/core/config.h"

using namespace larp;
namespace fs = std::filesystem;

namespace {
// Tests that change path selection must restore the host's values in any order.
struct SavedPath {
  const wchar_t* name;
  std::wstring value;
  explicit SavedPath(const wchar_t* key) : name(key) {
    if (const wchar_t* v = _wgetenv(name)) value = v;
  }
  ~SavedPath() { _wputenv_s(name, value.c_str()); }
  SavedPath(const SavedPath&) = delete;
  SavedPath& operator=(const SavedPath&) = delete;
};

Path scratch() {
  const Path d = check::temp_dir() / "larp-unit-policy";
  std::error_code ec;
  fs::remove_all(d, ec);
  fs::create_directories(d / "tree" / "src", ec);
  fs::create_directories(d / "outside", ec);
  std::ofstream(d / "tree" / ".larp-root") << "";
  return d;
}
}  // namespace

TEST(policy_refuses_inside_any_marked_tree) {
  const Path d = scratch();
  CHECK(ensure_outside_repo(d / "outside" / "cache").has_value());
  CHECK(ensure_outside_repo(d / "outside" / "not" / "yet" / "made").has_value());
  auto in = ensure_outside_repo(d / "tree" / "src" / "out" / "x.bin");
  CHECK(!in && in.error().code == Errc::Policy);
  // `..` in the non-existing tail is applied before the check.
  auto sneaky = ensure_outside_repo(d / "outside" / "new" / ".." / ".." / "tree" / "y");
  CHECK(!sneaky && sneaky.error().code == Errc::Policy);
  auto escape = ensure_outside_repo(d / "tree" / "new" / ".." / ".." / "outside" / "z");
  CHECK(escape.has_value());
}

TEST(policy_refuses_the_built_source_tree) {
  // This binary was built from the source tree, which carries the marker.
  auto r = ensure_outside_repo(Path(LARP_SOURCE_ROOT) / "build-output" / "cache");
  CHECK(!r && r.error().code == Errc::Policy);
}

TEST(resolve_path_normalises_tail) {
  const Path d = scratch();
  auto r = resolve_path(d / "outside" / "a" / "." / "b" / ".." / "c");
  REQUIRE(r.has_value());
  CHECK(r->filename() == "c");
  CHECK(r->parent_path().filename() == "a");
}

TEST(resolve_path_skips_a_trailing_separator) {
  const Path d = scratch();
  Path trailing = d / "outside" / "new" / "cache";
  trailing += Path::preferred_separator;
  auto plain = resolve_path(d / "outside" / "new" / "cache");
  auto with_sep = resolve_path(trailing);
  REQUIRE(plain.has_value());
  REQUIRE(with_sep.has_value());
  CHECK(*with_sep == *plain);
  CHECK(with_sep->filename() == "cache");
  // The repository check still sees through the separator.
  Path inside = d / "tree" / "src" / "new-cache";
  inside += Path::preferred_separator;
  auto refused = ensure_outside_repo(inside);
  CHECK(!refused && refused.error().code == Errc::Policy);
}

TEST(config_env_and_subdirs) {
  const SavedPath cache(L"LARP_CACHE_DIR"), data(L"LARP_DATA_DIR"), game(L"LARP_GAME_DIR");
  const SavedPath local(L"LOCALAPPDATA");
  REQUIRE(_wputenv_s(L"LOCALAPPDATA", check::temp_dir().c_str()) == 0);
  const Path d = scratch();
  _wputenv_s(L"LARP_CACHE_DIR", (d / "outside" / "cache").c_str());
  _wputenv_s(L"LARP_DATA_DIR", (d / "tree" / "data").c_str());
  _wputenv_s(L"LARP_GAME_DIR", L"");
  auto c = Config::load();
  REQUIRE(c.has_value());
  CHECK(!c->game_dir.has_value());
  auto sub = c->cache_subdir("pipelines");
  REQUIRE(sub.has_value());
  CHECK(fs::is_directory(*sub));
  auto bad = c->data_subdir("saves");  // the data dir is inside a marked tree
  CHECK(!bad && bad.error().code == Errc::Policy);
  CHECK(!fs::exists(d / "tree" / "data" / "saves"));
  _wputenv_s(L"LARP_CACHE_DIR", L"");
  _wputenv_s(L"LARP_DATA_DIR", L"");
  auto def = Config::load();
  REQUIRE(def.has_value());
  CHECK(def->cache_dir.filename() == "cache" && def->cache_dir.parent_path().filename() == "larp-neo");
}

// config.rs / M5-11: on Linux the roots are separate XDG roots, never
// both under the cache: data = $XDG_DATA_HOME/larp-neo/data (else
// ~/.local/share/larp-neo/data) and cache = $XDG_CACHE_HOME/larp-neo/cache
// (else ~/.cache/larp-neo/cache), with shaders and pipelines under the cache.
// LARP_DATA_DIR and LARP_CACHE_DIR keep precedence. Windows is unchanged
// (%LOCALAPPDATA%/larp-neo/{cache,data}) and is covered by the tests above.
#if defined(__linux__)
TEST(config_xdg_data_and_cache_roots) {
  const Path base = check::temp_dir() / "larp-unit-xdg";
  std::error_code ec;
  fs::remove_all(base, ec);
  const Path home = base / "home";
  const Path xdg_cache_home = base / "xdg-cache-home";
  const Path xdg_data_home = base / "xdg-data-home";
  fs::create_directories(home, ec);
  fs::create_directories(xdg_cache_home, ec);
  fs::create_directories(xdg_data_home, ec);

  const char* const names[] = {"HOME",           "XDG_CACHE_HOME", "XDG_DATA_HOME",
                               "LARP_CACHE_DIR", "LARP_DATA_DIR",  "LOCALAPPDATA"};
  std::vector<std::pair<std::string, std::optional<std::string>>> saved;
  for (const char* name : names) {
    const char* v = std::getenv(name);
    saved.emplace_back(name, v ? std::optional<std::string>(v) : std::nullopt);
  }
  const auto set_env = [](const char* name, const std::optional<Path>& v) {
    if (v)
      ::setenv(name, v->string().c_str(), 1);
    else
      ::unsetenv(name);
  };
  const auto set_raw = [](const char* name, const char* v) { ::setenv(name, v, 1); };

  std::optional<Path> xdg_cache, xdg_data, shaders, pipelines, home_cache, home_data, empty_cache, empty_data,
      override_cache, override_data;
  bool shaders_made = false;
  bool pipelines_made = false;
  bool xdg_loaded = false;
  bool home_loaded = false;
  bool empty_loaded = false;
  bool override_loaded = false;

  set_env("HOME", home);
  set_env("XDG_CACHE_HOME", xdg_cache_home);
  set_env("XDG_DATA_HOME", xdg_data_home);
  set_env("LARP_CACHE_DIR", std::nullopt);
  set_env("LARP_DATA_DIR", std::nullopt);
  // A Windows folder in a Linux environment must not become a root.
  set_env("LOCALAPPDATA", base / "wrong-localappdata");
  if (auto c = Config::load()) {
    xdg_loaded = true;
    xdg_cache = c->cache_dir;
    xdg_data = c->data_dir;
    if (auto s = c->cache_subdir("shaders")) {
      shaders = *s;
      shaders_made = fs::is_directory(*s);
    }
    if (auto p = c->cache_subdir("pipelines")) {
      pipelines = *p;
      pipelines_made = fs::is_directory(*p);
    }
  }

  set_env("XDG_CACHE_HOME", std::nullopt);
  set_env("XDG_DATA_HOME", std::nullopt);
  if (auto c = Config::load()) {
    home_loaded = true;
    home_cache = c->cache_dir;
    home_data = c->data_dir;
  }

  set_raw("XDG_CACHE_HOME", "");
  set_raw("XDG_DATA_HOME", "");
  if (auto c = Config::load()) {
    empty_loaded = true;
    empty_cache = c->cache_dir;
    empty_data = c->data_dir;
  }

  set_env("XDG_CACHE_HOME", xdg_cache_home);
  set_env("XDG_DATA_HOME", xdg_data_home);
  set_env("LARP_CACHE_DIR", base / "custom-cache");
  set_env("LARP_DATA_DIR", base / "custom-data");
  if (auto c = Config::load()) {
    override_loaded = true;
    override_cache = c->cache_dir;
    override_data = c->data_dir;
  }

  for (const auto& [name, v] : saved) {
    if (v)
      ::setenv(name.c_str(), v->c_str(), 1);
    else
      ::unsetenv(name.c_str());
  }

  CHECK(xdg_loaded);
  CHECK(xdg_cache == xdg_cache_home / "larp-neo" / "cache");
  CHECK(xdg_data == xdg_data_home / "larp-neo" / "data");
  CHECK(shaders == xdg_cache_home / "larp-neo" / "cache" / "shaders");
  CHECK(pipelines == xdg_cache_home / "larp-neo" / "cache" / "pipelines");
  CHECK(shaders_made);
  CHECK(pipelines_made);
  CHECK(home_loaded);
  CHECK(home_cache == home / ".cache" / "larp-neo" / "cache");
  CHECK(home_data == home / ".local" / "share" / "larp-neo" / "data");
  CHECK(empty_loaded);
  CHECK(empty_cache == home_cache);
  CHECK(empty_data == home_data);
  CHECK(override_loaded);
  CHECK(override_cache == base / "custom-cache");
  CHECK(override_data == base / "custom-data");

  fs::remove_all(base, ec);
}
#endif

// config.rs at 06c7b857: the pipelines folder and quoted environment values.
namespace {
std::optional<PipelinesOverride> from_env(const wchar_t* dir) { return PipelinesOverride{Path(dir), PipelinesFrom::Env}; }
std::optional<PipelinesOverride> from_file(const wchar_t* dir) {
  return PipelinesOverride{Path(dir), PipelinesFrom::Settings};
}
}  // namespace

TEST(config_pipelines_override) {
  CHECK(pipelines_override(std::nullopt, std::nullopt) == std::nullopt);
  CHECK(pipelines_override(L"D:\\pso", std::nullopt) == from_env(L"D:\\pso"));
  CHECK(pipelines_override(std::nullopt, "E:\\larp\\pipelines") == from_file(L"E:\\larp\\pipelines"));
  CHECK(pipelines_override(L"D:\\pso", "E:\\larp\\pipelines") == from_env(L"D:\\pso"));
  // An empty environment value is as unset.
  CHECK(pipelines_override(L"", std::nullopt) == std::nullopt);
  CHECK(pipelines_override(L"", "E:\\larp\\pipelines") == from_file(L"E:\\larp\\pipelines"));
  // `default` or nothing in the file is as unset.
  for (const char* nothing : {"", "   ", "default", "Default", " default ", "\"\""}) {
    CHECK(pipelines_override(std::nullopt, nothing) == std::nullopt);
  }
  CHECK(pipelines_override(L"D:\\pso", "default") == from_env(L"D:\\pso"));
  // Trimmed and unquoted, the file's value and the variable's alike.
  CHECK(pipelines_override(std::nullopt, "  \"E:\\my cache\\pipelines\" ") == from_file(L"E:\\my cache\\pipelines"));
  for (const wchar_t* value : {L"\"D:\\my pso\"", L"D:\\my pso ", L" \"D:\\my pso\" "}) {
    CHECK(pipelines_override(value, std::nullopt) == from_env(L"D:\\my pso"));
  }
  CHECK(pipelines_override(L"\"\"", std::nullopt) == std::nullopt);
}

TEST(config_env_path_value_is_trimmed_and_unquoted) {
  const SavedPath cache(L"LARP_CACHE_DIR"), data(L"LARP_DATA_DIR"), local(L"LOCALAPPDATA");
  REQUIRE(_wputenv_s(L"LOCALAPPDATA", check::temp_dir().c_str()) == 0);
  CHECK(env_path_value(L"D:\\pso") == Path(L"D:\\pso"));
  CHECK(env_path_value(L"\"D:\\my pso\"") == Path(L"D:\\my pso"));
  CHECK(env_path_value(L"\"\"") == std::nullopt);
  // Through the environment, as cmd leaves `set LARP_CACHE_DIR="D:\my cache"`.
  _wputenv_s(L"LARP_CACHE_DIR", L" \"D:\\my cache\" ");
  _wputenv_s(L"LARP_DATA_DIR", L"\"\"");
  auto c = Config::load();
  REQUIRE(c.has_value());
  CHECK(c->cache_dir == Path(L"D:\\my cache"));
  CHECK(c->data_dir.filename() == "data" && c->data_dir.parent_path().filename() == "larp-neo");
  _wputenv_s(L"LARP_CACHE_DIR", L"");
  _wputenv_s(L"LARP_DATA_DIR", L"");
}

TEST(config_ignores_relative_environment_defaults) {
  const SavedPath cache(L"LARP_CACHE_DIR"), data(L"LARP_DATA_DIR");
  REQUIRE(_wputenv_s(L"LARP_CACHE_DIR", L"") == 0);
  REQUIRE(_wputenv_s(L"LARP_DATA_DIR", L"") == 0);
#if defined(_WIN32)
  const SavedPath local(L"LOCALAPPDATA"), xdg(L"XDG_CACHE_HOME"), home(L"HOME");
  REQUIRE(_wputenv_s(L"LOCALAPPDATA", L" \"D:\\my local\" ") == 0);
  REQUIRE(_wputenv_s(L"XDG_CACHE_HOME", L"E:\\xdg") == 0);
  REQUIRE(_wputenv_s(L"HOME", L"F:\\home") == 0);
  const auto check_root = [](const Path& root) {
    const auto config = Config::load();
    REQUIRE(config.has_value());
    CHECK(config->cache_dir == root / "larp-neo" / "cache");
    CHECK(config->data_dir == root / "larp-neo" / "data");
  };
  check_root(L"D:\\my local");
  REQUIRE(_wputenv_s(L"LOCALAPPDATA", L"D:local") == 0);
  check_root(L"E:\\xdg");
  REQUIRE(_wputenv_s(L"XDG_CACHE_HOME", L"\\relative-to-drive") == 0);
  check_root(L"F:\\home\\.cache");
  REQUIRE(_wputenv_s(L"HOME", L"..\\relative") == 0);
#elif defined(__linux__)
  // Linux roots: XDG_CACHE_HOME and XDG_DATA_HOME, else ~/.cache and
  // ~/.local/share; a relative base is no base (the XDG rule).
  const SavedPath xdg_cache(L"XDG_CACHE_HOME"), xdg_data(L"XDG_DATA_HOME"), home(L"HOME");
  // Set first, asserted after: the environment is the process's, so what changes it is not to hang on an assertion.
  bool set = _wputenv_s(L"XDG_CACHE_HOME", L"/xdg") == 0;
  set = _wputenv_s(L"XDG_DATA_HOME", L"/xdg-data") == 0 && set;
  set = _wputenv_s(L"HOME", L"/home") == 0 && set;
  REQUIRE(set);
  {
    const auto config = Config::load();
    REQUIRE(config.has_value());
    CHECK(config->cache_dir == Path("/xdg") / "larp-neo" / "cache");
    CHECK(config->data_dir == Path("/xdg-data") / "larp-neo" / "data");
  }
  set = _wputenv_s(L"XDG_CACHE_HOME", L"relative") == 0;
  set = _wputenv_s(L"XDG_DATA_HOME", L"relative") == 0 && set;
  REQUIRE(set);
  {
    const auto config = Config::load();
    REQUIRE(config.has_value());
    CHECK(config->cache_dir == Path("/home") / ".cache" / "larp-neo" / "cache");
    CHECK(config->data_dir == Path("/home") / ".local" / "share" / "larp-neo" / "data");
  }
  set = _wputenv_s(L"HOME", L"relative") == 0;
  REQUIRE(set);
#else
#error "larpcity builds on Windows and Linux only"
#endif
  const auto missing = Config::load();
  CHECK(!missing && missing.error().code == Errc::NotFound);
  // The explicit directories are taken as they are, relative ones included.
  REQUIRE(_wputenv_s(L"LARP_CACHE_DIR", L"my-cache") == 0);
  REQUIRE(_wputenv_s(L"LARP_DATA_DIR", L"my-data") == 0);
  const auto explicit_paths = Config::load();
  REQUIRE(explicit_paths.has_value());
  CHECK(explicit_paths->cache_dir == "my-cache" && explicit_paths->data_dir == "my-data");
}

TEST(config_cache_dir_at) {
  const Path root = check::temp_dir() / "larp-unit-config-made";
  std::error_code ec;
  fs::remove_all(root, ec);
  // Elsewhere: created and absolute.
  auto made = cache_dir_at(root / "a" / "pipelines");
  REQUIRE(made.has_value());
  CHECK(made->is_absolute());
  CHECK(fs::is_directory(*made));
  // A new folder named with a trailing separator is made too.
  Path trailing = root / "a" / "cache-with-sep";
  trailing += Path::preferred_separator;
  auto made_trailing = cache_dir_at(trailing);
  REQUIRE(made_trailing.has_value());
  CHECK(fs::is_directory(*made_trailing));
  // One that cannot be made is refused.
  std::ofstream(root / "a-file") << "";
  CHECK(!cache_dir_at(root / "a-file" / "pipelines").has_value());
  fs::remove_all(root, ec);
  // Inside the source tree: refused, and not made.
  const Path inside = Path(LARP_SOURCE_ROOT) / "pipelines-never-made";
  auto r = cache_dir_at(inside);
  CHECK(!r && r.error().code == Errc::Policy);
  CHECK(!fs::exists(inside));
}

// policy.rs at 06c7b857: `..` in a tail that does not exist.
TEST(policy_parent_dir_in_nonexistent_path) {
  const Path out = fs::temp_directory_path() / "larp-policy-nonexistent-a" / "larp-policy-nonexistent-b" / ".." / "cache";
  CHECK(ensure_outside_repo(out).has_value());
  const Path in = Path(LARP_SOURCE_ROOT) / "larp-policy-nonexistent-a" / "larp-policy-nonexistent-b" / ".." / "inside";
  auto r = ensure_outside_repo(in);
  CHECK(!r && r.error().code == Errc::Policy);
}
