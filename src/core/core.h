#pragma once

#include <windows.h>

#include <string>

// Core subsystem: engine state/globals, hook initialization thread, and
// frame/WndProc entry points driven by the low-level hooks
namespace wmtk_core {

// Idempotent: initialize engine globals/functions and the Lua state
void init();

// Our DLL directory (mods/ lives next to it); set by the init thread
void set_module_dir(const wchar_t *dir);
const std::wstring &module_dir();

} // namespace wmtk_core

// Entry points called from the hooks layer
void wmtk_frame(); // every IDirect3DDevice9::Present, before the real Present
bool wmtk_handle_wndproc(HWND hWnd, UINT msg, WPARAM wParam,
                         LPARAM lParam); // true = consumed
