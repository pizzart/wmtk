#pragma once

// Low-level process-memory helpers shared by bind.cpp, hooks.cpp and
// patch_asm.cpp: safe (VirtualQuery-checked) typed reads/writes plus the
// small Lua-object/string utilities built on them. Header-only.

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sol/sol.hpp>

#include <cstdint>
#include <cstring>
#include <string>

// Accept integer or number; Lua numbers are doubles, addresses < 2^53.
inline uintptr_t as_addr(sol::object obj) {
  if (obj.is<double>())
    return static_cast<uintptr_t>(obj.as<double>());
  if (obj.is<int64_t>())
    return static_cast<uintptr_t>(obj.as<int64_t>());
  return 0;
}

template <typename T> bool mem_read(uintptr_t addr, T &out) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(&out, reinterpret_cast<const void *>(addr), sizeof(T));
  return true;
}

template <typename T> bool mem_write(uintptr_t addr, T value) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(reinterpret_cast<void *>(addr), &value, sizeof(T));
  return true;
}

// True when [p, p+n) lies inside a single committed, readable region.
inline bool region_ok(const void *p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0)
    return false;
  if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  const uintptr_t start = reinterpret_cast<uintptr_t>(p);
  const uintptr_t end =
      reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
  return start + n <= end;
}

// Read a NUL-terminated string at `addr` (at most `maxlen` bytes). Returns
// false when nothing could be read.
inline bool read_cstr(uintptr_t addr, size_t maxlen, std::string &out) {
  if (addr == 0 || maxlen == 0)
    return false;
  out.clear();
  for (size_t i = 0; i < maxlen; ++i) {
    char c = 0;
    if (!mem_read<char>(addr + i, c) || c == '\0')
      return !out.empty();
    out.push_back(c);
  }
  return !out.empty();
}

inline bool starts_with_ci(const std::string &s, const char *prefix) {
  const size_t n = strlen(prefix);
  if (s.size() < n)
    return false;
  for (size_t i = 0; i < n; ++i) {
    const unsigned char a = static_cast<unsigned char>(s[i]);
    const unsigned char b = static_cast<unsigned char>(prefix[i]);
    const unsigned char la = (a >= 'A' && a <= 'Z') ? a + 32 : a;
    const unsigned char lb = (b >= 'A' && b <= 'Z') ? b + 32 : b;
    if (la != lb)
      return false;
  }
  return true;
}
