#pragma once

#include <sol/sol.hpp>

#include <string>
#include <vector>

// Bulk function-call tracing (see trace.cpp)
// Inert unless the exe was launched with --trace
namespace trace {

// Scan args for --trace; on match load .wmtk\traces\trace_rvas.txt,
// install entry hooks and start logging. Returns true when --trace present
bool install(const std::vector<std::string> &args);
// (Re)start logging: open output file, patch sites, spawn writer thread
// Refuses without --trace. False when not gated or nothing hooked
bool start();
// Stop logging: flush writer, restore original site bytes
bool stop();
// Registers wmtk.trace.* (start/stop/status/hook/set_sample/file/path)
void register_all(sol::state &lua);

} // namespace trace
