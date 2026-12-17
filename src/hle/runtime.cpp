// Process-wide state the implementations need (port of larp-hle runtime.rs): the platform-neutral part;
// runtime_win.cpp has what asks Windows (a lost hook return, the timer resolution).
#include "larp/hle/runtime.h"

#include <atomic>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <format>
#include <mutex>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "larp/core/log.h"
#include "larp/loader/crash.h"

namespace larp::hle::runtime {

namespace {

std::atomic<uptr> g_main_image{0};

// Original file of each title image we mapped, by base address. Never destroyed.
struct ImagePaths {
  std::mutex lock;
  std::vector<std::pair<uptr, Path>> list;
};

ImagePaths& image_paths() {
  static ImagePaths* const paths = new ImagePaths;
  return *paths;
}

void drop(std::vector<std::pair<uptr, Path>>& list, uptr base) {
  std::erase_if(list, [base](const std::pair<uptr, Path>& entry) { return entry.first == base; });
}

bool equal_ignoring_ascii_case(std::string_view a, std::string_view b) noexcept {
  if (a.size() != b.size()) return false;
  const auto lower = [](char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c; };
  for (usize i = 0; i < a.size(); ++i) {
    if (lower(a[i]) != lower(b[i])) return false;
  }
  return true;
}

std::atomic<const TitleDllLoader*> g_title_dll_loader{nullptr};

struct TitleSlot {
  std::mutex lock;
  std::optional<Title> title;
};

TitleSlot& title_slot() {
  static TitleSlot* const slot = new TitleSlot;
  return *slot;
}

bool is_space(char c) noexcept {
  return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

std::string_view trim(std::string_view text) noexcept {
  while (!text.empty() && is_space(text.front())) text.remove_prefix(1);
  while (!text.empty() && is_space(text.back())) text.remove_suffix(1);
  return text;
}

void replace_all(std::string& text, std::string_view from, std::string_view to) {
  usize at = 0;
  while ((at = text.find(from, at)) != std::string::npos) {
    text.replace(at, from.size(), to);
    at += to.size();
  }
}

// Each element of an XML text as its path from the root (`Game/TitleId`) and
// its trimmed text up to the first child, the predefined entities decoded;
// comments, CDATA sections, declarations and attributes are skipped.
std::vector<std::pair<std::string, std::string>> elements(std::string_view text) {
  constexpr usize npos = std::string_view::npos;
  std::vector<std::pair<std::string, std::string>> out;
  std::vector<std::string_view> path;
  std::string_view rest = text;
  for (;;) {
    const usize open = rest.find('<');
    if (open == npos) break;
    rest.remove_prefix(open);
    usize end = npos;
    if (rest.starts_with("<!--")) {
      if (const usize e = rest.find("-->"); e != npos) end = e + 3;
    } else if (rest.starts_with("<![CDATA[")) {
      if (const usize e = rest.find("]]>"); e != npos) end = e + 3;
    } else {
      if (const usize e = rest.find('>'); e != npos) end = e + 1;
    }
    if (end == npos) break;
    const std::string_view tag = rest.substr(1, end - 2);
    rest.remove_prefix(end);
    if (tag.starts_with('!') || tag.starts_with('?')) continue;
    if (tag.starts_with('/')) {
      const std::string_view name = trim(tag.substr(1));
      for (usize at = path.size(); at-- > 0;) {
        if (path[at] == name) {
          path.resize(at);
          break;
        }
      }
      continue;
    }
    const bool closed = tag.ends_with('/');
    std::string_view name = tag;
    while (name.ends_with('/')) name.remove_suffix(1);
    while (!name.empty() && is_space(name.front())) name.remove_prefix(1);
    usize name_len = 0;
    while (name_len < name.size() && !is_space(name[name_len])) ++name_len;
    name = name.substr(0, name_len);
    path.push_back(name);

    std::string body(trim(rest.substr(0, rest.find('<'))));
    replace_all(body, "&lt;", "<");
    replace_all(body, "&gt;", ">");
    replace_all(body, "&quot;", "\"");
    replace_all(body, "&apos;", "'");
    replace_all(body, "&amp;", "&");

    std::string joined;
    for (const std::string_view part : path) {
      if (!joined.empty()) joined += '/';
      joined += part;
    }
    out.emplace_back(std::move(joined), std::move(body));
    if (closed) path.pop_back();
  }
  return out;
}

// A whole text as a number in `base` (an optional leading `+`, digits only,
// no overflow), as Rust's integer parsing takes it.
template <class T>
std::optional<T> parse_whole(std::string_view text, int base) noexcept {
  if (text.starts_with('+')) text.remove_prefix(1);
  if (text.empty()) return std::nullopt;
  T value{};
  const char* const last = text.data() + text.size();
  const std::from_chars_result r = std::from_chars(text.data(), last, value, base);
  if (r.ec != std::errc{} || r.ptr != last) return std::nullopt;
  return value;
}

// A manifest's TitleId as hex: whitespace anywhere in it dropped and an
// optional `0x` prefix stripped (`0x0000 1234`), then the digits as a u32.
std::optional<u32> parse_title_id(std::string_view text) {
  std::string digits;
  for (const char c : text) {
    if (c != ' ' && (c < '\t' || c > '\r')) digits += c;
  }
  std::string_view body = digits;
  if (body.starts_with("0x") || body.starts_with("0X")) body.remove_prefix(2);
  return parse_whole<u32>(body, 16);
}

// Rust's `Path::with_file_name`: the last component replaced by `name`,
// joined as Rust's `push` joins (the host's separator, whichever one stood
// before the replaced component).
Path with_file_name(const Path& base, const wchar_t* name) {
  Path out = base;
  if (!out.has_filename() && out.has_relative_path()) out = out.parent_path();  // a trailing separator
  if (out.filename() == L"..") return out / name;
  return out.parent_path() / name;
}

}  // namespace

void set_main_image(uptr base) noexcept { g_main_image.store(base, std::memory_order_release); }

usize image_size(uptr base) noexcept {
  // `e_lfanew` at 0x3c, and the 64-bit optional header's `SizeOfImage` at
  // the NT headers + 0x50.
  u32 e_lfanew = 0;
  std::memcpy(&e_lfanew, reinterpret_cast<const void*>(base + 0x3c), sizeof e_lfanew);
  u32 size = 0;
  std::memcpy(&size, reinterpret_cast<const void*>(base + e_lfanew + 0x50), sizeof size);
  return size;
}

std::string hook_return_lost_text(std::string_view hook, std::optional<std::string_view> thread) {
  return std::format("larp: {} returned on thread {} with no call of it pending (its return address is lost); ending",
                     hook, thread.value_or("?"));
}


std::optional<uptr> main_image() noexcept {
  const uptr base = g_main_image.load(std::memory_order_acquire);
  if (base == 0) return std::nullopt;
  return base;
}

void set_image_path(uptr base, const Path& path) {
  std::error_code ec;
  Path absolute = std::filesystem::absolute(path, ec);
  if (ec) absolute = path;
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  drop(paths.list, base);
  paths.list.emplace_back(base, std::move(absolute));
}

void forget_image(uptr base) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  drop(paths.list, base);
}

std::optional<Path> image_path(uptr base) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  for (const auto& [b, p] : paths.list) {
    if (b == base) return p;
  }
  return std::nullopt;
}

