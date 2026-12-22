#pragma once

#include <cstdint>

// Action state-change hook: calls registered callbacks after ActionRecord
// update when held state changes (press/release edge)
namespace action_api {

// Install the post-update hook on InputPlatForm_Z::UpdateInput (idempotent)
bool install();

// Native callback registration (called on main thread on action edges)
// Returns callback id (>0) or 0 on failure
int add_callback(void (*fn)(int slot, int action, int held, float value));
bool remove_callback(int id);

// Recompute cached Lua on_action listener flag (called after mod load
// registers hooks); native listener state tracked in add/remove
void refresh_lua_listener();

} // namespace action_api
