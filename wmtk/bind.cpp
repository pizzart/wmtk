// wmtk Lua bindings — thin primitives only.
//
// Exposed to Lua (see mods/coop.lua and mods/patches.lua for usage):
//   wmtk.exec(cmd)                     run a TSC/console command line
//   wmtk.remove_all_dialogs()          destroy in-game HUD dialog lists
//   wmtk.current_world()               active level name (nil if unknown)
//   wmtk.set_world(name|nil)           override the detected world name
//   wmtk.world_active()                is the cached world object live?
//   wmtk.invalidate_world()            drop the cached world object
//   wmtk.engine_ready()                true once script/level globals are live
//   wmtk.teleport(x,y,z[,slot])        move player(s) to a position; returns
//                                      count teleported (-1 on failure)
//   wmtk.teleport_engine(x,y,z[,slot[,set_spawn]])
//                                      teleport via the engine's own request
//                                      (no rubber-band); set_spawn = make the
//                                      destination the respawn point
//   wmtk.addr(name)                    runtime VA of a named global/function
//   wmtk.ptr(name)                     dereferenced pointer of a named global
//   (0 if null) wmtk.mem.read_u8/u16/u32/i32/f32/f64/ptr/str/bytes(addr, ...)
//   wmtk.mem.write_u8/u16/u32/i32/f32/f64/ptr(addr, value)
//   wmtk.patch.jmp/jz/nop/u32/hex(...) x86 patch encoders
//   wmtk.patch.code_cave(n)            executable scratch space for patches
//   wmtk.hwnd() / wmtk.d3d_device()    render-window / device pointers
//
// Callbacks invoked by wmtk.cpp (set them in a mod):
//   wmtk.on_init()                     once, when engine globals are live
//   wmtk.on_frame(dt_seconds)          every rendered frame
//   wmtk.hooks.on_command(cmd)         every TSC/console command run

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <iterator>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "addr.h"
#include "bind.h"
#include "imgui_bind.h"

#include <tlhelp32.h>

namespace {

uintptr_t as_addr(sol::object obj) {
  // Accept integer or number; Lua numbers are doubles, addresses < 2^53.
  if (obj.is<double>())
    return static_cast<uintptr_t>(obj.as<double>());
  if (obj.is<int64_t>())
    return static_cast<uintptr_t>(obj.as<int64_t>());
  return 0;
}

template <typename T> bool mem_read(uintptr_t addr, T &out) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(&out, reinterpret_cast<const void *>(addr), sizeof(T));
  return true;
}

template <typename T> bool mem_write(uintptr_t addr, T value) {
  if (addr == 0)
    return false;
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
      mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  memcpy(reinterpret_cast<void *>(addr), &value, sizeof(T));
  return true;
}

struct NamedAddress {
  const char *name;
  uintptr_t va;   // preferred-image VA (0x400000-based)
  bool is_global; // true -> address of pointer variable; false -> code VA
};

// Keep in sync with addr.h.
const NamedAddress kNamedAddresses[] = {
    // global pointer variables (deref with wmtk.ptr / wmtk.mem)
    {"tsc_state", 0x92e738, true},
    {"game_data", 0x92e74c, true},
    {"level", 0x92e740, true},
    {"renderer", 0x92e73c, true},
    {"split_mgr", 0x92e764, true},
    {"fade_mgr", 0x92e780, true},
    // functions
    {"exec_script", 0x476580, false},
    {"exec_tsc", 0x4546b0, false},
    {"game_sprintf", 0x77803a, false},
    {"str_upper", 0x7aa98d, false},
    // command handlers (informational)
    {"fn_PlayLevelMulti", 0x6a7290, false},
    {"fn_PlayLevel", 0x6a9590, false},
    {"fn_SwitchGameToMUlti", 0x4c6570, false},
    {"fn_SwitchGameToMono", 0x4c64d0, false},
    {"fn_AddGamePlayer", 0x4c6160, false},
    {"fn_ActivateGamePlayer", 0x4c6420, false},
    {"fn_RemoveGamePlayer", 0x4c62c0, false},
    {"fn_DeactivateGamePlayer", 0x4c6a10, false},
    {"fn_SetSplitType", 0x425330, false},
    {"fn_SetWorldToSplit", 0x425390, false},
    {"fn_WinInput_vfunc_23", 0x5a2510, false},
};

const NamedAddress *find_named(const char *name) {
  for (const auto &e : kNamedAddresses)
    if (strcmp(e.name, name) == 0)
      return &e;
  return nullptr;
}

uintptr_t named_addr(const char *name) {
  we::resolve_exe_module();
  const NamedAddress *e = find_named(name);
  if (e == nullptr)
    return 0;
  return reinterpret_cast<uintptr_t>(we::at(e->va));
}

// ---------------------------------------------------------------------------
// Dialog cleanup before a level reload.
//
// PlayLevel/PlayLevelMulti tears the current level down while the in-game HUD
// dialogs still exist. Those dialogs (ResGame.tsc: Minimap, Walle/EveLifeGauge,
// LaserGauge, LaserTarget, ...) are children of the InGamePlayer_G agent and
// cache level-object handles that the teardown invalidates. Their per-frame
// update resolves such a handle to 0 and copies through it unchecked:
//   Dialog_Minimap::vfunc_23 -> sub_739840 -> sub_73b2b0 -> sub_704e30
// and sub_704e30 does `REP MOVSD` from this+4 with this == NULL -> AV.
//
// The game's own pause-menu level change destroys the dialog lists first
// (MenuManager_G::vfunc_40 -> "RemoveAllDialogs %d" -> BaseInGameDatas_G::
// vfunc_19), so do the same before running a PlayLevel command of ours.
//
// Agents are found by walking the level manager's handle table (level+0x8,
// 0x10-byte entries) and keeping the ones whose vtable slot 0x4c is one of the
// engine's dialog-list clear vfuncs. No handle refcounts are touched and every
// pointer is validated with VirtualQuery before use.
// ---------------------------------------------------------------------------

bool region_ok(const void *p, size_t n) {
  MEMORY_BASIC_INFORMATION mbi{};
  if (VirtualQuery(p, &mbi, sizeof(mbi)) == 0)
    return false;
  if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
    return false;
  const uintptr_t start = reinterpret_cast<uintptr_t>(p);
  const uintptr_t end =
      reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
  return start + n <= end;
}

constexpr uintptr_t kDialogAgentVfuncs[] = {
    0x632430, // BaseInGameDatas_G::vfunc_19
    0x6384d0, // FrontGlobalInGameData_G::vfunc_19 (resGIGD.tsc)
    0x638d50, // InGamePlayer_G::vfunc_19 (ResGame.tsc HUD)
    0x706ac0, // MenuManager_G::vfunc_19 (menus)
};

bool is_dialog_agent(void *obj) {
  if (!region_ok(obj, 0xa0))
    return false;
  auto *vt = *reinterpret_cast<uintptr_t *const *>(obj);
  if (vt == nullptr || !region_ok(vt, 0x50))
    return false;
  const uintptr_t slot = vt[0x4c / 4];
  for (uintptr_t v : kDialogAgentVfuncs)
    if (slot == reinterpret_cast<uintptr_t>(we::at(v)))
      return true;
  return false;
}

