// wmtk hooks: dinput8.dll proxy + DX9 vtable/IAT hooks. SecuROM-safe
// never patches .text/.rdata; only the d3d9 IAT slot and heap COM vtables move

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d9.h>
#include <dinput.h>

#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <spdlog/spdlog.h>

#include <deque>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <vector>

#include <tlhelp32.h>

#include "api/common/patch_asm.h"
#include "core/addr.h"
#include "core/core.h"
#include "core/mem.h"
#include "crash/crash.h"
#include "hooks/hooks.h"
#include "hooks/hooks_internal.h"
#include "trace/trace.h"
#include "ui/ui.h"

using std::string;

// --- Generic IAT hook on WALL-E.exe

// Replace the IAT entry for `func` imported from `dll_name` inside `module`
// Returns the original function pointer via orig_out
bool iat_hook(HMODULE module, const char *dll_name, const char *func_name,
              void *new_fn, void **orig_out) {
  if (module == nullptr || new_fn == nullptr)
    return false;

  void *target = nullptr;
  {
    char lower[64];
    size_t n = strlen(dll_name);
    if (n >= sizeof(lower))
      return false;
    for (size_t i = 0; i <= n; ++i)
      lower[i] =
          static_cast<char>(tolower(static_cast<unsigned char>(dll_name[i])));
    HMODULE dll = GetModuleHandleA(lower);
    if (dll == nullptr)
      dll = LoadLibraryA(lower);
    if (dll == nullptr)
      return false;
    target = reinterpret_cast<void *>(GetProcAddress(dll, func_name));
    if (target == nullptr)
      return false;
  }

  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(module);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    return false;
  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(
      reinterpret_cast<uint8_t *>(module) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE)
    return false;

  auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (dir.VirtualAddress == 0)
    return false;

  auto *desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(
      reinterpret_cast<uint8_t *>(module) + dir.VirtualAddress);

  for (; desc->Name != 0; ++desc) {
    const char *name = reinterpret_cast<const char *>(
        reinterpret_cast<uint8_t *>(module) + desc->Name);
    if (_stricmp(name, dll_name) != 0)
      continue;

    auto *oft = reinterpret_cast<IMAGE_THUNK_DATA32 *>(
        reinterpret_cast<uint8_t *>(module) + (desc->OriginalFirstThunk
                                                   ? desc->OriginalFirstThunk
                                                   : desc->FirstThunk));
    auto *ft = reinterpret_cast<IMAGE_THUNK_DATA32 *>(
        reinterpret_cast<uint8_t *>(module) + desc->FirstThunk);

    for (size_t i = 0; oft[i].u1.AddressOfData != 0; ++i) {
      if (oft[i].u1.Ordinal & IMAGE_ORDINAL_FLAG32)
        continue;
      auto *ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME *>(
          reinterpret_cast<uint8_t *>(module) + oft[i].u1.AddressOfData);
      if (strcmp(reinterpret_cast<const char *>(ibn->Name), func_name) != 0)
        continue;

      void **slot = reinterpret_cast<void **>(&ft[i].u1.Function);
      DWORD old_protect = 0;
      if (!VirtualProtect(static_cast<void *>(slot), sizeof(void *),
                          PAGE_READWRITE, &old_protect))
        return false;
      if (orig_out != nullptr)
        *orig_out = *slot;
      *slot = new_fn;
      VirtualProtect(static_cast<void *>(slot), sizeof(void *), old_protect,
                     &old_protect);
      return true;
    }
    return false; // dll found but function not in its thunk list
  }
  return false;
}

