#pragma once

#include <string>

#include <sol/sol.hpp>

// Shared Lua state (LuaJIT via sol2). theLua() returns the singleton state
// used by bindings, mod loading and the console.
sol::state &theLua();

// Idempotent: open Lua libraries and register the core API tables
namespace lua_state {
void init();

// Lua thread recorded at init. Lua API may only be touched there.
unsigned long lua_thread_id();
bool on_lua_thread();

// pcall message handler: error object -> "msg\nstack traceback:..."
// (luaL_traceback, handler frame skipped). Use as msgh index in lua_pcall.
int traceback_msgh(lua_State *L);

// luaL_traceback wrapper preserving the stack top. level as in
// luaL_traceback (1 = skip calling C function).
std::string traceback_str(lua_State *L, int level = 1);

// Manual stack walk via lua_getstack/lua_getinfo("nSl"): one line per
// frame "#NN source:line in function 'name' [C]". start_level 0 is the
// innermost (current C) frame.
std::string stack_str(lua_State *L, int max_frames = 32, int start_level = 0);

// Snapshot of the current Lua stack (label + stack_str) for crash dumps,
// updated at wmtk.call entry. Main-thread writes; crash read via try-lock.
void note_context(const char *label);
std::string last_context();

// Best-effort Lua stack for the crash handler: live walk when the fault
// is on the Lua thread (stack still intact inside a C-called native fn),
// else the last note_context snapshot, else a placeholder. Recursion
// guarded.
std::string crash_stack_str();
} // namespace lua_state
