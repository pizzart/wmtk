#pragma once

#include <sol/sol.hpp>

// Shared Lua state (LuaJIT via sol2). theLua() returns the singleton state
// used by bindings, mod loading and the console.
sol::state &theLua();

// Idempotent: open Lua libraries and register the core API tables
namespace lua_state {
void init();
} // namespace lua_state
