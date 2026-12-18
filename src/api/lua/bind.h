#pragma once

#include <sol/sol.hpp>

// Registers the thin `wmtk.*` Lua API. Primitives only - all multiplayer /
// gameplay logic lives in mods/*.lua
namespace wmtk_bind {

void register_all(sol::state &lua);

// Resumes wmtk.defer coroutines that are due this frame. Called from
// wmtk_frame once per frame, on the main thread
void tick_deferred(sol::state &lua);

} // namespace wmtk_bind