int clear_dialog_agents() {
  void *lvl = we::level();
  if (lvl == nullptr || we::clear_agent_dialogs == nullptr)
    return 0;

  auto *tbl = *reinterpret_cast<uint8_t **>(static_cast<uint8_t *>(lvl) + 0x8);
  if (tbl == nullptr)
    return 0;

  int cleared = 0;
  for (uint32_t slot = 1; slot < 0x2000; ++slot) {
    uint8_t *e = tbl + slot * 0x10;
    if (!region_ok(e, 0x10))
      break;
    const uint8_t tag = e[0];
    if (tag == 0)
      continue; // free slot
    const uint8_t flags = e[1];
    const uint16_t fw = *reinterpret_cast<uint16_t *>(e + 0xe);
    if (fw < 0x8000 && (flags & 3) >= 2)
      continue; // engine slow-resolve path, entry+4 is not the object
    void *obj = *reinterpret_cast<void **>(e + 4);
    if (!is_dialog_agent(obj))
      continue;
    auto *bytes = static_cast<uint8_t *>(obj);
    const uint32_t before = *reinterpret_cast<uint32_t *>(bytes + 0x98) >> 14;
    we::clear_agent_dialogs(obj);
    const uint32_t after = *reinterpret_cast<uint32_t *>(bytes + 0x98) >> 14;
    SPDLOG_INFO("wmtk.clear_dialogs: slot=0x{:X} obj=0x{:08X} dialogs {} -> {}",
                slot, static_cast<unsigned>(reinterpret_cast<uintptr_t>(obj)),
                before, after);
    ++cleared;
  }
  return cleared;
}

bool starts_with_ci(const std::string &s, const char *prefix) {
  const size_t n = strlen(prefix);
  if (s.size() < n)
    return false;
  for (size_t i = 0; i < n; ++i) {
    const unsigned char a = static_cast<unsigned char>(s[i]);
    const unsigned char b = static_cast<unsigned char>(prefix[i]);
    const unsigned char la = (a >= 'A' && a <= 'Z') ? a + 32 : a;
    const unsigned char lb = (b >= 'A' && b <= 'Z') ? b + 32 : b;
    if (la != lb)
      return false;
  }
  return true;
}

// ---------------------------------------------------------------------------
// World detection.
//
// The loaded world object stores its name inline at +0x2A (and +0x21) and is
// the only world object in the level manager flagged at +0x14. The fast path
// is the handle at game_data+0x4D4 resolved through the level manager (the
// same path SetSPLIT uses). When that misses (menu/loading), fall back to
// scanning committed memory for the known level names and validating the
// enclosing object layout. The scan is rate-limited to one pass per 10s.
// ---------------------------------------------------------------------------

constexpr const char *kWorldNames[] = {
    "CH_EXAMP", "CH_MEMO",  "CH_SHOOT", "CH_SIMON", "CO_JUNK",  "CO_PLAHI",
    "CO_PLANT", "HB_AXIOM", "HB_EARTH", "MG_BUTT",  "MG_FROG",  "MG_MO1",
    "MG_MO2",   "MG_POD",   "MG_SHIP",  "MP_FROG",  "MP_RACE",  "MP_SHOOT",
    "PG_ERASE", "PG_HUB",   "PG_TANK",  "PU_CAPT",  "PZ_BOSS",  "PZ_CHARM",
    "PZ_ERASE", "SL_JUNK",  "SL_SHIP",  "SL_TRUCK", "TU_AXIOM", "TU_EARTH",
    "WO_AXIOM", "WO_EARTH", "WO_EXTIN", "WO_FINAL", "WO_SPACE",
};

struct WorldObject {
  std::string name;
  uintptr_t obj = 0;
};

uintptr_t world_state_obj = 0;   // cached world object
std::string world_state_name;    // cached world name
bool world_state_manual = false; // set_world() override active
ULONGLONG world_last_scan = 0;   // GetTickCount64 of the last memory scan

bool read_cstr(uintptr_t addr, size_t maxlen, std::string &out) {
  if (addr == 0 || maxlen == 0)
    return false;
  out.clear();
  for (size_t i = 0; i < maxlen; ++i) {
    char c = 0;
    if (!mem_read<char>(addr + i, c) || c == '\0')
      return !out.empty();
    out.push_back(c);
  }
  return !out.empty();
}

// Walk committed memory for exact token matches against `want`.
template <typename Fn>
void scan_known_tokens(const std::unordered_set<std::string> &want,
                       Fn &&on_hit) {
  auto is_tok = [](uint8_t c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           (c >= '0' && c <= '9') || c == '_';
  };
  int hits = 0;
  uintptr_t addr = 0x10000;
  MEMORY_BASIC_INFORMATION mbi{};
  while (addr < 0x7ffe0000 && hits < 8192) {
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0)
      break;
    uintptr_t base = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
    uintptr_t end = base + mbi.RegionSize;
    bool readable =
        mbi.State == MEM_COMMIT &&
        !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) &&
        (mbi.Protect &
         (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE |
          PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY));
    if (readable) {
      const uint8_t *p = reinterpret_cast<const uint8_t *>(base);
      const size_t n = static_cast<size_t>(mbi.RegionSize);
      size_t i = 0;
      while (i < n && hits < 8192) {
        if (!is_tok(p[i]) || (i > 0 && is_tok(p[i - 1]))) {
          ++i;
          continue;
        }
        char buf[40];
        int bl = 0;
        size_t j = i;
        while (j < n && bl < 39 && is_tok(p[j])) {
          buf[bl++] = static_cast<char>(p[j]);
          ++j;
        }
        buf[bl] = '\0';
        if (bl >= 4 && j < n && p[j] == '\0' && want.count(buf) != 0) {
          on_hit(std::string(buf), base + i);
          ++hits;
        }
        i = (j > i) ? j : i + 1;
      }
    }
    if (end <= addr)
      break;
    addr = end;
  }
}

std::vector<WorldObject> find_world_objects() {
  we::resolve_exe_module();
  std::unordered_set<std::string> want(std::begin(kWorldNames),
                                       std::end(kWorldNames));
  std::vector<WorldObject> out;
  std::unordered_set<uintptr_t> seen;
  const uintptr_t image = we::g_exe_module
                              ? reinterpret_cast<uintptr_t>(we::g_exe_module)
                              : we::g_exe_base;

  scan_known_tokens(want, [&](const std::string &name, uintptr_t str_addr) {
    for (uintptr_t off : {0x2a, 0x21}) {
      const uintptr_t obj = str_addr - off;
      if (obj == 0 || obj % 8 != 0 || seen.count(obj) != 0)
        continue;
      uint32_t vt = 0;
      uint32_t f10 = 0;
      std::string nm;
      if (!mem_read<uint32_t>(obj, vt) || !mem_read<uint32_t>(obj + 0x10, f10))
        continue;
      if (vt < image || vt >= image + 0x8000000 || f10 >= 0x1000)
        continue;
      if (!read_cstr(obj + off, 32, nm) || nm != name)
        continue;
      seen.insert(obj);
      out.push_back({name, obj});
      break;
    }
  });

  std::sort(out.begin(), out.end(),
            [](const WorldObject &a, const WorldObject &b) {
              return a.name < b.name;
            });
  return out;
}

bool world_obj_valid() {
  if (world_state_obj == 0 || world_state_name.empty())
    return false;
  uint32_t active = 0;
  std::string nm;
  return mem_read<uint32_t>(world_state_obj + 0x14, active) && active != 0 &&
         read_cstr(world_state_obj + 0x2a, 32, nm) && nm == world_state_name;
}

