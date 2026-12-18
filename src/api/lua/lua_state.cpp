// lua_state.cpp - shared sol2/LuaJIT state creation and API registration

#include "api/lua/lua_state.h"

#include <sol/sol.hpp>

#include "api/common/log_api.h"
#include "api/lua/bind.h"
#include "trace/trace.h"

sol::state &theLua() {
  static sol::state lua;
  return lua;
}

namespace lua_state {

void init() {
  static bool done = false;
  if (done)
    return;
  done = true;

  sol::state &lua = theLua();
  lua.open_libraries(sol::lib::base, sol::lib::package, sol::lib::coroutine,
                     sol::lib::string, sol::lib::os, sol::lib::math,
                     sol::lib::table, sol::lib::debug, sol::lib::bit32,
                     sol::lib::io, sol::lib::ffi, sol::lib::jit,
                     sol::lib::utf8);

  log_api::register_all(lua);

  // Thin primitives (exec/mem/addr/...) - see bind.cpp
  wmtk_bind::register_all(lua);
  trace::register_all(lua);

  lua["print"] = lua["wmtk"]["log"]["info"];
}

} // namespace lua_state
