// action_api.cpp - action state change hook and native callback registry

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <tlhelp32.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

#include "api/common/action_api.h"
#include "api/common/patch_asm.h"
#include "core/addr.h"
#include "core/mem.h"
#include "mod/mod_hooks.h"

using std::string;

// --- Compiled hook thunk (replaces the hand-emitted code cave)
// Entry: ESI = updated ActionRecord after sub_477740. Saves flags/GPRs,
// calls action_event_cb(record), restores state and replays the overwritten
// instructions (add edi,0x48; sub dword [esp+0x10],1)
extern "C" void wmtk_action_event_cb(uint32_t record);
extern "C" {
void *wmtk_action_hook_cont = nullptr;
}

extern "C" __attribute__((naked)) void wmtk_action_hook_stub() {
  __asm__ volatile("pushfl\n\t"
                   "pushal\n\t"
                   "pushl %esi\n\t"
                   "call _wmtk_action_event_cb\n\t"
                   "addl $4, %esp\n\t"
                   "popal\n\t"
                   "popfl\n\t"
                   "addl $0x48, %edi\n\t"
                   "subl $1, 0x10(%esp)\n\t"
                   "jmp *_wmtk_action_hook_cont\n\t");
}

namespace action_api {
namespace {

constexpr uintptr_t kPostUpdateVa = 0x41889F;
constexpr size_t kStolenLen = 8;
constexpr uint8_t kSiteBytes[kStolenLen] = {0x83, 0xC7, 0x48, 0x83,
                                            0x6C, 0x24, 0x10, 0x01};

struct CallbackEntry {
  int id;
  void (*fn)(int slot, int action, int held, float value);
};

std::mutex g_cb_mutex;
std::vector<CallbackEntry> g_callbacks;
int g_next_id = 1;
bool g_installed = false;

// Cached listener flags for the per-record fast path: check is one
// relaxed load instead of mutex + mod hook scan per record. Native
// count mirrors g_callbacks.size() under g_cb_mutex; Lua flag set by
// refresh_lua_listener() at mod load
std::atomic<int> g_native_count{0};
std::atomic<bool> g_lua_listener{false};
std::atomic<bool> g_any_listener{false};

void update_any_listener() {
  g_any_listener.store(g_lua_listener.load(std::memory_order_relaxed) ||
                           g_native_count.load(std::memory_order_relaxed) > 0,
                       std::memory_order_relaxed);
}

void suspend_other_threads(std::vector<HANDLE> &held) {
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return;
  THREADENTRY32 te{};
  te.dwSize = sizeof(te);
  const DWORD self = GetCurrentThreadId();
  const DWORD pid = GetCurrentProcessId();
  for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
    if (te.th32OwnerProcessID != pid || te.th32ThreadID == self)
      continue;
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
    if (h == nullptr)
      continue;
    if (SuspendThread(h) != static_cast<DWORD>(-1))
      held.push_back(h);
    else
      CloseHandle(h);
  }
  CloseHandle(snap);
}

void resume_threads(std::vector<HANDLE> &held) {
  for (HANDLE h : held) {
    ResumeThread(h);
    CloseHandle(h);
  }
}

void dispatch_callbacks(int slot, int action, int held, float value) {
  if (g_native_count.load(std::memory_order_relaxed) == 0)
    return;
  std::vector<void (*)(int, int, int, float)> fns;
  {
    std::lock_guard<std::mutex> lock(g_cb_mutex);
    fns.reserve(g_callbacks.size());
    for (const auto &cb : g_callbacks)
      fns.push_back(cb.fn);
  }
  for (auto fn : fns)
    fn(slot, action, held, value);
}

// InputPlatForm_Z::UpdateInput after sub_477740 call (0x41889f)
// ESI still holds the updated ActionRecord pointer
void action_event_cb(uint32_t record) {
  if (record < 0x10000)
    return;
  uint8_t pressed = 0;
  uint8_t released = 0;
  if (!mem_read<uint8_t>(record + 0x31, pressed) ||
      !mem_read<uint8_t>(record + 0x32, released))
    return;
  if (pressed == 0 && released == 0)
    return;
  if (!g_any_listener.load(std::memory_order_relaxed))
    return;
  const bool lua_hook = g_lua_listener.load(std::memory_order_relaxed);
  uint32_t slot = 0;
  uint32_t action = 0;
  uint8_t held = 0;
  float value = 0.0f;
  if (!mem_read<uint32_t>(record + 0x40, slot) ||
      !mem_read<uint32_t>(record + 0x44, action) ||
      !mem_read<uint8_t>(record + 0x30, held) ||
      !mem_read<float>(record + 0x2C, value))
    return;
  const int held_i = held != 0 ? 1 : 0;
  dispatch_callbacks(static_cast<int>(slot), static_cast<int>(action), held_i,
                     value);
  if (lua_hook)
    call_lua(HookId::Action, slot, action, held != 0,
             static_cast<double>(value));
}

} // namespace

