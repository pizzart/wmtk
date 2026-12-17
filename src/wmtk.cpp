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
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <functional>
#include <map>
#include <mutex>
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
#include <spdlog/pattern_formatter.h>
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
#include "mixin.h"
#include "hooks/hooks.h"
#include "trace.h"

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
// Raw crash log uses only Win32 file APIs so it works from VEH/exit hooks
// even if spdlog locks are held or console sinks are gone

struct CrashModule {
  uintptr_t base;
  uintptr_t end;
  char name[64];
};

void crash_raw_append(const char *text, size_t len) {
  HANDLE h = CreateFileA(".wmtk/logs/crash.log", FILE_APPEND_DATA,
                         FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE)
    return;
  DWORD wrote = 0;
  WriteFile(h, text, static_cast<DWORD>(len), &wrote, nullptr);
  CloseHandle(h);
}

void crash_logf(const char *fmt, ...) {
  char buf[2048];
  va_list ap;
  va_start(ap, fmt);
  int n = std::vsnprintf(buf, sizeof(buf) - 1, fmt, ap);
  va_end(ap);
  if (n < 0)
    return;
  if (n >= static_cast<int>(sizeof(buf)) - 1)
    n = static_cast<int>(sizeof(buf)) - 1;
  if (n == 0 || buf[n - 1] != '\n')
    buf[n++] = '\n';
  crash_raw_append(buf, static_cast<size_t>(n));
}

int crash_collect_modules(CrashModule *mods, int max) {
  int count = 0;
  HANDLE snap =
      CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
  if (snap == INVALID_HANDLE_VALUE)
    return 0;
  MODULEENTRY32W me{};
  me.dwSize = sizeof(me);
  if (Module32FirstW(snap, &me)) {
    do {
      if (count >= max)
        break;
      CrashModule &m = mods[count];
      m.base = reinterpret_cast<uintptr_t>(me.modBaseAddr);
      m.end = m.base + me.modBaseSize;
      char narrow[64]{};
      WideCharToMultiByte(CP_UTF8, 0, me.szModule, -1, narrow, sizeof(narrow),
                          nullptr, nullptr);
      std::snprintf(m.name, sizeof(m.name), "%s", narrow);
      ++count;
    } while (Module32NextW(snap, &me));
  }
  CloseHandle(snap);
  return count;
}

void crash_format_addr(uintptr_t addr, const CrashModule *mods, int nmods,
                       char *out, size_t outsz) {
  for (int i = 0; i < nmods; ++i) {
    if (addr >= mods[i].base && addr < mods[i].end) {
      std::snprintf(out, outsz, "%s+0x%X", mods[i].name,
                    static_cast<unsigned>(addr - mods[i].base));
      return;
    }
  }
  std::snprintf(out, outsz, "0x%08X", static_cast<unsigned>(addr));
}

