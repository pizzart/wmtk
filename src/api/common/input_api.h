#pragma once

#include <sol/sol.hpp>

#include <cstdint>
#include <string>
#include <tuple>

// Input hook: action-record update hooks and wmtk.input Lua API
namespace input_api {

// Install the action-record head hook (idempotent)
bool install();

// Head action-record raw value control
bool set_block(int slot, bool on);
bool set_override(int slot, int action, float value);
bool clear_override(int slot, int action);
void clear_all();
std::tuple<bool, float> get_override(int slot, int action);

// Action name -> engine action id (-1 unknown)
int action_id(const std::string &name);

// Register wmtk.input Lua table
void register_all(sol::state &lua);

} // namespace input_api
