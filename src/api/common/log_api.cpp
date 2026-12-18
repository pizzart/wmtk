// log_api.cpp - wmtk.log Lua bindings and Lua caller-tag formatting

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <cstring>
#include <map>
#include <mutex>
#include <string>

#include "api/common/log_api.h"

using std::string;

namespace {

string lua_stack_args_to_string(lua_State *L, int first) {
  string message;
  int n = lua_gettop(L);
  for (int i = first; i <= n; ++i) {
    if (i > first)
      message += '\t';
    // luaL_tolstring: tostring() semantics, respects __tostring metamethod
    size_t len = 0;
    const char *s = luaL_tolstring(L, i, &len);
    message.append(s, len);
    lua_pop(L, 1);
  }
  return message;
}

// --- Lua caller tag for log lines: [modname:line] instead of the empty [:]
// First Lua frame's source: "@<path>" (mod/snip file) -> basename stem,
// "=name" chunk -> name, anonymous chunk (console line) -> "console",
// no Lua frame (called from C) -> "lua" with line 0. Line = that frame's
// currentline (the log call site). Tags are interned and never freed:
// spdlog ringbuffer entries keep the source pointer until evicted
const char *intern_log_tag(const string &tag) {
  static std::map<string, string> pool;
  static std::mutex pool_mutex;
  std::lock_guard<std::mutex> lock(pool_mutex);
  return pool.try_emplace(tag, tag).first->second.c_str();
}

string lua_caller_tag(lua_State *L, int &line) {
  line = 0;
  lua_Debug ar;
  for (int level = 1; lua_getstack(L, level, &ar) != 0; ++level) {
    if (lua_getinfo(L, "Sl", &ar) == 0)
      continue;
    if (ar.what != nullptr && strcmp(ar.what, "C") == 0)
      continue;
    const char *src = ar.source;
    if (src == nullptr || src[0] == '\0')
      continue;
    const int call_line = ar.currentline > 0 ? ar.currentline : 0;
    if (src[0] != '@' && src[0] != '=') {
      line = call_line;
      return "console"; // anonymous chunk: source is the code text itself
    }
    string name(src + 1);
    // folder mods log under their mod name: .../mods/<mod>/file.lua
    // flat mods: .../mods/<mod>.lua
    string lower = name;
    for (auto &c : lower)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    std::string::size_type modpos = lower.rfind("\\mods\\");
    std::string::size_type modlen = 6;
    if (modpos == std::string::npos) {
      modpos = lower.rfind("/mods/");
    }
    if (modpos != std::string::npos) {
      string rest = name.substr(modpos + modlen);
      const std::string::size_type sep = rest.find_first_of("\\/");
      if (sep != std::string::npos) {
        name = rest.substr(0, sep);
      } else {
        name = rest;
        if (name.size() > 4 && name.compare(name.size() - 4, 4, ".lua") == 0)
          name.resize(name.size() - 4);
      }
    } else {
      const std::string::size_type slash = name.find_last_of("\\/");
      if (slash != std::string::npos)
        name = name.substr(slash + 1);
      if (name.size() > 4 && name.compare(name.size() - 4, 4, ".lua") == 0)
        name.resize(name.size() - 4);
    }
    if (!name.empty()) {
      line = call_line;
      return name;
    }
  }
  return "lua";
}

int lua_log_impl(lua_State *L, spdlog::level::level_enum level, int first) {
  int tag_line = 0;
  const string tag = lua_caller_tag(L, tag_line);
  string message;
  bool formatted = false;
  // string.format semantics: first arg is the format string, rest substitute
  const int top = lua_gettop(L);
  lua_getglobal(L, "string");
  lua_getfield(L, -1, "format");
  lua_remove(L, -2);
  if (lua_isfunction(L, -1) && top >= first) {
    const int nargs = top - first + 1;
    for (int i = first; i <= top; i++) {
      // strings/numbers pass through raw (numbers stay numeric for
      // %d/%f/%x); any other type is tostring()ed before formatting
      if (lua_isstring(L, i) || lua_isnumber(L, i))
        lua_pushvalue(L, i);
      else
        luaL_tolstring(L, i, nullptr);
    }
    if (lua_pcall(L, nargs, 1, 0) == 0) {
      size_t len = 0;
      if (const char *s = lua_tolstring(L, -1, &len)) {
        message.assign(s, len);
        formatted = true;
      }
    }
    lua_pop(L, 1); // result or error message
  } else {
    lua_pop(L, 1);
  }
  if (!formatted)
    message = lua_stack_args_to_string(L, first);
  spdlog::log(spdlog::source_loc{intern_log_tag(tag), tag_line, ""}, level,
              "{}", message);
  return 0;
}

int lua_log_trace(lua_State *L) {
  return lua_log_impl(L, spdlog::level::trace, 1);
}
int lua_log_debug(lua_State *L) {
  return lua_log_impl(L, spdlog::level::debug, 1);
}
int lua_log_info(lua_State *L) {
  return lua_log_impl(L, spdlog::level::info, 1);
}
int lua_log_warn(lua_State *L) {
  return lua_log_impl(L, spdlog::level::warn, 1);
}
int lua_log_error(lua_State *L) {
  return lua_log_impl(L, spdlog::level::err, 1);
}
int lua_log_critical(lua_State *L) {
  return lua_log_impl(L, spdlog::level::critical, 1);
}
int lua_log_any(lua_State *L) {
  int l = static_cast<int>(lua_tointeger(L, 1));
  if (l < 0 || l > 5)
    l = 2; // clamp to valid spdlog levels, default info
  return lua_log_impl(L, static_cast<spdlog::level::level_enum>(l), 2);
}

} // namespace

namespace log_api {

void register_all(sol::state &lua) {
  lua["wmtk"] = lua.create_table_with(
      "log", lua.create_table_with(
                 "level",
                 lua.create_table_with(
                     "trace", spdlog::level::trace, "debug",
                     spdlog::level::debug, "info", spdlog::level::info, "warn",
                     spdlog::level::warn, "err", spdlog::level::err, "critical",
                     spdlog::level::critical, "off", spdlog::level::off),
                 "trace", lua_log_trace, "debug", lua_log_debug, "info",
                 lua_log_info, "warn", lua_log_warn, "error", lua_log_error,
                 "critical", lua_log_critical, "log", lua_log_any));
}

} // namespace log_api
