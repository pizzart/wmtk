// bind_impl.cpp - implementations behind the wmtk.* Lua bindings
// named addresses, dialog cleanup, world/player access, teleport
// debug dump, exec queue, deferred coroutines. (bind.cpp registers them.)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <spdlog/spdlog.h>

#include <chrono>
#include <deque>
#include <mutex>
#include <vector>

#include "addr.h"
#include "bind_impl.h"
#include "mem.h"
#include "tsc_commands.h"

using std::string;

namespace wmtk_bind {

uintptr_t named_addr(const char *name) {
  we::resolve_exe_module();
  const we::NamedAddress *e = we::find_named(name);
  if (e == nullptr)
    return 0;
  return addr_of(we::at(e->va));
}

uint32_t find_player_mid(int slot0, uintptr_t *world_out);

// --- Menu dialogs
// Close visible menu dialog windows through the engine's normal state
// transition (Dialog_G::ChangeState(dialog, 2), the same path used by
// DialogMenu_G::CloseDialog's non-alert branch). Never free dialog objects:
// HUD dialogs live in persistent manager arrays and engine code dereferences
// them later (e.g. PlayerSaveStruct_G::ResetForChapter -> UnlockAbility
// resolves igp dialog 4 and crashes on null after destructive teardown)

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

string current_world_impl() {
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
int player_count_impl() {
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
// by all agents; tick_teleports zeroes it while requests are pending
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
int teleport_impl(double x, double y, double z, sol::optional<int> slot,
                  sol::optional<bool> set_spawn) {
  const int count = player_count_impl();
  if (count <= 0)
    return -1;

  const int first = slot.value_or(0);
  const int last = slot.has_value() ? first : count - 1;
  if (first < 0 || last >= count)
    return -1;

  // ActiveTeleport: enable the engine teleport branch
  const uintptr_t active = addr_of(we::at(0x8d07ac));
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
sol::optional<std::tuple<double, double, double>>
get_position_impl(sol::optional<int> slot) {
  const int slot0 = slot.value_or(0);
  const int count = player_count_impl();
  if (slot0 < 0 || slot0 >= count)
    return sol::nullopt;

  uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
  if (!player_chain(slot0, player, mid, agent, entity) || agent == 0)
    return sol::nullopt;

  uint32_t wrapper = 0, node = 0;
  if (!PlayerAgent::read_wrapper(agent, wrapper) || wrapper == 0 ||
      !SceneNodeWrapper::read_node(wrapper, node) || node == 0)
    return sol::nullopt;

  Vector3f pos{};
  if (!SceneNode::read_pos(node, pos))
    return sol::nullopt;
  return std::make_tuple(static_cast<double>(pos.x), static_cast<double>(pos.y),
                         static_cast<double>(pos.z));
}

// Per-frame: drop consumed/timed-out requests, hold dat_8d07b4 at 0
// while pending, restore saved spawn transforms once consumed
void tick_teleports() {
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

// Debug dump of the player chain + candidate position fields
sol::table debug_player_impl(sol::this_state ts, int slot0) {
  auto lua = sol::state_view(ts);
  auto t = lua.create_table();
  t["ok"] = false;
  uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
  if (!player_chain(slot0, player, mid, agent, entity))
    return t;
  t["ok"] = true;
  t["world"] = to_num(player);
  t["mid"] = to_num(mid);
  t["agent"] = to_num(agent);
  t["entity"] = to_num(entity);
  t["count"] = player_count_impl();

  uint32_t pawn = 0;
  PlayerAgent::read_pawn(agent, pawn);
  t["pawn"] = to_num(pawn);

  // "Current position" mirror globals used by camera/LOD/AI code
  auto mirror = lua.create_table();
  const uintptr_t posbase = addr_of(we::at(0x8f4968));
  for (int i = 0; i < 3; ++i) {
    float f = 0;
    mem_read<float>(posbase + i * 4, f);
    mirror[i + 1] = f;
  }
  t["mirror"] = mirror;

  if (entity != 0) {
    // Candidate A: entity -> +0x78 pointer -> +0x30/0x34/0x38 floats
    // (the pattern used for dummy/spawn position reads in sub_613354)
    uint32_t t78 = 0;
    if (mem_read<uint32_t>(entity + 0x78, t78) && t78 != 0) {
      auto tp = lua.create_table();
      for (int i = 0; i < 3; ++i) {
        float f = 0;
        mem_read<float>(t78 + 0x30 + i * 4, f);
        tp[i + 1] = f;
      }
      t["ent_t"] = tp;
      t["ent_t_ptr"] = to_num(t78);
    }
    // Candidate B: floats directly at entity+0x30/0x34/0x38
    auto dp = lua.create_table();
    for (int i = 0; i < 3; ++i) {
      float f = 0;
      mem_read<float>(entity + 0x30 + i * 4, f);
      dp[i + 1] = f;
    }
    t["ent_direct"] = dp;
  }

  // Authoritative position (from CreaturesMove_G::Update)
  //   node = *(*(agent + 0x4a8) + 0x78);  pos = node + 0x30/0x34/0x38
  // copied each frame into agent+0x9e8/0x9ec/0x9f0
  uint32_t p4a8 = 0, node = 0;
  if (PlayerAgent::read_wrapper(agent, p4a8) && p4a8 != 0 &&
      SceneNodeWrapper::read_node(p4a8, node) && node != 0) {
    auto tp = lua.create_table();
    Vector3f pos{};
    SceneNode::read_pos(node, pos);
    tp[1] = pos.x;
    tp[2] = pos.y;
    tp[3] = pos.z;
    t["auth"] = tp;
    t["auth_node"] = to_num(node);
    // dump 0x60 bytes around the position for velocity/neighbor analysis
    auto around = lua.create_table();
    for (int i = -8; i < 16; ++i) {
      float f = 0;
      mem_read<float>(node + 0x30 + i * 4, f);
      around[i + 9] = f;
    }
    t["auth_around"] = around;
  }
  t["p4a8"] = to_num(p4a8);
  return t;
}

// --- Snippet files under <exe dir>/.wmtk/snips ---
// write_snip(name, text) stores arbitrary text (often a Lua snip)
// in .wmtk/snips/<name>; load_snip(name) executes the file when it is valid
// Lua and returns its first return value (true when it returns nothing),
// otherwise returns the file text as a plain string. Missing file -> nil.
// Names may be any string: bytes outside [A-Za-z0-9._-] are %-encoded
// (empty name rejected), so the on-disk name never escapes .wmtk/snips.
// note_last_command (called by the console after each Lua line runs)
// remembers that line in memory only - it never writes files. Lines that
// only call the last-snip helpers stay transparent, so rerunning "last"
// does not replace the remembered command. write_last is the sole writer:
// stores the remembered line as snip "last" (default) or a chosen name
namespace {

std::string snip_dir_path() {
  char exe[MAX_PATH] = {};
  if (GetModuleFileNameA(nullptr, exe, MAX_PATH) == 0) {
    return {};
  }
  std::string dir(exe);
  const std::string::size_type pos = dir.find_last_of("\\/");
  if (pos == std::string::npos) {
    return {};
  }
  dir.resize(pos + 1);
  dir += ".wmtk";
  CreateDirectoryA(dir.c_str(), nullptr);
  dir += "\\snips";
  CreateDirectoryA(dir.c_str(), nullptr);
  return dir;
}

std::string snip_encode(const std::string &name) {
  const bool dot_only = name == "." || name == "..";
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string out;
  for (const unsigned char ch : name) {
    const bool safe = (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
                      (ch >= '0' && ch <= '9') || ch == '_' || ch == '-' ||
                      (ch == '.' && !dot_only);
    if (safe) {
      out.push_back(static_cast<char>(ch));
    } else {
      out.push_back('%');
      out.push_back(kHex[ch >> 4]);
      out.push_back(kHex[ch & 0xF]);
    }
  }
  return out;
}

std::string snip_path(const std::string &name) {
  const std::string dir = snip_dir_path();
  if (dir.empty()) {
    return {};
  }
  return dir + "\\" + snip_encode(name);
}

bool read_whole_file(const std::string &path, std::string &out) {
  FILE *f = std::fopen(path.c_str(), "rb");
  if (f == nullptr) {
    return false;
  }
  char buf[8192];
  std::size_t n = 0;
  out.clear();
  while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
    out.append(buf, n);
  }
  std::fclose(f);
  return true;
}

} // namespace

std::string snip_dir_impl() { return snip_dir_path(); }

sol::optional<std::string> write_snip_impl(const std::string &name,
                                           const std::string &text) {
  if (name.empty()) {
    SPDLOG_WARN("wmtk.write_snip: empty name");
    return sol::nullopt;
  }
  const std::string path = snip_path(name);
  if (path.empty()) {
    return sol::nullopt;
  }
  FILE *f = std::fopen(path.c_str(), "wb");
  if (f == nullptr) {
    SPDLOG_WARN("wmtk.write_snip: cannot open {}", path);
    return sol::nullopt;
  }
  const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fclose(f);
  if (!ok) {
    SPDLOG_WARN("wmtk.write_snip: write failed for {}", path);
    return sol::nullopt;
  }
  return path;
}

sol::object load_snip_impl(sol::this_state ts, const std::string &name) {
  sol::state_view lua(ts);
  lua_State *L = lua.lua_state();
  if (name.empty()) {
    return sol::make_object(lua, sol::nil);
  }
  std::string text;
  if (!read_whole_file(snip_path(name), text)) {
    return sol::make_object(lua, sol::nil);
  }
  const int base = lua_gettop(L);
  const std::string srcname = "@.wmtk/snips/" + name;
  if (luaL_loadbufferx(L, text.data(), text.size(), srcname.c_str(), nullptr) !=
      LUA_OK) {
    lua_pop(L, 1);
    return sol::make_object(lua, text);
  }
  if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk.load_snip('{}'): {}", name,
                err != nullptr ? err : "(lua error)");
    lua_pop(L, 1);
    return sol::make_object(lua, sol::nil);
  }
  const int nret = lua_gettop(L) - base;
  if (nret <= 0) {
    return sol::make_object(lua, true);
  }
  sol::object first = sol::object(L, base + 1);
  lua_settop(L, base);
  return first;
}

namespace {

std::string &last_command_store() {
  static std::string last;
  return last;
}

bool is_last_helper_call(const std::string &line) {
  return line.find("write_last") != std::string::npos ||
         line.find(".wl(") != std::string::npos ||
         line.find("load_last") != std::string::npos ||
         line.find(".ll(") != std::string::npos ||
         line.find("last_command") != std::string::npos ||
         line.find(".last(") != std::string::npos ||
         line.find("\"last\"") != std::string::npos ||
         line.find("'last'") != std::string::npos;
}

} // namespace

sol::optional<std::string> last_command_impl() {
  const std::string &last = last_command_store();
  if (last.empty())
    return sol::nullopt;
  return last;
}

sol::optional<std::string> write_last_impl(sol::optional<std::string> name) {
  if (last_command_store().empty()) {
    SPDLOG_WARN("wmtk.write_last: no command run yet");
    return sol::nullopt;
  }
  return write_snip_impl(name ? *name : "last", last_command_store());
}

void note_last_command(const std::string &line) {
  if (line.empty() || is_last_helper_call(line))
    return;
  last_command_store() = line;
}

} // namespace wmtk_bind

namespace wmtk_bind {

namespace {

struct ExecJob {
  string cmd;
  bool console;
};

std::mutex g_exec_mutex;
std::deque<ExecJob> &exec_queue() {
  static std::deque<ExecJob> q;
  return q;
}

// First token of a command line (leading blanks and an optional I@
// script prefix stripped) for interpreter routing
string exec_first_token(const char *cmd) {
  if (cmd == nullptr)
    return string();
  while (*cmd == ' ' || *cmd == '\t')
    ++cmd;
  if (cmd[0] == 'I' && cmd[1] == '@')
    cmd += 2;
  string tok;
  while (*cmd != '\0' && *cmd != ' ' && *cmd != '\t')
    tok.push_back(*cmd++);
  return tok;
}

bool is_console_command(const char *cmd) {
  const string tok = exec_first_token(cmd);
  if (tok.empty())
    return false;
  for (const char *c : wmtk_tsc::kTscConsoleCommands)
    if (tok.size() == strlen(c) && starts_with_ci(tok, c))
      return true;
  return false;
}

bool queue_exec(const char *cmd, bool console) {
  if (cmd == nullptr || *cmd == '\0') {
    SPDLOG_WARN("wmtk.exec: empty command");
    return false;
  }
  std::lock_guard<std::mutex> lock(g_exec_mutex);
  exec_queue().push_back({cmd, console});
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
                static_cast<unsigned>(addr_of(tsc)), job.cmd);
    we::exec_tsc(tsc, "%s", job.cmd.c_str());
    SPDLOG_INFO("wmtk.exec_console: returned");
    return;
  }
  if (we::exec_script == nullptr) {
    SPDLOG_WARN("wmtk.exec: exec_script fn ptr null");
    return;
  }
  SPDLOG_INFO("wmtk.exec: tsc=0x{:08X} cmd='{}'",
              static_cast<unsigned>(addr_of(tsc)), job.cmd);
  we::exec_script(tsc, job.cmd.c_str(), 0);
  SPDLOG_INFO("wmtk.exec: returned");
}

} // namespace

bool exec_command(const char *cmd) { return queue_exec(cmd, false); }
bool exec_console_command(const char *cmd) { return queue_exec(cmd, true); }
bool exec_dispatch_command(const char *cmd) {
  return queue_exec(cmd, is_console_command(cmd));
}

int flush_exec_queue() {
  std::deque<ExecJob> jobs;
  {
    std::lock_guard<std::mutex> lock(g_exec_mutex);
    jobs.swap(exec_queue());
  }
  for (const ExecJob &job : jobs)
    run_exec(job);
  return static_cast<int>(jobs.size());
}

// --- Deferred coroutines
// tick_deferred resumes due ones each frame; a yielded number is a delay
// in seconds (wmtk.wait)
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

} // namespace wmtk_bind

