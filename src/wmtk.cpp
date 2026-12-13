// wmtk - WALL-E modding toolkit (fork of fmtk): ImGui DX9 overlay
// spdlog logging, sol2/LuaJIT scripting + console. This DLL loads as
// dinput8.dll (proxy); hooks.cpp owns injection/DX9/WndProc hooks and calls
// the wmtk_* entry points below

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

// clang-format off
#include <windows.h>
#include <shellapi.h>
// clang-format on

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

#include <d3d9.h>
#include <dbghelp.h>
#include <tlhelp32.h>

#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_win32.h>
#include <imgui_internal.h>

#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/wincolor_sink.h>
#include <spdlog/spdlog.h>

#define SOL_ALL_SAFETIES_ON 1
#define SOL_USING_CXX_LUA_JIT 1
#define SOL_EXCEPTIONS_SAFE_PROPAGATION 1
#define SOL_DEFAULT_PASS_ON_ERROR 1
#include <sol/sol.hpp>

#include "addr.h"
#include "backward.hpp"
#include "lua/bind.h"
#include "console.h"
#include "mem.h"
#include "hooks/hooks.h"

using std::string;

// Forward declare message handler from imgui_impl_win32.cpp
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd,
                                                             UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace {

std::wstring g_module_dir;

bool g_scripts_loaded = false;

// --- Crash diagnostics
// Own unhandled-exception filter (backward's deadlocks under Wine)

BOOL CALLBACK wmtk_read_mem(HANDLE, DWORD64 addr, PVOID buf, DWORD size,
                            LPDWORD read) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
    *read = 0;
    return FALSE;
  }
  memcpy(buf, ptr_at<const void>(addr), size);
  *read = size;
  return TRUE;
}

// Stack-walk core used by the crash filter
// ctx may be nullptr to use the thread's current context
void wmtk_dump_stack(HANDLE hThread, DWORD tid, CONTEXT *ctx, int max_frames) {
  CONTEXT local{};
  if (ctx == nullptr) {
    local.ContextFlags = CONTEXT_FULL | CONTEXT_SEGMENTS;
    if (!GetThreadContext(hThread, &local))
      return;
    ctx = &local;
  }
  STACKFRAME64 sf{};
  sf.AddrPC.Offset = ctx->Eip;
  sf.AddrPC.Mode = AddrModeFlat;
  sf.AddrFrame.Offset = ctx->Ebp;
  sf.AddrFrame.Mode = AddrModeFlat;
  sf.AddrStack.Offset = ctx->Esp;
  sf.AddrStack.Mode = AddrModeFlat;

  for (int i = 0; i < max_frames; ++i) {
    if (!StackWalk64(IMAGE_FILE_MACHINE_I386, GetCurrentProcess(), hThread, &sf,
                     ctx, wmtk_read_mem, SymFunctionTableAccess64,
                     SymGetModuleBase64, nullptr))
      break;
    DWORD64 pc = sf.AddrPC.Offset;
    if (pc == 0)
      break;
    char buf[sizeof(SYMBOL_INFO) + 256]{};
    auto *sym = reinterpret_cast<SYMBOL_INFO *>(buf);
    sym->SizeOfStruct = sizeof(SYMBOL_INFO);
    sym->MaxNameLen = 255;
    DWORD64 disp = 0;
    string name;
    if (SymFromAddr(GetCurrentProcess(), pc, &disp, sym))
      name = sym->Name;
    IMAGEHLP_MODULE64 mod{};
    mod.SizeOfStruct = sizeof(mod);
    string modname;
    uintptr_t rva = 0;
    if (SymGetModuleInfo64(GetCurrentProcess(), pc, &mod)) {
      modname = mod.ModuleName;
      rva =
          static_cast<uintptr_t>(pc) - static_cast<uintptr_t>(mod.BaseOfImage);
    }
    SPDLOG_WARN("wmtk:   stk tid={:5} #{:02} {:08X} {}+0x{:X} {}+0x{:X}", tid,
                i, static_cast<unsigned>(pc), modname,
                static_cast<unsigned>(rva), name, static_cast<unsigned>(disp));
    if (name == "wmtk_read_mem")
      break;
  }
}