// Like iat_hook but matches an ordinal-only import (XINPUT1_3 has no
// named imports in WALL-E.exe; XInputGetState is ordinal 2)
bool iat_hook_ordinal(HMODULE module, const char *dll_name, WORD ordinal,
                      void *new_fn, void **orig_out) {
  if (module == nullptr || new_fn == nullptr)
    return false;
  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(module);
  if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    return false;
  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(
      reinterpret_cast<uint8_t *>(module) + dos->e_lfanew);
  if (nt->Signature != IMAGE_NT_SIGNATURE)
    return false;
  auto &dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
  if (dir.VirtualAddress == 0)
    return false;
  auto *desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR *>(
      reinterpret_cast<uint8_t *>(module) + dir.VirtualAddress);
  for (; desc->Name != 0; ++desc) {
    const char *name = reinterpret_cast<const char *>(
        reinterpret_cast<uint8_t *>(module) + desc->Name);
    if (_stricmp(name, dll_name) != 0)
      continue;
    auto *oft = reinterpret_cast<IMAGE_THUNK_DATA32 *>(
        reinterpret_cast<uint8_t *>(module) + (desc->OriginalFirstThunk
                                                   ? desc->OriginalFirstThunk
                                                   : desc->FirstThunk));
    auto *ft = reinterpret_cast<IMAGE_THUNK_DATA32 *>(
        reinterpret_cast<uint8_t *>(module) + desc->FirstThunk);
    for (size_t i = 0; oft[i].u1.AddressOfData != 0; ++i) {
      if (!(oft[i].u1.Ordinal & IMAGE_ORDINAL_FLAG32) ||
          LOWORD(oft[i].u1.Ordinal) != ordinal)
        continue;
      void **slot = reinterpret_cast<void **>(&ft[i].u1.Function);
      DWORD old_protect = 0;
      if (!VirtualProtect(static_cast<void *>(slot), sizeof(void *),
                          PAGE_READWRITE, &old_protect))
        return false;
      if (orig_out != nullptr)
        *orig_out = *slot;
      *slot = new_fn;
      VirtualProtect(static_cast<void *>(slot), sizeof(void *), old_protect,
                     &old_protect);
      return true;
    }
    return false;
  }
  return false;
}

// --- Exit/abort logging hooks (game imports ExitProcess, TerminateProcess,
// FatalAppExitA from KERNEL32; static CRT abort/_exit funnel through these)

using ExitProcess_t = void(WINAPI *)(UINT);
using TerminateProcess_t = BOOL(WINAPI *)(HANDLE, UINT);
using FatalAppExitA_t = void(WINAPI *)(UINT, LPCSTR);

ExitProcess_t g_orig_exit_process = nullptr;
TerminateProcess_t g_orig_terminate_process = nullptr;
FatalAppExitA_t g_orig_fatal_app_exit = nullptr;

void WINAPI ExitProcess_hook(UINT code) {
  crash::log_process_exit("ExitProcess", static_cast<uint32_t>(code));
  if (g_orig_exit_process != nullptr) {
    g_orig_exit_process(code);
    for (;;)
      Sleep(1000);
  }
  TerminateProcess(GetCurrentProcess(), code);
}

BOOL WINAPI TerminateProcess_hook(HANDLE process, UINT code) {
  crash::log_process_exit("TerminateProcess", static_cast<uint32_t>(code));
  if (g_orig_terminate_process != nullptr)
    return g_orig_terminate_process(process, code);
  return FALSE;
}

void WINAPI FatalAppExitA_hook(UINT action, LPCSTR message) {
  crash::log_process_exit("FatalAppExitA", static_cast<uint32_t>(action));
  if (g_orig_fatal_app_exit != nullptr)
    g_orig_fatal_app_exit(action, message);
}

void install_exit_hooks(HMODULE exe) {
  void *orig = nullptr;
  if (iat_hook(exe, "KERNEL32.dll", "ExitProcess",
               reinterpret_cast<void *>(&ExitProcess_hook), &orig)) {
    g_orig_exit_process = reinterpret_cast<ExitProcess_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked ExitProcess (orig=0x{:08X})",
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(orig)));
  }
  orig = nullptr;
  if (iat_hook(exe, "KERNEL32.dll", "TerminateProcess",
               reinterpret_cast<void *>(&TerminateProcess_hook), &orig)) {
    g_orig_terminate_process = reinterpret_cast<TerminateProcess_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked TerminateProcess (orig=0x{:08X})",
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(orig)));
  }
  orig = nullptr;
  if (iat_hook(exe, "KERNEL32.dll", "FatalAppExitA",
               reinterpret_cast<void *>(&FatalAppExitA_hook), &orig)) {
    g_orig_fatal_app_exit = reinterpret_cast<FatalAppExitA_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked FatalAppExitA (orig=0x{:08X})",
                 static_cast<unsigned>(reinterpret_cast<uintptr_t>(orig)));
  }
}