bool find_active_world(std::string &name) {
  std::vector<std::string> flagged;
  uintptr_t flagged_obj = 0;
  for (const WorldObject &c : find_world_objects()) {
    uint32_t active = 0;
    if (!mem_read<uint32_t>(c.obj + 0x14, active) || active == 0)
      continue;
    flagged.push_back(c.name);
    if (flagged_obj == 0)
      flagged_obj = c.obj;
  }
  if (flagged.empty())
    return false;
  if (flagged.size() > 1) {
    std::string list;
    for (const auto &n : flagged) {
      if (!list.empty())
        list += ", ";
      list += n;
    }
    SPDLOG_INFO("wmtk: multiple active worlds? {}", list);
  }
  world_state_obj = flagged_obj;
  world_state_name = flagged.front();
  world_state_manual = false;
  name = world_state_name;
  return true;
}

std::string current_world_impl() {
  if (world_state_manual && !world_state_name.empty())
    return world_state_name;
  if (world_obj_valid())
    return world_state_name;
  world_state_obj = 0;

  void *gd = we::game_data();
  if (gd != nullptr && we::level() != nullptr &&
      we::resolve_handle != nullptr) {
    uint32_t handle = 0;
    if (mem_read<uint32_t>(reinterpret_cast<uintptr_t>(gd) + 0x4d4, handle) &&
        handle != 0) {
      const uint32_t obj = we::resolve_handle(we::level(), &handle);
      if (obj != 0) {
        std::string nm;
        if (read_cstr(obj + 0x2a, 64, nm) && !nm.empty()) {
          world_state_obj = obj;
          world_state_name = nm;
          return nm;
        }
        SPDLOG_DEBUG("wmtk: world obj=0x{:X} but name empty",
                     static_cast<unsigned>(obj));
      } else {
        SPDLOG_DEBUG("wmtk: world resolve failed handle=0x{:X}",
                     static_cast<unsigned>(handle));
      }
    }
  }

  const ULONGLONG now = GetTickCount64();
  if (now - world_last_scan >= 10000) {
    world_last_scan = now;
    std::string w;
    if (find_active_world(w))
      return w;
  }
  return world_state_name;
}

void set_world_impl(sol::optional<std::string> name) {
  world_state_manual = name.has_value();
  world_state_name = name.value_or("");
  world_state_obj = 0;
  SPDLOG_INFO("wmtk: world override = {}",
              world_state_manual ? world_state_name : std::string("nil"));
}

// ---------------------------------------------------------------------------
// Per-slot player access — the same walk the engine does in sub_6b3740
// (the generic "give me player N" helper, 313 callers) and sub_6b2240
// ("how many players are active").
//
//   split_mgr+0x18 >> 14   number of loaded WORLDS (packed count)  <-- NOT players
//   split_mgr+0x1c         array of world handles
//   world        = resolve_handle(level, &worldHandles[i])
//   world+0x164  = number of PLAYERS in that world (sub_6b2240 reads exactly
//                  this from world[0])
//   world+0x128  = pointer to the per-slot handle array (one dword per player)
//   mid          = resolve_handle(level, world+0x128 + slot*4)  <-- slot index!
//   move agent   = resolve_handle(level, mid+0x70)        (PlayerMove_G)
//   pawn         = *(agent+0x4a4)                         (P_WALLE)
//   entity       = resolve_handle(level, pawn+0x58)
//
// Earlier versions used world+0x128 with the slot *ignored* and treated
// split_mgr+0x18>>14 as the player count, so only slot 0 of the first world
// (i.e. player 1) was ever addressed — the reason multiplayer teleports only
// moved the first player.
constexpr int k_max_players = 4; // engine MAX_NUMBER_OF_PLAYERS

// The engine's player-N accessor (sub_6b3740 @ 0x6b3740): scan the loaded
// worlds and return the first live player object at index `slot0`.
// `world_out` (optional) receives the world object that owned it.
uint32_t find_player_mid(int slot0, uintptr_t *world_out) {
  if (world_out != nullptr)
    *world_out = 0;
  if (slot0 < 0 || slot0 >= k_max_players)
    return 0;
  if (!we::engine_ready() || we::split_mgr() == nullptr ||
      we::resolve_handle == nullptr)
    return 0;

  const uintptr_t sm = reinterpret_cast<uintptr_t>(we::split_mgr());
  uint32_t packed = 0, arr = 0;
  if (!mem_read<uint32_t>(sm + 0x18, packed) ||
      !mem_read<uint32_t>(sm + 0x1c, arr) || arr == 0)
    return 0;
  const int worlds = static_cast<int>(packed >> 14);
  for (int w = 0; w < worlds; ++w) {
    const uint32_t world = we::resolve_handle(
        we::level(), reinterpret_cast<const uint32_t *>(arr + w * 4));
    if (world == 0)
      continue;
    uint32_t slots = 0;
    if (!mem_read<uint32_t>(world + 0x128, slots) || slots == 0)
      continue;
    const uintptr_t entry = slots + static_cast<uintptr_t>(slot0) * 4;
    uint32_t handle = 0;
    if (!mem_read<uint32_t>(entry, handle) || handle == 0)
      continue;
    const uint32_t mid = we::resolve_handle(
        we::level(), reinterpret_cast<const uint32_t *>(entry));
    if (mid != 0) {
      if (world_out != nullptr)
        *world_out = world;
      return mid;
    }
  }
  return 0;
}

// Returns the number of active players (0 when the level isn't live).
// Primary source is world+0x164 (what sub_6b2240 returns); if that looks
// wrong we count the live slots instead.
int player_count_impl() {
  if (we::engine_ready() && we::split_mgr() != nullptr &&
      we::resolve_handle != nullptr) {
    const uintptr_t sm = reinterpret_cast<uintptr_t>(we::split_mgr());
    uint32_t packed = 0, arr = 0;
    if (mem_read<uint32_t>(sm + 0x18, packed) &&
        mem_read<uint32_t>(sm + 0x1c, arr) && arr != 0 &&
        (packed >> 14) != 0) {
      const uint32_t world = we::resolve_handle(
          we::level(), reinterpret_cast<const uint32_t *>(arr));
      uint32_t n = 0;
      if (world != 0 && mem_read<uint32_t>(world + 0x164, n) && n > 0 &&
          n <= static_cast<uint32_t>(k_max_players))
        return static_cast<int>(n);
    }
  }
  // Fallback: count the contiguous live slots (player 1 must exist).
  int n = 0;
  while (n < k_max_players && find_player_mid(n, nullptr) != 0)
    ++n;
  return n;
}

// Resolve the per-slot object chain shared by teleport_impl,
// teleport_engine_impl and debug_player_impl. `slot0` is 0-based.
// Returns false when any link fails. Out-params are runtime addresses (0 on
// failure for that link).
bool player_chain(int slot0, uintptr_t &player, uintptr_t &mid,
                  uintptr_t &agent, uintptr_t &entity) {
  player = mid = agent = entity = 0;
  const uint32_t mid_obj = find_player_mid(slot0, &player);
  if (mid_obj == 0)
    return false;
  mid = mid_obj;

  const uint32_t ag = we::resolve_handle(
      we::level(), reinterpret_cast<const uint32_t *>(mid_obj + 0x70));
  if (ag == 0)
    return false;
  agent = ag;

  // The mover entity: *(agent+0x4a4) is a pointer whose +0x58 holds a handle
  // (sub_613354: sub_586a70(level, *(v8+0x4a4)+0x58) -> goal object).
  uint32_t p4a4 = 0;
  if (mem_read<uint32_t>(agent + 0x4a4, p4a4) && p4a4 != 0) {
    entity = we::resolve_handle(
        we::level(), reinterpret_cast<const uint32_t *>(p4a4 + 0x58));
  }
  return true;
}

