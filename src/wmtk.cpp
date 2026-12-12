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
#include "bind.h"
#include "mem.h"
#include "hooks.h"
#include "lua_signatures.h"
#include "tsc_commands.h"

using std::string;

// Forward declare message handler from imgui_impl_win32.cpp
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd,
                                                             UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace {

bool show_overlay = false;

std::wstring g_module_dir;

bool g_imgui_ready = false;
bool g_scripts_loaded = false;

// --- Crash diagnostics
// Own unhandled-exception filter (backward's deadlocks under Wine)

BOOL CALLBACK wmtk_read_mem(HANDLE, DWORD64 addr, PVOID buf, DWORD size,
                            LPDWORD read) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) {
    *read = 0;
    return FALSE;
  }
  memcpy(buf, reinterpret_cast<const void *>(addr), size);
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
      message += "\t";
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
  logger->flush_on(spdlog::level::trace); // real-time logs, even on hang
  spdlog::set_default_logger(logger);
  SPDLOG_INFO("wmtk: logging initialized");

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
    LocalFree(wargv);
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

// --- DX9 device-state tracking (kept from fmtk)

enum class WMTKDX9DeviceState {
  Unknown,
  Ready,
  Lost,
  Unavailable,
};

struct WMTKDX9StateTracker {
  WMTKDX9DeviceState last_state = WMTKDX9DeviceState::Unknown;
  bool imgui_device_objects_valid = false;
};

static WMTKDX9StateTracker g_dx9_state{};

static void update_imgui_cursor_policy() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  ImGuiIO &io = ImGui::GetIO();
  // Let the game own the OS cursor and draw an ImGui cursor only when overlay
  // is open
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  io.MouseDrawCursor = show_overlay;
}

static const char *dx9_device_state_to_string(WMTKDX9DeviceState state) {
  switch (state) {
  case WMTKDX9DeviceState::Ready:
    return "ready";
  case WMTKDX9DeviceState::Lost:
    return "lost";
  case WMTKDX9DeviceState::Unavailable:
    return "unavailable";
  case WMTKDX9DeviceState::Unknown:
  default:
    return "unknown";
  }
}

static WMTKDX9DeviceState get_dx9_device_state(HRESULT test_result,
                                               bool engine_device_lost) {
  if (engine_device_lost || test_result == D3DERR_DEVICELOST ||
      test_result == D3DERR_DEVICENOTRESET)
    return WMTKDX9DeviceState::Lost;
  if (test_result == D3D_OK)
    return WMTKDX9DeviceState::Ready;
  return WMTKDX9DeviceState::Unavailable;
}

static void update_dx9_imgui_device_state() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  IDirect3DDevice9 *dev = static_cast<IDirect3DDevice9 *>(we::g_d3d_device);
  if (dev == nullptr) {
    if (g_dx9_state.last_state != WMTKDX9DeviceState::Unavailable) {
      SPDLOG_WARN("DX9 transition: {} -> {}",
                  dx9_device_state_to_string(g_dx9_state.last_state),
                  dx9_device_state_to_string(WMTKDX9DeviceState::Unavailable));
      g_dx9_state.last_state = WMTKDX9DeviceState::Unavailable;
    }
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects (device unavailable)");
    }
    return;
  }

  HRESULT test_result = dev->TestCooperativeLevel();
  if (we::g_device_lost && test_result == D3D_OK) {
    SPDLOG_WARN(
        "DX9: device_lost was set while device is ready; clearing stale flag");
    we::g_device_lost = false;
  }

  WMTKDX9DeviceState next_state =
      get_dx9_device_state(test_result, we::g_device_lost);
  if (next_state != g_dx9_state.last_state) {
    SPDLOG_INFO("DX9 transition: {} -> {} (TestCooperativeLevel=0x{:08X}, "
                "device_lost={})",
                dx9_device_state_to_string(g_dx9_state.last_state),
                dx9_device_state_to_string(next_state),
                static_cast<unsigned int>(test_result),
                we::g_device_lost ? 1 : 0);
    g_dx9_state.last_state = next_state;
  }

  if (next_state == WMTKDX9DeviceState::Lost ||
      next_state == WMTKDX9DeviceState::Unavailable) {
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects");
    }
    return;
  }

  if (next_state == WMTKDX9DeviceState::Ready &&
      !g_dx9_state.imgui_device_objects_valid) {
    if (ImGui_ImplDX9_CreateDeviceObjects()) {
      g_dx9_state.imgui_device_objects_valid = true;
      SPDLOG_INFO("DX9 ImGui: recreated device objects");
    } else {
      SPDLOG_WARN("DX9 ImGui: failed to recreate device objects");
    }
  }
}

// --- ImGui init / frame (called from hooks.cpp)

void wmtk_imgui_init() {
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;

  ImGui::StyleColorsDark();

  ImGui_ImplWin32_Init(we::g_hwnd);
  ImGui_ImplDX9_Init(static_cast<IDirect3DDevice9 *>(we::g_d3d_device));
  update_imgui_cursor_policy();
  g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
  g_dx9_state.imgui_device_objects_valid = true;
  update_dx9_imgui_device_state();
  g_imgui_ready = true;

  SPDLOG_INFO("wmtk: ImGui initialized");
}

// --- Console + overlay UI