std::optional<uptr> image_named(std::string_view file) {
  ImagePaths& paths = image_paths();
  const std::scoped_lock lock(paths.lock);
  for (const auto& [b, p] : paths.list) {
    if (!p.has_filename()) continue;
#if defined(_WIN32)
    const std::string name = crash::detail::utf8(p.filename().native());
#elif defined(__linux__)
    const std::string name = p.filename().string();  // the path is UTF-8 already
#else
#error "larpcity builds on Windows and Linux only"
#endif
    if (equal_ignoring_ascii_case(name, file)) return b;
  }
  return std::nullopt;
}

void set_title_dll_loader(TitleDllLoader loader) {
  const TitleDllLoader* const mine = new TitleDllLoader(std::move(loader));
  const TitleDllLoader* expected = nullptr;
  if (!g_title_dll_loader.compare_exchange_strong(expected, mine, std::memory_order_acq_rel)) delete mine;
}

TitleDllResult load_title_dll(std::string_view file) {
  const TitleDllLoader* const load = g_title_dll_loader.load(std::memory_order_acquire);
  if (load == nullptr || !*load) return std::optional<uptr>{};
  return (*load)(file);
}

Title Title::from_manifest(std::string_view text) {
  const std::vector<std::pair<std::string, std::string>> all = elements(text);
  const auto get = [&all](std::string_view path) -> std::optional<std::string_view> {
    for (const auto& [p, body] : all) {
      if (p == path) return std::string_view(body);
    }
    return std::nullopt;
  };
  Title out;
  if (const auto v = get("Game/TitleId")) out.id = parse_title_id(*v).value_or(0);
  if (const auto v = get("Game/StoreId")) out.store_id = std::string(*v);
  u64 storage_mb = 0;
  if (const auto v = get("Game/PersistentLocalStorage/SizeMB")) storage_mb = parse_whole<u64>(*v, 10).value_or(0);
  // Saturating: `SizeMB << 20` wraps in u64 once SizeMB >= 2^44 (2^44 wraps to
  // 0). An overflowing manifest gets the largest MiB-aligned value.
  constexpr u64 kMaxStorageMb = ~u64{0} >> 20;
  out.storage_bytes = storage_mb > kMaxStorageMb ? kMaxStorageMb << 20 : storage_mb << 20;
  return out;
}

Path Title::saves() const { return with_file_name(storage, L"saves"); }

Path Title::settings_file() const { return with_file_name(storage, L"settings.ini"); }

void set_title(Title title) {
  TitleSlot& slot = title_slot();
  const std::scoped_lock lock(slot.lock);
  slot.title = std::move(title);
}

Title title() {
  TitleSlot& slot = title_slot();
  const std::scoped_lock lock(slot.lock);
  return slot.title.value_or(Title{});
}

}  // namespace larp::hle::runtime
