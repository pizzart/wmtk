#pragma once

// Mixin library (tiers 1-4): boundary hooks, statement sites with named
// locals, semantic anchors (after_call/before_call), raw register specs.
// Lua surface: mixin.inject / mixin.inject_c / mixin.bytes / mixin.alloc,
// wmtk.call (unified convention dispatch), wmtk.state_block (shared blocks)
// C++ surface: register_c handlers (WmtkHookHandler, include/wmtk/mixin_api.h)

#include <sol/sol.hpp>

#include <cstddef>
#include <cstdint>

#include "wmtk/mixin_api.h"
#include "wmtk/mod_api.h"

namespace mixin {

// Register a named C handler for mixin.inject_c (false on duplicate/empty)
bool register_c(const char *name, WmtkHookHandler fn);

// Named zero-initialized state block, stable pointer for process lifetime
void *state_block(const char *name, size_t size);

// Zero-initialized writable allocation, process lifetime (never freed)
void *alloc_mem(size_t size);

// Registers mixin.* and wmtk.call*/state_block/panel_* Lua bindings
void register_all(sol::state &lua);

// Populate the public WmtkApi table for an external mod DLL
void fill_mod_api(WmtkApi *api);

} // namespace mixin