// Returns the number of player slots teleported, or -1 on bad args/state.
int teleport_impl(double x, double y, double z, sol::optional<int> slot) {
  const int count = player_count_impl();
  if (count <= 0)
    return -1;

  const int first = slot.value_or(0);
  const int last = slot.has_value() ? first : count - 1;
  if (first < 0 || last >= count)
    return -1;

  int done = 0;
  for (int i = first; i <= last; ++i) {
    uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
    if (!player_chain(i, player, mid, agent, entity) || agent == 0)
      continue;

    // Authoritative position node (CreaturesMove_G::vfunc_13 @ 0x5efb10):
    //   node = *(*(agent + 0x4a8) + 0x78); pos at node + 0x30/0x34/0x38.
    uint32_t p4a8 = 0, node = 0;
    if (!mem_read<uint32_t>(agent + 0x4a8, p4a8) || p4a8 == 0 ||
        !mem_read<uint32_t>(p4a8 + 0x78, node) || node == 0)
      continue;

    const float fx = static_cast<float>(x);
    const float fy = static_cast<float>(y);
    const float fz = static_cast<float>(z);
    if (!mem_write<float>(node + 0x30, fx) ||
        !mem_write<float>(node + 0x34, fy) ||
        !mem_write<float>(node + 0x38, fz))
      continue;
    ++done;
  }
  return done;
}

// ---------------------------------------------------------------------------
// Engine teleport — the game's OWN teleport request, the one used by its
// DUMMY_TELEP / GotoDummyTeleport route (PlayerMove_G::vfunc_13 @ 0x612480).
//
// The request is consumed inside PlayerMove_G::vfunc_13, gated on the byte
// dat_8d07ac (0x8d07ac), which ONLY the TSC command "ActiveTeleport"
// (handler sub_6a6640 @ 0x6a6640) toggles — so nothing in normal gameplay
// leaves it enabled.
//
// Request fields on the move agent (= our `agent` from player_chain):
//   agent+0xd70 = 1                 pending teleport (consumed next update)
//   agent+0xd74/0xd78/0xd7c = x,y,z destination floats
//   agent+0xd74 is read even when no DUMMY_TELEP entity exists in the level
//   (0x61339c: only the 0xd70 flag is required).
//
// The update then compares the destination against the "current position"
// mirror (dat_8f4968/6c/70) and, when the target is far enough away, calls
//   sub_5eb330(entity, &target_pos, &target_quat)   @ 0x5eb330
// which is the engine's hard SetTransform:
//   pawn   = resolve(agent+0x4a4) -> +0xfc pos, +0x108 quat
//   pawn+0xbc = 1
//   entity+0xb0..0xb8 = pos, entity+0xa0..0xac = quat
//   sub_5edd20(entity, pos, quat, 1,1,1)  -> normalize quat, sub_417440
//     (node wrapper rot), sub_416d90 (commit), entity+0x93d = 1
// The +0x93d "teleported" flag / +0x92c/+0x92e resets are what make the move
// agent accept the position instead of pulling it back to its integrated
// state, which is why a raw node+0x30 write rubber-bands and this does not.
//
// Quaternion source: when no DUMMY_TELEP node is found the update fills the
// rotation from the globals dat_8cdbd8/dc/e0/e4 (current player rotation), so
// the player keeps its facing.
//
// SPAWN: sub_5eb330 also writes the pawn's stored spawn/checkpoint transform
// (pawn+0xfc pos3, pawn+0x108 quat4). The engine's respawn helper
// (sub_6d1a70 @0x6d1a70) reads exactly those fields when it respawns a player,
// so every engine teleport moves the respawn point unless we put it back.
// `set_spawn == false` (default) snapshots the eight floats before queueing and
// restores them as soon as the request has been consumed (agent+0xd70 != 1),
// which is detected per frame in tick_teleport(). `set_spawn == true` keeps the
// engine behaviour: the destination becomes the new respawn point.

// Spawn transform saved from a not-yet-consumed teleport request.
struct spawn_restore {
  uintptr_t pawn;
  uintptr_t agent;
  float pos[3];  // pawn+0xfc/0x100/0x104
  float quat[4]; // pawn+0x108/0x10c/0x110/0x114
  int frames;    // frames waited for the request to be consumed
};

std::vector<spawn_restore> g_spawn_restores;

// Requests that have been queued but not yet consumed by the engine.
// Kept for the shared teleport cooldown: dat_8d07b4 (see pmove_v13.c line 487)
// is one global 1.0s timer for ALL PlayerMove_G agents — the first player to
// consume a request sets it to 1.0, so without clearing it the other players
// would teleport one second apart (one per second).
struct pending_tp {
  uintptr_t agent;
  int frames;
};

std::vector<pending_tp> g_pending_tps;

constexpr int k_spawn_restore_timeout = 300; // ~5s at 60fps

void queue_pending_tp(uintptr_t agent) {
  for (auto &e : g_pending_tps) {
    if (e.agent == agent) {
      e.frames = 0;
      return;
    }
  }
  g_pending_tps.push_back({agent, 0});
}

void queue_spawn_restore(uintptr_t pawn, uintptr_t agent) {
  spawn_restore r{};
  r.pawn = pawn;
  r.agent = agent;
  for (int i = 0; i < 3; ++i)
    mem_read<float>(pawn + 0xfc + i * 4, r.pos[i]);
  for (int i = 0; i < 4; ++i)
    mem_read<float>(pawn + 0x108 + i * 4, r.quat[i]);
  r.frames = 0;
  for (auto &e : g_spawn_restores) {
    if (e.pawn == pawn) { // re-requested before consumption: keep the original
      e.agent = agent;
      return;
    }
  }
  g_spawn_restores.push_back(r);
}

void restore_spawn(const spawn_restore &r) {
  for (int i = 0; i < 3; ++i)
    mem_write<float>(r.pawn + 0xfc + i * 4, r.pos[i]);
  for (int i = 0; i < 4; ++i)
    mem_write<float>(r.pawn + 0x108 + i * 4, r.quat[i]);
}

// Returns the number of player slots requested, or -1 on bad args/state.
int teleport_engine_impl(double x, double y, double z, sol::optional<int> slot,
                         sol::optional<bool> set_spawn) {
  const int count = player_count_impl();
  if (count <= 0)
    return -1;

  const int first = slot.value_or(0);
  const int last = slot.has_value() ? first : count - 1;
  if (first < 0 || last >= count)
    return -1;

  // ActiveTeleport: enable the engine teleport branch.
  const uintptr_t active = reinterpret_cast<uintptr_t>(we::at(0x8d07ac));
  mem_write<uint8_t>(active, 1);

  const float fx = static_cast<float>(x);
  const float fy = static_cast<float>(y);
  const float fz = static_cast<float>(z);
  const bool keep_spawn = !set_spawn.value_or(false);

  int done = 0;
  for (int i = first; i <= last; ++i) {
    uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
    if (!player_chain(i, player, mid, agent, entity) || agent == 0)
      continue;

    uint32_t pawn = 0;
    if (keep_spawn && mem_read<uint32_t>(agent + 0x4a4, pawn) && pawn != 0)
      queue_spawn_restore(pawn, agent);

    if (!mem_write<float>(agent + 0xd74, fx) ||
        !mem_write<float>(agent + 0xd78, fy) ||
        !mem_write<float>(agent + 0xd7c, fz))
      continue;
    if (!mem_write<uint8_t>(agent + 0xd70, 1))
      continue;
    queue_pending_tp(agent);
    ++done;
  }
  return done;
}

