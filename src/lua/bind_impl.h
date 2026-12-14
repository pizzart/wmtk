#pragma once

#include <sol/sol.hpp>

#include <cstdint>
#include <string>
#include <tuple>

// Implementations behind the wmtk.* bindings registered in bind.cpp
// bind.cpp contains only the Lua registration (thin lambdas over these)
// everything else lives here
namespace wmtk_bind {

uintptr_t named_addr(const char *name);
int clear_dialog_agents();
std::string current_world_impl();
bool world_is_active();
int player_count_impl();
int teleport_impl(double x, double y, double z, sol::optional<int> slot,
                  sol::optional<bool> set_spawn);
sol::optional<std::tuple<double, double, double>>
get_position_impl(sol::optional<int> slot);
sol::table debug_player_impl(sol::this_state ts, int slot0);
std::string snippet_dir_impl();
sol::optional<std::string> write_snippet_impl(const std::string &name,
                                              const std::string &text);
sol::object read_snippet_impl(sol::this_state ts, const std::string &name);
sol::table scan_pattern_impl(sol::state_view lua, double x, double y, double z,
                             double tol, const char *kind);
sol::object defer_impl(sol::this_state ts, const sol::object &fn);

} // namespace wmtk_bind
