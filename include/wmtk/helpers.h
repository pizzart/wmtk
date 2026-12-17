#pragma once

// Convenience forwards over WmtkApi for external mods (store the api
// pointer passed to wmtk_mod_register in a module-global)

#include <stddef.h>
#include <stdint.h>

#include "mod_api.h"

#ifdef __cplusplus
extern "C" {
#endif

static inline int wmtk_register_handler(const WmtkApi *api, const char *name,
                                        WmtkHookHandler fn) {
  return (api != nullptr && api->register_c != nullptr)
             ? api->register_c(name, fn)
             : 0;
}

static inline uintptr_t wmtk_api_resolve(const WmtkApi *api, const char *name) {
  return (api != nullptr && api->resolve_va != nullptr) ? api->resolve_va(name)
                                                        : 0;
}

static inline void *wmtk_api_state(const WmtkApi *api, const char *name,
                                   size_t size) {
  return (api != nullptr && api->state_block != nullptr)
             ? api->state_block(name, size)
             : nullptr;
}

#ifdef __cplusplus
} // extern "C"
#endif
