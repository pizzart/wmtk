#pragma once

#include <sol/sol.hpp>

// Registers the thin `wmtk.*` Lua API. Primitives only — all multiplayer /
// gameplay logic lives in mods/*.lua.
namespace wmtk_bind {

void register_all(sol::state& lua);

// Non-Lua helper used by the ImGui console. Queues the command; it is
// executed by flush_exec_queue() after the frame's Present returns, so
// engine commands never run inside a D3D call.
bool exec_command(const char* cmd);
bool exec_console_command(const char* cmd);

// Drains queued commands. Called from the Present hook after the original
// Present returns (between frames, outside D3D). Returns jobs executed.
int flush_exec_queue();

} // namespace wmtk_bind