// Per-frame upkeep for the teleport path. Called from wmtk_frame (main thread).
//  1. drops consumed/timed-out requests from g_pending_tps and keeps the shared
//     teleport cooldown dat_8d07b4 at 0 while any request is still pending, so
//     every player teleports on the next move update instead of one per second;
//  2. puts the saved spawn transform back once the engine consumed a request.
void tick_teleports() {
  if (!g_pending_tps.empty()) {
    for (size_t i = g_pending_tps.size(); i-- > 0;) {
      pending_tp &p = g_pending_tps[i];
      uint8_t flag = 0;
      const bool readable = mem_read<uint8_t>(p.agent + 0xd70, flag);
      ++p.frames;
      if ((readable && flag != 1) || p.frames > k_spawn_restore_timeout)
        g_pending_tps.erase(g_pending_tps.begin() + static_cast<long>(i));
    }
    if (!g_pending_tps.empty()) {
      // PMove vfunc_13: `dat_8d07b4 -= dt; if (0 < dat_8d07b4) return;`
      // It is global (shared by every player agent) and set to 1.0 whenever a
      // teleport is applied. Zeroing it while our requests are pending lets
      // all players be moved in the same update.
      mem_write<float>(reinterpret_cast<uintptr_t>(we::at(0x8d07b4)), 0.0f);
    }
  }
  for (size_t i = g_spawn_restores.size(); i-- > 0;) {
    spawn_restore &r = g_spawn_restores[i];
    uint8_t pending = 0;
    const bool readable = mem_read<uint8_t>(r.agent + 0xd70, pending);
    ++r.frames;
    // pending == 0: the engine applied the transform (it clears the flag in
    // the same block that calls sub_5eb330), so restoring now is safe.
    if ((readable && pending != 1) || r.frames > k_spawn_restore_timeout) {
      restore_spawn(r);
      g_spawn_restores.erase(g_spawn_restores.begin() + static_cast<long>(i));
    }
  }
}

// Debug dump of the per-slot player object chain and candidate position
// fields, for finding the authoritative transform offset empirically.
// Returns a table: {ok, world, mid, agent, entity, p4a4, mirror={x,y,z},
//                  ent_t={x,y,z}, ent_direct={x,y,z}}
// `world` is the streamed-world object that holds the per-slot player handle
// array; `mid` is the player object for this slot inside it.
sol::table debug_player_impl(sol::this_state ts, int slot0) {
  sol::state_view lua(ts);
  sol::table t = lua.create_table();
  t["ok"] = false;
  uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
  if (!player_chain(slot0, player, mid, agent, entity))
    return t;
  t["ok"] = true;
  t["world"] = static_cast<double>(player);
  t["mid"] = static_cast<double>(mid);
  t["agent"] = static_cast<double>(agent);
  t["entity"] = static_cast<double>(entity);
  t["count"] = player_count_impl();

  uint32_t p4a4 = 0;
  mem_read<uint32_t>(agent + 0x4a4, p4a4);
  t["p4a4"] = static_cast<double>(p4a4);

  // "Current position" mirror globals used by camera/LOD/AI code.
  sol::table mirror = lua.create_table();
  const uintptr_t posbase = reinterpret_cast<uintptr_t>(we::at(0x8f4968));
  for (int i = 0; i < 3; ++i) {
    float f = 0;
    mem_read<float>(posbase + i * 4, f);
    mirror[i + 1] = f;
  }
  t["mirror"] = mirror;

  if (entity != 0) {
    // Candidate A: entity -> +0x78 pointer -> +0x30/0x34/0x38 floats
    // (the pattern used for dummy/spawn position reads in sub_613354).
    uint32_t t78 = 0;
    if (mem_read<uint32_t>(entity + 0x78, t78) && t78 != 0) {
      sol::table tp = lua.create_table();
      for (int i = 0; i < 3; ++i) {
        float f = 0;
        mem_read<float>(t78 + 0x30 + i * 4, f);
        tp[i + 1] = f;
      }
      t["ent_t"] = tp;
      t["ent_t_ptr"] = static_cast<double>(t78);
    }
    // Candidate B: floats directly at entity+0x30/0x34/0x38.
    sol::table dp = lua.create_table();
    for (int i = 0; i < 3; ++i) {
      float f = 0;
      mem_read<float>(entity + 0x30 + i * 4, f);
      dp[i + 1] = f;
    }
    t["ent_direct"] = dp;
  }

  // Authoritative position (from CreaturesMove_G::vfunc_13 @ 0x5efb10):
  //   node = *(*(agent + 0x4a8) + 0x78);  pos = node + 0x30/0x34/0x38
  // copied each frame into agent+0x9e8/0x9ec/0x9f0.
  uint32_t p4a8 = 0, node = 0;
  if (mem_read<uint32_t>(agent + 0x4a8, p4a8) && p4a8 != 0 &&
      mem_read<uint32_t>(p4a8 + 0x78, node) && node != 0) {
    sol::table tp = lua.create_table();
    for (int i = 0; i < 3; ++i) {
      float f = 0;
      mem_read<float>(node + 0x30 + i * 4, f);
      tp[i + 1] = f;
    }
    t["auth"] = tp;
    t["auth_node"] = static_cast<double>(node);
    // dump 0x60 bytes around the position for velocity/neighbor analysis
    sol::table around = lua.create_table();
    for (int i = -8; i < 16; ++i) {
      float f = 0;
      mem_read<float>(node + 0x30 + i * 4, f);
      around[i + 9] = f;
    }
    t["auth_around"] = around;
  }
  t["p4a8"] = static_cast<double>(p4a8);
  return t;
}

// ---------------------------------------------------------------------------
// TSC command hook — observes EVERY command line that reaches the engine's
// script-command parser sub_476580 (VA 0x476580, thiscall:
// ecx = tsc_state, [esp+4] = cmd string, [esp+8] = flags).
//
// Both wmtk.exec (exec_script) and wmtk.exec_console (ConsoleInterp ->
// sub_4e1000 -> sub_476ac0 -> sub_476580) funnel through this one function,
// along with every mission/TSC script emitter, so a single site covers all
// command sources.
//
// A JMP inside sub_476580 redirects through a code cave that calls
// tsc_observe_cmd(edi) — edi is the cmd pointer the engine itself just
// loaded. The string is queued; wmtk.cpp drains it into the console log
// ("tsc> ...", gated by the "Log TSC Commands" option) and into
// wmtk.hooks.on_command(cmd) for mods.
// ---------------------------------------------------------------------------

std::deque<std::string> g_tsc_cmd_queue;
std::mutex g_tsc_cmd_mutex;
bool g_tsc_cmd_hook_installed = false;

void tsc_observe_cmd(const char *cmd) {
  if (cmd == nullptr || *cmd == '\0')
    return;
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (g_tsc_cmd_queue.size() >= 4096)
    g_tsc_cmd_queue.pop_front();
  g_tsc_cmd_queue.emplace_back(cmd);
}

} // namespace



