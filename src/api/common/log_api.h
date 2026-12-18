#pragma once

#include <sol/sol.hpp>

// Common Lua logging API: wmtk.log.{trace,debug,info,warn,error,critical,log}
// plus wmtk.log.level constants. Registered on the shared Lua state.
namespace log_api {

void register_all(sol::state &lua);

} // namespace log_api
