#pragma once

#include <sol/sol.hpp>

// Named-address lookup tables: wmtk.fns (functions) and wmtk.vars
// (globals and locals)
namespace names_api {

// Register wmtk.fns and wmtk.vars Lua tables
void register_all(sol::state &lua);

} // namespace names_api