namespace {

// ---------------------------------------------------------------------------
// x86 patch encoding helpers (used by mods/patches.lua).
// ---------------------------------------------------------------------------

std::string pack_u32(int64_t n) {
  const uint32_t v = static_cast<uint32_t>(n);
  char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
               static_cast<char>((v >> 16) & 0xFF),
               static_cast<char>((v >> 24) & 0xFF)};
  return std::string(b, 4);
}

std::string encode_jmp(uintptr_t site, uintptr_t target) {
  return std::string(1, '\xE9') + pack_u32(static_cast<int64_t>(target) -
                                           static_cast<int64_t>(site + 5));
}

std::string encode_jz(uintptr_t site, uintptr_t target) {
  return std::string("\x0F\x84", 2) + pack_u32(static_cast<int64_t>(target) -
                                               static_cast<int64_t>(site + 6));
}

std::string hex_bytes(const std::string &s) {
  static const char *digits = "0123456789ABCDEF";
  std::string out;
  out.reserve(s.size() * 3);
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (i != 0)
      out.push_back(' ');
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 0xF]);
  }
  return out;
}

} // namespace

namespace wmtk_bind {

namespace {

struct ExecJob {
  std::string cmd;
  bool console;
};

std::mutex g_exec_mutex;
std::deque<ExecJob> g_exec_queue;

bool queue_exec(const char *cmd, bool console) {
  if (cmd == nullptr || *cmd == '\0') {
    SPDLOG_WARN("wmtk.exec: empty command");
    return false;
  }
  std::lock_guard<std::mutex> lock(g_exec_mutex);
  g_exec_queue.push_back({cmd, console});
  return true;
}

void run_exec(const ExecJob &job) {
  if (!we::resolve_exe_module()) {
    SPDLOG_WARN("wmtk.exec: exe module unresolved");
    return;
  }
  void *tsc = we::tsc_state();
  if (tsc == nullptr) {
    SPDLOG_WARN("wmtk.exec: tsc_state object null (engine not ready?)");
    return;
  }
  if (job.console) {
    if (we::exec_tsc == nullptr) {
      SPDLOG_WARN("wmtk.exec_console: exec_tsc fn ptr null");
      return;
    }
    SPDLOG_INFO("wmtk.exec_console: tsc=0x{:08X} cmd='{}'",
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(tsc)),
                job.cmd);
    we::exec_tsc(tsc, "%s", job.cmd.c_str());
    SPDLOG_INFO("wmtk.exec_console: returned");
    return;
  }
  if (we::exec_script == nullptr) {
    SPDLOG_WARN("wmtk.exec: exec_script fn ptr null");
    return;
  }
  SPDLOG_INFO("wmtk.exec: tsc=0x{:08X} cmd='{}'",
              static_cast<unsigned>(reinterpret_cast<uintptr_t>(tsc)), job.cmd);
  // if (starts_with_ci(job.cmd, "PlayLevel")) {
  //   const int n = clear_dialog_agents();
  //   SPDLOG_INFO("wmtk.exec: cleared {} dialog agent(s) before level reload",
  //   n);
  // }
  we::exec_script(tsc, job.cmd.c_str(), 0);
  SPDLOG_INFO("wmtk.exec: returned");
}

} // namespace

bool exec_command(const char *cmd) { return queue_exec(cmd, false); }
bool exec_console_command(const char *cmd) { return queue_exec(cmd, true); }

// ---------------------------------------------------------------------------
// Engine crash fix — SoundManager_Z::vfunc_6 (VA 0x4798b0).
//
// The sound thread resolves voice handles through the level handle table and
// dereferences the result without a null check. World/split switches leave
// stale voice handles -> AV at 0x4799e9 (MOV EDX,[ESI+0x130], ESI=0).
//
// Fix: redirect the 10-byte tail at 0x4799e5 (MOV ECX,[ESP+0xC] +
// MOV EDX,[ESI+0x130]) through a code cave that treats ESI==0 like the
// designed "not found" path at 0x479a03 (writes -1, continues the loop).
// ---------------------------------------------------------------------------

static uintptr_t find_code_cave(size_t need) {
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr)
    return 0;
  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(we::g_exe_module);
  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(
      reinterpret_cast<uint8_t *>(we::g_exe_module) + dos->e_lfanew);
  auto *sec = IMAGE_FIRST_SECTION(nt);
  for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    if (!(sec->Characteristics & IMAGE_SCN_CNT_CODE))
      continue;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(we::g_exe_module) +
                       sec->VirtualAddress;
    size_t run = 0;
    for (DWORD j = 0; j < sec->Misc.VirtualSize; ++j) {
      if (p[j] == 0xCC) {
        if (++run >= need)
          return reinterpret_cast<uintptr_t>(
              const_cast<uint8_t *>(p + j - run + 1));
      } else {
        run = 0;
      }
    }
  }

  // No 0xCC padding to reuse: the Steam .text has no long int3 runs (the
  // old SecuROM build did, which is where the 0x4034xx caves came from).
  // Fall back to a private executable page so the patches still apply.
  static uintptr_t page = 0;
  static size_t used = 0;
  static size_t size = 0;
  if (page == 0) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    size = si.dwPageSize ? si.dwPageSize : 0x1000;
    if (size < need)
      size = (need + 0xFFF) & ~static_cast<size_t>(0xFFF);
    // The patch sites JMP here with a rel32, so the page must be within
    // +-2GB of the exe.  Ask for low, definitely-free hints first so we
    // never end up above 0x80000000..
    const uintptr_t image = reinterpret_cast<uintptr_t>(we::g_exe_module);
    const uintptr_t hints[] = {0x10000000, 0x20000000, 0x30000000, 0x0};
    for (uintptr_t hint : hints) {
      page = reinterpret_cast<uintptr_t>(
          VirtualAlloc(reinterpret_cast<LPVOID>(hint), size,
                       MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
      if (page == 0)
        continue;
      const int64_t delta =
          static_cast<int64_t>(page) - static_cast<int64_t>(image);
      if (delta > -0x7FFF0000LL && delta < 0x7FFF0000LL)
        break;
      VirtualFree(reinterpret_cast<LPVOID>(page), 0, MEM_RELEASE);
      page = 0;
    }
    if (page == 0)
      return 0;
    SPDLOG_INFO(
        "wmtk: no in-image code cave, allocated 0x{:X} bytes at 0x{:08X}", size,
        page);
  }
  need = (need + 0xF) & ~static_cast<size_t>(0xF); // 16-byte align helpers
  if (used + need > size)
    return 0;
  const uintptr_t p = page + used;
  used += need;
  return p;
}

// Write arbitrary bytes to (possibly read-only/executable) memory:
// temporarily makes the pages RWX, copies, restores protection, flushes
// i-cache.
static bool protect_write(uintptr_t addr, const void *data, size_t size) {
  const uintptr_t base = addr & ~static_cast<uintptr_t>(0xfff);
  const uintptr_t end = (addr + size + 0xfff) & ~static_cast<uintptr_t>(0xfff);
  DWORD old = 0;
  if (!VirtualProtect(reinterpret_cast<LPVOID>(base), end - base,
                      PAGE_EXECUTE_READWRITE, &old))
    return false;
  memcpy(reinterpret_cast<void *>(addr), data, size);
  VirtualProtect(reinterpret_cast<LPVOID>(base), end - base, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr),
                        size);
  return true;
}

int flush_exec_queue() {
  std::deque<ExecJob> jobs;
  {
    std::lock_guard<std::mutex> lock(g_exec_mutex);
    jobs.swap(g_exec_queue);
  }
  for (const ExecJob &job : jobs)
    run_exec(job);
  return static_cast<int>(jobs.size());
}

