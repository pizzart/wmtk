// input_api.cpp - action-record input hook and wmtk.input Lua API

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <tlhelp32.h>

#include <cctype>
#include <cstdint>
#include <cstring>
#include <string>
#include <tuple>
#include <vector>

#include <spdlog/spdlog.h>

#include "api/common/input_api.h"
#include "api/common/patch_asm.h"
#include "core/addr.h"
#include "core/mem.h"

using std::string;

// --- Compiled hook thunk (replaces the hand-emitted code cave)
// Entry: ESI = ActionRecord at sub_477740 head. Saves flags/GPRs, calls the
// C input_action_cb(records), restores state and replays the overwritten
// instructions (mov eax,[esi+0x40]; sub esp,8; push ebx; xor ebx,ebx)
extern "C" void wmtk_input_action_cb(uint32_t record);
extern "C" {
void *wmtk_input_hook_cont = nullptr;
}

extern "C" __attribute__((naked)) void wmtk_input_hook_stub() {
  __asm__ volatile("pushfl\n\t"
                   "pushal\n\t"
                   "pushl %esi\n\t"
                   "call _wmtk_input_action_cb\n\t"
                   "addl $4, %esp\n\t"
                   "popal\n\t"
                   "popfl\n\t"
                   "movl 0x40(%esi), %eax\n\t"
                   "subl $8, %esp\n\t"
                   "pushl %ebx\n\t"
                   "xorl %ebx, %ebx\n\t"
                   "jmp *_wmtk_input_hook_cont\n\t");
}

namespace input_api {
namespace {

constexpr int kSlots = 4;
constexpr int kActions = 128;
constexpr uintptr_t kActionUpdateVa = 0x477740;
constexpr size_t kStolenLen = 9;
constexpr uint8_t kSiteBytes[kStolenLen] = {0x8B, 0x46, 0x40, 0x83, 0xEC,
                                            0x08, 0x53, 0x33, 0xDB};

struct InputOverride {
  uint8_t block[kSlots];
  float value[kSlots][kActions];
  uint8_t enable[kSlots][kActions];
};

InputOverride g_input{};
bool g_any_active = false;
bool g_installed = false;
uintptr_t g_input_manager_var = 0;

struct ActionName {
  const char *name;
  int id;
};

constexpr ActionName kActionNames[] = {
    {"LEFT_ACTION", 0},
    {"RIGHT_ACTION", 1},
    {"UP_ACTION", 2},
    {"DOWN_ACTION", 3},
    {"CAMERA_LEFT_ACTION", 4},
    {"CAMERA_RIGHT_ACTION", 5},
    {"CAMERA_UP_ACTION", 6},
    {"CAMERA_DOWN_ACTION", 7},
    {"PAUSE_MODE", 8},
    {"INFOS", 9},
    {"CONTEXT", 10},
    {"JUMP", 11},
    {"CUBE", 12},
    {"LASER", 13},
    {"HUD", 14},
    {"FIRST_VIEW", 15},
    {"MUSIC", 16},
    {"VEH_ACCEL", 0x20},
    {"MENU_UP", 0x40},
    {"MENU_DOWN", 0x41},
    {"MENU_RIGHT", 0x42},
    {"MENU_LEFT", 0x43},
    {"MENU_VALID", 0x44},
    {"MENU_CANCEL", 0x45},
    {"MENU_BACK", 0x46},
    {"MENU_VALI2", 0x47},
    {"MENU_L1", 0x48},
    {"MENU_R1", 0x49},
    {"MENU_START", 0x4A},
    {"MENU_SELECT", 0x4B},
};

void refresh_active() {
  g_any_active = false;
  for (int slot = 0; slot < kSlots && !g_any_active; ++slot) {
    if (g_input.block[slot] != 0) {
      g_any_active = true;
      break;
    }
    for (int action = 0; action < kActions; ++action) {
      if (g_input.enable[slot][action] != 0) {
        g_any_active = true;
        break;
      }
    }
  }
}

bool valid_slot_action(int slot, int action) {
  return slot >= 0 && slot < kSlots && action >= 0 && action < kActions;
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

// sub_477740 updates one ActionRecord (ESI = record, stack arg dt)
// Apply per-slot raw action overrides/blocks before threshold/smoothing
void input_action_cb(uint32_t record) {
  if (!g_any_active || record < 0x10000 || g_input_manager_var == 0)
    return;
  uint32_t slot = 0;
  uint32_t action = 0;
  if (!mem_read<uint32_t>(record + 0x40, slot) ||
      !mem_read<uint32_t>(record + 0x44, action))
    return;
  if (slot >= kSlots || action >= kActions)
    return;
  const bool block = g_input.block[slot] != 0;
  const bool over = g_input.enable[slot][action] != 0;
  if (!block && !over)
    return;
  uint32_t mgr = 0;
  uint32_t packed = 0;
  uint32_t raw_base = 0;
  if (!mem_read<uint32_t>(g_input_manager_var, mgr) || mgr == 0 ||
      !mem_read<uint32_t>(mgr + 4, packed) ||
      !mem_read<uint32_t>(mgr + 8, raw_base) || raw_base == 0)
    return;
  if (slot >= (packed >> 14))
    return;
  const float value = block ? 0.0f : g_input.value[slot][action];
  const uintptr_t cell =
      static_cast<uintptr_t>(raw_base) + slot * 0x454 + 0xC + action * 8;
  mem_write<float>(cell, value);
  mem_write<uint8_t>(cell + 4, 0);
}

int resolve_action_obj(const sol::object &obj) {
  if (obj.is<string>())
    return action_id(obj.as<string>());
  if (obj.is<double>())
    return static_cast<int>(obj.as<double>());
  if (obj.is<int64_t>())
    return static_cast<int>(obj.as<int64_t>());
  return -1;
}

} // namespace

extern "C" void wmtk_input_action_cb(uint32_t record) {
  input_action_cb(record);
}

bool set_block(int slot, bool on) {
  if (slot < 0 || slot >= kSlots)
    return false;
  g_input.block[slot] = on ? 1 : 0;
  refresh_active();
  return true;
}

bool set_override(int slot, int action, float value) {
  if (!valid_slot_action(slot, action))
    return false;
  g_input.value[slot][action] = value;
  g_input.enable[slot][action] = 1;
  g_any_active = true;
  return true;
}

bool clear_override(int slot, int action) {
  if (!valid_slot_action(slot, action))
    return false;
  g_input.enable[slot][action] = 0;
  g_input.value[slot][action] = 0.0f;
  refresh_active();
  return true;
}

void clear_all() {
  std::memset(&g_input, 0, sizeof(g_input));
  g_any_active = false;
}

std::tuple<bool, float> get_override(int slot, int action) {
  if (!valid_slot_action(slot, action))
    return {false, 0.0f};
  return {g_input.enable[slot][action] != 0, g_input.value[slot][action]};
}

int action_id(const std::string &name) {
  string upper = name;
  for (char &ch : upper)
    ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
  for (const auto &entry : kActionNames) {
    if (upper == entry.name)
      return entry.id;
  }
  return -1;
}

bool install() {
  if (g_installed)
    return true;
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr) {
    SPDLOG_WARN("wmtk: input hook: exe module not resolved");
    return false;
  }
  const we::NamedAddress *gmp = we::find_named("g_inputManager");
  if (gmp == nullptr) {
    SPDLOG_WARN("wmtk: input hook: g_inputManager address missing");
    return false;
  }
  g_input_manager_var = addr_of(we::at(gmp->va));

