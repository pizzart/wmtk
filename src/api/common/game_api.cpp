// game_api.cpp - common engine/gameplay API: menu dialog cleanup, world
// lookup, per-slot player access, engine teleport + spawn restore, positions

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include "api/common/game_api.h"

#include <windows.h>

#include <string>
#include <vector>

#include "core/addr.h"
#include "core/mem.h"

using std::string;

namespace game_api {

uint32_t find_player_mid(int slot0, uintptr_t *world_out);

constexpr uintptr_t kMenuManagerUnregVa =
    0x706ac0; // MenuManager_G::UnRegisterFromGame
constexpr uintptr_t kMaxMenuDialogs = 512;

typedef void *GetDialogImpl(void *mgr, int index) WMTK_THISCALL;
typedef void ChangeDialogStateImpl(void *dialog, int state) WMTK_THISCALL;
typedef uint8_t DialogIsToBeDrawnImpl(void *dialog) WMTK_THISCALL;

template <typename Fn> Fn resolve_fn(const char *name) {
  if (!we::resolve_exe_module())
    return nullptr;
  uintptr_t pref = we::resolve_named_va(name);
  if (pref == 0)
    return nullptr;
  return reinterpret_cast<Fn>(we::at(pref));
}

void *resolve_game_object(uintptr_t gd_off) {
  void *gd = we::game_data();
  if (gd == nullptr || we::level() == nullptr || we::resolve_handle == nullptr)
    return nullptr;
  uint32_t handle = 0;
  if (!mem_read(addr_of(gd) + gd_off, handle) || handle == 0)
    return nullptr;
  uint32_t obj = we::resolve_handle(we::level(), &handle);
  return reinterpret_cast<void *>(static_cast<uintptr_t>(obj));
}

bool is_menu_manager(void *obj) {
  if (obj == nullptr || !region_ok(obj, 0x1444))
    return false;
  uintptr_t vt = *reinterpret_cast<uintptr_t *>(obj);
  if (vt == 0 || !region_ok(ptr_at<const void>(vt), 0x50))
    return false;
  return *ptr_at<const uintptr_t>(vt + 0x4c) ==
         addr_of(we::at(kMenuManagerUnregVa));
}

void collect_menu_managers(std::vector<void *> &out) {
  auto add = [&](void *mgr) {
    if (!is_menu_manager(mgr))
      return;
    for (void *seen : out)
      if (seen == mgr)
        return;
    out.push_back(mgr);
  };

  void *gd = we::game_data();
  if (gd == nullptr)
    return;
  uint32_t packed = 0, arr = 0;
  if (mem_read(addr_of(gd) + 0x2d8, packed) &&
      mem_read(addr_of(gd) + 0x2dc, arr)) {
    uint32_t count = packed >> 14;
    if (count > 64)
      count = 64;
    if (arr != 0 && count != 0 &&
        region_ok(ptr_at<const void>(arr), count * 4)) {
      for (uint32_t i = 0; i < count; ++i) {
        uint32_t handle = *ptr_at<const uint32_t>(arr + i * 4);
        if (handle == 0 || we::level() == nullptr ||
            we::resolve_handle == nullptr)
          continue;
        void *agent = reinterpret_cast<void *>(
            static_cast<uintptr_t>(we::resolve_handle(we::level(), &handle)));
        if (agent == nullptr || !region_ok(agent, 0x70))
          continue;
        uint32_t mgr_handle = 0;
        if (!mem_read(addr_of(agent) + 0x6c, mgr_handle) || mgr_handle == 0)
          continue;
        void *mgr = reinterpret_cast<void *>(static_cast<uintptr_t>(
            we::resolve_handle(we::level(), &mgr_handle)));
        add(mgr);
      }
    }
  }
  add(resolve_game_object(0x400));
}

void *menu_dialog_at(void *mgr, uint32_t index, uint32_t count) {
  if (index >= count || index >= kMaxMenuDialogs)
    return nullptr;
  uint32_t arr = 0;
  if (!mem_read(addr_of(mgr) + 0x9c, arr) || arr == 0 ||
      !region_ok(ptr_at<const void>(arr), count * 4))
    return nullptr;
  uint32_t ptr = 0;
  if (!mem_read(arr + index * 4, ptr) || ptr == 0 ||
      !region_ok(ptr_at<const void>(ptr), 0xa0))
    return nullptr;
  return reinterpret_cast<void *>(static_cast<uintptr_t>(ptr));
}

bool menu_manager_count(void *mgr, uint32_t &count) {
  count = 0;
  uint32_t packed = 0, arr = 0;
  if (!mem_read(addr_of(mgr) + 0x98, packed) ||
      !mem_read(addr_of(mgr) + 0x9c, arr))
    return false;
  count = packed >> 14;
  if (count > kMaxMenuDialogs)
    return false;
  if (count != 0 &&
      (arr == 0 || !region_ok(ptr_at<const void>(arr), count * 4)))
    return false;
  return true;
}

void resume_after_dialog_close(void *mgr) {
  mem_write<uint8_t>(addr_of(mgr) + 0x13f9, 1);
  mem_write<uint8_t>(addr_of(mgr) + 0x12a0, 0);

  auto change_state =
      resolve_fn<ChangeDialogStateImpl *>("Dialog_G::ChangeState");
  if (change_state != nullptr) {
    void *gdmgr = resolve_game_object(0x400);
    if (gdmgr != nullptr && region_ok(gdmgr, 0xa0)) {
      uint32_t count = 0;
      if (menu_manager_count(gdmgr, count) && count > 1) {
        void *dialog1 = menu_dialog_at(gdmgr, 1, count);
        if (dialog1 != nullptr)
          change_state(dialog1, 4);
      }
    }
  }

  uint32_t mid = find_player_mid(0, nullptr);
  if (mid != 0) {
    uint32_t agent = 0;
    if (mem_read(mid + 0x84, agent) && agent != 0 &&
        region_ok(ptr_at<const void>(agent), 0xd84))
      mem_write<uint8_t>(agent + 0xd80, 1);
  }
}

int close_menu_dialogs() {
  auto change_state =
      resolve_fn<ChangeDialogStateImpl *>("Dialog_G::ChangeState");
  auto is_to_be_drawn =
      resolve_fn<DialogIsToBeDrawnImpl *>("Dialog_G::IsToBeDrawn");
  if (change_state == nullptr)
    return 0;

  std::vector<void *> managers;
  collect_menu_managers(managers);
  int closed = 0;
  for (void *mgr : managers) {
    uint32_t count = 0;
    if (!menu_manager_count(mgr, count))
      continue;
    bool touched = false;
    for (uint32_t i = 0; i < count; ++i) {
      void *dialog = menu_dialog_at(mgr, i, count);
      if (dialog == nullptr)
        continue;
      uint32_t state = 0;
      if (!mem_read(addr_of(dialog) + 0x44, state))
        continue;
      bool drawn = is_to_be_drawn != nullptr ? is_to_be_drawn(dialog) != 0
                                             : (state != 0 && state != 7);
      if (!drawn)
        continue;
      touched = true;
      if (state != 2) {
        change_state(dialog, 2);
        ++closed;
      }
    }
    if (touched)
      resume_after_dialog_close(mgr);
  }
  return closed;
}

int menu_dialog_count() {
  auto is_to_be_drawn =
      resolve_fn<DialogIsToBeDrawnImpl *>("Dialog_G::IsToBeDrawn");
  std::vector<void *> managers;
  collect_menu_managers(managers);
  int drawn = 0;
  for (void *mgr : managers) {
    uint32_t count = 0;
    if (!menu_manager_count(mgr, count))
      continue;
    for (uint32_t i = 0; i < count; ++i) {
      void *dialog = menu_dialog_at(mgr, i, count);
      if (dialog == nullptr)
        continue;
      uint32_t state = 0;
      if (!mem_read(addr_of(dialog) + 0x44, state))
        continue;
      bool active = is_to_be_drawn != nullptr ? is_to_be_drawn(dialog) != 0
                                              : (state != 0 && state != 7);
      if (active)
        ++drawn;
    }
  }
  return drawn;
}

// --- World detection
// Resolve game_data+0x4d4 via the level manager (HandleManager_Z::GetPtr) - the
// path SetSPLIT/AddGamePlayer use. Menu reads "MENU"

// The live world object (resolve of game_data+0x4d4), or 0 when no level is
// loaded / the engine isn't up yet
uintptr_t current_world_obj() {
  void *gd = we::game_data();
  if (gd == nullptr || we::level() == nullptr || we::resolve_handle == nullptr)
    return 0;
  uint32_t handle = 0;
  if (!GameData::read_world_handle(addr_of(gd), handle) || handle == 0)
    return 0;
  return we::resolve_handle(we::level(), &handle);
}

string current_world() {
  const uintptr_t obj = current_world_obj();
  string nm;
  if (obj != 0 && GameWorld::read_name(obj, nm))
    return nm;
  return "";
}

bool world_is_active() { return current_world_obj() != 0; }

// --- Per-slot player access (engine
// ScriptManager_G::GetMainPlayer/ScriptManager_G::GetNbPlayer walk)
//   worlds = *(split_mgr+0x18)>>14  (WORLD count, not players)
//   world  = resolve(level, (*(split_mgr+0x1c))[i]); players = *(world+0x164)
//   mid    = resolve(level, *(world+0x128) + slot*4)
//   agent  = resolve(level, mid+0x70)  (PlayerMove_G)
constexpr int k_max_players = 4; // engine MAX_NUMBER_OF_PLAYERS

// The engine's player-N accessor (ScriptManager_G::GetMainPlayer @
// ScriptManager_G::GetMainPlayer): scan the loaded worlds and return the first
// live player object at index `slot0` `world_out` (optional) receives the world
// object that owned it
uint32_t find_player_mid(int slot0, uintptr_t *world_out) {
  if (world_out != nullptr)
    *world_out = 0;
  if (slot0 < 0 || slot0 >= k_max_players)
    return 0;
  if (!we::engine_ready() || we::split_mgr() == nullptr ||
      we::resolve_handle == nullptr)
    return 0;

  const uintptr_t sm = addr_of(we::split_mgr());
  uint32_t worlds_u = 0, arr = 0;
  if (!SplitManager::read_world_count(sm, worlds_u) ||
      !SplitManager::read_world_handles(sm, arr) || arr == 0)
    return 0;
  const int worlds = static_cast<int>(worlds_u);
  for (int w = 0; w < worlds; ++w) {
    const uint32_t world =
        we::resolve_handle(we::level(), ptr_at<const uint32_t>(arr + w * 4));
    if (world == 0)
      continue;
    uint32_t slots = 0;
    if (!GameWorld::read_slot_array(world, slots) || slots == 0)
      continue;
    const uintptr_t entry = slots + static_cast<uintptr_t>(slot0) * 4;
    uint32_t handle = 0;
    if (!mem_read<uint32_t>(entry, handle) || handle == 0)
      continue;
    const uint32_t mid =
        we::resolve_handle(we::level(), ptr_at<const uint32_t>(entry));
    if (mid != 0) {
      if (world_out != nullptr)
        *world_out = world;
      return mid;
    }
  }
  return 0;
}

// Returns the number of active players (0 when the level isn't live)
// Primary source is world+0x164 (what ScriptManager_G::GetNbPlayer returns); if
// that looks wrong we count the live slots instead
int player_count() {
  if (we::engine_ready() && we::split_mgr() != nullptr &&
      we::resolve_handle != nullptr) {
    const uintptr_t sm = addr_of(we::split_mgr());
    uint32_t worlds_u = 0, arr = 0;
    if (SplitManager::read_world_count(sm, worlds_u) &&
        SplitManager::read_world_handles(sm, arr) && arr != 0 &&
        worlds_u != 0) {
      const uint32_t world =
          we::resolve_handle(we::level(), ptr_at<const uint32_t>(arr));
      uint32_t n = 0;
      if (world != 0 && GameWorld::read_player_count(world, n) && n > 0 &&
          n <= static_cast<uint32_t>(k_max_players))
        return static_cast<int>(n);
    }
  }
  // Fallback: count the contiguous live slots (player 1 must exist)
  int n = 0;
  while (n < k_max_players && find_player_mid(n, nullptr) != 0)
    ++n;
  return n;
}

// Resolve the per-slot chain (out-params are runtime addresses, 0 on failure)
bool player_chain(int slot0, uintptr_t &player, uintptr_t &mid,
                  uintptr_t &agent, uintptr_t &entity) {
  player = mid = agent = entity = 0;
  const uint32_t mid_obj = find_player_mid(slot0, &player);
  if (mid_obj == 0)
    return false;
  mid = mid_obj;

  const uint32_t ag =
      we::resolve_handle(we::level(), ptr_at<const uint32_t>(mid_obj + 0x70));
  if (ag == 0)
    return false;
  agent = ag;

  // The mover entity: *(agent+0x4a4) is a pointer whose +0x58 holds a handle
  // (sub_613354: HandleManager_Z::GetPtr(level, *(v8+0x4a4)+0x58) -> goal
  // object)
  uint32_t pawn = 0;
  if (PlayerAgent::read_pawn(agent, pawn) && pawn != 0) {
    entity =
        we::resolve_handle(we::level(), ptr_at<const uint32_t>(pawn + 0x58));
  }
  return true;
}

// --- Engine teleport
// Queue the game's own request (agent+0xd70=1, +0xd74..0xd7c = dest) for
// PlayerMove_G::vfunc_13 to consume via Creatures_G::DoTeleportTo (hard
// SetTransform) Gated on dat_8d07ac ("ActiveTeleport"; only its TSC command
// toggles it)
// - we set it. Rotation comes from the dat_8cdbd8.. globals (current
// facing). Creatures_G::DoTeleportTo also rewrites the pawn spawn transform,
// hence the snapshot/restore below

// Spawn transform saved from a not-yet-consumed teleport request
struct spawn_restore {
  uintptr_t pawn;
  uintptr_t agent;
  Transform spawn; // pawn+0xfc (pos) / +0x108 (quat)
  int frames;      // frames waited for the request to be consumed
};

std::vector<spawn_restore> g_spawn_restores;

// Queued teleport requests. dat_8d07b4 is a global 1.0s cooldown shared
// by all agents; tick_teleport zeroes it while requests are pending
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
  r.spawn.mem_read(pawn + 0xfc);
  r.frames = 0;
  for (auto &e : g_spawn_restores) {
    if (e.pawn == pawn) { // re-requested before consumption: keep the original
      e.agent = agent;
      return;
    }
  }
  g_spawn_restores.push_back(r);
}