// Own unhandled-exception filter: logs fault + real stack from the exception
// context, then terminates cleanly
LONG WINAPI wmtk_unhandled_filter(EXCEPTION_POINTERS *ep) {
  auto *er = ep->ExceptionRecord;
  auto *c = ep->ContextRecord;
  SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_DEFERRED_LOADS | SYMOPT_UNDNAME);
  SymInitialize(GetCurrentProcess(), nullptr, TRUE);

  IMAGEHLP_MODULE64 mod{};
  mod.SizeOfStruct = sizeof(mod);
  string where;
  if (SymGetModuleInfo64(GetCurrentProcess(), (DWORD64)er->ExceptionAddress,
                         &mod)) {
    char buf[128];
    snprintf(buf, sizeof(buf), "%s+0x%X", mod.ModuleName,
             static_cast<unsigned>((uintptr_t)er->ExceptionAddress -
                                   (uintptr_t)mod.BaseOfImage));
    where = buf;
  }
  SPDLOG_CRITICAL(
      "wmtk: UNHANDLED exception code=0x{:08X} addr={} "
      "eip=0x{:08X} eax=0x{:08X} ebx=0x{:08X} ecx=0x{:08X} edx=0x{:08X} "
      "esi=0x{:08X} edi=0x{:08X} ebp=0x{:08X} esp=0x{:08X}",
      er->ExceptionCode, where,
      static_cast<unsigned>(addr_of(er->ExceptionAddress)), c->Eip, c->Eax,
      c->Ebx, c->Ecx, c->Edx, c->Esi, c->Edi, c->Ebp, c->Esp);
  SPDLOG_CRITICAL("wmtk: faulting stack:");
  CONTEXT ctx = *c;
  wmtk_dump_stack(GetCurrentThread(), GetCurrentThreadId(), &ctx, 48);
  spdlog::default_logger()->flush();
  TerminateProcess(GetCurrentProcess(), er->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

// Called by hooks.cpp with our DLL's directory (mods/ lives there)
void wmtk_set_module_path(const wchar_t *dir) {
  g_module_dir = dir ? dir : L"";
}

// --- Logging / Lua state (was fmtk_extension_point_before_win_main)

// Can't make this a global because of static initialization fiasco
backward::SignalHandling &theSignalHandling() {
  static backward::SignalHandling sh;
  return sh;
}

sol::state &theLua() {
  static sol::state lua;
  return lua;
}

string lua_stack_args_to_string(lua_State *L, int first) {
  string message;
  int n = lua_gettop(L);
  for (int i = first; i <= n; ++i) {
    if (i > first)
      message += '\t';
    size_t len = 0;
    const char *s = lua_tolstring(L, i, &len);
    if (s != nullptr)
      message.append(s, len);
    else
      message += "(nil)";
  }
  return message;
}

int lua_log_impl(lua_State *L, spdlog::level::level_enum level, int first) {
  spdlog::log(level, "{}", lua_stack_args_to_string(L, first));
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

void wmtk_init_logging_and_lua() {
  static bool done = false;
  if (done)
    return;
  done = true;

  auto console_sink =
      std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>();
  auto rotating_file_sink =
      std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
          "logs/wmtk.txt", 1024ull * 1024ull * 1024ull, 5, true);
  auto ringbuffer_sink =
      std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8192);

  auto logger = std::make_shared<spdlog::logger>(spdlog::logger(
      "wmtk_logger", {console_sink, rotating_file_sink, ringbuffer_sink}));
  // Logger at trace so the ringbuffer sink captures every line; the
  // console sink carries the user level (Console LogLevel, default info),
  // the file sink is always debug+, and the log view filters by the user
  // level at render time - otherwise lines logged above the then-current
  // level would never appear later
  logger->set_level(spdlog::level::trace);
  console_sink->set_level(spdlog::level::info);
  rotating_file_sink->set_level(spdlog::level::debug); // file always debug+
  ringbuffer_sink->set_level(spdlog::level::trace);
  logger->flush_on(spdlog::level::trace); // real-time logs, even on hang
  spdlog::set_default_logger(logger);
  SPDLOG_DEBUG("wmtk: logging initialized");

  theSignalHandling();
  // Replace backward's handler (it deadlocks under Wine) with ours, which
  // logs the fault context + stack then terminates cleanly
  SetUnhandledExceptionFilter(wmtk_unhandled_filter);

  sol::state &lua = theLua();
  lua.open_libraries(sol::lib::base, sol::lib::package, sol::lib::coroutine,
                     sol::lib::string, sol::lib::os, sol::lib::math,
                     sol::lib::table, sol::lib::debug, sol::lib::bit32,
                     sol::lib::io, sol::lib::ffi, sol::lib::jit,
                     sol::lib::utf8);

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

  // Thin primitives (exec/mem/addr/...) - see bind.cpp
  wmtk_bind::register_all(lua);

  lua["print"] = lua["wmtk"]["log"]["info"];
}

