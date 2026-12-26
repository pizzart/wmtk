// lua_state.cpp - shared sol2/LuaJIT state creation and API registration

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "api/lua/lua_state.h"

#include <sol/sol.hpp>

#include <atomic>
#include <cstring>
#include <mutex>

#include "api/common/log_api.h"
#include "api/lua/bind.h"
#include "trace/trace.h"

sol::state &theLua() {
  static sol::state lua;
  return lua;
}

namespace lua_state {
namespace {

unsigned long g_lua_thread = 0;
std::atomic<unsigned long> g_context_thread{0};
std::mutex g_context_mutex;
std::string g_last_context;

std::string frame_line(lua_State *L, lua_Debug &ar, int idx) {
  std::string out = "  #";
  out += std::to_string(idx);
  out += ' ';
  if (ar.source != nullptr && ar.source[0] == '@')
    out += ar.source + 1;
  else if (ar.source != nullptr)
    out += ar.source;
  else
    out += "<unknown>";
  if (ar.currentline > 0) {
    out += ':';
    out += std::to_string(ar.currentline);
  }
  if (ar.what != nullptr && std::strcmp(ar.what, "C") == 0)
    out += " [C]";
  if (ar.name != nullptr && ar.name[0] != '\0') {
    out += " in function '";
    out += ar.name;
    out += '\'';
  } else if (ar.what != nullptr && std::strcmp(ar.what, "main") == 0) {
    out += " in main chunk";
  } else if (ar.what != nullptr && std::strcmp(ar.what, "tail") == 0) {
    out += " in tail call";
  }
  (void)L;
  return out;
}

} // namespace

unsigned long lua_thread_id() { return g_lua_thread; }

bool on_lua_thread() {
  return g_lua_thread != 0 &&
         static_cast<unsigned long>(GetCurrentThreadId()) == g_lua_thread;
}

int traceback_msgh(lua_State *L) {
  const char *msg = lua_tostring(L, 1);
  if (msg == nullptr) {
    size_t len = 0;
    msg = luaL_tolstring(L, 1, &len);
    luaL_traceback(L, L, msg, 1);
    lua_pop(L, 1);
    return 1;
  }
  luaL_traceback(L, L, msg, 1);
  return 1;
}

std::string traceback_str(lua_State *L, int level) {
  if (L == nullptr)
    return "<no lua state>";
  const int top = lua_gettop(L);
  luaL_traceback(L, L, nullptr, level);
  const char *s = lua_tostring(L, -1);
  std::string out = s != nullptr ? s : "<traceback unavailable>";
  lua_settop(L, top);
  return out;
}

std::string stack_str(lua_State *L, int max_frames, int start_level) {
  if (L == nullptr)
    return "<no lua state>";
  std::string out;
  lua_Debug ar;
  int idx = 0;
  for (int level = start_level;
       level < start_level + max_frames && lua_getstack(L, level, &ar) != 0;
       ++level, ++idx) {
    if (lua_getinfo(L, "nSl", &ar) == 0)
      continue;
    if (!out.empty())
      out += '\n';
    out += frame_line(L, ar, idx);
  }
  if (out.empty())
    out = "<no lua frames>";
  return out;
}

void note_context(const char *label) {
  lua_State *L = theLua().lua_state();
  if (L == nullptr)
    return;
  std::string snap = label != nullptr ? label : "?";
  snap += ":\n";
  snap += stack_str(L, 16, 1);
  {
    std::lock_guard<std::mutex> lock(g_context_mutex);
    g_last_context = std::move(snap);
  }
  g_context_thread.store(static_cast<unsigned long>(GetCurrentThreadId()),
                         std::memory_order_release);
}

std::string last_context() {
  std::unique_lock<std::mutex> lock(g_context_mutex, std::try_to_lock);
  if (!lock.owns_lock())
    return "<context snapshot locked>";
  return g_last_context.empty() ? "<none recorded>" : g_last_context;
}

std::string crash_stack_str() {
  static volatile LONG busy = 0;
  if (InterlockedCompareExchange(&busy, 1, 0) != 0)
    return "<lua stack walk recursive>";
  std::string out;
  const unsigned long cur = static_cast<unsigned long>(GetCurrentThreadId());
  const unsigned long ctx_tid =
      g_context_thread.load(std::memory_order_acquire);
  if (on_lua_thread() || (ctx_tid != 0 && cur == ctx_tid)) {
    lua_State *L = theLua().lua_state();
    out = L != nullptr ? stack_str(L, 32, 0) : "<no lua state (live walk)>";
  } else {
    out = "<not lua call thread (cur=" + std::to_string(cur) +
          " ctx=" + std::to_string(ctx_tid) + "); last wmtk.call context:>\n" +
          last_context();
  }
  InterlockedExchange(&busy, 0);
  return out;
}

void init() {
  static bool done = false;
  if (done)
    return;
  done = true;
  g_lua_thread = static_cast<unsigned long>(GetCurrentThreadId());

  sol::state &lua = theLua();
  lua.open_libraries(sol::lib::base, sol::lib::package, sol::lib::coroutine,
                     sol::lib::string, sol::lib::os, sol::lib::math,
                     sol::lib::table, sol::lib::debug, sol::lib::bit32,
                     sol::lib::io, sol::lib::ffi, sol::lib::jit,
                     sol::lib::utf8);

  log_api::register_all(lua);

  // Thin primitives (exec/mem/addr/...) - see bind.cpp
  wmtk_bind::register_all(lua);
  trace::register_all(lua);

  lua["print"] = lua["wmtk"]["log"]["info"];
}

} // namespace lua_state