static bool prefix_match_ci(const char *s, const string &prefix) {
  size_t i = 0;
  for (; i < prefix.size() && s[i]; ++i) {
    char a = s[i], b = prefix[i];
    if (a >= 'A' && a <= 'Z')
      a += 'a' - 'A';
    if (b >= 'A' && b <= 'Z')
      b += 'a' - 'A';
    if (a != b)
      return false;
  }
  return i == prefix.size();
}

// Capital letters of a command name ("PL" for PlayLevel): an all-caps
// typed token matches a command when it is a prefix of its capitals
static string tsc_initials(const char *name) {
  string s;
  for (; *name != '\0'; ++name)
    if (*name >= 'A' && *name <= 'Z')
      s.push_back(*name);
  return s;
}

static bool tsc_initials_match(const char *name, const string &word) {
  if (word.empty())
    return false;
  for (char ch : word)
    if (ch < 'A' || ch > 'Z')
      return false;
  return tsc_initials(name).starts_with(word);
}

static bool tsc_name_eq_ci(const char *name, const string &word) {
  return strlen(name) == word.size() && prefix_match_ci(name, word);
}

// Canonical spelling of a typed command token when it resolves
// unambiguously: exact, fully-spelled case-insensitive, or unique
// all-caps initials match. Empty when unknown or ambiguous
static string canonical_tsc_command(const string &word) {
  string found;
  for (const char *c : wmtk_tsc::kTscCommands) {
    if (strcmp(c, word.c_str()) == 0)
      return c;
    if (tsc_name_eq_ci(c, word)) {
      if (!found.empty())
        return string();
      found = c;
    }
  }
  if (!found.empty())
    return found;
  for (const char *c : wmtk_tsc::kTscCommands) {
    if (tsc_initials_match(c, word)) {
      if (!found.empty())
        return string();
      found = c;
    }
  }
  return found;
}

// Argument usage for the command named by the first token of a TSC input
// line (empty when the command is unknown or has no documented usage).
// Fully-spelled names match case-insensitively; all-caps tokens fall back
// to the first command whose capitals they prefix (PL -> PlayLevel).
// CSV placeholders are stored md-escaped (\\<...\\>); unescape for display
static string tsc_usage_for(const char *buf) {
  while (*buf == ' ' || *buf == '\t')
    ++buf;
  if (buf[0] == 'I' && buf[1] == '@')
    buf += 2;
  string tok;
  while (*buf != '\0' && *buf != ' ' && *buf != '\t')
    tok.push_back(*buf++);
  if (tok.empty())
    return string();
  const wmtk_tsc::TscCommandUsage *hit = nullptr;
  for (const auto &u : wmtk_tsc::kTscCommandUsages)
    if (tsc_name_eq_ci(u.name, tok)) {
      hit = &u;
      break;
    }
  if (hit == nullptr && tok.size() >= 2)
    for (const auto &u : wmtk_tsc::kTscCommandUsages)
      if (tsc_initials(u.name) == tok) {
        hit = &u;
        break;
      }
  if (hit == nullptr && tok.size() >= 2)
    for (const auto &u : wmtk_tsc::kTscCommandUsages)
      if (tsc_initials_match(u.name, tok)) {
        hit = &u;
        break;
      }
  if (hit == nullptr)
    return string();
  string out;
  for (size_t i = 0; hit->usage[i] != '\0'; ++i) {
    if (hit->usage[i] == '\\' &&
        (hit->usage[i + 1] == '<' || hit->usage[i + 1] == '>'))
      continue;
    out.push_back(hit->usage[i]);
  }
  return out;
}

// Signature (with argument types) for the function being typed in the
// Lua input, considering only the text before the cursor (len bytes): the
// callee of the innermost unclosed '(' (string literals skipped), else
// the trailing dotted name. A ')' after the cursor (e.g. tab-completed
// "()") does not hide it. Empty when nothing matches
static string lua_signature_for(const char *buf, size_t len) {
  const string s(buf, len);
  std::vector<size_t> stack;
  bool in_str = false;
  char quote = 0;
  for (size_t i = 0; i < s.size(); ++i) {
    const char c = s[i];
    if (in_str) {
      if (c == '\\')
        ++i;
      else if (c == quote)
        in_str = false;
      continue;
    }
    if (c == '"' || c == '\'') {
      in_str = true;
      quote = c;
    } else if (c == '(') {
      stack.push_back(i);
    } else if (c == ')' && !stack.empty()) {
      stack.pop_back();
    }
  }
  size_t callee_end;
  if (!stack.empty()) {
    callee_end = stack.back();
  } else {
    callee_end = s.size();
    while (callee_end > 0 &&
           (s[callee_end - 1] == ' ' || s[callee_end - 1] == '\t'))
      --callee_end;
    if (callee_end == 0 || s[callee_end - 1] == ')')
      return string();
  }
  while (callee_end > 0 &&
         (s[callee_end - 1] == ' ' || s[callee_end - 1] == '\t'))
    --callee_end;
  size_t begin = callee_end;
  while (begin > 0) {
    const char c = s[begin - 1];
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
        (c >= '0' && c <= '9') || c == '_' || c == '.')
      --begin;
    else
      break;
  }
  if (begin == callee_end || s[callee_end - 1] == '.')
    return string();
  const string path = s.substr(begin, callee_end - begin);
  for (const auto &sg : wmtk_sig::kLuaSignatures)
    if (path == sg.name)
      return sg.signature;
  return string();
}

