#pragma once

#include <cstdint>

// Crash handling: raw crash log (independent of spdlog), VEH + unhandled
// exception filter dumps, backward signal handling init, exit-hook logging
namespace crash {

// Idempotent: install VEH + unhandled exception filter
void init();

// Called from the ExitProcess/TerminateProcess/FatalAppExitA IAT hooks
void log_process_exit(const char *api, uint32_t code);

} // namespace crash