extern "C" void wmtk_action_event_cb(uint32_t record) {
  action_event_cb(record);
}

bool install() {
  if (g_installed)
    return true;
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr) {
    SPDLOG_WARN("wmtk: action hook: exe module not resolved");
    return false;
  }
  const uintptr_t site = addr_of(we::at(kPostUpdateVa));
  uint8_t cur[kStolenLen]{};
  for (size_t i = 0; i < kStolenLen; ++i) {
    if (!mem_read<uint8_t>(site + i, cur[i])) {
      SPDLOG_WARN("wmtk: action hook: site read failed at 0x{:08X}", site);
      return false;
    }
  }
  if (std::memcmp(cur, kSiteBytes, kStolenLen) != 0) {
    SPDLOG_WARN("wmtk: action hook: unexpected site bytes at 0x{:08X}", site);
    return false;
  }

  wmtk_action_hook_cont = ptr_at<void>(site + kStolenLen);
  string patch = patch_asm::encode_jmp(
      site, reinterpret_cast<uintptr_t>(&wmtk_action_hook_stub));
  patch.append(kStolenLen - patch.size(), '\x90');
  std::vector<HANDLE> held;
  suspend_other_threads(held);
  const bool ok = patch_asm::protect_write(site, patch.data(), patch.size());
  resume_threads(held);
  if (!ok) {
    SPDLOG_WARN("wmtk: action hook: site write failed");
    return false;
  }
  g_installed = true;
  SPDLOG_DEBUG("wmtk: action hook installed site=0x{:08X} stub=0x{:08X}", site,
               static_cast<unsigned>(
                   reinterpret_cast<uintptr_t>(&wmtk_action_hook_stub)));
  return true;
}

int add_callback(void (*fn)(int slot, int action, int held, float value)) {
  if (fn == nullptr)
    return 0;
  int id = 0;
  {
    std::lock_guard<std::mutex> lock(g_cb_mutex);
    id = g_next_id++;
    g_callbacks.push_back({id, fn});
    g_native_count.store(static_cast<int>(g_callbacks.size()),
                         std::memory_order_relaxed);
  }
  update_any_listener();
  return id;
}

bool remove_callback(int id) {
  bool removed = false;
  {
    std::lock_guard<std::mutex> lock(g_cb_mutex);
    for (auto it = g_callbacks.begin(); it != g_callbacks.end(); ++it) {
      if (it->id == id) {
        g_callbacks.erase(it);
        removed = true;
        break;
      }
    }
    if (removed)
      g_native_count.store(static_cast<int>(g_callbacks.size()),
                           std::memory_order_relaxed);
  }
  if (removed)
    update_any_listener();
  return removed;
}

void refresh_lua_listener() {
  g_lua_listener.store(has_lua_hook(HookId::Action), std::memory_order_relaxed);
  update_any_listener();
}

} // namespace action_api
