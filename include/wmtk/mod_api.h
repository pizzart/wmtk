#pragma once

// External per-mod DLL registration API (option B: mods/<name>.dll loaded
// beside its .lua). In-repo handlers compiled into the core DLL use
// src/mixin.h instead; both paths land in the same handler registry

#include <stddef.h>
#include <stdint.h>

#include "mixin_api.h"

#ifdef __cplusplus
extern "C" {
#endif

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
} WmtkApi;

// Exported by each external mod DLL; core calls it right after LoadLibrary
typedef void (*WmtkModRegisterFn)(const WmtkApi *api);

#ifdef __cplusplus
} // extern "C"
#endif
