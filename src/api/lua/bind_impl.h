#pragma once

#include <sol/sol.hpp>

#include <string>

// Lua-specific glue implementations behind the wmtk.* bindings registered in
// bind.cpp. Common C++ implementations live in api/common/.
namespace wmtk_bind {

sol::table debug_player_impl(sol::this_state ts, int slot0);
sol::object load_snip_impl(sol::this_state ts, const std::string &name);
sol::table scan_pattern_impl(sol::state_view lua, double x, double y, double z,
                             double tol, const char *kind);
sol::object defer_impl(sol::this_state ts, const sol::object &fn);
double field_ptr_impl(const sol::object &ptr, const sol::object &field,
                      const sol::object &extra);
double field_get_impl(const sol::object &ptr, const sol::object &field,
                      const sol::object &extra);

} // namespace wmtk_bind
