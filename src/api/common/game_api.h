#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "core/mem.h"

// Common engine/gameplay API shared by Lua bindings, native mod API and core
// helpers. Plain C++ types only; Lua-specific wrapping lives in api/lua/.
namespace game_api {

// Menu dialogs
int close_menu_dialogs();
int menu_dialog_count();

// Current loaded world
std::string current_world();
bool world_is_active();

// Per-slot player access (0-based slot index)
int player_count();
uint32_t find_player_mid(int slot0, uintptr_t *world_out = nullptr);
bool player_chain(int slot0, uintptr_t &player, uintptr_t &mid,
                  uintptr_t &agent, uintptr_t &entity);

// Engine teleport request: slot -1 = all players, otherwise 0-based slot.
// Returns number of slots queued or -1 on bad args/state.
int teleport(double x, double y, double z, int slot, bool set_spawn);

// Authoritative live position of one player (nullopt when unavailable)
std::optional<Vector3f> get_position(int slot0);

// Per-frame upkeep for queued teleports (spawn restore, cooldown drain)
void tick_teleport();

} // namespace game_api