// --- TSC command hook thunk (compiled, replaces the hand-emitted cave)
// Entry: EDI = command string. Realigns the stack, calls tsc_observe_cmd(edi),
// replays the overwritten instructions (mov eax,edi; lea edx,[eax+1]) and
// returns to the engine
extern "C" void wmtk_tsc_observe_cmd(const char *cmd);
extern "C" {
void *wmtk_tsc_hook_cont = nullptr;
}

extern "C" __attribute__((naked)) void wmtk_tsc_hook_stub() {
  __asm__ volatile("pushl %ebp\n\t"
                   "movl %esp, %ebp\n\t"
                   "andl $-16, %esp\n\t"
                   "subl $12, %esp\n\t"
                   "pushl %edi\n\t"
                   "call _wmtk_tsc_observe_cmd\n\t"
                   "leave\n\t"
                   "movl %edi, %eax\n\t"
                   "leal 1(%eax), %edx\n\t"
                   "jmp *_wmtk_tsc_hook_cont\n\t");
}

// --- COM vtable swap helper

namespace {

HWND g_orig_wndproc_owner = nullptr;
WNDPROC g_orig_wndproc = nullptr;

// --- WndProc subclass

LRESULT WINAPI WndProc_hook(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (wmtk_handle_wndproc(hWnd, msg, wParam, lParam))
    return 0;
  return CallWindowProcW(g_orig_wndproc, hWnd, msg, wParam, lParam);
}

} // namespace

namespace wmtk_hooks {

namespace {

// --- TSC command hook
// Observes every command reaching the engine parser Console_Z::InterpCommand
// (both exec paths funnel through it). The cave stub queues the line; core
// drains it to the log + wmtk.hooks.on_command

std::deque<string> &tsc_cmd_queue() {
  static std::deque<string> q;
  return q;
}
std::mutex g_tsc_cmd_mutex;
bool g_tsc_cmd_hook_installed = false;
// Consumer gate (log toggle or on_command hook, refreshed per frame by
// core drain; starts true so early commands queue until first frame)
// + atomic count so empty-queue drains skip the mutex
std::atomic<bool> g_tsc_consumer{true};
std::atomic<uint32_t> g_tsc_count{0};

void tsc_observe_cmd(const char *cmd) {
  if (cmd == nullptr || *cmd == '\0' ||
      !g_tsc_consumer.load(std::memory_order_relaxed))
    return;
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (tsc_cmd_queue().size() >= 4096) {
    tsc_cmd_queue().pop_front();
  } else {
    g_tsc_count.fetch_add(1, std::memory_order_relaxed);
  }
  tsc_cmd_queue().emplace_back(cmd);
}

} // namespace

extern "C" void wmtk_tsc_observe_cmd(const char *cmd) { tsc_observe_cmd(cmd); }

void install_tsc_command_hook() {
  if (g_tsc_cmd_hook_installed)
    return;
  we::resolve_exe_module();
  if (we::g_exe_module == nullptr)
    return;

  // Hook inside Console_Z::InterpCommand at 0x4765b4, right after it loads EDI
  // = cmd ptr (stack frame established, no caller-layout dependence). Patched
  // bytes MOV EAX,EDI / LEA EDX,[EAX+1]; resume at 0x4765b9
  const uintptr_t site = addr_of(we::at(0x4765b4));

  // Already patched (e.g. a previous install attempt succeeded)
  uint8_t b0 = 0;
  if (mem_read<uint8_t>(site, b0) && b0 == 0xE9) {
    g_tsc_cmd_hook_installed = true;
    return;
  }

  uint32_t w0 = 0;
  if (!mem_read<uint32_t>(site, w0) || w0 != 0x508DC78B ||
      !mem_read<uint8_t>(site + 4, b0) || b0 != 0x01) {
    SPDLOG_WARN("wmtk: tsc hook site bytes unexpected at 0x{:08X}", site);
    return;
  }

  // Compiled stub calls tsc_observe_cmd(edi) with a realigned stack, then
  // replays the relocated insns and jumps back
  wmtk_tsc_hook_cont = reinterpret_cast<void *>(site + 5);

  // The site patch is a non-atomic 5-byte write - suspend the other threads
  // briefly so none can execute a half-written JMP
  std::vector<HANDLE> held;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap != INVALID_HANDLE_VALUE) {
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
      if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (h != nullptr) {
          if (SuspendThread(h) != static_cast<DWORD>(-1))
            held.push_back(h);
          else
            CloseHandle(h);
        }
      }
    }
    CloseHandle(snap);
  }

  string patch = patch_asm::encode_jmp(
      site, reinterpret_cast<uintptr_t>(&wmtk_tsc_hook_stub));
  const bool ok = patch_asm::protect_write(site, patch.data(), patch.size());

  for (HANDLE h : held) {
    ResumeThread(h);
    CloseHandle(h);
  }

  if (!ok) {
    SPDLOG_WARN("wmtk: tsc hook: site write failed");
    return;
  }

  g_tsc_cmd_hook_installed = true;
  SPDLOG_DEBUG(
      "wmtk: tsc command hook installed site=0x{:08X} stub=0x{:08X}", site,
      static_cast<unsigned>(reinterpret_cast<uintptr_t>(&wmtk_tsc_hook_stub)));
}