// ---------------------------------------------------------------------------
// Deferred Lua coroutines (wmtk.defer / wmtk.wait).
//
// wmtk.defer(fn_or_code) wraps the callable in a coroutine that is resumed
// once per frame by tick_deferred() — long-running work yields control back
// to the engine instead of blocking the main thread. A numeric
// coroutine.yield() value is treated as a delay in seconds before the next
// resume; wmtk.wait(sec) produces exactly that inside a coroutine (and a
// real sleep on the main thread).
// ---------------------------------------------------------------------------

struct DeferredCo {
  sol::object co;
  double resume_at = 0.0; // steady_clock seconds; <= now means due
};

std::vector<DeferredCo> g_deferred;

double steady_now() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void install_tsc_command_hook() {
  if (g_tsc_cmd_hook_installed)
    return;
  we::resolve_exe_module();
  if (we::g_exe_module == nullptr)
    return;

  // Hook INSIDE sub_476580 at 0x4765b4 — right after the function itself has
  // loaded EDI = cmd pointer (MOV EDI,[ESP+0x4018] at 0x4765ad). At this
  // point EDI is guaranteed to be the command string and the 16KB stack
  // frame is established, so the stub never depends on caller arg layout.
  //
  // Patched bytes (exactly 5, one JMP):
  //   8B C7    MOV EAX,EDI
  //   8D 50 01 LEA EDX,[EAX+1]        ; strlen-loop setup
  // Resume at 0x4765b9 (LEA ESP,[ESP] alignment nop).
  const uintptr_t site = reinterpret_cast<uintptr_t>(we::at(0x4765b4));

  // Already patched (e.g. a previous install attempt succeeded).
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

  const uintptr_t cave = find_code_cave(64);
  if (cave == 0) {
    SPDLOG_WARN("wmtk: tsc hook: no code cave");
    return;
  }

  // Cave stub — calls tsc_observe_cmd(edi) with a realigned stack, then
  // replays the two relocated instructions and jumps back.
  //
  //   55                push ebp
  //   8B EC             mov ebp,esp
  //   83 E4 F0          and esp,-16        ; dynamic realign (4-byte ABI)
  //   83 EC 0C          sub esp,0xC
  //   57                push edi            ; arg = cmd
  //   B8 <observe>      mov eax,imm32
  //   FF D0             call eax            ; callee sees esp%16==12
  //   C9                leave               ; esp/ebp restored exactly
  //   8B C7             mov eax,edi         ; replay relocated insns
  //   8D 50 01          lea edx,[eax+1]
  //   E9 <rel32>        jmp site+5
  const uintptr_t observe =
      reinterpret_cast<uintptr_t>(&tsc_observe_cmd);
  std::string code;
  code += "\x55";                                   // push ebp
  code += "\x8B\xEC";                               // mov ebp,esp
  code += "\x83\xE4\xF0";                           // and esp,-16
  code += "\x83\xEC\x0C";                           // sub esp,0xC
  code += "\x57";                                   // push edi (arg)
  code += "\xB8" + pack_u32(static_cast<int64_t>(observe)); // mov eax,imm32
  code += "\xFF\xD0";                               // call eax
  code += "\xC9";                                   // leave
  code += "\x8B\xC7";                               // mov eax,edi
  code += "\x8D\x50\x01";                           // lea edx,[eax+1]
  code += encode_jmp(cave + code.size(), site + 5); // jmp back

  if (!protect_write(cave, code.data(), code.size())) {
    SPDLOG_WARN("wmtk: tsc hook: cave write failed");
    return;
  }

  // The site patch is a non-atomic 5-byte write — suspend the other threads
  // briefly so none can execute a half-written JMP.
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

  const bool ok =
      protect_write(site, encode_jmp(site, cave).data(), 5);

  for (HANDLE h : held) {
    ResumeThread(h);
    CloseHandle(h);
  }

  if (!ok) {
    SPDLOG_WARN("wmtk: tsc hook: site write failed");
    return;
  }

  g_tsc_cmd_hook_installed = true;
  SPDLOG_INFO("wmtk: tsc command hook installed site=0x{:08X} cave=0x{:08X}",
              site, cave);
}

// Pop the next command observed by the cave stub (main thread only).
// Returns false when nothing new arrived since the last call.
bool pop_tsc_command(std::string &out) {
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (g_tsc_cmd_queue.empty())
    return false;
  out = std::move(g_tsc_cmd_queue.front());
  g_tsc_cmd_queue.pop_front();
  return true;
}



} // namespace wmtk_bind