// --- Script loading (mods/*.lua)

string wide_to_utf8(const wchar_t *w) {
  if (w == nullptr)
    return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
  if (n <= 1)
    return {};
  auto s = string(static_cast<size_t>(n - 1), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
  return s;
}

std::wstring join_path(const std::wstring &dir, const wchar_t *name) {
  if (dir.empty())
    return name;
  if (dir.back() == L'\\' || dir.back() == L'/')
    return dir + name;
  return dir + L"\\" + name;
}

std::vector<string> command_line_args() {
  std::vector<string> args;
  int wargc = 0;
  LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
  if (wargv != nullptr) {
    for (int i = 0; i < wargc; ++i)
      args.push_back(wide_to_utf8(wargv[i]));
    LocalFree(static_cast<void *>(wargv));
  }
  return args;
}

bool run_lua_file(const string &path) {
  sol::state &lua = theLua();
  auto result = lua.safe_script_file(path);
  if (!result.valid()) {
    sol::error err = result;
    SPDLOG_ERROR("wmtk: {}: {}", path, err.what());
    return false;
  }
  return true;
}

// --- Mod dependencies
// Each chunk is pre-run in a sandbox env to read its global _META.deps
// (absent = none), then all load in topo order - load-time code runs twice
// (keep idempotent). Missing dep/cycle: warn, load anyway

string mod_stem_of(const string &filename) {
  // strip a trailing ".lua" (any case) if present
  if (filename.size() > 4) {
    auto tail = filename.substr(filename.size() - 4);
    for (auto &c : tail)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (tail == ".lua")
      return filename.substr(0, filename.size() - 4);
  }
  return filename;
}

// Run `path` in a sandbox env (__index = real globals) purely to read the
// global _META.deps list. Returns dep names (normalized, deduped)
std::vector<string> read_mod_deps(const string &path, const string &name) {
  std::vector<string> deps;
  lua_State *L = theLua().lua_state();

  if (luaL_loadfile(L, path.c_str()) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk: mod '{}' _META scan failed to load ({}); "
                "treating as no dependencies",
                name, err ? err : "?");
    lua_pop(L, 1);
    return deps;
  }
  // stack: chunk. Build env = { __index = globals } and set it as chunk env
  lua_newtable(L); // env
  lua_newtable(L); // metatable
  lua_pushvalue(L, LUA_GLOBALSINDEX);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, -2); // env's metatable (pops metatable)
  lua_pushvalue(L, -1);    // copy of env
  lua_setfenv(L, -3);      // chunk env = env (pops the copy), stack: chunk, env
  lua_insert(L, -2);       // chunk back on top for pcall, stack: env, chunk
  if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk: mod '{}' _META pre-pass error ({}); "
                "treating as no dependencies",
                name, err ? err : "?");
    lua_pop(L, 2); // error, env
    return deps;
  }
  // stack: env
  lua_getfield(L, -1, "_META"); // -> env, meta
  if (lua_isnil(L, -1)) {
    // no _META: counts as empty
  } else if (!lua_istable(L, -1)) {
    SPDLOG_WARN("wmtk: mod '{}' _META is not a table; ignoring it", name);
  } else {
    lua_getfield(L, -1, "deps"); // -> env, meta, deps
    if (lua_isnil(L, -1)) {
      // no deps key
    } else if (!lua_istable(L, -1)) {
      SPDLOG_WARN("wmtk: mod '{}' _META.deps is not a table; ignoring it",
                  name);
    } else {
      const lua_Integer n = static_cast<lua_Integer>(lua_objlen(L, -1));
      for (lua_Integer i = 1; i <= n; ++i) {
        lua_rawgeti(L, -1, static_cast<int>(i));
        if (lua_isstring(L, -1)) {
          auto dep = mod_stem_of(lua_tostring(L, -1));
          if (std::find(deps.begin(), deps.end(), dep) == deps.end())
            deps.push_back(dep);
        } else {
          SPDLOG_WARN("wmtk: mod '{}' _META.deps[{}] is not a string; "
                      "ignoring it",
                      name, static_cast<long long>(i));
        }
        lua_pop(L, 1);
      }
    }
    lua_pop(L, 1); // deps
  }
  lua_pop(L, 2); // _META, env
  return deps;
}

