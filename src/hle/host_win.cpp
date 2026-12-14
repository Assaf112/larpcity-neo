// Pass-through to the host's own implementation of shared APIs (port of
// larp-hle host.rs).
#include "larp/hle/host.h"

#include <mutex>
#include <unordered_map>

#include <windows.h>

#include "larp/hle/registry.h"

namespace larp::hle {

namespace {

// Module handles by lower-case DLL name. Never destroyed.
struct Modules {
  std::mutex lock;
  std::unordered_map<std::string, uptr> by_name;
};

Modules& modules_cache() {
  static Modules* const cache = new Modules;
  return *cache;
}

std::optional<uptr> host_module(std::string_view dll) {
  std::string key = detail::ascii_lower(dll);
  if (key.find('\0') != std::string::npos) return std::nullopt;
  Modules& cache = modules_cache();
  const std::scoped_lock lock(cache.lock);
  if (const auto found = cache.by_name.find(key); found != cache.by_name.end()) return found->second;
  // System32 only: never pick up a same-named DLL from the current folder or PATH.
  const uptr handle =
      reinterpret_cast<uptr>(::LoadLibraryExA(key.c_str(), nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32));
  if (handle == 0) return std::nullopt;
  cache.by_name.emplace(std::move(key), handle);
  return handle;
}

}  // namespace

namespace detail {

std::optional<uptr> host_resolve(std::string_view dll, const pe::ImportSymbol& symbol) {
  const std::optional<uptr> handle = host_module(dll);
  if (!handle) return std::nullopt;
  const HMODULE h = reinterpret_cast<HMODULE>(*handle);
  FARPROC proc = nullptr;
  if (symbol.by_ordinal) {
    // MAKEINTRESOURCE-style ordinal lookup.
    proc = ::GetProcAddress(h, reinterpret_cast<LPCSTR>(static_cast<uptr>(symbol.ordinal)));
  } else {
    const std::string name(symbol.name);
    if (name.find('\0') != std::string::npos) return std::nullopt;
    proc = ::GetProcAddress(h, name.c_str());
  }
  if (proc == nullptr) return std::nullopt;
  return reinterpret_cast<uptr>(proc);
}

}  // namespace detail

}  // namespace larp::hle