// Gates per-command TSC logging in lua_frame_tick (Options -> "Log TSC
// Commands"). File scope so the frame tick can see it
bool g_log_tsc_commands = false;

struct Console {
  char TSCInputBuf[2048];
  char LuaInputBuf[2048];
  ImVector<char *> History;
  int HistoryPos; // -1: new line, 0..History.Size-1 browsing history
  ImGuiTextFilter Filter;
  bool AutoScroll;
  bool ScrollToBottom;
  int LogLevel = spdlog::level::info; // spdlog::level::level_enum value
  int CompletionKind;                 // 0 none, 1 TSC, 2 Lua
  std::vector<string> CandidateStore;
  bool CompletionPopupOpen = false;
  int CompletionTarget = 0; // 1 TSC, 2 Lua
  int CompletionClicked = -1;
  int CompletionActiveIdx = -1;
  bool CompletionSelectionChanged = false;
  string CompletionPrefix;
  string CompletionSuffix;
  ImVec2 CompletionPos = ImVec2(0, 0);
  bool CompletionHasPos = false;
  bool CompletionRefocus = false;
  int CompletionCursorPos = -1; // desired LuaInputBuf cursor after function
                                // completion (-1 = none)
  ImGuiID LuaInputID = 0;       // item id of the Lua input (for cursor state)

  Console() {
    ClearLog();
    memset(TSCInputBuf, 0, sizeof(TSCInputBuf));
    memset(LuaInputBuf, 0, sizeof(LuaInputBuf));
    HistoryPos = -1;
    CompletionKind = 0;

    AutoScroll = true;
    ScrollToBottom = false;
    SPDLOG_INFO("Welcome to wmtk!");
  }
  ~Console() {
    ClearLog();
    for (int i = 0; i < History.Size; i++)
      ImGui::MemFree(History[i]);
  }

  static void Strtrim(char *s) {
    char *str_end = s + strlen(s);
    while (str_end > s && str_end[-1] == ' ')
      str_end--;
    *str_end = 0;
  }

  // Collect Lua global/table member names matching `word` (dotted path)
  void CollectLuaCandidates(const string &word) {
    CandidateStore.clear();
    string base;
    auto prefix = word;
    size_t dot = word.rfind('.');
    if (dot != string::npos) {
      base = word.substr(0, dot);
      prefix = word.substr(dot + 1);
    }
    sol::object scope = theLua().globals();
    if (!base.empty()) {
      size_t pos = 0;
      while (true) {
        size_t d = base.find('.', pos);
        auto seg = base.substr(pos, d == string::npos ? d : d - pos);
        if (!scope.is<sol::table>())
          return;
        scope = scope.as<sol::table>()[seg.c_str()];
        if (!scope.valid() || scope.get_type() == sol::type::nil)
          return;
        if (d == string::npos)
          break;
        pos = d + 1;
      }
    }
    if (!scope.is<sol::table>())
      return;
    auto t = scope.as<sol::table>();
    for (auto &kv : t) {
      if (!kv.first.is<string>())
        continue;
      auto key = kv.first.as<string>();
      if (!prefix_match_ci(key.c_str(), prefix))
        continue;
      CandidateStore.push_back(base.empty() ? key : base + "." + key);
    }
  }

  // Resolve a dotted Lua name against the globals (invalid object on miss)
  sol::object LuaResolveName(const string &name) {
    sol::object scope = theLua().globals();
    size_t pos = 0;
    while (true) {
      size_t d = name.find('.', pos);
      auto seg = name.substr(pos, d == string::npos ? d : d - pos);
      if (!scope.is<sol::table>())
        return sol::object();
      scope = scope.as<sol::table>()[seg.c_str()];
      if (!scope.valid() || scope.get_type() == sol::type::nil)
        return sol::object();
      if (d == string::npos)
        return scope;
      pos = d + 1;
    }
  }

  // Completion suffix decides: table -> ".", function -> "()", else " "
  bool LuaNameIsTable(const string &name) {
    auto o = LuaResolveName(name);
    return o.valid() && o.is<sol::table>();
  }

  bool LuaNameIsFunction(const string &name) {
    auto o = LuaResolveName(name);
    return o.valid() && o.is<sol::function>();
  }

  void ApplyCompletionCandidate(int idx) {
    if (idx < 0 || idx >= static_cast<int>(CandidateStore.size()))
      return;
    const auto &cand = CandidateStore[idx];
    const char *sep = " ";
    CompletionCursorPos = -1;
    if (CompletionTarget == 2 && LuaNameIsFunction(cand)) {
      // Function: append "()" and park the cursor between the parens
      // (applied in Draw() via the InputText reload-selection machinery)
      sep = "()";
      CompletionCursorPos =
          static_cast<int>(CompletionPrefix.size() + cand.size()) + 1;
    } else if (CompletionTarget == 2 && LuaNameIsTable(cand)) {
      sep = ".";
    }
    const auto text = CompletionPrefix + cand + sep + CompletionSuffix;
    char *buf = (CompletionTarget == 1) ? TSCInputBuf : LuaInputBuf;
    const size_t cap =
        (CompletionTarget == 1) ? sizeof(TSCInputBuf) : sizeof(LuaInputBuf);
    strncpy(buf, text.c_str(), cap - 1);
    buf[cap - 1] = '\0';
    CompletionPopupOpen = false;
    CompletionClicked = -1;
    CompletionActiveIdx = -1;
    CompletionSelectionChanged = false;
    CompletionHasPos = false;
    CompletionRefocus = true;
  }

