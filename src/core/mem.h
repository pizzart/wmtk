#pragma once

// Low-level process-memory helpers shared by bind.cpp, hooks.cpp and
// patch_asm.cpp: safe (VirtualQuery-checked) typed reads/writes plus the
// small Lua-object/string utilities built on them. Header-only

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
#include <type_traits>

#include "core/addr.h"

// Accept integer or number; Lua numbers are doubles, addresses < 2^53
inline uintptr_t as_addr(const sol::object &obj) {
  if (obj.is<double>())
    return static_cast<uintptr_t>(obj.as<double>());
  if (obj.is<int64_t>())
    return static_cast<uintptr_t>(obj.as<int64_t>());
  return 0;
}

// Pointer (object or function) to its integer address
template <typename T> uintptr_t addr_of(T p) {
  static_assert(std::is_pointer_v<T>, "addr_of requires a pointer");
  return reinterpret_cast<uintptr_t>(p);
}

template <typename T> bool mem_read(uintptr_t addr, T &out) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(&out, ptr_at<const void>(addr), sizeof(T));
  return true;
}

template <typename T> bool mem_write(uintptr_t addr, T value) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(ptr_at<void>(addr), &value, sizeof(T));
  return true;
}

// Generic readable/writable base (CRTP): derived structs gain checked
// mem_read/mem_write member functions over the whole object
template <typename Derived> struct MemReadable {
  MemReadable() = default;

  bool mem_read(uintptr_t addr) {
    static_assert(std::is_trivially_copyable_v<Derived>,
                  "MemReadable requires a trivially copyable struct");
    return ::mem_read<Derived>(addr, static_cast<Derived &>(*this));
  }

  bool mem_write(uintptr_t addr) const {
    static_assert(std::is_trivially_copyable_v<Derived>,
                  "MemReadable requires a trivially copyable struct");
    return ::mem_write<Derived>(addr, static_cast<const Derived &>(*this));
  }
};

// Minimal math types matching the engine's in-memory layouts. Vector3 is
// generic over its scalar type: float for world-space positions, uint8_t
// for byte vectors (e.g. color/anim channels stored as three bytes)
template <typename T = float> struct Vector3 : MemReadable<Vector3<T>> {
  static_assert(std::is_same_v<T, float> || std::is_same_v<T, std::uint8_t>,
                "Vector3 scalar must be float or uint8_t");
  Vector3() = default;
  Vector3(T x_, T y_, T z_) : x(x_), y(y_), z(z_) {}
  T x, y, z;
};

using Vector3f = Vector3<float>;
using Vector3b = Vector3<std::uint8_t>;

struct Quaternion : MemReadable<Quaternion> {
  float x, y, z, w;
};

// Engine transform: position + rotation as separate fields, stored
// contiguously (pos3 immediately followed by quat4) - e.g. the pawn
// spawn/checkpoint transform at pawn+0xfc (quat at +0x108)
struct Transform : MemReadable<Transform> {
  Vector3f pos;
  Quaternion quat;
};

// Numeric conversion for Lua-facing returns: addresses, handles and counts
// are all handed to Lua as doubles. Pointers convert via their integer
// address; everything else via a plain numeric conversion
template <typename T> double to_num(T v) {
  if constexpr (std::is_pointer_v<std::decay_t<T>>)
    return static_cast<double>(addr_of(v));
  else
    return static_cast<double>(v);
}

// Byte-offset field access: byte_at<T>(base, off) is the field of type T at
// base+off - replaces reinterpret_cast<T*>(static_cast<uint8_t*>(base)+off)
// at raw-struct walk sites
template <typename T> T *byte_at(void *base, uintptr_t off) {
  return reinterpret_cast<T *>(reinterpret_cast<uint8_t *>(base) + off);
}
template <typename T> const T *byte_at(const void *base, uintptr_t off) {
  return reinterpret_cast<const T *>(reinterpret_cast<const uint8_t *>(base) +
                                     off);
}

// True when [p, p+n) lies inside a single committed, readable region
inline bool region_ok(const void *p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0)
    return false;
  if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  const uintptr_t start = addr_of(p);
  const uintptr_t end = addr_of(mbi.BaseAddress) + mbi.RegionSize;
  return start + n <= end;
}

// Read a NUL-terminated string at `addr` (at most `maxlen` bytes). Returns
// false when nothing could be read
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

// --- Engine objects (layouts: AGENTS.md, .decomp/world_struct.md)
// Static single-field helpers only - never instantiated or read whole

// GameData (dat_92e74c): the engine's central game-data object
struct GameData {
  // +0x4d4: handle of the current world (Game_Z)
  static bool read_world_handle(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x4d4, out);
  }
};

// SplitManager (dat_92e764): owns the loaded-world handle array
struct SplitManager {
  // +0x18: packed world count (count << 14 | flags); returns the count
  static bool read_world_count(uintptr_t self, uint32_t &out) {
    uint32_t packed = 0;
    if (!mem_read<uint32_t>(self + 0x18, packed))
      return false;
    out = packed >> 14;
    return true;
  }
  // +0x1c: array of world handles
  static bool read_world_handles(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x1c, out);
  }
};

// GameWorld (Game_Z): one loaded world / split-screen game
struct GameWorld {
  // +0x2a: inline world name (String_Z buffer)
  static bool read_name(uintptr_t self, std::string &out) {
    return read_cstr(self + 0x2a, 64, out);
  }
  // +0x128: per-player mid handle array
  static bool read_slot_array(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x128, out);
  }
  // +0x164: player count (plain, not packed)
  static bool read_player_count(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x164, out);
  }
};

// PlayerAgent (PlayerMove_G): per-player movement agent
struct PlayerAgent {
  // +0x4a4: pawn (P_WALLE) object pointer
  static bool read_pawn(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x4a4, out);
  }
  // +0x4a8: scene-node wrapper pointer
  static bool read_wrapper(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x4a8, out);
  }
  // +0xd70: pending-teleport flag (cleared by the engine once consumed)
  static bool read_pending(uintptr_t self, uint8_t &out) {
    return mem_read<uint8_t>(self + 0xd70, out);
  }
  // Queue an engine teleport request: destination at +0xd74..0xd7c, then
  // the pending flag at +0xd70 last
  static bool write_teleport_request(uintptr_t self, const Vector3f &dest) {
    bool ok = mem_write<float>(self + 0xd74, dest.x);
    ok &= mem_write<float>(self + 0xd78, dest.y);
    ok &= mem_write<float>(self + 0xd7c, dest.z);
    ok &= mem_write<uint8_t>(self + 0xd70, 1);
    return ok;
  }
};

// SceneNodeWrapper: agent's scene-node wrapper (rotation owner)
struct SceneNodeWrapper {
  // +0x78: scene node pointer
  static bool read_node(uintptr_t self, uint32_t &out) {
    return mem_read<uint32_t>(self + 0x78, out);
  }
};

// SceneNode: the live transform node
struct SceneNode {
  // +0x30: position (authoritative transform, copied to agent+0x9e8/9ec/9f0
  // each frame)
  static bool read_pos(uintptr_t self, Vector3f &out) {
    return out.mem_read(self + 0x30);
  }
};
