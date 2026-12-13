#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <cstdlib>

// Shared helpers for the hook translation units in this directory
// (iat_hook/iat_hook_ordinal defined in hooks.cpp, vtable_clone inline)

// Replace an IAT entry in `module` (named or ordinal import).
// Returns the original function pointer via orig_out
bool iat_hook(HMODULE module, const char *dll_name, const char *func_name,
              void *new_fn, void **orig_out);
bool iat_hook_ordinal(HMODULE module, const char *dll_name, WORD ordinal,
                      void *new_fn, void **orig_out);

// Copy a COM object's vtable and replace selected slots (d3d9.cpp /
// dinput8.cpp): `object` is the COM interface pointer; we patch its
// vptr in place
template <size_t N> void **vtable_clone(void *object) {
  void **vtbl = *reinterpret_cast<void ***>(object);
  void **copy = static_cast<void **>(malloc(N * sizeof(void *)));
  std::copy_n(vtbl, N, copy);
  *reinterpret_cast<void ***>(object) = copy;
  return copy;
}

extern bool g_show_overlay; // console.cpp; consume gate needs visibility

// Subclass the game window (hooks.cpp); called from the D3D9 device hook
void wmtk_ensure_input_hook();

// Per-DLL IAT hook installers (called from init_thread in hooks.cpp)
void install_d3d_hooks(HMODULE exe);
void install_di_hooks(HMODULE exe);

// Restore original Present/Reset vtable entries (d3d9.cpp; shutdown path)
void wmtk_d3d_restore_vtable();
