#pragma once

// WALL-E (2008, Asobo/Zouna) addresses. Stored as RVAs from the preferred
// image base (0x400000), resolved at runtime (ASLR-safe). Verified vs
// WALL-E.exe SHA-256
// 6779299c5ba82d0551fbe195f07cfc9b9762d4a02f88c06f5727bf5880ab1ab9 (kuna);
// re-verify if the binary changes

#include <windows.h>

#include <cstdint>
#include <cstring>

// Integer engine address to typed pointer (the one sanctioned int-to-ptr
// cast; engine objects are addressed by uintptr_t throughout). Global
// scope like addr_of (mem.h) so every TU finds it unqualified
template <typename T> T *ptr_at(uintptr_t addr) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<T *>(addr);
}

// Integer address to function pointer (WinAPI returns LONG_PTR where a
// WNDPROC is wanted, e.g. SetWindowLongPtrW)
template <typename F> F fn_from_addr(uintptr_t addr) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<F>(addr);
}

namespace we {

inline HMODULE g_exe_module = nullptr;
inline uintptr_t g_exe_base = 0x400000; // preferred ImageBase
inline uintptr_t g_exe_size = 0;

// RVA (offset from image base) of a VA in the preferred image
constexpr uintptr_t rva_of(uintptr_t va) { return va - g_exe_base; }
constexpr uintptr_t va_of(uintptr_t rva) { return g_exe_base + rva; }

// Resolve an absolute preferred-base VA to a runtime pointer
inline void *at(uintptr_t va) { return ptr_at<void>(g_exe_base + rva_of(va)); }

// Locate WALL-E.exe's module base/size from its own headers (not the loader
// base, which may differ if the image was relocated)
inline bool resolve_exe_module() {
  if (g_exe_module != nullptr)
    return true;

  HMODULE mod = GetModuleHandleW(L"WALL-E.exe");
  if (mod == nullptr)
    return false;

  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(mod);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    return false;
  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(
      reinterpret_cast<uint8_t *>(mod) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE)
    return false;

  g_exe_module = mod;
  g_exe_base = reinterpret_cast<uintptr_t>(mod);
  g_exe_size = nt->OptionalHeader.SizeOfImage;
  return true;
}

// --- Named addresses (single source of truth for VA literals)
// Preferred-image VAs. Globals are pointer-variable addresses (deref for
// the object); functions are code VAs. Consumed by init_globals /
// init_functions below and by wmtk.addr / wmtk.ptr (bind_impl named_addr)
struct NamedAddress {
  const char *name;
  uintptr_t va;
  bool is_global; // true -> address of pointer variable; false -> code VA
};

inline constexpr NamedAddress kNamedAddresses[] = {
    // global pointer variables (deref with wmtk.ptr / wmtk.mem)
    {"tsc_state", 0x92e738, true},
    {"game_data", 0x92e74c, true},
    {"level", 0x92e740, true},
    {"renderer", 0x92e73c, true},
    {"split_mgr", 0x92e764, true},
    {"fade_mgr", 0x92e780, true},
    // functions
    {"exec_script", 0x476580, false},
    {"exec_tsc", 0x4546b0, false},
    {"game_sprintf", 0x77803a, false},
    {"str_upper", 0x7aa98d, false},
    {"resolve_handle", 0x586a70, false},
    {"clear_agent_dialogs", 0x632430, false},
    // command handlers (informational)
    {"fn_PlayLevelMulti", 0x6a7290, false},
    {"fn_PlayLevel", 0x6a9590, false},
    {"fn_SwitchGameToMUlti", 0x4c6570, false},
    {"fn_SwitchGameToMono", 0x4c64d0, false},
    {"fn_AddGamePlayer", 0x4c6160, false},
    {"fn_ActivateGamePlayer", 0x4c6420, false},
    {"fn_RemoveGamePlayer", 0x4c62c0, false},
    {"fn_DeactivateGamePlayer", 0x4c6420, false},
    {"fn_REsetGame", 0x4c6a10, false},
    {"fn_SetSplitType", 0x425330, false},
    {"fn_SetWorldToSplit", 0x425390, false},
    {"fn_WinInput_vfunc_23", 0x5a2510, false},
};

inline const NamedAddress *find_named(const char *name) {
  for (const auto &e : kNamedAddresses)
    if (strcmp(e.name, name) == 0)
      return &e;
  return nullptr;
}

// TSC / script-command parser state. Console_Z::PushCommand(dat_92e738, cmd)
// executes a console/TSC command line through the "ConsoleInterp" interpreter
inline void **g_tsc_state = nullptr; // VA 0x92e738 -> void*

// Game/chars manager. +0x48c char array, +0x4a4 level-menu state
inline void **g_game_data = nullptr; // VA 0x92e74c -> void*

// Level record. +0x10 players array, +0x674 menu-mode flag
inline void **g_level = nullptr; // VA 0x92e740 -> void*

// Renderer. vfunc +0x3c = SetSplitType; byte flag at renderer+0x3be
inline void **g_renderer = nullptr; // VA 0x92e73c -> void*

// World / split-screen manager (viewports & player slots)
inline void **g_split_mgr = nullptr; // VA 0x92e764 -> void*

// Fade / transition manager
inline void **g_fade_mgr = nullptr; // VA 0x92e780 -> void*

// Runtime objects captured by the hooks layer (not game globals)
inline HWND g_hwnd = nullptr;        // focus window from CreateDevice
inline void *g_d3d_device = nullptr; // IDirect3DDevice9* we hooked
inline bool g_device_lost = false;   // set by hooks on DEVICELOST paths

inline void init_globals() {
  g_tsc_state = static_cast<void **>(at(find_named("tsc_state")->va));
  g_game_data = static_cast<void **>(at(find_named("game_data")->va));
  g_level = static_cast<void **>(at(find_named("level")->va));
  g_renderer = static_cast<void **>(at(find_named("renderer")->va));
  g_split_mgr = static_cast<void **>(at(find_named("split_mgr")->va));
  g_fade_mgr = static_cast<void **>(at(find_named("fade_mgr")->va));
}

// Convenience dereferences (0 until the engine has created the object)
inline void *tsc_state() { return g_tsc_state ? *g_tsc_state : nullptr; }
inline void *game_data() { return g_game_data ? *g_game_data : nullptr; }
inline void *level() { return g_level ? *g_level : nullptr; }
inline void *renderer() { return g_renderer ? *g_renderer : nullptr; }
inline void *split_mgr() { return g_split_mgr ? *g_split_mgr : nullptr; }
inline void *fade_mgr() { return g_fade_mgr ? *g_fade_mgr : nullptr; }

// True once the script/level globals the toolkit needs are live
inline bool engine_ready() {
  return resolve_exe_module() && tsc_state() != nullptr && level() != nullptr;
}

// --- Functions (kuna names; verify ABI before relying on extra params)

// Calling-convention helpers. The engine is MSVC thiscall/cdecl; clang-cl
// accepts __thiscall, GCC i386 needs the attribute form
#if defined(__GNUC__)
#define WMTK_THISCALL __attribute__((thiscall))
#else
#define WMTK_THISCALL __thiscall
#endif

// Console_Z::InterpCommand: TSC/script parser+dispatcher (thiscall
// ecx=tsc_state, args cmd,0). Gameplay commands (PlayLevel, SwitchGameToMUlti,
// …) go here
typedef void ExecScriptImpl(void *state, const char *cmd,
                            int flags) WMTK_THISCALL;
using ExecScriptFn = ExecScriptImpl *;
inline ExecScriptFn exec_script = nullptr; // Console_Z::InterpCommand

// Console_Z::PushCommand: ConsoleInterp exec, printf-style (cdecl).
// Console/debug only
using ExecTscFn = void(__cdecl *)(void *mgr, const char *fmt, ...);
inline ExecTscFn exec_tsc = nullptr; // Console_Z::PushCommand

// _sprintf - sprintf-style formatter used by command emitters
// (kept for Lua-side formatting helpers / advanced mods)
using SprintfFn = int(__cdecl *)(char *dst, const char *fmt, ...);
inline SprintfFn game_sprintf = nullptr; // VA _sprintf

// strupr - string uppercase helper used on command tokens
using StrUpperFn = char *(__cdecl *)(char *s);
inline StrUpperFn str_upper = nullptr; // VA strupr

// HandleManager_Z::GetPtr: handle->object resolver (thiscall ecx=level(),
// arg=&handle)
typedef uint32_t ResolveHandleImpl(void *mgr,
                                   const uint32_t *handle) WMTK_THISCALL;
using ResolveHandleFn = ResolveHandleImpl *;
inline ResolveHandleFn resolve_handle = nullptr; // HandleManager_Z::GetPtr

// BaseInGameDatas_G::vfunc_19: destroy an agent's child dialogs (count at
// +0x98>>14, ptrs at +0x9c). Overrides: 0x6384d0, 0x638d50 (ResGame HUD)
// 0x706ac0 (menus)
typedef void ClearAgentDialogsImpl(void *agent) WMTK_THISCALL;
using ClearAgentDialogsFn = ClearAgentDialogsImpl *;
inline ClearAgentDialogsFn clear_agent_dialogs = nullptr; // VA 0x632430

// Split plumbing (informational): GameManager_Z::GetGameIdByWorld→world index,
// sub_41a1c0→ N viewports, sub_41a4a0→slot info; renderer+0x3c SetSplitType
inline void init_functions() {
  exec_script =
      reinterpret_cast<ExecScriptFn>(at(find_named("exec_script")->va));
  exec_tsc = reinterpret_cast<ExecTscFn>(at(find_named("exec_tsc")->va));
  game_sprintf =
      reinterpret_cast<SprintfFn>(at(find_named("game_sprintf")->va));
  str_upper = reinterpret_cast<StrUpperFn>(at(find_named("str_upper")->va));
  resolve_handle =
      reinterpret_cast<ResolveHandleFn>(at(find_named("resolve_handle")->va));
  clear_agent_dialogs = reinterpret_cast<ClearAgentDialogsFn>(
      at(find_named("clear_agent_dialogs")->va));
}

} // namespace we
