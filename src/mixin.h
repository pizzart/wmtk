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

namespace mixin {

// Shared p2panel state block offsets (state_block("p2panel", 64), Lua+C++)
inline constexpr int kPanelWant = 0;
inline constexpr int kPanelSaved = 1;
inline constexpr int kPanelActive = 2;
inline constexpr int kPanelSavedOff = 3;
// follow-offset trio: three u32 at +4,+8,+12

// Register a named C handler for mixin.inject_c (false on duplicate/empty)
bool register_c(const char *name, WmtkHookHandler fn);

// Named zero-initialized state block, stable pointer for process lifetime
void *state_block(const char *name, size_t size);

// Zero-initialized writable allocation, process lifetime (never freed)
void *alloc_mem(size_t size);

// Registers mixin.* and wmtk.call*/state_block/panel_* Lua bindings
void register_all(sol::state &lua);

} // namespace mixin

// Patch handlers living beside their Lua in mods/ (compiled into core DLL)
namespace patches_mixin {
void register_handlers();
} // namespace patches_mixin
