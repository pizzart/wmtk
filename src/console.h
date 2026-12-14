#pragma once

#include <cstring>
#include <string>
#include <vector>

#include <sol/sol.hpp>

// Lua state (defined in wmtk.cpp)
sol::state &theLua();

// Per-mod hook functions harvested at mod load (wmtk.cpp): every mod
// that assigns wmtk.hooks.<name> (or wmtk.<name>) during its load gets
// its own entry, so multiple mods can each define on_init/on_frame/
// on_imgui/on_command without overwriting each other
struct ModHookFns {
  sol::function on_init;
  sol::function on_frame;
  sol::function on_imgui;
  sol::function on_command;
};
extern std::vector<ModHookFns> g_mod_hooks; // defined in wmtk.cpp

inline sol::function *hook_for(ModHookFns &h, const char *name) {
  if (std::strcmp(name, "on_init") == 0)
    return &h.on_init;
  if (std::strcmp(name, "on_frame") == 0)
    return &h.on_frame;
  if (std::strcmp(name, "on_imgui") == 0)
    return &h.on_imgui;
  if (std::strcmp(name, "on_command") == 0)
    return &h.on_command;
  return nullptr;
}

// True if both objects are the same Lua function (defined in wmtk.cpp)
bool hook_fn_equal(const sol::object &a, const sol::object &b);

// Snapshot the current wmtk.hooks.* functions into the registry if a mod
// load changed them (called by the mod loader after each mod)
void harvest_mod_hooks();

// Call a Lua hook: every registered mod hook by that name, in load
// order, plus the current wmtk.hooks/wmtk function if it is not one of
// the registered ones (e.g. defined later via the console)
template <typename... Args> void call_lua(const char *name, Args &&...args) {
  sol::state &lua = theLua();
  bool called_current = false;
  for (auto &mh : g_mod_hooks) {
    sol::function *slot = hook_for(mh, name);
    if (slot != nullptr && slot->is<sol::function>()) {
      sol::protected_function pf = *slot;
      auto r = pf(args...);
      if (!r.valid()) {
        sol::error err = r;
        SPDLOG_ERROR("wmtk: {} failed: {}", name, err.what());
      }
    }
  }
  sol::object fn = lua["wmtk"]["hooks"][name];
  if (!fn.is<sol::function>())
    fn = lua["wmtk"][name];
  if (!fn.is<sol::function>())
    return;
  for (auto &mh : g_mod_hooks) {
    sol::function *slot = hook_for(mh, name);
    if (slot != nullptr && slot->is<sol::function>() &&
        hook_fn_equal(fn, *slot)) {
      called_current = true;
      break;
    }
  }
  if (called_current)
    return;
  sol::protected_function pf = fn;
  auto r = pf(args...);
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