bool crash_safe_u32(uintptr_t addr, uint32_t *out) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<const void *>(addr), &mbi, sizeof(mbi)) ==
      0)
    return false;
  if (mbi.State != MEM_COMMIT ||
      (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
    return false;
  std::memcpy(out, reinterpret_cast<const void *>(addr), sizeof(*out));
  return true;
}

void crash_scan_stack(uintptr_t esp, uintptr_t ebp, const CrashModule *mods,
                      int nmods, const char *tag) {
  if (esp == 0)
    return;
  char hexline[512];
  int pos = 0;
  pos += std::snprintf(hexline + pos, sizeof(hexline) - pos,
                       "%s esp=0x%08X:", tag, static_cast<unsigned>(esp));
  for (int i = 0; i < 24 && pos < static_cast<int>(sizeof(hexline)) - 12; ++i) {
    uint32_t v = 0;
    if (!crash_safe_u32((esp & ~3u) + static_cast<uintptr_t>(i * 4), &v))
      break;
    pos += std::snprintf(hexline + pos, sizeof(hexline) - pos, " %08X",
                         static_cast<unsigned>(v));
  }
  crash_logf("%s", hexline);
  int hits = 0;
  for (int i = 0; i < 512 && hits < 96; ++i) {
    uint32_t v = 0;
    if (!crash_safe_u32((esp & ~3u) + static_cast<uintptr_t>(i * 4), &v))
      break;
    for (int m = 0; m < nmods; ++m) {
      if (v >= mods[m].base && v < mods[m].end) {
        crash_logf("%s #%03d [esp+0x%03X] %s+0x%X", tag, hits, i * 4,
                   mods[m].name, static_cast<unsigned>(v - mods[m].base));
        ++hits;
        break;
      }
    }
  }
  if (ebp != 0) {
    uintptr_t frame = ebp;
    for (int i = 0; i < 32; ++i) {
      uint32_t next = 0, ret = 0;
      if (!crash_safe_u32(frame, &next) || !crash_safe_u32(frame + 4, &ret) ||
          ret == 0)
        break;
      char where[128];
      crash_format_addr(ret, mods, nmods, where, sizeof(where));
      crash_logf("%s ebp#%02d frame=0x%08X ret=0x%08X %s", tag, i,
                 static_cast<unsigned>(frame), static_cast<unsigned>(ret),
                 where);
      if (next <= frame || next - frame > 0x100000)
        break;
      frame = next;
    }
  }
}

struct CrashRegs {
  uint32_t edi, esi, ebx, edx, ecx, eax, ebp, eip, eflags, esp;
};

// Read raw Windows x86 CONTEXT offsets (Wine fills this layout; mingw's
// header field order differs and shifts named fields by one)
CrashRegs crash_read_regs(const CONTEXT *c) {
  const auto *raw = reinterpret_cast<const uint8_t *>(c);
  auto rd = [raw](size_t off) {
    uint32_t v = 0;
    std::memcpy(&v, raw + off, sizeof(v));
    return v;
  };
  CrashRegs r{};
  r.edi = rd(0x9c);
  r.esi = rd(0xa0);
  r.ebx = rd(0xa4);
  r.edx = rd(0xa8);
  r.ecx = rd(0xac);
  r.eax = rd(0xb0);
  r.ebp = rd(0xb4);
  r.eip = rd(0xb8);
  r.eflags = rd(0xc0);
  r.esp = rd(0xc4);
  return r;
}

void crash_log_exception(EXCEPTION_POINTERS *ep, const char *tag) {
  if (ep == nullptr || ep->ExceptionRecord == nullptr ||
      ep->ContextRecord == nullptr)
    return;
  auto *er = ep->ExceptionRecord;
  static CrashModule mods[256];
  const int nmods = crash_collect_modules(mods, 256);
  CrashRegs r = crash_read_regs(ep->ContextRecord);
  char where[128];
  crash_format_addr(reinterpret_cast<uintptr_t>(er->ExceptionAddress), mods,
                    nmods, where, sizeof(where));
  uint32_t info[4] = {0, 0, 0, 0};
  for (unsigned i = 0; i < er->NumberParameters && i < 4; ++i)
    info[i] = static_cast<uint32_t>(er->ExceptionInformation[i]);
  crash_logf(
      "=== %s exception code=0x%08X addr=0x%08X %s tid=%u esp=0x%08X "
      "eip=0x%08X eax=0x%08X ebx=0x%08X ecx=0x%08X edx=0x%08X "
      "esi=0x%08X edi=0x%08X ebp=0x%08X eflags=0x%08X info=%d:"
      "0x%08X,0x%08X,0x%08X,0x%08X",
      tag, static_cast<unsigned>(er->ExceptionCode),
      static_cast<unsigned>(reinterpret_cast<uintptr_t>(er->ExceptionAddress)),
      where, static_cast<unsigned>(GetCurrentThreadId()),
      static_cast<unsigned>(r.esp), static_cast<unsigned>(r.eip),
      static_cast<unsigned>(r.eax), static_cast<unsigned>(r.ebx),
      static_cast<unsigned>(r.ecx), static_cast<unsigned>(r.edx),
      static_cast<unsigned>(r.esi), static_cast<unsigned>(r.edi),
      static_cast<unsigned>(r.ebp), static_cast<unsigned>(r.eflags),
      static_cast<int>(er->NumberParameters), info[0], info[1], info[2],
      info[3]);
  for (int i = 0; i < nmods; ++i)
    crash_logf("mod base=0x%08X size=0x%X %s",
               static_cast<unsigned>(mods[i].base),
               static_cast<unsigned>(mods[i].end - mods[i].base), mods[i].name);
  crash_scan_stack(r.esp, r.ebp, mods, nmods, tag);
}

LONG CALLBACK wmtk_veh(EXCEPTION_POINTERS *ep) {
  if (ep == nullptr || ep->ExceptionRecord == nullptr)
    return EXCEPTION_CONTINUE_SEARCH;
  const DWORD code = ep->ExceptionRecord->ExceptionCode;
  // First-chance fatal exceptions (VEH runs even when the game/wine SEH
  // later swallows them); skip debug/breakpoint noise
  if ((code & 0xF0000000u) != 0xC0000000u || code == EXCEPTION_BREAKPOINT ||
      code == EXCEPTION_SINGLE_STEP)
    return EXCEPTION_CONTINUE_SEARCH;
  static volatile LONG busy = 0;
  if (InterlockedCompareExchange(&busy, 1, 0) == 0) {
    crash_log_exception(ep, "VEH");
    InterlockedExchange(&busy, 0);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// Own unhandled-exception filter: logs fault + real stack from the exception
// context, then terminates cleanly
LONG WINAPI wmtk_unhandled_filter(EXCEPTION_POINTERS *ep) {
  if (ep == nullptr || ep->ExceptionRecord == nullptr ||
      ep->ContextRecord == nullptr)
    return EXCEPTION_CONTINUE_SEARCH;
  auto *er = ep->ExceptionRecord;
  auto *c = ep->ContextRecord;
  uint16_t old_cw = 0, old_sw = 0;
  uint32_t old_mx = 0;
  uint8_t old_env[28]{};
  __asm__ volatile("fnstcw %0" : "=m"(old_cw));
  __asm__ volatile("fnstsw %0" : "=m"(old_sw));
  __asm__ volatile("stmxcsr %0" : "=m"(old_mx));
  __asm__ volatile("fnstenv %0" : "=m"(old_env));
  uint16_t old_tag = 0;
  std::memcpy(&old_tag, old_env + 8, 2);
  uint16_t mask_cw = 0x027f;
  uint32_t mask_mx = 0x1f80;
  __asm__ volatile("fldcw %0" : : "m"(mask_cw));
  __asm__ volatile("ldmxcsr %0" : : "m"(mask_mx));

  crash_log_exception(ep, "UNHANDLED");
  crash_logf("FPU cw=0x%04X sw=0x%04X top=%u tag=0x%04X mxcsr=0x%08X", old_cw,
             old_sw, static_cast<unsigned>((old_sw >> 11) & 7), old_tag,
             old_mx);

  CrashRegs r = crash_read_regs(c);
  static CrashModule mods[256];
  const int nmods = crash_collect_modules(mods, 256);
  char where[128]{};
  crash_format_addr(reinterpret_cast<uintptr_t>(er->ExceptionAddress), mods,
                    nmods, where, sizeof(where));
  SPDLOG_CRITICAL(
      "wmtk: UNHANDLED exception code=0x{:08X} addr={} "
      "eip=0x{:08X} eax=0x{:08X} ebx=0x{:08X} ecx=0x{:08X} edx=0x{:08X} "
      "esi=0x{:08X} edi=0x{:08X} ebp=0x{:08X} esp=0x{:08X}",
      er->ExceptionCode, where, r.eip, r.eax, r.ebx, r.ecx, r.edx, r.esi, r.edi,
      r.ebp, r.esp);
  SPDLOG_CRITICAL("wmtk: faulting stack (full dump in .wmtk/logs/crash.log)");
  spdlog::default_logger()->flush();
  TerminateProcess(GetCurrentProcess(), er->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

} // namespace

// Called from IAT hooks on game ExitProcess/TerminateProcess/FatalAppExitA
void wmtk_log_process_exit(const char *api, uint32_t code) {
  static CrashModule mods[256];
  const int nmods = crash_collect_modules(mods, 256);
  uintptr_t esp = 0;
  __asm__ volatile("mov %%esp, %0" : "=r"(esp));
  uintptr_t ra = reinterpret_cast<uintptr_t>(__builtin_return_address(0));
  char rawhere[128];
  crash_format_addr(ra, mods, nmods, rawhere, sizeof(rawhere));
  crash_logf("=== PROCESS EXIT api=%s code=0x%X tid=%u esp=0x%08X ra=0x%08X %s",
             api != nullptr ? api : "?", static_cast<unsigned>(code),
             static_cast<unsigned>(GetCurrentThreadId()),
             static_cast<unsigned>(esp), static_cast<unsigned>(ra), rawhere);
  for (int i = 0; i < nmods; ++i)
    crash_logf("mod base=0x%08X size=0x%X %s",
               static_cast<unsigned>(mods[i].base),
               static_cast<unsigned>(mods[i].end - mods[i].base), mods[i].name);
  crash_scan_stack(esp, 0, mods, nmods, "exit");
  if (code == 0xC0000409) {
    // Static CRT __report_gsfailure saved the fault context at exe globals
    // (0x8d2578..0x8d2590): eip=[ebp+4], esp=&[ebp+8], ebp=[ebp]
    HMODULE exe = GetModuleHandleW(L"WALL-E.exe");
    if (exe != nullptr) {
      const uintptr_t base = reinterpret_cast<uintptr_t>(exe);
      auto rd = [base](uint32_t pref) {
        uint32_t v = 0;
        crash_safe_u32(base + (pref - 0x400000u), &v);
        return v;
      };
      const uint32_t gs_eip = rd(0x8d2580);
      const uint32_t gs_ebp = rd(0x8d257c);
      const uint32_t gs_esp = rd(0x8d258c);
      const uint32_t gs_efl = rd(0x8d2588);
      char gswhere[128];
      crash_format_addr(gs_eip, mods, nmods, gswhere, sizeof(gswhere));
      crash_logf("GS ctx eip=0x%08X %s ebp=0x%08X esp=0x%08X "
                 "eax=0x%08X ebx=0x%08X ecx=0x%08X edx=0x%08X "
                 "esi=0x%08X edi=0x%08X eflags=0x%08X",
                 gs_eip, gswhere, gs_ebp, gs_esp, rd(0x8d2578), rd(0x8d256c),
                 rd(0x8d2574), rd(0x8d2570), rd(0x8d2568), rd(0x8d2564),
                 gs_efl);
      crash_scan_stack(gs_esp, gs_ebp, mods, nmods, "gs");
    }
  }
  if (code == 0 && api != nullptr && _stricmp(api, "FatalAppExitA") != 0)
    SPDLOG_INFO("wmtk: {} code=0x{:X}", api, static_cast<unsigned>(code));
  else
    SPDLOG_CRITICAL("wmtk: {} code=0x{:X} (dump in .wmtk/logs/crash.log)",
                    api != nullptr ? api : "?", static_cast<unsigned>(code));
  spdlog::default_logger()->flush();
}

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

// --- Per-mod hook registry (see console.h): harvested after each mod
// loads so every mod's on_init/on_frame/on_imgui/on_command runs, instead
// of the last mod to assign wmtk.hooks.* winning
std::vector<ModHookFns> g_mod_hooks;

bool hook_fn_equal(const sol::object &a, const sol::object &b) {
  if (!a.is<sol::function>() || !b.is<sol::function>())
    return false;
  lua_State *L = theLua().lua_state();
  a.push();
  b.push();
  const int r = lua_rawequal(L, -1, -2);
  lua_pop(L, 2);
  return r != 0;
}

void harvest_mod_hooks() {
  static const char *kHookNames[4] = {"on_init", "on_frame", "on_imgui",
                                      "on_command"};
  static sol::object last_seen[4];
  sol::state &lua = theLua();
  ModHookFns entry;
  bool any = false;
  for (int i = 0; i < 4; ++i) {
    sol::object cur = lua["wmtk"]["hooks"][kHookNames[i]];
    if (!cur.is<sol::function>())
      cur = lua["wmtk"][kHookNames[i]];
    if (cur.is<sol::function>() && !hook_fn_equal(cur, last_seen[i])) {
      *hook_for(entry, kHookNames[i]) = cur.as<sol::function>();
      last_seen[i] = cur;
      any = true;
    }
  }
  if (any)
    g_mod_hooks.push_back(std::move(entry));
}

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
    const std::string::size_type slash = name.find_last_of("\\/");
    if (slash != std::string::npos)
      name = name.substr(slash + 1);
    if (name.size() > 4 && name.compare(name.size() - 4, 4, ".lua") == 0)
      name.resize(name.size() - 4);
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

// --- elapsed-since-start log timestamp: %P = seconds since logger creation
class elapsed_since_start_formatter final
    : public spdlog::custom_flag_formatter {
public:
  std::unique_ptr<spdlog::custom_flag_formatter> clone() const override {
    return std::make_unique<elapsed_since_start_formatter>(*this);
  }

  void format(const spdlog::details::log_msg &msg, const std::tm &,
              spdlog::memory_buf_t &dest) {
    const double secs =
        std::chrono::duration<double>(msg.time - start_).count();
    char buf[32];
    const int n = std::snprintf(buf, sizeof(buf), "%.3f", secs);
    for (int i = 0; i < n; i++)
      dest.push_back(buf[i]);
  }

private:
  spdlog::log_clock::time_point start_ = spdlog::log_clock::now();
};

// --- source tag: %s overridden (custom flags win over built-ins in
// pattern_formatter). Native lines print basename:line; Lua lines carry
// a mod tag filename + call-site line (see lua_caller_tag) and print
// tag:line (tag only when line is 0); no filename at all prints "lua"
class source_tag_formatter final : public spdlog::custom_flag_formatter {
public:
  std::unique_ptr<spdlog::custom_flag_formatter> clone() const override {
    return std::make_unique<source_tag_formatter>(*this);
  }

  void format(const spdlog::details::log_msg &msg, const std::tm &,
              spdlog::memory_buf_t &dest) {
    const char *file = msg.source.filename;
    if (file == nullptr || file[0] == '\0') {
      for (const char *p = "lua"; *p != '\0'; ++p)
        dest.push_back(*p);
      return;
    }
    const char *base = file;
    for (const char *p = file; *p != '\0'; ++p)
      if (*p == '\\' || *p == '/')
        base = p + 1;
    for (const char *p = base; *p != '\0'; ++p)
      dest.push_back(*p);
    if (msg.source.line > 0) {
      dest.push_back(':');
      char buf[16];
      const int n = std::snprintf(buf, sizeof(buf), "%d", msg.source.line);
      for (int i = 0; i < n; i++)
        dest.push_back(buf[i]);
    }
  }
};

void wmtk_init_logging_and_lua() {
  static bool done = false;
  if (done)
    return;
  done = true;

  auto console_sink =
      std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>();
  auto rotating_file_sink =
      std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
          ".wmtk/logs/wmtk.log", 1024ull * 1024ull * 1024ull, 5, true);
  auto ringbuffer_sink =
      std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(8192);

  auto logger = std::make_shared<spdlog::logger>(spdlog::logger(
      "wmtk_logger", {console_sink, rotating_file_sink, ringbuffer_sink}));
  // %+ pattern minus [%n] logger name, %P = seconds since logger creation
  // (unpadded), %L = stock short level (T/D/I/W/E/C/O),
  // %s = source_tag_formatter (file:line native, [mod:line] Lua)
  spdlog::pattern_formatter::custom_flags custom_flags;
  custom_flags.emplace('P', std::make_unique<elapsed_since_start_formatter>());
  custom_flags.emplace('s', std::make_unique<source_tag_formatter>());
  logger->set_formatter(std::make_unique<spdlog::pattern_formatter>(
      "[%P] [%L] [%s] %v", spdlog::pattern_time_type::local,
      spdlog::details::os::default_eol, std::move(custom_flags)));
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
  SPDLOG_INFO("Welcome to wmtk!");

  theSignalHandling();
  // Replace backward's handler (it deadlocks under Wine) with ours, which
  // logs the fault context + stack then terminates cleanly. VEH catches first
  // chance fatal exceptions before Wine/game SEH can swallow or exit silently
  if (AddVectoredExceptionHandler(1, wmtk_veh) == nullptr)
    SPDLOG_WARN("wmtk: AddVectoredExceptionHandler failed");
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
  trace::register_all(lua);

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
  // Snapshot hook slots: the pre-pass executes mod top-level code and
  // `function wmtk.hooks.on_imgui()` writes through the sandbox __index
  // into the real wmtk.hooks table; restoring stops harvest_mod_hooks
  // (real loads only) from registering the stale pre-pass closure as the
  // first-loaded mod's hook (double on_imgui when a later mod redefines it)
  sol::state &lua = theLua();
  static const char *kPrePassHookNames[4] = {"on_init", "on_frame", "on_imgui",
                                             "on_command"};
  sol::object saved_hooks[4];
  sol::object saved_root[4];
  for (int i = 0; i < 4; i++) {
    saved_hooks[i] = lua["wmtk"]["hooks"][kPrePassHookNames[i]];
    saved_root[i] = lua["wmtk"][kPrePassHookNames[i]];
  }
  auto restore_hooks = [&]() {
    for (int i = 0; i < 4; i++) {
      lua["wmtk"]["hooks"][kPrePassHookNames[i]] = saved_hooks[i];
      lua["wmtk"][kPrePassHookNames[i]] = saved_root[i];
    }
  };
  if (lua_pcall(L, 0, 0, 0) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk: mod '{}' _META pre-pass error ({}); "
                "treating as no dependencies",
                name, err ? err : "?");
    restore_hooks();
    lua_pop(L, 2); // error, env
    return deps;
  }
  restore_hooks();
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

// External mod DLLs: load every *.dll in mods/ before Lua mods so their
// registered mixin C handlers exist when Lua mods run
void load_mod_dlls(const std::wstring &mods_dir_w) {
  WIN32_FIND_DATAW fd;
  std::wstring pattern = join_path(mods_dir_w, L"*.dll");
  HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
  if (h == INVALID_HANDLE_VALUE)
    return;
  std::vector<std::wstring> files;
  do {
    if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      continue;
    files.push_back(fd.cFileName);
  } while (FindNextFileW(h, &fd));
  FindClose(h);
  std::sort(files.begin(), files.end());
  for (const auto &f : files) {
    const std::wstring full_w = join_path(mods_dir_w, f.c_str());
    const string full = wide_to_utf8(full_w.c_str());
    HMODULE mod = LoadLibraryW(full_w.c_str());
    if (mod == nullptr) {
      SPDLOG_ERROR("wmtk: mod dll {} load failed (error {})", full,
                   GetLastError());
      continue;
    }
    FARPROC proc = GetProcAddress(mod, "wmtk_mod_register");
    if (proc == nullptr)
      proc = GetProcAddress(mod, "_wmtk_mod_register");
    if (proc == nullptr) {
      SPDLOG_ERROR("wmtk: mod dll {} has no wmtk_mod_register export", full);
      FreeLibrary(mod);
      continue;
    }
    static WmtkApi api;
    static bool api_ready = false;
    if (!api_ready) {
      mixin::fill_mod_api(&api);
      api_ready = true;
    }
    auto reg = reinterpret_cast<WmtkModRegisterFn>(proc);
    reg(&api);
    SPDLOG_INFO("wmtk: mod dll {} loaded", wide_to_utf8(f.c_str()));
  }
}

struct mod_node {
  string name;           // file stem
  string path;           // full utf8 path
  std::vector<int> deps; // indices into the nodes vector (resolved deps only)
};

void load_mods_directory(const std::wstring &mods_dir_w) {
  auto mods_dir = wide_to_utf8(mods_dir_w.c_str());
  load_mod_dlls(mods_dir_w);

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
    if (run_lua_file(nodes[i].path)) {
      SPDLOG_INFO("wmtk: mod {} loaded", nodes[i].name);
      harvest_mod_hooks();
    }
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
  trace::install(args); // no-op unless --trace present (see trace.cpp)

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

  // Fire every mod's wmtk.hooks.on_init() (registry harvested at load;
  // call_lua also covers a hook defined outside mod loading)
  {
    int n_init = 0;
    for (auto &mh : g_mod_hooks)
      if (mh.on_init.is<sol::function>())
        ++n_init;
    SPDLOG_DEBUG("wmtk: {} mod on_init hook(s) registered", n_init);
  }
  call_lua("on_init");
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
  {
    static uint16_t last_cw = 0x027f;
    static uint16_t last_top = 0;
    static uint32_t last_mx = 0x1f80;
    uint16_t cw = 0, sw = 0;
    uint32_t mx = 0;
    uint8_t env[28]{};
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    __asm__ volatile("stmxcsr %0" : "=m"(mx));
    __asm__ volatile("fnstenv %0" : "=m"(env));
    uint16_t tag = 0;
    std::memcpy(&tag, env + 8, 2);
    uint16_t top = (sw >> 11) & 7;
    if (cw != last_cw || top != last_top || mx != last_mx || tag != 0xFFFF) {
      SPDLOG_DEBUG("wmtk: FPU after frame cw=0x{:04X} sw=0x{:04X} "
                   "tag=0x{:04X} top={} mxcsr=0x{:08X}",
                   cw, sw, tag, top, mx);
      last_cw = cw;
      last_top = top;
      last_mx = mx;
    }
  }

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
