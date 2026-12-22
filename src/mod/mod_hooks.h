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
  // Set once at mod load (parse_entry_return); dispatch checks these
  // instead of re-probing sol types per frame. Index order matches
  // hook_index below
  bool has[5] = {};
};
extern std::vector<ModHookFns> g_mod_hooks; // defined in mod_runtime.cpp

inline int hook_index(const char *name) {
  if (std::strcmp(name, "on_init") == 0)
    return 0;
  if (std::strcmp(name, "on_frame") == 0)
    return 1;
  if (std::strcmp(name, "on_imgui") == 0)
    return 2;
  if (std::strcmp(name, "on_command") == 0)
    return 3;
  if (std::strcmp(name, "on_action") == 0)
    return 4;
  return -1;
}

inline sol::function *hook_for(ModHookFns &h, const char *name) {
  switch (hook_index(name)) {
  case 0:
    return &h.on_init;
  case 1:
    return &h.on_frame;
  case 2:
    return &h.on_imgui;
  case 3:
    return &h.on_command;
  case 4:
    return &h.on_action;
  default:
    return nullptr;
  }
}

inline sol::function *slot_for(ModHookFns &h, int idx) {
  switch (idx) {
  case 0:
    return &h.on_init;
  case 1:
    return &h.on_frame;
  case 2:
    return &h.on_imgui;
  case 3:
    return &h.on_command;
  case 4:
    return &h.on_action;
  default:
    return nullptr;
  }
}

inline bool has_lua_hook(const char *name) {
  const int idx = hook_index(name);
  if (idx < 0)
    return false;
  for (auto &mh : g_mod_hooks)
    if (mh.has[idx])
      return true;
  return false;
}

// Call a Lua hook: every registered mod hook by that name, in load order
template <typename... Args> void call_lua(const char *name, Args &&...args) {
  const int idx = hook_index(name);
  if (idx < 0)
    return;
  for (auto &mh : g_mod_hooks) {
    if (!mh.has[idx])
      continue;
    sol::function *slot = slot_for(mh, idx);
    auto r = (*slot)(args...);
    if (!r.valid()) {
      sol::error err = r;
      SPDLOG_ERROR("wmtk: {} failed: {}", name, err.what());
    }
  }
}