struct mod_node {
  string name;           // file stem
  string path;           // full utf8 path
  std::vector<int> deps; // indices into the nodes vector (resolved deps only)
};

void load_mods_directory(const std::wstring &mods_dir_w) {
  auto mods_dir = wide_to_utf8(mods_dir_w.c_str());

  WIN32_FIND_DATAW fd;
  std::wstring pattern = join_path(mods_dir_w, L"*");
  HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE) {
    SPDLOG_WARN("wmtk: cannot enumerate mods dir {}", mods_dir);
    return;
  }

  std::vector<std::wstring> files;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;
    // Only Lua mods: the directory may contain docs or .gitkeep
    std::wstring name = fd.cFileName;
    if (name.size() < 5)
      continue;
    std::wstring ext = name.substr(name.size() - 4);
    for (auto &c : ext)
      c = static_cast<wchar_t>(towlower(c));
    if (ext != L".lua")
      continue;
    files.push_back(fd.cFileName);
  } while (FindNextFileW(h, &fd));
  FindClose(h);

  std::sort(files.begin(), files.end());

  // Build the mod list (alphabetical base order) and resolve _META deps
  std::vector<mod_node> nodes;
  std::unordered_map<string, int> by_name;
  for (const auto &f : files) {
    const auto full = wide_to_utf8(join_path(mods_dir_w, f.c_str()).c_str());
    const auto name = mod_stem_of(wide_to_utf8(f.c_str()));
    by_name[name] = static_cast<int>(nodes.size());
    nodes.push_back({name, full, {}});
  }
  for (size_t i = 0; i < nodes.size(); ++i) {
    for (const auto &dep : read_mod_deps(nodes[i].path, nodes[i].name)) {
      auto it = by_name.find(dep);
      if (it == by_name.end()) {
        SPDLOG_WARN("wmtk: mod '{}' depends on '{}', which is not installed; "
                    "loading anyway",
                    nodes[i].name, dep);
        continue;
      }
      nodes[i].deps.push_back(it->second);
    }
  }

  // Topological sort (deps first). A dependency cycle warns and the
  // back-edge is ignored so every mod still loads
  std::vector<int> order;
  auto state =
      std::vector<int>(nodes.size(), 0); // 0 unvisited, 1 on stack, 2 done
  std::vector<int> stack;
  std::function<void(int)> visit = [&](int i) {
    state[i] = 1;
    stack.push_back(i);
    for (int d : nodes[i].deps) {
      if (state[d] == 1) {
        string cycle;
        for (auto it = std::find(stack.begin(), stack.end(), d);
             it != stack.end(); ++it) {
          if (!cycle.empty())
            cycle += " -> ";
          cycle += nodes[*it].name;
        }
        SPDLOG_WARN("wmtk: cyclic mod dependency: {} -> {}; "
                    "breaking the cycle and loading anyway",
                    cycle, nodes[d].name);
      } else if (state[d] == 0) {
        visit(d);
      }
    }
    stack.pop_back();
    state[i] = 2;
    order.push_back(i);
  };
  for (size_t i = 0; i < nodes.size(); ++i)
    if (state[i] == 0)
      visit(static_cast<int>(i));

  {
    string names;
    for (int i : order) {
      if (!names.empty())
        names += ", ";
      names += nodes[i].name;
    }
    SPDLOG_DEBUG("wmtk: mod load order: {}", names);
  }
  for (int i : order) {
    SPDLOG_DEBUG("wmtk: loading mod {}", nodes[i].path);
    if (run_lua_file(nodes[i].path))
      SPDLOG_INFO("wmtk: mod {} loaded", nodes[i].path);
  }
}

void ensure_scripts_loaded() {
  if (g_scripts_loaded)
    return;
  if (!we::engine_ready())
    return;

  wmtk_init_logging_and_lua();

  sol::state &lua = theLua();

  // Pass command-line args to a Lua global (scripts may inspect it)
  auto args = command_line_args();
  auto argt = lua.create_table();
  for (size_t i = 0; i < args.size(); ++i)
    argt[i + 1] = args[i];
  lua["arg"] = argt;

  // Load every mod from <dll_dir>\mods (fallback: .\mods)
  std::wstring mods_dir;
  if (!g_module_dir.empty())
    mods_dir = join_path(g_module_dir, L"mods");
  if (mods_dir.empty() ||
      GetFileAttributesW(mods_dir.c_str()) == INVALID_FILE_ATTRIBUTES)
    mods_dir = L"mods";
  if (GetFileAttributesW(mods_dir.c_str()) != INVALID_FILE_ATTRIBUTES)
    load_mods_directory(mods_dir);
  else
    SPDLOG_WARN(
        "wmtk: no mods/ directory found; toolkit primitives still available");

  g_scripts_loaded = true;

  // Fire wmtk.hooks.on_init() if the script defined it
  sol::object fn = lua["wmtk"]["hooks"]["on_init"];
  if (!fn.is<sol::function>())
    fn = lua["wmtk"]["on_init"];
  SPDLOG_DEBUG("wmtk: on_init present={} type={}", fn.valid(),
               fn.is<sol::function>() ? "function" : "other");
  if (fn.is<sol::function>()) {
    sol::protected_function pf = fn;
    auto r = pf();
    if (!r.valid()) {
      sol::error err = r;
      SPDLOG_ERROR("wmtk: on_init failed: {}", err.what());
    }
  }
}

