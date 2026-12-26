#pragma once

#include <cstring>
#include <string>
#include <utility>
#include <vector>

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include "api/lua/lua_state.h"
#include "ui/ui.h"

// Per-mod hook functions collected from each mod's returned
// { _wmtk = { hooks = { ... } } } table: every mod gets its own entry so
// multiple mods can each define on_init/on_frame/on_imgui/on_command/on_action
enum class HookId : int {
  Init = 0,
  Frame,
  ImGui,
  Command,
  Action,
  Count // sentinel: also hook_id_from_name's unknown result
};

inline constexpr size_t hook_index(HookId id) {
  return static_cast<size_t>(id);
}

inline const char *hook_name(HookId id) {
  switch (id) {
  case HookId::Init:
    return "on_init";
  case HookId::Frame:
    return "on_frame";
  case HookId::ImGui:
    return "on_imgui";
  case HookId::Command:
    return "on_command";
  case HookId::Action:
    return "on_action";
  default:
    return "?";
  }
}

// Lua _wmtk.hooks key -> HookId (HookId::Count when unknown)
inline HookId hook_id_from_name(const char *name) {
  if (std::strcmp(name, "on_init") == 0)
    return HookId::Init;
  if (std::strcmp(name, "on_frame") == 0)
    return HookId::Frame;
  if (std::strcmp(name, "on_imgui") == 0)
    return HookId::ImGui;
  if (std::strcmp(name, "on_command") == 0)
    return HookId::Command;
  if (std::strcmp(name, "on_action") == 0)
    return HookId::Action;
  return HookId::Count;
}

struct ModHookFns {
  std::string name;          // owning mod (View > Mods menu)
  bool imgui_enabled = true; // View > Mods toggle: gates on_imgui dispatch
  sol::function on_init;
  sol::function on_frame;
  sol::function on_imgui;
  sol::function on_command;
  sol::function on_action;
  // Set once at mod load (parse_entry_return); dispatch checks these
  // instead of re-probing sol types per frame, indexed by HookId
  bool has[hook_index(HookId::Count)] = {};
};
extern std::vector<ModHookFns> g_mod_hooks; // defined in mod_runtime.cpp

inline sol::function *slot_for(ModHookFns &h, HookId id) {
  switch (id) {
  case HookId::Init:
    return &h.on_init;
  case HookId::Frame:
    return &h.on_frame;
  case HookId::ImGui:
    return &h.on_imgui;
  case HookId::Command:
    return &h.on_command;
  case HookId::Action:
    return &h.on_action;
  default:
    return nullptr;
  }
}

// on_imgui dispatch gate: wmtk overlay itself must be visible
inline bool imgui_hook_visible(const ModHookFns &mh) {
  return g_show_overlay && mh.imgui_enabled;
}

inline bool has_lua_hook(HookId id) {
  if (id == HookId::Count)
    return false;
  for (auto &mh : g_mod_hooks) {
    if (id == HookId::ImGui && !imgui_hook_visible(mh))
      continue;
    if (mh.has[hook_index(id)])
      return true;
  }
  return false;
}

inline void push_hook_args(lua_State *) {}

template <typename T, typename... Rest>
inline void push_hook_args(lua_State *L, T &&v, Rest &&...rest) {
  sol::stack::push(L, std::forward<T>(v));
  push_hook_args(L, std::forward<Rest>(rest)...);
}

// Call a Lua hook: every registered mod hook by id, in load order.
// ImGui hooks only fire while the overlay is shown and the mod is
// enabled (View > Mods toggle) — see imgui_hook_visible. Raw lua_pcall
// with a traceback message handler so hook errors carry the full Lua
// stack (mod file:line chain), not just the error location.
template <typename... Args> void call_lua(HookId id, Args &&...args) {
  if (id == HookId::Count)
    return;
  if (id == HookId::ImGui && !g_show_overlay)
    return;
  lua_State *L = theLua().lua_state();
  for (auto &mh : g_mod_hooks) {
    if (!mh.has[hook_index(id)])
      continue;
    if (id == HookId::ImGui && !mh.imgui_enabled)
      continue; // mod toggled off in View > Mods (overlay checked above)
    sol::function *slot = slot_for(mh, id);
    const int base = lua_gettop(L);
    try {
      lua_pushcfunction(L, &lua_state::traceback_msgh);
      const int msgh = lua_gettop(L);
      slot->push();
      push_hook_args(L, args...);
      const int nargs = static_cast<int>(sizeof...(Args));
      if (lua_pcall(L, nargs, 0, msgh) != 0) {
        const char *err = lua_tostring(L, -1);
        SPDLOG_ERROR("wmtk: mod '{}' hook {} failed:\n{}", mh.name,
                     hook_name(id), err != nullptr ? err : "(lua error)");
      }
    } catch (const std::exception &e) {
      SPDLOG_ERROR("wmtk: mod '{}' hook {} failed: {}\n  lua stack:\n{}",
                   mh.name, hook_name(id), e.what(),
                   lua_state::stack_str(L, 16, 0));
    } catch (...) {
      SPDLOG_ERROR("wmtk: mod '{}' hook {} failed (unknown exception)", mh.name,
                   hook_name(id));
    }
    lua_settop(L, base);
  }
}
