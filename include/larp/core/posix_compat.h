// Force-included (-include) into every C++ file of the Linux GCC build
// (CMakeLists.txt, `CMAKE_SYSTEM_NAME STREQUAL "Linux"`): the MSVC CRT calls the shared sources make
// on a path, where a path is `char` here and `wchar_t` on Windows. The sources
// themselves stay as upstream writes them.
#pragma once

#if defined(__linux__) && defined(__cplusplus)

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <string>

// No calling conventions to name on x86-64 System V (MSVC's __cdecl does nothing on x64 either).
#ifndef __cdecl
#define __cdecl
#endif

#ifndef _ReturnAddress
#define _ReturnAddress() __builtin_return_address(0)
#endif

namespace larp::posix_compat {
// UTF-8 to wchar_t (UTF-32 here) and back, for the environment (whose bytes are UTF-8 on Linux).
inline std::wstring widen(const char* s) {
  std::wstring out;
  const auto* p = reinterpret_cast<const unsigned char*>(s);
  while (*p) {
    char32_t c = *p++;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (more) c &= 0x3F >> more;
    for (; more && (*p & 0xC0) == 0x80; --more) c = (c << 6) | (*p++ & 0x3F);
    out.push_back(more ? L'�' : static_cast<wchar_t>(c));
  }
  return out;
}
inline std::string narrow(const wchar_t* s) {
  std::string out;
  for (; *s; ++s) {
    const auto c = static_cast<char32_t>(*s);
    if (c < 0x80) {
      out.push_back(static_cast<char>(c));
    } else if (c < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (c >> 6)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else if (c < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (c >> 12)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (c >> 18)));
      out.push_back(static_cast<char>(0x80 | ((c >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((c >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (c & 0x3F)));
    }
  }
  return out;
}
}  // namespace larp::posix_compat

// MSVC: the variable as wide text, or null. The pointer is the calling thread's, good until its next call.
inline wchar_t* _wgetenv(const wchar_t* name) {
  const char* v = std::getenv(larp::posix_compat::narrow(name).c_str());
  if (!v) return nullptr;
  static thread_local std::wstring value;
  value = larp::posix_compat::widen(v);
  return value.data();
}

// MSVC: sets the variable; an empty value removes it. 0 on success.
// _putenv_s: setenv (an empty value removes the variable, as on Windows).
inline int _putenv_s(const char* name, const char* value) {
  return (value == nullptr || *value == '\0' ? ::unsetenv(name) : ::setenv(name, value, 1)) == 0 ? 0 : errno;
}
inline int _wputenv_s(const wchar_t* name, const wchar_t* value) {
  const std::string n = larp::posix_compat::narrow(name);
  return (*value ? ::setenv(n.c_str(), larp::posix_compat::narrow(value).c_str(), 1) : ::unsetenv(n.c_str())) == 0
             ? 0
             : errno;
}
// _wputenv_s(name, path.c_str()): the path is already narrow (UTF-8) here.
inline int _wputenv_s(const wchar_t* name, const char* value) {
  const std::string n = larp::posix_compat::narrow(name);
  return (*value ? ::setenv(n.c_str(), value, 1) : ::unsetenv(n.c_str())) == 0 ? 0 : errno;
}

// _wfopen(path.c_str(), L"ab"): the path is already narrow (UTF-8); the mode is ASCII.
inline std::FILE* _wfopen(const char* path, const wchar_t* mode) noexcept {
  std::string narrow;
  for (; *mode; ++mode) narrow.push_back(static_cast<char>(*mode));
  return std::fopen(path, narrow.c_str());
}

#endif
