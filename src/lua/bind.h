#pragma once

#include <sol/sol.hpp>

#include <string>

// Registers the thin `wmtk.*` Lua API. Primitives only - all multiplayer /
// gameplay logic lives in mods/*.lua
namespace wmtk_bind {

void register_all(sol::state &lua);

// Non-Lua helper used by the ImGui console. Queues the command; it is
// executed by flush_exec_queue() after the frame's Present returns, so
// engine commands never run inside a D3D call
bool exec_command(const char *cmd);
bool exec_console_command(const char *cmd);
// Routes by command name: console-family commands (kTscConsoleCommands)
// go to the console interpreter, everything else to the gameplay one
bool exec_dispatch_command(const char *cmd);

// Drains queued commands. Called from the Present hook after the original
// Present returns (between frames, outside D3D). Returns jobs executed
int flush_exec_queue();

// True while the ~ overlay is open (drives wmtk.overlay_open())
bool wmtk_overlay_visible();

// Resumes wmtk.defer coroutines that are due this frame. Called from
// wmtk_frame once per frame, on the main thread
void tick_deferred(sol::state &lua);

// Per-frame upkeep for wmtk.teleport's spawn snapshot/restore. Called
// from wmtk_frame once per frame, on the main thread
void tick_teleport();

} // namespace wmtk_bind