namespace wmtk_bind {

// Per-frame upkeep for the engine teleport binding: restores the spawn
// transform saved by wmtk.teleport_engine(..., set_spawn=false) once the
// engine has consumed the queued request. Main thread only.
void tick_teleport() { tick_teleports(); }

// Resumes every deferred coroutine that is due. Called once per frame from
// wmtk_frame (next to on_frame). Runs on the main thread — same constraint
// as on_frame: no ImGui widget calls here.
void tick_deferred(sol::state &lua) {
  if (g_deferred.empty())
    return;
  const double now = steady_now();
  sol::protected_function resume = lua["coroutine"]["resume"];
  sol::protected_function status = lua["coroutine"]["status"];

  for (size_t i = g_deferred.size(); i-- > 0;) {
    DeferredCo &dc = g_deferred[i];
    if (dc.resume_at > now)
      continue;

    auto r = resume(dc.co);
    if (!r.valid()) {
      sol::error err = r.get<sol::error>();
      SPDLOG_ERROR("wmtk.defer: resume crashed: {}", err.what());
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // coroutine.resume -> (ok, yielded...) | (false, errmsg). Extract
    // values immediately — the result object pops its stack on destruction.
    int idx = 0;
    bool okv = false;
    double delay = 0.0;
    std::string errmsg;
    for (sol::object obj : r) {
      if (idx == 0) {
        okv = obj.is<bool>() && obj.as<bool>();
      } else if (idx == 1) {
        if (obj.is<double>() || obj.is<int>()) {
          delay = obj.as<double>();
        } else {
          sol::protected_function tostring = lua["tostring"];
          auto tr = tostring(obj);
          errmsg = tr.valid() ? tr.get<std::string>() : std::string("?");
        }
      }
      ++idx;
    }
    if (!okv) {
      SPDLOG_ERROR("wmtk.defer: {}",
                   errmsg.empty() ? "coroutine error" : errmsg);
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    sol::object st = status(dc.co);
    if (st.is<std::string>() && st.as<std::string>() == "dead") {
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // First yielded value, if numeric, is a delay in seconds.
    dc.resume_at = delay > 0.0 ? now + delay : now;
  }
}

void register_all(sol::state &lua) {
  // Install the TSC command observer here (engine is up, same phase the
  // mods/patches.lua crash fixes apply) rather than in the init thread —
  // .text is settled and a stray early command can't hit a half-patched
  // site. Idempotent; no-ops if the site bytes don't match.
  install_tsc_command_hook();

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
  // Teleport players to x,y,z (engine MovePlayerTo semantics).
  // slot: optional 0-based player index; omitted = all active players.
  // Returns count teleported, -1 on failure.
  wmtk.set_function("teleport", [](double x, double y, double z,
                                   sol::optional<int> slot) {
    return teleport_impl(x, y, z, slot);
  });
  // Teleport through the game's own request path (does not rubber-band).
  // Enables the engine's ActiveTeleport branch (dat_8d07ac) and queues the
  // pending move on the move agent (agent+0xd70/0xd74/d78/d7c); the engine's
  // PlayerMove_G::vfunc_13 performs sub_5eb330 (hard SetTransform) next tick.
  //   x, y, z   destination
  //   slot      0-based player index, nil = every active player
  //   set_spawn true = the destination also becomes the respawn point
  //             (engine default behaviour), false/nil = keep the old spawn
  // Returns count queued, -1 on failure.
  wmtk.set_function("teleport_engine",
                    [](double x, double y, double z, sol::optional<int> slot,
                       sol::optional<bool> set_spawn) {
                      return teleport_engine_impl(x, y, z, slot, set_spawn);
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

  sol::table mem = lua.create_table();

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
      return std::string();
    if (max > 4096)
      max = 4096;
    std::string s;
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
      return std::string();
    if (n > 65536)
      n = 65536;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi, sizeof(mbi)) == 0 ||
        mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return std::string();
    uintptr_t region_end =
        reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    if (addr + static_cast<uintptr_t>(n) > region_end)
      n = static_cast<int>(region_end - addr);
    if (n <= 0)
      return std::string();
    std::string s(static_cast<size_t>(n), '\0');
    memcpy(s.data(), reinterpret_cast<const void *>(addr),
           static_cast<size_t>(n));
    return s;
  });

  // Scans all committed writable regions for a run of three values near
  // (x,y,z). kind: "f32" or "f64". Returns {addrs={...}, count=N, capped=bool}.
  auto scan_pattern = [&](double x, double y, double z, double tol,
                          const char *kind) {
    sol::table t = lua.create_table();
    sol::table addrs = lua.create_table();
    const bool is_f64 = std::strcmp(kind, "f64") == 0;
    const size_t esz = is_f64 ? 8 : 4;
    const double lo_x = x - tol, hi_x = x + tol;
    const double lo_y = y - tol, hi_y = y + tol;
    const double lo_z = z - tol, hi_z = z + tol;
    size_t count = 0, kept = 0;
    const size_t kMaxKeep = 65536;

    uintptr_t addr = 0x10000;
    MEMORY_BASIC_INFORMATION mbi{};
    while (addr < 0x7FFE0000 &&
           VirtualQuery(reinterpret_cast<LPCVOID>(addr), &mbi,
                        sizeof(mbi)) != 0) {
      uintptr_t next = reinterpret_cast<uintptr_t>(mbi.BaseAddress) +
                       mbi.RegionSize;
      const bool readable =
          mbi.State == MEM_COMMIT &&
          (mbi.Protect & (PAGE_READWRITE | PAGE_WRITECOPY |
                          PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) &&
          !(mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD));
      if (readable && mbi.RegionSize >= esz * 3) {
        const unsigned char *p =
            reinterpret_cast<const unsigned char *>(mbi.BaseAddress);
        const size_t n = mbi.RegionSize / esz;
        for (size_t i = 0; i + 2 < n; ++i) {
          double a, b, c;
          if (is_f64) {
            const double *d = reinterpret_cast<const double *>(p);
            a = d[i]; b = d[i + 1]; c = d[i + 2];
          } else {
            const float *f = reinterpret_cast<const float *>(p);
            a = f[i]; b = f[i + 1]; c = f[i + 2];
          }
          if (a >= lo_x && a <= hi_x && b >= lo_y && b <= hi_y &&
              c >= lo_z && c <= hi_z) {
            ++count;
            if (kept < kMaxKeep) {
              addrs[kept + 1] = static_cast<double>(
                  reinterpret_cast<uintptr_t>(mbi.BaseAddress) +
                  i * esz);
              ++kept;
            }
          }
        }
      }
      addr = next > addr ? next : addr + 0x1000;
    }
    t["addrs"] = addrs;
    t["count"] = static_cast<double>(count);
    t["kept"] = static_cast<double>(kept);
    t["capped"] = count > kept;
    return t;
  };
  mem.set_function("scan_f32", [scan_pattern](double x, double y, double z,
                                              sol::optional<double> tol) {
    return scan_pattern(x, y, z, tol.value_or(0.5), "f32");
  });
  mem.set_function("scan_f64", [scan_pattern](double x, double y, double z,
                                              sol::optional<double> tol) {
    return scan_pattern(x, y, z, tol.value_or(0.5), "f64");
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
  mem.set_function("write_bytes", [](sol::object a, const std::string &s) {
    uintptr_t addr = as_addr(a);
    if (addr == 0 || s.empty())
      return false;
    return protect_write(addr, s.data(), s.size());
  });
  wmtk["mem"] = mem;

  // -- world detection ----------------------------------------------------
  //
  // returns currently loaded world or nil
  sol::table world = lua.create_table();
  world.set_function("get_current", []() -> sol::optional<std::string> {
    std::string w = current_world_impl();
    if (w.empty())
      return sol::nullopt;
    return w;
  });
  // overrides set world
  world.set_function(
      "set", [](sol::optional<std::string> name) { set_world_impl(name); });
  // returns if world is valid
  world.set_function("is_active", []() { return world_obj_valid(); });
  // invalidates world
  world.set_function("invalidate", []() { world_state_obj = 0; });
  wmtk["world"] = world;

  // -- patch encoders -----------------------------------------------------

  sol::table patch = lua.create_table();
  patch.set_function("jmp", [](sol::object site, sol::object target) {
    return encode_jmp(as_addr(site), as_addr(target));
  });
  patch.set_function("jz", [](sol::object site, sol::object target) {
    return encode_jz(as_addr(site), as_addr(target));
  });
  patch.set_function("nop", [](int n) {
    if (n <= 0)
      return std::string();
    return std::string(static_cast<size_t>(n), '\x90');
  });
  patch.set_function("u32", [](sol::object n) {
    return pack_u32(static_cast<int64_t>(as_addr(n)));
  });
  patch.set_function("hex", [](const std::string &s) { return hex_bytes(s); });
  patch.set_function("code_cave", [](int n) {
    if (n <= 0)
      return 0.0;
    return static_cast<double>(find_code_cave(static_cast<size_t>(n)));
  });
  wmtk["patch"] = patch;

  // -- deferred coroutines ---------------------------------------------------
  sol::table thr = lua.create_table();

  // wmtk.defer(fn|"code") -> coroutine. Resumed once per frame by
  // wmtk_bind::tick_deferred; coroutine.yield(number) sleeps that many
  // seconds (see wmtk.wait). Non-blocking: work spreads across frames.
  thr.set_function("defer", [](sol::this_state ts, sol::object fn) {
    sol::state_view lua(ts);
    sol::object co;
    if (fn.is<std::string>()) {
      auto lr = lua.load(fn.as<std::string>());
      if (!lr.valid()) {
        sol::error err = lr.get<sol::error>();
        SPDLOG_WARN("wmtk.defer: load failed: {}", err.what());
        return sol::object();
      }
      // protected_function owns a registry ref — must stay alive through
      // coroutine.create (the coroutine then holds its own reference).
      sol::protected_function pf = lr.get<sol::protected_function>();
      co = lua["coroutine"]["create"](pf);
    } else if (fn.is<sol::function>()) {
      co = lua["coroutine"]["create"](fn);
    } else {
      SPDLOG_WARN("wmtk.thread.defer: expected function or code string");
      return sol::object();
    }
    g_deferred.push_back({co, 0.0});
    return co;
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
