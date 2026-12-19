#pragma once

#include <cstring>
#include <vector>

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

// Per-mod hook functions collected from each mod's returned
// { _wmtk = { hooks = { ... } } } table: every mod gets its own entry so
// multiple mods can each define on_init/on_frame/on_imgui/on_command/on_action
struct ModHookFns {
  sol::function on_init;
  sol::function on_frame;
  sol::function on_imgui;
  sol::function on_command;
  sol::function on_action;
};
extern std::vector<ModHookFns> g_mod_hooks; // defined in mod_runtime.cpp

inline sol::function *hook_for(ModHookFns &h, const char *name) {
  if (std::strcmp(name, "on_init") == 0)
    return &h.on_init;
  if (std::strcmp(name, "on_frame") == 0)
    return &h.on_frame;
  if (std::strcmp(name, "on_imgui") == 0)
    return &h.on_imgui;
  if (std::strcmp(name, "on_command") == 0)
    return &h.on_command;
  if (std::strcmp(name, "on_action") == 0)
    return &h.on_action;
  return nullptr;
}

inline bool has_lua_hook(const char *name) {
  for (auto &mh : g_mod_hooks) {
    sol::function *slot = hook_for(mh, name);
    if (slot != nullptr && slot->is<sol::function>())
      return true;
  }
  return false;
}

// Call a Lua hook: every registered mod hook by that name, in load order
template <typename... Args> void call_lua(const char *name, Args &&...args) {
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
}
