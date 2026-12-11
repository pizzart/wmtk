#pragma once

// WALL-E (2008, Asobo/Zouna) addresses for the wmtk build.
//
// All game addresses are stored as RVAs relative to the WALL-E.exe image base
// (0x400000) and resolved at runtime against the actual module base, so the
// bindings survive ASLR / a different preferred base.
//
// Verified against WALL-E.exe SHA-256
// 6779299c5ba82d0551fbe195f07cfc9b9762d4a02f88c06f5727bf5880ab1ab9
// using kuna static analysis. Re-verify if the binary changes.

#include <windows.h>
#include <cstdint>

namespace we {

// ---------------------------------------------------------------------------
// Image / module helpers
// ---------------------------------------------------------------------------

inline HMODULE g_exe_module = nullptr;
inline uintptr_t g_exe_base = 0x400000; // preferred ImageBase
inline uintptr_t g_exe_size = 0;

// RVA (offset from image base) of a VA in the preferred image.
constexpr uintptr_t rva_of(uintptr_t va) { return va - 0x400000; }
constexpr uintptr_t va_of(uintptr_t rva) { return 0x400000 + rva; }

// Resolve an absolute preferred-base VA to a runtime pointer.
inline void* at(uintptr_t va)
{
    return reinterpret_cast<void*>(g_exe_base + rva_of(va));
}

// Locate WALL-E.exe's module base/size from its own headers (not the loader
// base, which may differ if the image was relocated).
inline bool resolve_exe_module()
{
    if (g_exe_module != nullptr)
        return true;

    HMODULE mod = GetModuleHandleW(L"WALL-E.exe");
    if (mod == nullptr)
        return false;

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(mod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
        return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(
        reinterpret_cast<uint8_t*>(mod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
        return false;

    g_exe_module = mod;
    g_exe_base = reinterpret_cast<uintptr_t>(mod);
    g_exe_size = nt->OptionalHeader.SizeOfImage;
    return true;
}

// ---------------------------------------------------------------------------
// Global objects (each is a pointer variable in .data; deref for the object)
// ---------------------------------------------------------------------------

// TSC / script-command parser state. sub_4546b0(dat_92e738, cmd) executes a
// console/TSC command line through the "ConsoleInterp" interpreter.
inline void** g_tsc_state = nullptr;   // VA 0x92e738 -> void*

// Game/chars manager. +0x48c char array, +0x4a4 level-menu state.
inline void** g_game_data = nullptr;   // VA 0x92e74c -> void*

// Level record. +0x10 players array, +0x674 menu-mode flag.
inline void** g_level = nullptr;       // VA 0x92e740 -> void*

// Renderer. vfunc +0x3c = SetSplitType; byte flag at renderer+0x3be.
inline void** g_renderer = nullptr;    // VA 0x92e73c -> void*

// World / split-screen manager (viewports & player slots).
inline void** g_split_mgr = nullptr;   // VA 0x92e764 -> void*

// Fade / transition manager.
inline void** g_fade_mgr = nullptr;    // VA 0x92e780 -> void*

// Runtime objects captured by the hooks layer (not game globals).
inline HWND  g_hwnd = nullptr;        // focus window from CreateDevice
inline void* g_d3d_device = nullptr;  // IDirect3DDevice9* we hooked
inline bool  g_device_lost = false;   // set by hooks on DEVICELOST paths

inline void init_globals()
{
    g_tsc_state   = static_cast<void**>(at(0x92e738));
    g_game_data   = static_cast<void**>(at(0x92e74c));
    g_level       = static_cast<void**>(at(0x92e740));
    g_renderer    = static_cast<void**>(at(0x92e73c));
    g_split_mgr   = static_cast<void**>(at(0x92e764));
    g_fade_mgr    = static_cast<void**>(at(0x92e780));
}

// Convenience dereferences (0 until the engine has created the object).
inline void* tsc_state()   { return g_tsc_state   ? *g_tsc_state   : nullptr; }
inline void* game_data()   { return g_game_data   ? *g_game_data   : nullptr; }
inline void* level()       { return g_level       ? *g_level       : nullptr; }
inline void* renderer()    { return g_renderer    ? *g_renderer    : nullptr; }
inline void* split_mgr()   { return g_split_mgr   ? *g_split_mgr   : nullptr; }
inline void* fade_mgr()    { return g_fade_mgr    ? *g_fade_mgr    : nullptr; }

// True once the script/level globals the toolkit needs are live.
inline bool engine_ready()
{
    return resolve_exe_module() &&
           tsc_state() != nullptr &&
           level() != nullptr;
}

// ---------------------------------------------------------------------------
// Functions (kuna names; verify ABI before relying on extra params)
// ---------------------------------------------------------------------------

// Calling-convention helpers. The engine is MSVC thiscall/cdecl; clang-cl
// accepts __thiscall, GCC i386 needs the attribute form.
#if defined(__GNUC__)
#define WMTK_THISCALL __attribute__((thiscall))
#else
#define WMTK_THISCALL __thiscall
#endif

// sub_476580 — TSC/script command parser + dispatcher.
// Disasm-verified thiscall: ecx = dat_92e738 object, stack args (cmd, 0).
// Tokenizes the line into the parser param area (+0x67c4 count, +0x67c8..
// string ptrs, +0x6808 flags, +0x6818 floats) then dispatches via sub_4764b0.
// This is the path the game's own scripts/emitters use for gameplay commands
// (PlayLevel, PlayChapter, SwitchGameToMUlti, ...).
typedef void ExecScriptImpl(void* state, const char* cmd, int flags) WMTK_THISCALL;
using ExecScriptFn = ExecScriptImpl*;
inline ExecScriptFn exec_script = nullptr;   // VA 0x476580

// sub_4546b0 — console/ConsoleInterp command exec, printf-style:
//   sub_4546b0(state, fmt, ...)  (cdecl, caller cleans)
// Formats the command then runs it through the "ConsoleInterp" interpreter.
// Good for console/debug commands; gameplay TSC commands go through
// exec_script instead.
using ExecTscFn = void(__cdecl*)(void* mgr, const char* fmt, ...);
inline ExecTscFn exec_tsc = nullptr;   // VA 0x4546b0

// sub_77803a — sprintf-style formatter used by command emitters.
// (kept for Lua-side formatting helpers / advanced mods)
using SprintfFn = int(__cdecl*)(char* dst, const char* fmt, ...);
inline SprintfFn game_sprintf = nullptr; // VA 0x77803a

// sub_7aa98d — string uppercase helper used on command tokens.
using StrUpperFn = char*(__cdecl*)(char* s);
inline StrUpperFn str_upper = nullptr;   // VA 0x7aa98d

// sub_586a70 — engine handle -> object resolver.
// thiscall: ecx = level() manager, stack arg = pointer to handle dword.
// Returns the resolved object pointer or 0 (handles the slow-resolve path
// internally via sub_498460). Verified against sub_6a9520 (SetSPLIT) which
// resolves the world handle at game_data+0x4d4 through level() this way.
typedef uint32_t ResolveHandleImpl(void* mgr, const uint32_t* handle) WMTK_THISCALL;
using ResolveHandleFn = ResolveHandleImpl*;
inline ResolveHandleFn resolve_handle = nullptr; // VA 0x586a70

// BaseInGameDatas_G::vfunc_19 — destroy every child dialog of an agent.
// thiscall: ecx = agent. The dialog list lives at agent+0x98 (count in the
// upper bits, low 14 bits are flags) and agent+0x9c (array of dialog ptrs).
// Each class that owns dialogs overrides it with a thin tail-jump:
//   FrontGlobalInGameData_G::vfunc_19 -> 0x6384d0  (resGIGD.tsc)
//   InGamePlayer_G::vfunc_19           -> 0x638d50  (ResGame.tsc: Minimap,
//                                                   life gauges, LaserTarget)
//   MenuManager_G::vfunc_19            -> 0x706ac0  (resMenu.tsc)
// The engine runs it at level teardown and before its own pause-menu
// PlayLevel ("RemoveAllDialogs %d" in MenuManager_G::vfunc_40).
typedef void ClearAgentDialogsImpl(void* agent) WMTK_THISCALL;
using ClearAgentDialogsFn = ClearAgentDialogsImpl*;
inline ClearAgentDialogsFn clear_agent_dialogs = nullptr; // VA 0x632430

// Multi/split plumbing (informational; Lua may call via wmtk.mem or future
// bindings):
//   sub_41a540(split_mgr, world)      -> world index
//   sub_41a1c0(split_mgr, idx, count) -> configure N viewports
//   sub_41a4a0(split_mgr, slot, &out) -> slot info, slots 1..4
//   renderer vfunc +0x3c              -> SetSplitType
//   sub_425330 / sub_425390           -> SetSplitType / SetWorldToSplit

inline void init_functions()
{
    exec_script   = reinterpret_cast<ExecScriptFn>(at(0x476580));
    exec_tsc      = reinterpret_cast<ExecTscFn>(at(0x4546b0));
    game_sprintf  = reinterpret_cast<SprintfFn>(at(0x77803a));
    str_upper     = reinterpret_cast<StrUpperFn>(at(0x7aa98d));
    resolve_handle = reinterpret_cast<ResolveHandleFn>(at(0x586a70));
    clear_agent_dialogs = reinterpret_cast<ClearAgentDialogsFn>(at(0x632430));
}

} // namespace we
