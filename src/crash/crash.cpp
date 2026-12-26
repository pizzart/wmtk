// crash.cpp - crash diagnostics: raw crash.log writer, VEH, unhandled
// exception filter, backward signal handling and process-exit hook log

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include <tlhelp32.h>

#include <spdlog/spdlog.h>

#include "backward.hpp"
#include "api/lua/lua_state.h"
#include "core/addr.h"
#include "crash/crash.h"

namespace {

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
  if (VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) == 0)
    return false;
  if (mbi.State != MEM_COMMIT ||
      (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) != 0)
    return false;
  std::memcpy(out, ptr_at<const void>(addr), sizeof(*out));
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
  {
    const std::string ls = lua_state::crash_stack_str();
    const char *p = ls.c_str();
    while (*p != '\0') {
      const char *nl = std::strchr(p, '\n');
      const size_t len =
          nl != nullptr ? static_cast<size_t>(nl - p) : std::strlen(p);
      char line[1024];
      const size_t n = len < sizeof(line) - 32 ? len : sizeof(line) - 32;
      std::snprintf(line, sizeof(line), "%s lua: %.*s", tag,
                    static_cast<int>(n), p);
      crash_logf("%s", line);
      if (nl == nullptr)
        break;
      p = nl + 1;
    }
  }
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
  SPDLOG_CRITICAL("wmtk: lua stack at fault:\n{}",
                  lua_state::crash_stack_str());
  spdlog::default_logger()->flush();
  TerminateProcess(GetCurrentProcess(), er->ExceptionCode);
  return EXCEPTION_EXECUTE_HANDLER;
}

backward::SignalHandling &theSignalHandling() {
  static backward::SignalHandling sh;
  return sh;
}

} // namespace

namespace crash {

void init() {
  static bool done = false;
  if (done)
    return;
  done = true;

  theSignalHandling();
  // Replace backward's handler (it deadlocks under Wine) with ours, which
  // logs the fault context + stack then terminates cleanly. VEH catches first
  // chance fatal exceptions before Wine/game SEH can swallow or exit silently
  if (AddVectoredExceptionHandler(1, wmtk_veh) == nullptr)
    SPDLOG_WARN("wmtk: AddVectoredExceptionHandler failed");
  SetUnhandledExceptionFilter(wmtk_unhandled_filter);
}

void log_process_exit(const char *api, uint32_t code) {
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

} // namespace crash