// Pop the next command observed by the cave stub (main thread only)
// Returns false when nothing new arrived since the last call
bool pop_tsc_command(string &out) {
  if (g_tsc_count.load(std::memory_order_relaxed) == 0)
    return false;
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (tsc_cmd_queue().empty())
    return false;
  out = std::move(tsc_cmd_queue().front());
  tsc_cmd_queue().pop_front();
  g_tsc_count.fetch_sub(1, std::memory_order_relaxed);
  return true;
}

void set_tsc_consumer(bool on) {
  g_tsc_consumer.store(on, std::memory_order_relaxed);
}

} // namespace wmtk_hooks

// Subclass the game window so ImGui gets input and ~ toggles the overlay
// Safe to call every frame; no-ops once installed
void wmtk_ensure_input_hook() {
  if (g_orig_wndproc != nullptr || we::g_hwnd == nullptr)
    return;
  g_orig_wndproc_owner = we::g_hwnd;
  g_orig_wndproc = fn_from_addr<WNDPROC>(static_cast<uintptr_t>(
      SetWindowLongPtrW(we::g_hwnd, GWLP_WNDPROC,
                        static_cast<LONG_PTR>(addr_of(&WndProc_hook)))));
  if (g_orig_wndproc != nullptr)
    SPDLOG_DEBUG("wmtk: WndProc subclassed on hwnd=0x{:X}",
                 static_cast<unsigned>(addr_of(we::g_hwnd)));
  else
    SPDLOG_WARN("wmtk: SetWindowLongPtrW failed (err={})", GetLastError());
}

namespace wmtk_hooks {

bool install() {
  HMODULE exe = GetModuleHandleW(L"WALL-E.exe");
  if (exe == nullptr) {
    SPDLOG_ERROR("wmtk: WALL-E.exe module not found");
    return false;
  }

  install_exit_hooks(exe);
  install_d3d_hooks(exe);
  install_di_hooks(exe);

  SPDLOG_DEBUG("wmtk: hooks installed (tsc_state=0x{:08X})",
               static_cast<unsigned>(addr_of(we::tsc_state())));
  return true;
}

void shutdown() {
  trace::stop(); // close zstd frame cleanly on process exit (no-op if idle)
  ui::shutdown();
  // Best effort: restore WndProc if we still own it
  if (g_orig_wndproc != nullptr && g_orig_wndproc_owner != nullptr) {
    SetWindowLongPtrW(g_orig_wndproc_owner, GWLP_WNDPROC,
                      reinterpret_cast<LONG_PTR>(g_orig_wndproc));
    g_orig_wndproc = nullptr;
  }
  wmtk_d3d_restore_vtable();
}

} // namespace wmtk_hooks