namespace wmtk_bind {

// Per-frame upkeep for the engine teleport binding: restores the spawn
// transform saved by wmtk.teleport(..., set_spawn=false) once the
// engine has consumed the queued request. Main thread only
void tick_teleport() { tick_teleports(); }

// Resumes every deferred coroutine that is due. Called once per frame from
// wmtk_frame (next to on_frame). Runs on the main thread - same constraint
// as on_frame: no ImGui widget calls here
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
      auto err = r.get<sol::error>();
      SPDLOG_ERROR("wmtk.defer: resume crashed: {}", err.what());
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // coroutine.resume -> (ok, yielded...) | (false, errmsg). Extract
    // values immediately - the result object pops its stack on destruction
    int idx = 0;
    bool okv = false;
    double delay = 0.0;
    string errmsg;
    for (auto obj : r) {
      if (idx == 0) {
        okv = obj.is<bool>() && obj.as<bool>();
      } else if (idx == 1) {
        if (obj.is<double>() || obj.is<int>()) {
          delay = obj.as<double>();
        } else {
          sol::protected_function tostring = lua["tostring"];
          auto tr = tostring(obj);
          errmsg = tr.valid() ? tr.get<string>() : string("?");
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
    if (st.is<string>() && st.as<string>() == "dead") {
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // First yielded value, if numeric, is a delay in seconds
    dc.resume_at = delay > 0.0 ? now + delay : now;
  }
}

sol::table scan_pattern_impl(sol::state_view lua, double x, double y, double z,
                             double tol, const char *kind) {
  auto t = lua.create_table();
  auto addrs = lua.create_table();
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
         VirtualQuery(ptr_at<const void>(addr), &mbi, sizeof(mbi)) != 0) {
    uintptr_t next = addr_of(mbi.BaseAddress) + mbi.RegionSize;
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
          a = d[i];
          b = d[i + 1];
          c = d[i + 2];
        } else {
          const float *f = reinterpret_cast<const float *>(p);
          a = f[i];
          b = f[i + 1];
          c = f[i + 2];
        }
        if (a >= lo_x && a <= hi_x && b >= lo_y && b <= hi_y && c >= lo_z &&
            c <= hi_z) {
          ++count;
          if (kept < kMaxKeep) {
            addrs[kept + 1] = to_num(addr_of(mbi.BaseAddress) + i * esz);
            ++kept;
          }
        }
      }
    }
    addr = next > addr ? next : addr + 0x1000;
  }
  t["addrs"] = addrs;
  t["count"] = to_num(count);
  t["kept"] = to_num(kept);
  t["capped"] = count > kept;
  return t;
}

sol::object defer_impl(sol::this_state ts, const sol::object &fn) {
  auto lua = sol::state_view(ts);
  sol::object co;
  if (fn.is<string>()) {
    auto lr = lua.load(fn.as<string>());
    if (!lr.valid()) {
      auto err = lr.get<sol::error>();
      SPDLOG_WARN("wmtk.defer: load failed: {}", err.what());
      return sol::object();
    }
    // protected_function owns a registry ref - must stay alive through
    // coroutine.create (the coroutine then holds its own reference)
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
}

} // namespace wmtk_bind
