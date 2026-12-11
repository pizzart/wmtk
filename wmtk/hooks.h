#pragma once

#include <windows.h>

// Injection + hook layer for wmtk.
//
// Loaded as dinput8.dll (proxy) next to WALL-E.exe. Forwards DirectInput8Create
// to the real System32 dinput8.dll, then hooks:
//   - WALL-E.exe IAT: d3d9!Direct3DCreate9 / Direct3DCreate9Ex
//   - IDirect3D9::CreateDevice  (vtable swap on the COM object)
//   - IDirect3DDevice9::Present / Reset (vtable swap)
//   - game window WndProc (subclass)
//
// No code in WALL-E.exe is patched, so SecuROM integrity checks are unaffected.

namespace wmtk_hooks {

// Entry point called on a worker thread from DllMain.
bool install();

// Best-effort cleanup on DLL_PROCESS_DETACH.
void shutdown();

} // namespace wmtk_hooks