  const uintptr_t site = addr_of(we::at(kActionUpdateVa));
  uint8_t cur[kStolenLen]{};
  for (size_t i = 0; i < kStolenLen; ++i) {
    if (!mem_read<uint8_t>(site + i, cur[i])) {
      SPDLOG_WARN("wmtk: input hook: site read failed at 0x{:08X}", site);
      return false;
    }
  }
  if (std::memcmp(cur, kSiteBytes, kStolenLen) != 0) {
    SPDLOG_WARN("wmtk: input hook: unexpected site bytes at 0x{:08X}", site);
    return false;
  }

  wmtk_input_hook_cont = reinterpret_cast<void *>(site + kStolenLen);
  string patch = patch_asm::encode_jmp(
      site, reinterpret_cast<uintptr_t>(&wmtk_input_hook_stub));
  patch.append(kStolenLen - patch.size(), '\x90');
  std::vector<HANDLE> held;
  suspend_other_threads(held);
  const bool ok = patch_asm::protect_write(site, patch.data(), patch.size());
  resume_threads(held);
  if (!ok) {
    SPDLOG_WARN("wmtk: input hook: site write failed");
    return false;
  }
  g_installed = true;
  SPDLOG_DEBUG("wmtk: input hook installed site=0x{:08X} stub=0x{:08X}", site,
               static_cast<unsigned>(
                   reinterpret_cast<uintptr_t>(&wmtk_input_hook_stub)));
  return true;
}

void register_all(sol::state &lua) {
  sol::table wmtk = lua["wmtk"];
  auto input = lua.create_table();

  // Block or unblock every action on an input slot (0 = P1, 1 = P2)
  // slot: input/device slot index (0..3), on: true blocks all actions
  input.set_function(
      "block", [](int slot, bool on) -> bool { return set_block(slot, on); });
  // Override one action's raw value for a slot (0..1; analog allowed)
  // slot: input/device slot index, action: id or name, value: raw value
  input.set_function(
      "override",
      [](int slot, const sol::object &action, double value) -> bool {
        const int id = resolve_action_obj(action);
        return id >= 0 && set_override(slot, id, static_cast<float>(value));
      });
  // Remove one action override for a slot
  // slot: input/device slot index, action: id or name
  input.set_function("clear", [](int slot, const sol::object &action) -> bool {
    const int id = resolve_action_obj(action);
    return id >= 0 && clear_override(slot, id);
  });
  // Remove all action blocks and overrides
  input.set_function("clear_all", []() { clear_all(); });
  // Read an action override as enabled, value
  // slot: input/device slot index, action: id or name
  input.set_function(
      "get",
      [](int slot, const sol::object &action) -> std::tuple<bool, double> {
        const int id = resolve_action_obj(action);
        if (id < 0)
          return {false, 0.0};
        auto [enabled, value] = get_override(slot, id);
        return {enabled, static_cast<double>(value)};
      });
  // Engine action id for an action name (-1 when unknown)
  // name: action name from Input/input.PC (case-insensitive)
  input.set_function("action_id",
                     [](const string &name) -> int { return action_id(name); });

  auto actions = lua.create_table();
  for (const auto &entry : kActionNames)
    actions[entry.name] = entry.id;
  input["actions"] = actions;

  wmtk["input"] = input;
}

} // namespace input_api