void restore_spawn(const spawn_restore &r) { r.spawn.mem_write(r.pawn + 0xfc); }

// Returns the number of player slots requested, or -1 on bad args/state
int teleport(double x, double y, double z, int slot, bool set_spawn) {
  const int count = player_count();
  if (count <= 0)
    return -1;
  if (slot < -1)
    return -1;

  const int first = slot < 0 ? 0 : slot;
  const int last = slot < 0 ? count - 1 : slot;
  if (first < 0 || last >= count)
    return -1;

  // ActiveTeleport: enable the engine teleport branch
  const uintptr_t active = addr_of(we::at(0x8d07ac));
  mem_write<uint8_t>(active, 1);

  const float fx = static_cast<float>(x);
  const float fy = static_cast<float>(y);
  const float fz = static_cast<float>(z);
  const bool keep_spawn = !set_spawn;

  int done = 0;
  for (int i = first; i <= last; ++i) {
    uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
    if (!player_chain(i, player, mid, agent, entity) || agent == 0)
      continue;

    uint32_t pawn = 0;
    if (keep_spawn && PlayerAgent::read_pawn(agent, pawn) && pawn != 0)
      queue_spawn_restore(pawn, agent);

    if (!PlayerAgent::write_teleport_request(agent, Vector3f{fx, fy, fz}))
      continue;
    queue_pending_tp(agent);
    ++done;
  }
  return done;
}

