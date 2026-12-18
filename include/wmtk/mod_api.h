#pragma once

// External per-mod DLL API. A folder mod may list native DLLs in
// _META.lua dlls = { "coop.dll" }; each DLL is loaded before init.lua.
// Native side is a stripped-down mirror of the Lua API: no hook
// registration, exports, or mod return values - those stay Lua side.

#include <stddef.h>
#include <stdint.h>

#include "mixin_api.h"

#ifdef __cplusplus
extern "C" {
#endif

// ImGui widget subset callable from native mods (main thread / on_imgui only)
typedef struct WmtkImGuiApi {
  int (*begin)(const char *name, int *open);
  void (*end)(void);
  void (*text)(const char *text);
  int (*button)(const char *label, double w, double h);
  int (*checkbox)(const char *label, int *value);
  int (*slider_int)(const char *label, int *value, int min, int max);
  int (*slider_float)(const char *label, float *value, float min, float max);
  int (*input_text)(const char *label, char *buf, size_t bufsize);
  int (*collapsing_header)(const char *label);
  int (*tree_node)(const char *label);
  void (*tree_pop)(void);
  void (*separator)(void);
  void (*same_line)(void);
  void (*new_line)(void);
  void (*spacing)(void);
  int (*is_key_down)(int key);
  int (*overlay_open)(void);
} WmtkImGuiApi;

typedef struct WmtkApi {
  uint32_t version; // WMTK_MOD_ABI_VERSION expected by this core build
  uint32_t size;    // sizeof(WmtkApi) as filled by core
  int (*register_c)(const char *name, WmtkHookHandler fn);
  uintptr_t (*resolve_va)(const char *name);
  uintptr_t (*resolve_global)(const char *name);
  // Zero-initialized named state block (stable for process lifetime)
  void *(*state_block)(const char *name, size_t size);
  // Zero-initialized writable allocation (process lifetime)
  void *(*alloc)(size_t size);
  int (*mem_read)(uintptr_t addr, void *out, size_t size);
  int (*mem_write)(uintptr_t addr, const void *data, size_t size);
  void (*log_msg)(int level, const char *msg); // level: spdlog::level values

  // Mod-scoped paths (valid for the DLL currently loading)
  const char *(*mod_name)(void);
  const char *(*mod_dir)(void);
  const char *(*data_dir)(void); // creates dir if needed
  const char *(*conf_path)(void);

  // Engine / gameplay helpers
  uintptr_t (*addr)(const char *name);
  double (*exe_base)(void);
  int (*exec)(const char *cmd);
  int (*exec_tsc)(const char *cmd);
  int (*exec_console)(const char *cmd);
  int (*teleport)(double x, double y, double z, int slot, int set_spawn);
  int (*get_position)(int slot, double *x, double *y, double *z);
  int (*player_count)(void);
  int (*engine_ready)(void);
  int (*close_menu_dialogs)(void);
  int (*menu_dialog_count)(void);

  int (*read_u32)(uintptr_t addr, uint32_t *out);
  int (*read_f32)(uintptr_t addr, float *out);
  int (*write_u32)(uintptr_t addr, uint32_t value);
  int (*write_f32)(uintptr_t addr, float value);

  const WmtkImGuiApi *imgui;
} WmtkApi;

// Exported by each native mod DLL; core calls it right after LoadLibrary
typedef void (*WmtkDllRegisterFn)(const WmtkApi *api);

#ifdef __cplusplus
} // extern "C"
#endif