  string GatherCompletionCandidates(const char *buf_begin,
                                    const char *word_start,
                                    const char *word_end) {
    CandidateStore.clear();
    auto word = string(word_start, word_end);
    if (CompletionKind == 1) {
      // TSC: only complete the first word (command name). Matching tiers:
      // exact, fully-spelled case-insensitive, all-caps initials exact
      // (PL -> PlayLevel), case-sensitive prefix, all-caps initials
      // prefix, case-insensitive prefix
      if (word_start == buf_begin) {
        struct Tiered {
          int tier;
          const char *name;
        };
        std::vector<Tiered> tiered;
        for (const char *c : wmtk_tsc::kTscCommands) {
          int tier = -1;
          if (strcmp(c, word.c_str()) == 0)
            tier = 0;
          else if (tsc_name_eq_ci(c, word))
            tier = 1;
          else if (word.size() >= 2 && tsc_initials(c) == word)
            tier = 2;
          else if (strncmp(c, word.c_str(), word.size()) == 0)
            tier = 3;
          else if (word.size() >= 2 && tsc_initials_match(c, word))
            tier = 4;
          else if (prefix_match_ci(c, word))
            tier = 5;
          if (tier >= 0)
            tiered.push_back({tier, c});
        }
        std::stable_sort(
            tiered.begin(), tiered.end(),
            [](const Tiered &a, const Tiered &b) { return a.tier < b.tier; });
        for (const auto &t : tiered)
          CandidateStore.push_back(t.name);
      }
    } else if (CompletionKind == 2) {
      try {
        CollectLuaCandidates(word);
      } catch (const sol::error &) {
      }
    }
    return word;
  }

  // Rebuilds the completion popup for the word at the cursor. Called on
  // every edit (auto-show while typing; no preselection unless asked, so
  // Enter still executes the line as typed). An empty word closes the
  // popup - on an empty line it only appears via the Tab callback
  void RefreshCompletionPopup(ImGuiInputTextCallbackData *data,
                              bool preselect) {
    const char *word_end = data->Buf + data->CursorPos;
    const char *word_start = word_end;
    while (word_start > data->Buf) {
      const char c = word_start[-1];
      if (c == ' ' || c == '\t' || c == ',' || c == ';')
        break;
      word_start--;
    }
    if (word_start == word_end) {
      CompletionPopupOpen = false;
      CompletionClicked = -1;
      CompletionActiveIdx = -1;
      CompletionSelectionChanged = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      return;
    }
    GatherCompletionCandidates(data->Buf, word_start, word_end);
    if (CandidateStore.empty()) {
      CompletionPopupOpen = false;
      CompletionClicked = -1;
      CompletionActiveIdx = -1;
      CompletionSelectionChanged = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      return;
    }
    CompletionPrefix.assign(data->Buf,
                            static_cast<size_t>(word_start - data->Buf));
    CompletionSuffix.assign(
        word_end,
        static_cast<size_t>(data->BufTextLen - (word_end - data->Buf)));
    CompletionTarget = CompletionKind;
    CompletionClicked = -1;
    CompletionActiveIdx = preselect ? 0 : -1;
    CompletionSelectionChanged = false;
    CompletionPopupOpen = true;
    CompletionHasPos = false;
  }

  void ClearLog() {}

  void Draw() {
    ImGui::SetNextWindowSize(ImVec2(540, 620), ImGuiCond_FirstUseEver);
    ImGui::Begin("wmtk");

    if (ImGui::Button("Clear")) {
      ClearLog();
    }
    ImGui::SameLine();
    bool copy_to_clipboard = ImGui::Button("Copy");

    ImGui::SameLine();

    // Options menu
    if (ImGui::BeginPopup("Options")) {
      ImGui::Checkbox("Auto-scroll", &AutoScroll);
      ImGui::Checkbox("Log TSC Commands", &g_log_tsc_commands);
      static const char *kLogLevelNames[] = {
          "trace", "debug", "info", "warn", "err", "critical", "off"};
      ImGui::Text("Log level");
      ImGui::PushItemWidth(180.0f);
      if (ImGui::SliderInt("##LogLevel", &LogLevel, 0, 6)) {
        if (auto logger = spdlog::get("wmtk_logger"))
          logger->set_level(static_cast<spdlog::level::level_enum>(LogLevel));
      }
      ImGui::PopItemWidth();
      ImGui::SameLine();
      ImGui::TextUnformatted(kLogLevelNames[LogLevel]);
      ImGui::EndPopup();
    }

    ImGui::SetNextItemShortcut(ImGuiMod_Ctrl | ImGuiKey_O,
                               ImGuiInputFlags_Tooltip);

    ImGui::SameLine();

    ImGui::Dummy(ImVec2(20.f, 0.f));
    ImGui::SameLine();
    if (ImGui::Button("Options"))
      ImGui::OpenPopup("Options");

    ImGui::Separator();

    ImGui::SameLine();
    Filter.Draw("Filter (\"incl,-excl\") (\"error\")", 180);
    ImGui::Separator();

    // Reserve enough left-over height for 1 separator + 1 input text
    const float footer_height_to_reserve =
        2 *
        (ImGui::GetStyle().ItemSpacing.y + ImGui::GetFrameHeightWithSpacing());
    if (ImGui::BeginChild("ScrollingRegion",
                          ImVec2(0, -footer_height_to_reserve),
                          ImGuiChildFlags_NavFlattened,
                          ImGuiWindowFlags_HorizontalScrollbar)) {
      if (ImGui::BeginPopupContextWindow()) {
        if (ImGui::Selectable("Clear"))
          ClearLog();
        ImGui::EndPopup();
      }

      ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                          ImVec2(4, 1)); // Tighten spacing
      if (copy_to_clipboard)
        ImGui::LogToClipboard();
      auto ring = dynamic_cast<spdlog::sinks::ringbuffer_sink_mt *>(
          spdlog::get("wmtk_logger")
              ? spdlog::get("wmtk_logger")->sinks().at(2).get()
              : nullptr);
      std::vector<spdlog::details::log_msg_buffer> items;
      if (ring != nullptr)
        items = ring->last_raw();
      for (auto item : items) {
        if (!Filter.PassFilter(item.payload.begin(), item.payload.end()))
          continue;

        ImVec4 color;
        switch (item.level) {
        case spdlog::level::trace:
          color = ImVec4(0.0f, 0.0f, 0.7f, 1.0f);
          break;
        case spdlog::level::debug:
          color = ImVec4(0.0f, 0.0f, 1.0f, 1.0f);
          break;
        case spdlog::level::info:
          color = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);
          break;
        case spdlog::level::warn:
          color = ImVec4(1.0f, 0.85f, 0.0f, 1.0f);
          break;
        case spdlog::level::err:
          color = ImVec4(8.0f, 0.4f, 0.4f, 1.0f);
          break;
        case spdlog::level::critical:
          color = ImVec4(1.0f, 0.4f, 0.4f, 1.0f);
          break;
        case spdlog::level::off:
        default:
          continue;
        }
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::TextUnformatted(item.payload.begin(), item.payload.end());
        ImGui::PopStyleColor();
      }
      if (copy_to_clipboard)
        ImGui::LogFinish();