// --- Player position
// Live position of one player from the authoritative node transform
// (agent+0x4a8 wrapper -> +0x78 node -> +0x30 pos, same read as
// debug_player auth). Returns nothing (nil in Lua) when the slot has no
// live player/agent/node or the read fails. Default slot: player 1
std::optional<Vector3f> get_position(int slot0) {
  const int count = player_count();
  if (slot0 < 0 || slot0 >= count)
    return std::nullopt;

  uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
  if (!player_chain(slot0, player, mid, agent, entity) || agent == 0)
    return std::nullopt;

  uint32_t wrapper = 0, node = 0;
  if (!PlayerAgent::read_wrapper(agent, wrapper) || wrapper == 0 ||
      !SceneNodeWrapper::read_node(wrapper, node) || node == 0)
    return std::nullopt;

  Vector3f pos{};
  if (!SceneNode::read_pos(node, pos))
    return std::nullopt;
  return pos;
}

// Per-frame: drop consumed/timed-out requests, hold dat_8d07b4 at 0
// while pending, restore saved spawn transforms once consumed
void tick_teleport() {
  if (!g_pending_tps.empty()) {
    for (size_t i = g_pending_tps.size(); i-- > 0;) {
      pending_tp &p = g_pending_tps[i];
      uint8_t flag = 0;
      const bool readable = PlayerAgent::read_pending(p.agent, flag);
      ++p.frames;
      if ((readable && flag != 1) || p.frames > k_spawn_restore_timeout)
        g_pending_tps.erase(g_pending_tps.begin() + static_cast<long>(i));
    }
    if (!g_pending_tps.empty()) {
      // Global cooldown shared by all agents (vfunc_13 returns while > 0)
      mem_write<float>(addr_of(we::at(0x8d07b4)), 0.0f);
    }
  }
  for (size_t i = g_spawn_restores.size(); i-- > 0;) {
    spawn_restore &r = g_spawn_restores[i];
    uint8_t pending = 0;
    const bool readable = PlayerAgent::read_pending(r.agent, pending);
    ++r.frames;
    // pending == 0: the engine applied the transform (it clears the flag in
    // the same block that calls Creatures_G::DoTeleportTo), so restoring now is
    // safe
    if ((readable && pending != 1) || r.frames > k_spawn_restore_timeout) {
      restore_spawn(r);
      g_spawn_restores.erase(g_spawn_restores.begin() + static_cast<long>(i));
    }
  }
}

} // namespace game_api
