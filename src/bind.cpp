// wmtk Lua bindings — registration only.
//
// This file contains nothing but register_all(): thin lambdas that wire
// the wmtk.* Lua API to implementations in bind_impl.cpp (declared in
// bind_impl.h), patch_asm.cpp (wmtk.patch.*) and imgui_bind.cpp (wmtk.ui).
//
// Exposed to Lua (see mods/coop.lua and mods/patches.lua for usage):
//   wmtk.exec(cmd)                     run a TSC/console command line
//   wmtk.remove_all_dialogs()          destroy in-game HUD dialog lists
//   wmtk.world.get_current()           active level name (nil if unknown)
//   wmtk.world.is_active()             is a world currently loaded?
//   wmtk.engine_ready()                true once script/level globals are live
//   wmtk.teleport(x,y,z[,slot[,set_spawn]])
//                                      teleport via the engine's own request
//                                      (no rubber-band); set_spawn = make the
//                                      destination the respawn point
//   wmtk.addr(name)                    runtime VA of a named global/function
//   wmtk.ptr(name)                     dereferenced pointer of a named global
//   (0 if null) wmtk.mem.read_u8/u16/u32/i32/f32/f64/ptr/str/bytes(addr, ...)
//   wmtk.mem.write_u8/u16/u32/i32/f32/f64/ptr(addr, value)
//   wmtk.patch.jmp/jz/jb/nop/u32/hex(...) x86 patch encoders
//   wmtk.patch.test/mov/mov_mem/mov_imm/lea/push/cmp/add/ret(...)
//                                      register/memory instruction encoders
//   wmtk.patch.code_cave(n)            executable scratch space for patches
//   wmtk.hwnd() / wmtk.d3d_device()    render-window / device pointers
//
// Callbacks invoked by wmtk.cpp (set them in a mod):
//   wmtk.on_init()                     once, when engine globals are live
//   wmtk.on_frame(dt_seconds)          every rendered frame
//   wmtk.hooks.on_command(cmd)         every TSC/console command run

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <chrono>
#include <cstring>
#include <thread>

#include "addr.h"
#include "bind.h"
#include "bind_impl.h"
#include "hooks.h"
#include "imgui_bind.h"
#include "mem.h"
#include "patch_asm.h"

using std::string;