// --- Entry points called from hooks.cpp

namespace wmtk_bind {
bool wmtk_overlay_visible() { return g_show_overlay; }
} // namespace wmtk_bind

// Per-frame Lua tick: hooks.on_frame(dt) then any due wmtk.defer coroutines
void lua_frame_tick(double dt) {
  if (!g_scripts_loaded)
    return;
  call_lua("on_frame", dt);
  wmtk_bind::tick_deferred(theLua());
  wmtk_bind::tick_teleport();

  // Drain observed TSC commands (capped per frame) into the log + on_command
  // hook
  string cmd;
  for (int i = 0; i < 256 && wmtk_hooks::pop_tsc_command(cmd); ++i) {
    if (g_log_tsc_commands)
      SPDLOG_INFO("tsc> {}", cmd);
    call_lua("on_command", cmd.c_str());
  }
}

// Called every IDirect3DDevice9::Present, before the real Present
void wmtk_frame() {
  wmtk_init_logging_and_lua();

  // Engine-init poll: once globals are live, load wmtk.lua + mods and fire
  // wmtk.hooks.on_init(). Runs even before ImGui is up so Lua logic isn't gated
  // on the overlay
  ensure_scripts_loaded();

  if (!wmtk_imgui_is_ready()) {
    if (we::g_d3d_device != nullptr && we::g_hwnd != nullptr)
      wmtk_imgui_init();
    else {
      lua_frame_tick(0.0);
      return;
    }
  }

  wmtk_imgui_update_device_state();
  if (!wmtk_imgui_device_ready()) {
    // Still give Lua a chance to run its frame logic even if the overlay
    // can't draw this frame
    lua_frame_tick(0.0);
    return;
  }

  // Per-frame Lua tick
  static auto last = std::chrono::steady_clock::now();
  auto now = std::chrono::steady_clock::now();
  double dt = std::chrono::duration<double>(now - last).count();
  last = now;
  lua_frame_tick(dt);

  wmtk_imgui_frame(g_scripts_loaded);
}

bool wmtk_handle_wndproc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (!wmtk_imgui_is_ready())
    return false;

  wmtk_imgui_update_cursor_policy();

  if (g_show_overlay && msg == WM_SETCURSOR) {
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    return true;
  }

  // Let ImGui process the message (updates io state), but only swallow
  // it ourselves below when capturing/consuming - returning true here
  // unconditionally starved the game of mouse messages (mouse look is
  // message/GetCursorPos-driven in this engine, keyboard is DI-polled)
  const bool gui_handled =
      ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);

  ImGuiIO &io = ImGui::GetIO();
  if (!io.WantTextInput) {
    switch (msg) {
    case WM_KEYDOWN:
      if (wParam == VK_OEM_3 && (lParam & 0x40000000) == 0) {
        g_show_overlay = !g_show_overlay;
        wmtk_imgui_update_cursor_policy();
        return true;
      }
      break;
    default:
      break;
    }
  }

  // Consume Input option: swallow window input messages so the game never
  // sees them (DirectInput/XInput reads are zeroed in hooks.cpp). Runs
  // after the ~ toggle above, so the overlay can always be dismissed
  if (wmtk_hooks::consume_input() && g_show_overlay) {
    switch (msg) {
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_INPUT:
      return true;
    default:
      break;
    }
  }

  // Not consuming: forward messages the overlay did not capture (mouse
  // over the game area, keys outside text inputs) so mouse look via
  // window messages keeps working with the overlay open
  if (gui_handled && (io.WantCaptureMouse || io.WantCaptureKeyboard))
    return true;

  return false;
}
