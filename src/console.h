#pragma once

#include <string>

#include <sol/sol.hpp>

// Lua state (defined in wmtk.cpp)
sol::state &theLua();

// Call a Lua hook on the wmtk.hooks table if it exists. Falls back to the
// top-level wmtk.* name for mods written before the hooks table existed
template <typename... Args> void call_lua(const char *name, Args &&...args) {
  sol::state &lua = theLua();
  sol::object fn = lua["wmtk"]["hooks"][name];
  if (!fn.is<sol::function>())
    fn = lua["wmtk"][name];
  if (!fn.is<sol::function>())
    return;
  sol::protected_function pf = fn;
  auto r = pf(std::forward<Args>(args)...);
  if (!r.valid()) {
    sol::error err = r;
    SPDLOG_ERROR("wmtk: {} failed: {}", name, err.what());
  }
}

// Console overlay state (defined in console.cpp)
extern bool g_show_overlay;
extern bool g_log_tsc_commands;

// ImGui init/frame entry points (console.cpp, called from wmtk.cpp frame glue)
void wmtk_imgui_init();
void wmtk_imgui_frame(bool scripts_loaded);
bool wmtk_imgui_is_ready();
bool wmtk_imgui_device_ready();
void wmtk_imgui_update_device_state();
void wmtk_imgui_update_cursor_policy();