namespace wmtk_bind {

void register_all(sol::state &lua) {
  // Install the TSC command observer here (engine is up, same phase the
  // mods/patches.lua crash fixes apply) rather than in the init thread —
  // .text is settled and a stray early command can't hit a half-patched
  // site. Idempotent; no-ops if the site bytes don't match.
  wmtk_hooks::install_tsc_command_hook();

  sol::object existing = lua["wmtk"];
  sol::table wmtk;
  if (existing.is<sol::table>())
    wmtk = existing.as<sol::table>();
  else {
    wmtk = lua.create_table();
    lua["wmtk"] = wmtk;
  }

  // -- commands -----------------------------------------------------------
  //
  // Lifecycle hooks live in their own table: wmtk.hooks.on_init /
  // on_frame(dt) / on_imgui(). Mod-facing API stays on wmtk.* directly.
  wmtk["hooks"] = lua.create_table();

  // executes a tsc command
  wmtk.set_function("exec", [](const char *cmd) { return exec_command(cmd); });
  // executes a tsc command through the console
  wmtk.set_function("exec_console",
                    [](const char *cmd) { return exec_console_command(cmd); });
  // Destroy the in-game HUD dialog lists (the game's own "RemoveAllDialogs").
  // Called automatically before every wmtk.exec("PlayLevel...") command.
  wmtk.set_function("remove_all_dialogs",
                    []() { return clear_dialog_agents(); });
  wmtk.set_function("engine_ready", []() { return we::engine_ready(); });
  // Number of active players in the current level (engine sub_6b2240).
  // NOTE: split_mgr+0x18>>14 is the *world* count, not the player count.
  wmtk.set_function("player_count", []() { return player_count_impl(); });
  // Teleport through the game's own request path (does not rubber-band).
  // Enables the engine's ActiveTeleport branch (dat_8d07ac) and queues the
  // pending move on the move agent (agent+0xd70/0xd74/d78/d7c); the engine's
  // PlayerMove_G::vfunc_13 performs sub_5eb330 (hard SetTransform) next tick.
  //   x, y, z   destination
  //   slot      0-based player index, nil = every active player
  //   set_spawn true = the destination also becomes the respawn point
  //             (engine default behaviour), false/nil = keep the old spawn
  // Returns count queued, -1 on failure.
  wmtk.set_function("teleport",
                    [](double x, double y, double z, sol::optional<int> slot,
                       sol::optional<bool> set_spawn) {
                      return teleport_impl(x, y, z, slot, set_spawn);
                    });
  // Debug dump of the player object chain + candidate position fields.
  wmtk.set_function("debug_player", [](sol::this_state ts, int slot) {
    return debug_player_impl(ts, slot);
  });
  wmtk.set_function("overlay_open", []() { return wmtk_overlay_visible(); });
  wmtk.set_function("test_log", [](const char *msg) {
    SPDLOG_INFO("TESTLOG: {}", msg ? msg : "(null)");
    return true;
  });
  wmtk.set_function("exe_base", []() {
    if (!we::resolve_exe_module() || we::g_exe_module == nullptr)
      return 0.0;
    return static_cast<double>(reinterpret_cast<uintptr_t>(we::g_exe_module));
  });

  // Engine handle -> object resolution via sub_586a70 (level() manager).
  // Returns the object pointer or 0. Handles the engine's slow-resolve
  // path, unlike a hand-rolled table walk.
  wmtk.set_function("resolve_handle", [](sol::object h) {
    we::resolve_exe_module();
    void *lvl = we::level();
    if (lvl == nullptr || we::resolve_handle == nullptr)
      return 0.0;
    uint32_t handle = static_cast<uint32_t>(as_addr(h));
    if (handle == 0)
      return 0.0;
    uint32_t obj = we::resolve_handle(lvl, &handle);
    return static_cast<double>(obj);
  });

  // -- named addresses ----------------------------------------------------

  wmtk.set_function("addr", [](const char *name) -> double {
    uintptr_t a = named_addr(name);
    return a ? static_cast<double>(a) : 0.0;
  });
  wmtk.set_function("ptr", [](const char *name) -> double {
    uintptr_t a = named_addr(name);
    if (a == 0)
      return 0.0;
    uintptr_t obj = 0;
    mem_read<uintptr_t>(a, obj);
    return static_cast<double>(obj);
  });

  // Convenience: current global object pointers as numbers.
  wmtk["g"] = lua.create_table_with(
      "tsc_state",
      []() {
        return static_cast<double>(
            reinterpret_cast<uintptr_t>(we::tsc_state()));
      },
      "game_data",
      []() {
        return static_cast<double>(
            reinterpret_cast<uintptr_t>(we::game_data()));
      },
      "level",
      []() {
        return static_cast<double>(reinterpret_cast<uintptr_t>(we::level()));
      },
      "renderer",
      []() {
        return static_cast<double>(reinterpret_cast<uintptr_t>(we::renderer()));
      },
      "split_mgr",
      []() {
        return static_cast<double>(
            reinterpret_cast<uintptr_t>(we::split_mgr()));
      },
      "fade_mgr",
      []() {
        return static_cast<double>(reinterpret_cast<uintptr_t>(we::fade_mgr()));
      });

  // -- render objects -----------------------------------------------------

  wmtk.set_function("hwnd", []() {
    return static_cast<double>(reinterpret_cast<uintptr_t>(we::g_hwnd));
  });
  wmtk.set_function("d3d_device", []() {
    return static_cast<double>(reinterpret_cast<uintptr_t>(we::g_d3d_device));
  });

  // -- memory --------------------------------------------------------------

  auto mem = lua.create_table();

  mem.set_function("read_u8", [](sol::object a) {
    uint8_t v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_u16", [](sol::object a) {
    uint16_t v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_u32", [](sol::object a) {
    uint32_t v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_i32", [](sol::object a) {
    int32_t v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_f32", [](sol::object a) {
    float v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_f64", [](sol::object a) {
    double v = 0;
    return mem_read(as_addr(a), v) ? v : 0.0;
  });
  mem.set_function("read_ptr", [](sol::object a) {
    uintptr_t v = 0;
    return mem_read(as_addr(a), v) ? static_cast<double>(v) : 0.0;
  });
  mem.set_function("read_str", [](sol::object a, sol::optional<int> maxlen) {
    uintptr_t addr = as_addr(a);
    int max = maxlen.value_or(256);
    if (addr == 0 || max <= 0)
      return string();
    if (max > 4096)
      max = 4096;
    string s;
    s.reserve(64);
    for (int i = 0; i < max; ++i) {
      char c = 0;
      if (!mem_read<char>(addr + i, c) || c == '\0')
        break;
      s.push_back(c);
    }
    return s;
  });
  mem.set_function("read_bytes", [](sol::object a, int n) {
    uintptr_t addr = as_addr(a);
    if (addr == 0 || n <= 0)
      return string();
    if (n > 65536)
      n = 65536;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return string();
    uintptr_t region_end =
        reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (addr + static_cast<uintptr_t>(n) > region_end)
      n = static_cast<int>(region_end - addr);
    if (n <= 0)
      return string();
    auto s = string(static_cast<size_t>(n), '\0');
    memcpy(s.data(), reinterpret_cast<const void *>(addr),
           static_cast<size_t>(n));
    return s;
  });

  // Scans all committed writable regions for a run of three values near
  // (x,y,z). kind: "f32" or "f64". Returns {addrs={...}, count=N, capped=bool}.
  mem.set_function("scan_f32", [](sol::this_state ts, double x, double y, double z,
                                  sol::optional<double> tol) {
    return scan_pattern_impl(sol::state_view(ts), x, y, z, tol.value_or(0.5),
                             "f32");
  });
  mem.set_function("scan_f64", [](sol::this_state ts, double x, double y, double z,
                                  sol::optional<double> tol) {
    return scan_pattern_impl(sol::state_view(ts), x, y, z, tol.value_or(0.5),
                             "f64");
  });
  mem.set_function("write_u8", [](sol::object a, sol::object v) {
    return mem_write<uint8_t>(as_addr(a), static_cast<uint8_t>(as_addr(v)));
  });
  mem.set_function("write_u16", [](sol::object a, sol::object v) {
    return mem_write<uint16_t>(as_addr(a), static_cast<uint16_t>(as_addr(v)));
  });
  mem.set_function("write_u32", [](sol::object a, sol::object v) {
    return mem_write<uint32_t>(as_addr(a), static_cast<uint32_t>(as_addr(v)));
  });
  mem.set_function("write_i32", [](sol::object a, sol::object v) {
    return mem_write<int32_t>(as_addr(a), static_cast<int32_t>(as_addr(v)));
  });
  mem.set_function("write_f32", [](sol::object a, double v) {
    return mem_write<float>(as_addr(a), static_cast<float>(v));
  });
  mem.set_function("write_f64", [](sol::object a, double v) {
    return mem_write<double>(as_addr(a), v);
  });
  mem.set_function("write_ptr", [](sol::object a, sol::object v) {
    return mem_write<uintptr_t>(as_addr(a), as_addr(v));
  });
  mem.set_function("write_bytes", [](sol::object a, const string &s) {
    uintptr_t addr = as_addr(a);
    if (addr == 0 || s.empty())
      return false;
    return patch_asm::protect_write(addr, s.data(), s.size());
  });
  wmtk["mem"] = mem;

  // -- world detection ----------------------------------------------------
  //
  // returns currently loaded world or nil
  auto world = lua.create_table();
  world.set_function("get_current", []() -> sol::optional<string> {
    auto w = current_world_impl();
    if (w.empty())
      return sol::nullopt;
    return w;
  });
  // returns if a world is currently loaded
  world.set_function("is_active", []() { return world_is_active(); });
  wmtk["world"] = world;

  // -- patch encoders (patch_asm.cpp) ------------------------------------
  patch_asm::register_all(lua);

  // -- deferred coroutines ---------------------------------------------------
  auto thr = lua.create_table();

  // wmtk.defer(fn|"code") -> coroutine. Resumed once per frame by
  // wmtk_bind::tick_deferred; coroutine.yield(number) sleeps that many
  // seconds (see wmtk.wait). Non-blocking: work spreads across frames.
  thr.set_function("defer", [](sol::this_state ts, sol::object fn) {
    return defer_impl(ts, fn);
  });

  // Blocking sleep used by wmtk.wait on the main thread.
  thr.set_function("_sleep", [](double sec) {
    if (sec > 0.0)
      std::this_thread::sleep_for(
          std::chrono::duration_cast<std::chrono::steady_clock::duration>(
              std::chrono::duration<double>(sec)));
  });

  // wmtk.wait(sec): inside a wmtk.defer coroutine this yields for `sec`
  // seconds (non-blocking); on the main thread it really sleeps.
  // NB: wmtk.thread must be installed on the wmtk table BEFORE this script
  // runs — `function wmtk.thread.wait` indexes it.
  wmtk["thread"] = thr;
  lua.safe_script(R"LUA(
function wmtk.thread.wait(sec)
  -- Lua 5.1 (LuaJIT): coroutine.running() -> nil on the main thread.
  -- Lua 5.2+: -> (co, is_main). Cover both.
  local co, is_main = coroutine.running()
  if co == nil or is_main then
    wmtk.thread._sleep(sec)
  else
    coroutine.yield(sec)
  end
end
)LUA");

  // wmtk.ui — ImGui bindings for mods (call from wmtk.on_imgui()).
  wmtk_imgui_bind::register_all(lua);
}

} // namespace wmtk_bind
