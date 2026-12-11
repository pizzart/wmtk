#pragma once

#include <sol/sol.hpp>

#include <string>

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

// True while the ~ overlay is open (drives wmtk.overlay_open()).
bool wmtk_overlay_visible();

// Resumes wmtk.defer coroutines that are due this frame. Called from
// wmtk_frame once per frame, on the main thread.
void tick_deferred(sol::state& lua);

// Per-frame upkeep for wmtk.teleport_engine's spawn snapshot/restore. Called
// from wmtk_frame once per frame, on the main thread.
void tick_teleport();

// Installs the JMP+code-cave hook on the engine's command parser
// (sub_476580) so every TSC/console command line is observed. Called from
// register_all once scripts load; safe to call again (no-ops once installed).
void install_tsc_command_hook();

// Pops the next queued command line observed by the hook. Main thread only;
// returns false when the queue is empty. Drained by wmtk_frame into the
// console log ("tsc> ...", when enabled) and wmtk.hooks.on_command(cmd).
bool pop_tsc_command(std::string& out);

} // namespace wmtk_bind
