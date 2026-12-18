#pragma once

// Common queued TSC/console command executor (shared by Lua, console, native
// mod API and the Present hook flush)
namespace exec_api {

bool exec_command(const char *cmd);         // gameplay TSC (InterpCommand)
bool exec_console_command(const char *cmd); // console interpreter (PushCommand)
bool exec_dispatch_command(const char *cmd); // route by command name
int flush_exec_queue(); // runs queued commands; call outside D3D calls

} // namespace exec_api
