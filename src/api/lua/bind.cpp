// bind.cpp - Lua registration only: register_all wires wmtk.* to impls in
// bind_impl.cpp / patch_asm.cpp / imgui_bind.cpp. Mods live in mods/<name>/
// and return { _wmtk = { hooks = ... }, <exports...> }.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstring>
#include <thread>
#include <tuple>
#include <utility>

#include "api/common/action_api.h"
#include "api/common/engine_api.h"
#include "api/common/exec_api.h"
#include "api/common/game_api.h"
#include "api/common/input_api.h"
#include "api/common/lua_profiler.h"
#include "api/common/mixin.h"
#include "api/common/names_api.h"
#include "api/common/patch_asm.h"
#include "api/common/snippets.h"
#include "api/lua/bind.h"
#include "api/lua/bind_impl.h"
#include "api/lua/imgui_bind.h"
#include "core/addr.h"
#include "core/mem.h"
#include "hooks/hooks.h"
#include "mod/mod_runtime.h"
#include "ui/profiler/profiler.h"
#include "ui/ui.h"

using std::string;

namespace wmtk_bind {

void register_all(sol::state &lua) {
  // Install the TSC observer now (scripts phase; .text settled). Idempotent
  wmtk_hooks::install_tsc_command_hook();
  input_api::install();
  action_api::install();

  sol::object existing = lua["wmtk"];
  sol::table wmtk;
  if (existing.is<sol::table>())
    wmtk = existing.as<sol::table>();
  else {
    wmtk = lua.create_table();
    lua["wmtk"] = wmtk;
  }

  // Console-facing loaded mod exports, keyed by mod name
  wmtk["mods"] = lua.create_table();

  // Mod-scoped context APIs: installed per mod env; shared table entries are
  // placeholders documenting the API for the console/LSP
  // require exported value from another mod (must be declared in _META.deps)
  wmtk.set_function(
      "require_mod",
      [](sol::this_state, const std::string &name) -> sol::object {
        mod_runtime::warn_no_context("require_mod", name.c_str());
        return sol::nil;
      });
  // require a local Lua file inside the current mod folder (cached)
  wmtk.set_function(
      "require_local",
      [](sol::this_state, const std::string &name) -> sol::object {
        mod_runtime::warn_no_context("require_local", name.c_str());
        return sol::nil;
      });
  // write current mod configuration table to .wmtk/conf/mods/<mod>.lua
  wmtk.set_function(
      "write_conf",
      [](sol::this_state, const sol::table &values) -> sol::object {
        (void)values;
        mod_runtime::warn_no_context("write_conf");
        return sol::nil;
      });
  // load current mod configuration merged over optional defaults table
  wmtk.set_function(
      "load_conf",
      [](sol::this_state ts,
         const sol::optional<sol::table> &defaults) -> sol::table {
        (void)defaults;
        mod_runtime::warn_no_context("load_conf");
        return sol::state_view(ts).create_table();
      });
  // current mod private data directory (.wmtk/data/<mod>/), created on demand
  wmtk.set_function("data_dir", []() -> sol::optional<std::string> {
    mod_runtime::warn_no_context("data_dir");
    return sol::nullopt;
  });

  // executes a gameplay tsc command (Console_Z::InterpCommand)
  wmtk.set_function(
      "exec_tsc", [](const char *cmd) { return exec_api::exec_command(cmd); });
  // executes a command through the appropriate interpreter: console-family
  // commands (kTscConsoleCommands) via PushCommand, everything else via
  // InterpCommand
  wmtk.set_function("exec", [](const char *cmd) {
    return exec_api::exec_dispatch_command(cmd);
  });
  // executes a command through the console interpreter (Console_Z::PushCommand)
  wmtk.set_function("exec_console", [](const char *cmd) {
    return exec_api::exec_console_command(cmd);
  });
  // close all visible menu dialog windows through the engine's normal
  // state transition (safe; never frees dialog objects)
  wmtk.set_function("remove_all_dialogs",
                    []() { return game_api::close_menu_dialogs(); });
  wmtk.set_function("close_menu_dialogs",
                    []() { return game_api::close_menu_dialogs(); });
  // number of drawn menu dialogs (poll after close_menu_dialogs)
  wmtk.set_function("menu_dialog_count",
                    []() { return game_api::menu_dialog_count(); });
  wmtk.set_function("engine_ready", []() { return we::engine_ready(); });
  // Number of active players in the current level (engine
  // ScriptManager_G::GetNbPlayer) NOTE: split_mgr+0x18>>14 is the *world*
  // count, not the player count
  wmtk.set_function("player_count", []() { return game_api::player_count(); });
  // Teleport via native engine function
  // slot: 0-based player index, nil = all. set_spawn: dest becomes the
  // respawn point (default false)
  wmtk.set_function("teleport",
                    [](double x, double y, double z, sol::optional<int> slot,
                       sol::optional<bool> set_spawn) {
                      return game_api::teleport(x, y, z, slot ? *slot : -1,
                                                set_spawn.value_or(false));
                    });
  // Live position of one player as x, y, z (nil when unavailable)
  // slot: 0-based player index (default 0)
  wmtk.set_function("get_position",
                    [](sol::optional<int> slot)
                        -> sol::optional<std::tuple<double, double, double>> {
                      auto pos = game_api::get_position(slot.value_or(0));
                      if (!pos)
                        return sol::nullopt;
                      return std::make_tuple(static_cast<double>(pos->x),
                                             static_cast<double>(pos->y),
                                             static_cast<double>(pos->z));
                    });
  // Debug dump of the player object chain + candidate position fields
  wmtk.set_function("debug_player", [](sol::this_state ts, int slot) {
    return debug_player_impl(ts, slot);
  });
  // Snippet store under <exe dir>/.wmtk/snips: write arbitrary text by name,
  // load it back executing it when valid Lua (else returns the text)
  wmtk.set_function("snip_dir", []() { return snippets::dir(); });
  wmtk.set_function(
      "write_snip",
      [](const string &name, const string &text) -> sol::optional<string> {
        auto path = snippets::write(name, text);
        if (!path)
          return sol::nullopt;
        return *path;
      });
  wmtk.set_function("load_snip", [](sol::this_state ts, const string &name) {
    return load_snip_impl(ts, name);
  });
  // Short aliases for console use
  wmtk.set_function(
      "ws",
      [](const string &name, const string &text) -> sol::optional<string> {
        auto path = snippets::write(name, text);
        if (!path)
          return sol::nullopt;
        return *path;
      });
  wmtk.set_function("ls", [](sol::this_state ts, const string &name) {
    return load_snip_impl(ts, name);
  });
  // Most recent Lua console line (nil before the first one), remembered
  // in memory only. write_last is the sole writer of snip "last":
  // stores that line under an optional name (default "last"), returns
  // path or nil. load_last executes snip "last"
  wmtk.set_function("last_command", []() -> sol::optional<string> {
    auto cmd = snippets::last_command();
    if (!cmd)
      return sol::nullopt;
    return *cmd;
  });
  wmtk.set_function("write_last",
                    [](sol::optional<string> name) -> sol::optional<string> {
                      auto path = snippets::write_last(name ? *name : "last");
                      if (!path)
                        return sol::nullopt;
                      return *path;
                    });
  wmtk.set_function("wl",
                    [](sol::optional<string> name) -> sol::optional<string> {
                      auto path = snippets::write_last(name ? *name : "last");
                      if (!path)
                        return sol::nullopt;
                      return *path;
                    });
  wmtk.set_function("load_last", [](sol::this_state ts) {
    return load_snip_impl(ts, "last");
  });
  wmtk.set_function(
      "ll", [](sol::this_state ts) { return load_snip_impl(ts, "last"); });
  // Overlay visibility: no arg reads, arg sets (returns new state)
  wmtk.set_function("overlay_open", [](sol::optional<bool> on) -> bool {
    if (on.has_value())
      g_show_overlay = on.value();
    return g_show_overlay;
  });
  // Profiler tab of the wmtk window: no arg reads, arg selects the tab
  // (applied on next window draw; returns requested state). Profiling
  // runs while the tab is selected (see profiler.cpp)
  wmtk.set_function("profiler_open", [](sol::optional<bool> on) -> bool {
    if (on.has_value())
      ui::profiler::request_visible(on.value());
    return ui::profiler::g_visible;
  });
  // Latest published Lua profiler snapshot rows (sampling runs while the
  // Profiler window is open; table rows sorted by total samples desc)
  wmtk.set_function("lua_profile_stats", [](sol::this_state ts) {
    sol::state_view lua = ts;
    sol::table out = lua.create_table();
    int i = 1;
    for (const auto &p : lua_profiler::snapshot().rows) {
      sol::table row = lua.create_table();
      row["name"] = p.name;
      row["samples"] = static_cast<double>(p.samples);
      row["samples_per_frame"] = p.samples_per_frame;
      row["ms_per_frame"] = p.ms_per_frame;
      out[i++] = row;
    }
    return out;
  });
  wmtk.set_function("test_log", [](const char *msg) {
    SPDLOG_INFO("TESTLOG: {}", msg ? msg : "(null)");
    return true;
  });
  wmtk.set_function("exe_base", []() { return engine_api::exe_base(); });

  // Engine handle -> object resolution via HandleManager_Z::GetPtr (level()
  // manager) Returns the object pointer or 0. Handles the engine's slow-resolve
  // path, unlike a hand-rolled table walk
  wmtk.set_function("resolve_handle", [](const sol::object &h) {
    we::resolve_exe_module();
    void *lvl = we::level();
    if (lvl == nullptr || we::resolve_handle == nullptr)
      return 0.0;
    uint32_t handle = static_cast<uint32_t>(as_addr(h));
    if (handle == 0)
      return 0.0;
    uint32_t obj = we::resolve_handle(lvl, &handle);
    return to_num(obj);
  });

  // --- named addresses: name string, var/field descriptor table, or
  // raw address (as_addr unwraps tables)
  wmtk.set_function("addr", [](const sol::object &name) -> double {
    if (name.is<string>()) {
      uintptr_t a = engine_api::named_addr(name.as<string>().c_str());
      return a ? to_num(a) : 0.0;
    }
    uintptr_t a = as_addr(name);
    return a ? to_num(a) : 0.0;
  });
  wmtk.set_function("ptr", [](const sol::object &name) -> double {
    uintptr_t a = name.is<string>()
                      ? engine_api::named_addr(name.as<string>().c_str())
                      : as_addr(name);
    if (a == 0)
      return 0.0;
    uintptr_t obj = 0;
    mem_read<uintptr_t>(a, obj);
    return to_num(obj);
  });

  // Named-address tables (names_api.cpp)
  names_api::register_all(lua);

  // Struct field access: field is a wmtk.structs.<Class>.<field> table
  // (also wmtk.vars.* table, "Class.field" / bare field-name string, raw
  // byte offset, or three-arg (class table/string, field name)). Single
  // arg: a var/field descriptor alone. field_ptr returns the field
  // address (0 when invalid); field_get returns the typed value (0 when
  // unreadable/invalid, like wmtk.mem reads)
  wmtk.set_function("field_ptr", [](const sol::object &ptr,
                                    sol::optional<sol::object> field,
                                    sol::optional<sol::object> field_name) {
    return field_ptr_impl(ptr, field ? *field : sol::object(),
                          field_name ? *field_name : sol::object());
  });
  wmtk.set_function("field_get", [](const sol::object &ptr,
                                    sol::optional<sol::object> field,
                                    sol::optional<sol::object> field_name) {
    return field_get_impl(ptr, field ? *field : sol::object(),
                          field_name ? *field_name : sol::object());
  });

  // Convenience: current global object pointers as numbers
  sol::table g = lua.create_table();
  g.set_function("tsc_state", []() { return to_num(we::tsc_state()); });
  g.set_function("g_scriptManager",
                 []() { return to_num(we::game_data()); });
  g.set_function("gData", []() { return to_num(we::level()); });
  g.set_function("renderer", []() { return to_num(we::renderer()); });
  g.set_function("split_mgr", []() { return to_num(we::split_mgr()); });
  g.set_function("fade_mgr", []() { return to_num(we::fade_mgr()); });
  wmtk["g"] = g;

  // --- render objects
  wmtk.set_function("hwnd", []() { return to_num(we::g_hwnd); });
  wmtk.set_function("d3d_device", []() { return to_num(we::g_d3d_device); });

  // --- memory
  auto mem = lua.create_table();

  mem.set_function("read_u8", [](const sol::object &a) {
    uint8_t v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_u16", [](const sol::object &a) {
    uint16_t v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_u32", [](const sol::object &a) {
    uint32_t v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_i32", [](const sol::object &a) {
    int32_t v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_f32", [](const sol::object &a) {
    float v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_f64", [](const sol::object &a) {
    double v = 0;
    return mem_read(as_addr(a), v) ? v : 0.0;
  });
  mem.set_function("read_ptr", [](const sol::object &a) {
    uintptr_t v = 0;
    return mem_read(as_addr(a), v) ? to_num(v) : 0.0;
  });
  mem.set_function("read_str",
                   [](const sol::object &a, sol::optional<int> maxlen) {
                     uintptr_t addr = as_addr(a);
                     int max = maxlen.value_or(256);
                     if (addr == 0 || max <= 0)
                       return string();
                     if (max > 4096)
                       max = 4096;
                     string s;
                     read_cstr(addr, static_cast<size_t>(max), s);
                     return s;
                   });
  mem.set_function("read_bytes", [](const sol::object &a, int n) {
    uintptr_t addr = as_addr(a);
    if (addr == 0 || n <= 0)
      return string();
    if (n > 65536)
      n = 65536;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return string();
    uintptr_t region_end = addr_of(mbi.BaseAddress) + mbi.RegionSize;
    if (addr + static_cast<uintptr_t>(n) > region_end)
      n = static_cast<int>(region_end - addr);
    if (n <= 0)
      return string();
    auto s = string(static_cast<size_t>(n), '\0');
    memcpy(s.data(), ptr_at<const void>(addr), static_cast<size_t>(n));
    return s;
  });

  // Scans all committed writable regions for a run of three values near
  // (x,y,z). kind: "f32" or "f64". Returns {addrs={...}, count=N, capped=bool}
  mem.set_function("scan_f32", [](sol::this_state ts, double x, double y,
                                  double z, sol::optional<double> tol) {
    return scan_pattern_impl(sol::state_view(ts), x, y, z, tol.value_or(0.5),
                             "f32");
  });
  mem.set_function("scan_f64", [](sol::this_state ts, double x, double y,
                                  double z, sol::optional<double> tol) {
    return scan_pattern_impl(sol::state_view(ts), x, y, z, tol.value_or(0.5),
                             "f64");
  });
  mem.set_function("write_u8", [](const sol::object &a, const sol::object &v) {
    return mem_write<uint8_t>(as_addr(a), static_cast<uint8_t>(as_addr(v)));
  });
  mem.set_function("write_u16", [](const sol::object &a, const sol::object &v) {
    return mem_write<uint16_t>(as_addr(a), static_cast<uint16_t>(as_addr(v)));
  });
  mem.set_function("write_u32", [](const sol::object &a, const sol::object &v) {
    return mem_write<uint32_t>(as_addr(a), static_cast<uint32_t>(as_addr(v)));
  });
  mem.set_function("write_i32", [](const sol::object &a, const sol::object &v) {
    return mem_write<int32_t>(as_addr(a), static_cast<int32_t>(as_addr(v)));
  });
  mem.set_function("write_f32", [](const sol::object &a, double v) {
    return mem_write<float>(as_addr(a), static_cast<float>(v));
  });
  mem.set_function("write_f64", [](const sol::object &a, double v) {
    return mem_write<double>(as_addr(a), v);
  });
  mem.set_function("write_ptr", [](const sol::object &a, const sol::object &v) {
    return mem_write<uintptr_t>(as_addr(a), as_addr(v));
  });
  mem.set_function("write_bytes", [](const sol::object &a, const string &s) {
    uintptr_t addr = as_addr(a);
    if (addr == 0 || s.empty())
      return false;
    return patch_asm::protect_write(addr, s.data(), s.size());
  });
  wmtk["mem"] = mem;

  // --- world detection
  //
  // returns currently loaded world or nil
  auto world = lua.create_table();
  world.set_function("get_current", []() -> sol::optional<string> {
    auto w = game_api::current_world();
    if (w.empty())
      return sol::nullopt;
    return w;
  });
  // returns if a world is currently loaded
  world.set_function("is_active", []() { return game_api::world_is_active(); });
  wmtk["world"] = world;

  // --- input action hook (input_api.cpp)
  input_api::register_all(lua);

  // --- patch encoders (patch_asm.cpp)
  patch_asm::register_all(lua);

  // --- mixin library (src/mixin.cpp)
  mixin::register_all(lua);

  // --- deferred coroutines
  auto thr = lua.create_table();

  // wmtk.defer(fn|"code") -> coroutine. Resumed once per frame by
  // wmtk_bind::tick_deferred; coroutine.yield(number) sleeps that many
  // seconds (see wmtk.wait). Non-blocking: work spreads across frames
  thr.set_function("defer", [](sol::this_state ts, const sol::object &fn) {
    return defer_impl(ts, fn);
  });

  // Blocking sleep used by wmtk.wait on the main thread
  thr.set_function("_sleep", [](double sec) {
    if (sec > 0.0)
      std::this_thread::sleep_for(
          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
              std::chrono::duration<double>(sec)));
  });

  wmtk["thread"] = thr;

  // wmtk.wait(sec): sleeps on thread/coroutine
  // wmtk.thread must exist before this script
  lua.safe_script(R"LUA(
function wmtk.thread.wait(sec)
  -- Lua 5.1 (LuaJIT): coroutine.running() -> nil on the main thread
  -- Lua 5.2+: -> (co, is_main). Cover both
  local co, is_main = coroutine.running()
  if co == nil or is_main then
    wmtk.thread._sleep(sec)
  else
    coroutine.yield(sec)
  end
end
)LUA");

  // wmtk.ui - ImGui bindings for mods (call from wmtk.on_imgui())
  wmtk_imgui_bind::register_all(lua);
}

} // namespace wmtk_bind
