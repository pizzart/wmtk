#pragma once

#include <windows.h>

#include <string>

// Injection + hook layer for wmtk
//
// Loaded as dinput8.dll (proxy) next to WALL-E.exe. Forwards DirectInput8Create
// to the real System32 dinput8.dll, then hooks
//   - WALL-E.exe IAT: d3d9!Direct3DCreate9 / Direct3DCreate9Ex
//   - IDirect3D9::CreateDevice  (vtable swap on the COM object)
//   - IDirect3DDevice9::Present / Reset (vtable swap)
//   - game window WndProc (subclass)
//
// No code in WALL-E.exe is patched, so SecuROM integrity checks are unaffected

namespace wmtk_hooks {

// Entry point called on a worker thread from DllMain
bool install();

// Best-effort cleanup on DLL_PROCESS_DETACH
void shutdown();

// Installs the JMP+code-cave hook on the engine's command parser
// (Console_Z::InterpCommand) so every TSC/console command line is observed.
// Called from register_all once scripts load; safe to call again (no-ops once
// installed)
void install_tsc_command_hook();

// Pops the next queued command line observed by the hook. Main thread only
// returns false when the queue is empty. Drained by wmtk_frame into the
// console log ("tsc> ...", when enabled) and wmtk.hooks.on_command(cmd)
bool pop_tsc_command(std::string &out);

} // namespace wmtk_hooks
