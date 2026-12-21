#pragma once

// Lua function profiler: low-overhead LuaJIT statistical sampling by
// function name (self/top frame). The LuaJIT sampler timer fires off-thread;
// its small callback copies the current stack-top name into a lock-free ring;
// the profiler worker thread drains the ring, aggregates per-function samples
// and computes per-frame rates + publishes snapshots. When disabled no Lua
// hook or timer is installed

#include <cstdint>
#include <string>
#include <vector>

namespace lua_profiler {

constexpr int kSampleIntervalMs = 10;

struct FuncProfile {
  std::string name;
  uint64_t samples = 0;         // cumulative attributed samples
  double samples_per_frame = 0; // EMA of samples / rendered frame
  double ms_per_frame = 0;      // EMA estimated sampled ms / frame
};

struct Snapshot {
  std::vector<FuncProfile> rows; // sorted by samples desc
  uint64_t total_samples = 0;    // all attributed samples
  uint64_t dropped_samples = 0;  // ring overflow samples
  uint64_t frame_no = 0;
  bool sampled = false;
  bool enabled = false;
};

bool enabled();

// Main/render thread only: starts/stops the LuaJIT sampling profiler on the
// shared Lua state (installs/removes its hook mask; flushes JIT traces)
void set_enabled(bool on);

// Clears cumulative counters on the next worker tick
void reset();

// Profiler worker thread only: drain ring, aggregate and publish snapshot.
// rebase=true resets per-frame baselines (caller just became visible)
void sample_tick(uint64_t frame_no, bool rebase);

// Safe from any thread; returns latest published snapshot
Snapshot snapshot();

} // namespace lua_profiler