      // Keep up at the bottom of the scroll region if we were already at the
      // bottom at the beginning of the frame
      if (ScrollToBottom ||
          (AutoScroll && ImGui::GetScrollY() >= ImGui::GetScrollMaxY()))
        ImGui::SetScrollHereY(1.0f);
      ScrollToBottom = false;

      ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::Separator();

    bool reclaim_focus = false;
    ImGuiInputTextFlags input_text_flags =
        ImGuiInputTextFlags_EnterReturnsTrue |
        ImGuiInputTextFlags_EscapeClearsAll |
        ImGuiInputTextFlags_CallbackCompletion |
        ImGuiInputTextFlags_CallbackHistory | ImGuiInputTextFlags_CallbackEdit;
    CompletionKind = 1;
    if (ImGui::InputText("TSC", TSCInputBuf, IM_ARRAYSIZE(TSCInputBuf),
                         input_text_flags, &TextEditCallbackStub,
                         (void *)this)) {
      if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && CompletionPopupOpen &&
          CompletionTarget == 1 && CompletionActiveIdx >= 0) {
        ApplyCompletionCandidate(CompletionActiveIdx);
      } else {
        CompletionPopupOpen = false;
        CompletionClicked = -1;
        CompletionActiveIdx = -1;
        CompletionSelectionChanged = false;
        CompletionHasPos = false;
        CompletionRefocus = false;
        char *s = TSCInputBuf;
        Strtrim(s);
        if (s[0])
          ExecCommand(s);
        TSCInputBuf[0] = '\0';
      }
      reclaim_focus = true;
    }
    if (CompletionPopupOpen && CompletionTarget == 1) {
      CompletionPos =
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
      CompletionHasPos = true;
    }
    if (CompletionRefocus && CompletionTarget == 1) {
      reclaim_focus = true;
      CompletionRefocus = false;
    }

    // Argument tooltip for the command currently in the TSC input,
    // anchored below the input line (not at the cursor)
    const string tsc_usage = tsc_usage_for(TSCInputBuf);
    if (!tsc_usage.empty() && !(CompletionPopupOpen && CompletionTarget == 1) &&
        (ImGui::IsItemHovered() || ImGui::IsItemActive())) {
      ImGui::SetNextWindowPos(
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 2));
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(tsc_usage.c_str());
      ImGui::EndTooltip();
    }

    ImGui::SetItemDefaultFocus();
    if (reclaim_focus)
      ImGui::SetKeyboardFocusHere(-1); // Auto focus previous widget

    CompletionKind = 2;
    if (ImGui::InputText("Lua", LuaInputBuf, IM_ARRAYSIZE(LuaInputBuf),
                         ImGuiInputTextFlags_EnterReturnsTrue |
                             ImGuiInputTextFlags_CallbackCompletion |
                             ImGuiInputTextFlags_CallbackHistory |
                             ImGuiInputTextFlags_CallbackEdit,
                         &TextEditCallbackStub, (void *)this)) {
      if (!ImGui::IsKeyPressed(ImGuiKey_Escape) && CompletionPopupOpen &&
          CompletionTarget == 2 && CompletionActiveIdx >= 0) {
        ApplyCompletionCandidate(CompletionActiveIdx);
      } else {
        CompletionPopupOpen = false;
        CompletionClicked = -1;
        CompletionActiveIdx = -1;
        CompletionSelectionChanged = false;
        CompletionHasPos = false;
        CompletionRefocus = false;
        char *s = LuaInputBuf;
        Strtrim(s);
        if (s[0]) {
          SPDLOG_INFO("# {}", s);
          AddToHistory(s);
          sol::state &lua = theLua();
          auto result = lua.safe_script(s);
          if (!result.valid()) {
            sol::error err = result;
            SPDLOG_ERROR(err.what());
          } else {
            // Print each non-nil return value (function calls /
            // expressions); statements simply yield nothing
            for (auto obj : result) {
              if (obj.get_type() == sol::type::nil)
                continue;
              sol::object ts = lua["tostring"](obj);
              SPDLOG_INFO("{}", ts.is<string>() ? ts.as<string>() : "?");
            }
          }
        }
        LuaInputBuf[0] = '\0';
      }
    }
    LuaInputID = ImGui::GetItemID();
    if (CompletionCursorPos >= 0) {
      // A function completion was applied to the buffer directly: place the
      // cursor between its parentheses on the next InputText reload
      if (ImGuiInputTextState *st = ImGui::GetInputTextState(LuaInputID)) {
        const int pos = (std::min)(CompletionCursorPos,
                                   static_cast<int>(strlen(LuaInputBuf)));
        st->WantReloadUserBuf = true;
        st->ReloadSelectionStart = st->ReloadSelectionEnd = pos;
      }
      CompletionCursorPos = -1;
    }
    if (CompletionPopupOpen && CompletionTarget == 2) {
      CompletionPos =
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y);
      CompletionHasPos = true;
    }
    if (CompletionRefocus && CompletionTarget == 2) {
      ImGui::SetKeyboardFocusHere(-1);
      CompletionRefocus = false;
    }

    // Signature tooltip for the function being typed in the Lua input,
    // anchored below the input line (not at the cursor)
    size_t lua_cursor = strlen(LuaInputBuf);
    if (ImGuiInputTextState *st = ImGui::GetInputTextState(LuaInputID))
      lua_cursor = static_cast<size_t>((
          std::min)(st->GetCursorPos(), static_cast<int>(strlen(LuaInputBuf))));
    const string lua_sig = lua_signature_for(LuaInputBuf, lua_cursor);
    if (!lua_sig.empty() && !(CompletionPopupOpen && CompletionTarget == 2) &&
        (ImGui::IsItemHovered() || ImGui::IsItemActive())) {
      ImGui::SetNextWindowPos(
          ImVec2(ImGui::GetItemRectMin().x, ImGui::GetItemRectMax().y + 2));
      ImGui::BeginTooltip();
      ImGui::TextUnformatted(lua_sig.c_str());
      ImGui::EndTooltip();
    }

    ImGui::End();

    if (CompletionPopupOpen && (ImGui::IsKeyPressed(ImGuiKey_Backspace) ||
                                ImGui::IsKeyPressed(ImGuiKey_Delete) ||
                                ImGui::IsKeyPressed(ImGuiKey_Escape))) {
      CompletionPopupOpen = false;
      CompletionClicked = -1;
      CompletionActiveIdx = -1;
      CompletionSelectionChanged = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
    }

    if (CompletionPopupOpen && CompletionHasPos && !CandidateStore.empty()) {
      ImGuiWindowFlags popup_flags =
          ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
          ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings |
          ImGuiWindowFlags_NoNavInputs | ImGuiWindowFlags_NoFocusOnAppearing |
          ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoDocking;
      ImGui::SetNextWindowPos(CompletionPos);
      const float line_h = ImGui::GetTextLineHeightWithSpacing();
      const int shown = CandidateStore.size() > 8
                            ? 8
                            : static_cast<int>(CandidateStore.size());
      ImGui::SetNextWindowSize(ImVec2(
          320.0f, line_h * shown + ImGui::GetStyle().WindowPadding.y * 2.0f));
      if (ImGui::Begin("##wmtk_completion", nullptr, popup_flags)) {
        if (ImGuiWindow *popup_window = ImGui::GetCurrentWindow())
          ImGui::BringWindowToDisplayFront(popup_window);
        if (CompletionActiveIdx >= static_cast<int>(CandidateStore.size()))
          CompletionActiveIdx = static_cast<int>(CandidateStore.size()) - 1;
        for (int i = 0; i < static_cast<int>(CandidateStore.size()); i++) {
          const bool active = (i == CompletionActiveIdx);
          if (ImGui::Selectable(CandidateStore[i].c_str(), active))
            CompletionClicked = i;
          if (active && CompletionSelectionChanged) {
            ImGui::SetScrollHereY(0.5f);
            CompletionSelectionChanged = false;
          }
        }
      }
      ImGui::End();
      if (CompletionClicked >= 0)
        ApplyCompletionCandidate(CompletionClicked);
    }
  }

  void AddToHistory(const char *command_line) {
    // Insert into history. First find match and delete it so it can be pushed
    // to the back
    HistoryPos = -1;
    for (int i = History.Size - 1; i >= 0; i--)
      if (_stricmp(History[i], command_line) == 0) {
        ImGui::MemFree(History[i]);
        History.erase(History.begin() + i);
        break;
      }
    History.push_back(_strdup(command_line));
  }

  void ExecCommand(const char *command_line) {
    CompletionPopupOpen = false;
    CompletionClicked = -1;
    CompletionHasPos = false;
    CompletionRefocus = false;

    // Canonicalize a fully-spelled (case-insensitive) or unique
    // initials-style command token before sending (engine dispatch
    // itself is case-sensitive); ambiguous/unknown lines pass through
    string line = command_line;
    {
      const char *p = line.c_str();
      while (*p == ' ' || *p == '\t')
        ++p;
      const bool at_prefix = (p[0] == 'I' && p[1] == '@');
      const char *tok_begin = p + (at_prefix ? 2 : 0);
      const char *tok_end = tok_begin;
      while (*tok_end != '\0' && *tok_end != ' ' && *tok_end != '\t')
        ++tok_end;
      const string canon = canonical_tsc_command(
          string(tok_begin, static_cast<size_t>(tok_end - tok_begin)));
      if (!canon.empty() && canon != string(tok_begin, tok_end - tok_begin))
        line = line.substr(0, static_cast<size_t>(tok_begin - line.c_str())) +
               canon + tok_end;
    }

    SPDLOG_INFO("# {}\n", line);

    AddToHistory(line.c_str());

    wmtk_bind::exec_command(line.c_str());

    // On command input, we scroll to bottom even if AutoScroll==false
    ScrollToBottom = true;
  }

  static int TextEditCallbackStub(ImGuiInputTextCallbackData *data) {
    Console *console = (Console *)data->UserData;
    return console->TextEditCallback(data);
  }

  int TextEditCallback(ImGuiInputTextCallbackData *data) {
    switch (data->EventFlag) {
    case ImGuiInputTextFlags_CallbackEdit:
      // Show/update the completion list on any edit (no preselection:
      // Enter executes as typed unless the user navigated or pressed Tab)
      RefreshCompletionPopup(data, false);
      break;
    case ImGuiInputTextFlags_CallbackCompletion: {
      const char *word_end = data->Buf + data->CursorPos;
      const char *word_start = word_end;
      while (word_start > data->Buf) {
        const char c = word_start[-1];
        if (c == ' ' || c == '\t' || c == ',' || c == ';')
          break;
        word_start--;
      }

      if (CompletionPopupOpen && CompletionTarget == CompletionKind &&
          CompletionActiveIdx >= 0 &&
          CompletionActiveIdx < static_cast<int>(CandidateStore.size())) {
        const auto &cand = CandidateStore[CompletionActiveIdx];
        data->DeleteChars((int)(word_start - data->Buf),
                          (int)(word_end - word_start));
        data->InsertChars(data->CursorPos, cand.c_str());
        const bool is_fn = CompletionKind == 2 && LuaNameIsFunction(cand);
        const bool is_table =
            !is_fn && CompletionKind == 2 && LuaNameIsTable(cand);
        data->InsertChars(data->CursorPos,
                          is_fn ? "()" : (is_table ? "." : " "));
        if (is_fn) {
          // Cursor sits after ')': step back between the parens
          data->CursorPos -= 1;
          data->SelectionStart = data->SelectionEnd = data->CursorPos;
        }
        CompletionPopupOpen = false;
        CompletionClicked = -1;
        CompletionActiveIdx = -1;
        CompletionSelectionChanged = false;
        CompletionHasPos = false;
        CompletionRefocus = false;
        break;
      }

      CompletionPopupOpen = false;
      CompletionHasPos = false;
      CompletionRefocus = false;
      auto word_str =
          GatherCompletionCandidates(data->Buf, word_start, word_end);

      ImVector<const char *> candidates;
      for (const auto &s : CandidateStore)
        candidates.push_back(s.c_str());

      if (candidates.Size == 0) {
        SPDLOG_INFO("No match for \"{}\"!\n",
                    std::string_view(word_start, word_end - word_start));
      } else if (candidates.Size == 1) {
        data->DeleteChars((int)(word_start - data->Buf),
                          (int)(word_end - word_start));
        data->InsertChars(data->CursorPos, candidates[0]);
        // Lua: functions get "()" (cursor between parens), tables get "." so
        // completion can descend, everything else gets " "
        bool is_fn = CompletionKind == 2 && LuaNameIsFunction(candidates[0]);
        bool is_table =
            !is_fn && CompletionKind == 2 && LuaNameIsTable(candidates[0]);
        data->InsertChars(data->CursorPos,
                          is_fn ? "()" : (is_table ? "." : " "));
        if (is_fn) {
          data->CursorPos -= 1;
          data->SelectionStart = data->SelectionEnd = data->CursorPos;
        }
      } else {
        CompletionPrefix.assign(data->Buf,
                                static_cast<size_t>(word_start - data->Buf));
        CompletionSuffix.assign(
            word_end,
            static_cast<size_t>(data->BufTextLen - (word_end - data->Buf)));
        CompletionTarget = CompletionKind;
        CompletionClicked = -1;
        CompletionActiveIdx = word_str.empty() ? -1 : 0;
        CompletionSelectionChanged = false;
        CompletionPopupOpen = true;

        int match_len = (int)(word_end - word_start);
        for (;;) {
          int c = 0;
          bool all_candidates_matches = true;
          for (int i = 0; i < candidates.Size && all_candidates_matches; i++)
            if (i == 0)
              c = toupper(candidates[i][match_len]);
            else if (c == 0 || c != toupper(candidates[i][match_len]))
              all_candidates_matches = false;
          if (!all_candidates_matches)
            break;
          match_len++;
        }

        if (match_len > 0) {
          data->DeleteChars((int)(word_start - data->Buf),
                            (int)(word_end - word_start));
          data->InsertChars(data->CursorPos, candidates[0],
                            candidates[0] + match_len);
        }
      }

      break;
    }
    case ImGuiInputTextFlags_CallbackHistory: {
      if (CompletionPopupOpen && CompletionTarget == CompletionKind) {
        const int count = static_cast<int>(CandidateStore.size());
        if (count > 0) {
          if (CompletionActiveIdx < 0)
            CompletionActiveIdx =
                (data->EventKey == ImGuiKey_DownArrow) ? 0 : count - 1;
          else if (data->EventKey == ImGuiKey_UpArrow)
            CompletionActiveIdx = (CompletionActiveIdx - 1 + count) % count;
          else if (data->EventKey == ImGuiKey_DownArrow)
            CompletionActiveIdx = (CompletionActiveIdx + 1) % count;
          CompletionSelectionChanged = true;
        }
        break;
      }
      const int prev_history_pos = HistoryPos;
      if (data->EventKey == ImGuiKey_UpArrow) {
        if (HistoryPos == -1)
          HistoryPos = History.Size - 1;
        else if (HistoryPos > 0)
          HistoryPos--;
      } else if (data->EventKey == ImGuiKey_DownArrow) {
        if (HistoryPos != -1)
          if (++HistoryPos >= History.Size)
            HistoryPos = -1;
      }

      if (prev_history_pos != HistoryPos) {
        const char *history_str = (HistoryPos >= 0) ? History[HistoryPos] : "";
        data->DeleteChars(0, data->BufTextLen);
        data->InsertChars(0, history_str);
      }
    }
    }
    return 0;
  }
};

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

