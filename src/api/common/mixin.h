#pragma once

// Mixin library (tiers 1-4): boundary hooks, addr sites with named
// locals, call sites (target/shift/nth), raw register specs.
// Lua surface: mixin.inject / mixin.inject_c / mixin.bytes / mixin.alloc,
// wmtk.call (unified convention dispatch), wmtk.state_block (shared blocks)
// C++ surface: register_c handlers (WmtkHookHandler, include/wmtk/mixin_api.h)

#include <sol/sol.hpp>

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "wmtk/mixin_api.h"
#include "wmtk/mod_api.h"

namespace mixin {

// Register a named C handler for mixin.inject_c (false on duplicate/empty)
bool register_c(const char *name, WmtkHookHandler fn);

// Named zero-initialized state block, stable pointer for process lifetime
void *state_block(const char *name, size_t size);

// Zero-initialized writable allocation, process lifetime (never freed)
void *alloc_mem(size_t size);

// Registers mixin.* and wmtk.call*/state_block/panel_* Lua bindings
void register_all(sol::state &lua);

// Populate the public WmtkApi table for an external mod DLL
void fill_mod_api(WmtkApi *api);

// --- Perf profiling (per-inject bridge time, QPC) -------------------------
// Timing is opt-in (disabled by default: one relaxed atomic load per bridge
// call when off). The profiler ImGui window enables it while open

struct InjectProfile {
  int id = 0;
  int mode = 0; // Mode enum value: 0 head, 1 return, 2 addr, 3 call, 4 inst
  std::string label;        // target name or 0xVA
  std::string handler;      // C handler name (empty for Lua callbacks)
  uintptr_t func = 0;       // runtime host function
  uintptr_t site = 0;       // runtime patch site
  uint64_t calls = 0;       // bridged callback/handler executions timed
  uint64_t passthrough = 0; // Lua callbacks skipped (non-main thread)
  uint64_t total_ns = 0;
  uint64_t max_ns = 0;
  uint64_t last_ns = 0;
};

const char *profile_mode_name(int mode);

// Snapshot of all installed injects (safe to call any thread)
std::vector<InjectProfile> profile_snapshot();
void profile_reset();
bool profile_enabled();
void set_profile_enabled(bool on);

} // namespace mixin