// Poll the mouse directly: while the engine's modal menu owns the mouse
// our hwnd gets no WM_MOUSE* messages to feed ImGui
static void poll_imgui_mouse() {
  if (we::g_hwnd == nullptr || GetForegroundWindow() != we::g_hwnd)
    return;

  ImGuiIO &io = ImGui::GetIO();

  POINT pt{};
  if (GetCursorPos(&pt) && ScreenToClient(we::g_hwnd, &pt))
    io.AddMousePosEvent(static_cast<float>(pt.x), static_cast<float>(pt.y));

  static const int vk_buttons[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
                                   VK_XBUTTON1, VK_XBUTTON2};
  for (int i = 0; i < 5; ++i)
    io.AddMouseButtonEvent(i, (GetAsyncKeyState(vk_buttons[i]) & 0x8000) != 0);
}

void wmtk_imgui_frame() {
  update_imgui_cursor_policy();

  // Start the Dear ImGui frame
  ImGui_ImplDX9_NewFrame();
  ImGui_ImplWin32_NewFrame();
  poll_imgui_mouse();
  ImGui::NewFrame();

  ImGui::DockSpaceOverViewport(0, nullptr,
                               ImGuiDockNodeFlags_PassthruCentralNode);

  if (show_overlay) {
    static Console console;
    console.Draw();
  }

  // Lua UI hook: mods draw ImGui widgets here (wmtk.ui bindings). Runs
  // every rendered frame so mods can do always-on HUDs too
  if (g_scripts_loaded)
    call_lua("on_imgui");

  // Rendering
  ImGui::EndFrame();
  ImGui::Render();
  ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

// --- Entry points called from hooks.cpp

namespace wmtk_bind {
bool wmtk_overlay_visible() { return show_overlay; }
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

  if (!g_imgui_ready) {
    if (we::g_d3d_device != nullptr && we::g_hwnd != nullptr)
      wmtk_imgui_init();
    else {
      lua_frame_tick(0.0);
      return;
    }
  }

  update_dx9_imgui_device_state();
  if (g_dx9_state.last_state != WMTKDX9DeviceState::Ready ||
      !g_dx9_state.imgui_device_objects_valid) {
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

  wmtk_imgui_frame();
}

// Called before/after IDirect3DDevice9::Reset
void wmtk_reset_pre() {
  if (g_imgui_ready && g_dx9_state.imgui_device_objects_valid)
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

void wmtk_reset_post() {
  if (g_imgui_ready && g_dx9_state.last_state == WMTKDX9DeviceState::Ready)
    g_dx9_state.imgui_device_objects_valid =
        ImGui_ImplDX9_CreateDeviceObjects();
}

// Called from our WndProc subclass. Returns true when the message was consumed
bool wmtk_handle_wndproc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (!g_imgui_ready)
    return false;

  update_imgui_cursor_policy();

  if (show_overlay && msg == WM_SETCURSOR) {
    SetCursor(LoadCursor(nullptr, IDC_ARROW));
    return true;
  }

  if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam))
    return true;

  ImGuiIO &io = ImGui::GetIO();
  if (!io.WantTextInput) {
    switch (msg) {
    case WM_KEYDOWN:
      if (wParam == VK_OEM_3 && (lParam & 0x40000000) == 0) {
        show_overlay = !show_overlay;
        update_imgui_cursor_policy();
        return true;
      }
      break;
    default:
      break;
    }
  }

  return false;
}

// Best-effort shutdown on DLL_PROCESS_DETACH
void wmtk_shutdown() {
  if (g_imgui_ready) {
    update_dx9_imgui_device_state();
    g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
    g_dx9_state.imgui_device_objects_valid = false;
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    g_imgui_ready = false;
  }
}
