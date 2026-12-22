// lua_profiler.cpp - Lua function profiler via LuaJIT's statistical sampler
// Timer thread triggers profile hooks; the LuaJIT callback runs at a VM safe
// point only to copy the top stack frame name into a lock-free SPSC ring.
// Aggregation, EMA per-frame math and publishing run on the profiler worker
// thread (ui/profiler sampler loop), never on the Lua frame path

#define SOL_ALL_SAFETIES_ON 1
#define SOL_USING_CXX_LUA_JIT 1
#define SOL_EXCEPTIONS_SAFE_PROPAGATION 1
#define SOL_DEFAULT_PASS_ON_ERROR 1
#include <sol/sol.hpp>

extern "C" {
#include <luajit.h>
}

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <spdlog/spdlog.h>

#include "api/common/lua_profiler.h"
#include "api/lua/lua_state.h"

namespace lua_profiler {
namespace {

constexpr size_t kNameMax = 160;
constexpr uint32_t kRingCap = 2048; // power of two

struct RawSample {
  char name[kNameMax];
  uint32_t samples;
  uint8_t vmstate;
};

RawSample g_ring[kRingCap];
std::atomic<uint32_t> g_head{0};
std::atomic<uint32_t> g_tail{0};
std::atomic<uint64_t> g_dropped{0};
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_reset{false};

// --- LuaJIT sampler callback (VM thread, one small copy per sample)

bool push_raw(const char *name, size_t len, uint32_t samples, int vmstate) {
  const uint32_t head = g_head.load(std::memory_order_relaxed);
  const uint32_t tail = g_tail.load(std::memory_order_acquire);
  if (head - tail >= kRingCap)
    return false;
  RawSample &slot = g_ring[head & (kRingCap - 1)];
  size_t n = len < kNameMax - 1 ? len : kNameMax - 1;
  std::memcpy(slot.name, name, n);
  slot.name[n] = '\0';
  slot.samples = samples;
  slot.vmstate = static_cast<uint8_t>(vmstate);
  g_head.store(head + 1, std::memory_order_release);
  return true;
}

void profile_cb(void *, lua_State *L, int samples, int vmstate) {
  if (!g_enabled.load(std::memory_order_relaxed))
    return;
  char name[kNameMax];
  size_t len = 0;
  const char *s = luaJIT_profile_dumpstack(L, "F", 1, &len);
  size_t n = 0;
  if (s != nullptr && len > 0) {
    while (len > 0 && static_cast<unsigned char>(s[len - 1]) <= ' ')
      --len;
    n = len < kNameMax - 1 ? len : kNameMax - 1;
    std::memcpy(name, s, n);
  }
  const char v =
      (vmstate >= 0x20 && vmstate <= 0x7e) ? static_cast<char>(vmstate) : '?';
  if (n == 0) {
    std::snprintf(name, kNameMax, "[vm:%c]", v);
    n = std::strlen(name);
  }
  name[n] = '\0';
  // vmstate is state at first trigger, not at this drain. Only I/N
  // (interpreter / compiled trace) triggers accrue in top Lua frame.
  // C/G/J triggers fired while VM was in C call, GC or JIT compile --
  // or idle in engine C++ between Lua pcalls (vmstate stays C after
  // Lua returns to host). Those samples belong to bucket, not to next
  // Lua frame drained into (e.g. per-frame on_frame entry). I/N with
  // samples > 1: credit 1, extras bucketed.
  const uint32_t total = static_cast<uint32_t>(samples > 0 ? samples : 1);
  uint32_t bucket_n = total;
  if (v == 'I' || v == 'N') {
    if (!push_raw(name, n, 1, vmstate)) {
      g_dropped.fetch_add(static_cast<uint64_t>(total),
                          std::memory_order_relaxed);
      return;
    }
    bucket_n = total - 1;
  }
  if (bucket_n > 0) {
    char extra[32];
    if (v == 'C')
      std::snprintf(extra, sizeof(extra), "[C/idle]");
    else
      std::snprintf(extra, sizeof(extra), "[accum:%c]", v);
    if (!push_raw(extra, std::strlen(extra), bucket_n, vmstate)) {
      g_dropped.fetch_add(static_cast<uint64_t>(bucket_n),
                          std::memory_order_relaxed);
    }
  }
}

bool pop_raw(RawSample &out) {
  const uint32_t tail = g_tail.load(std::memory_order_relaxed);
  if (tail == g_head.load(std::memory_order_acquire))
    return false;
  out = g_ring[tail & (kRingCap - 1)];
  g_tail.store(tail + 1, std::memory_order_release);
  return true;
}

// --- worker-owned aggregation state

struct Agg {
  uint64_t samples = 0;
  uint64_t prev_samples = 0;
  double samples_per_frame = 0;
  bool rate_init = false;
};

std::unordered_map<std::string, Agg> g_agg;
uint64_t g_total_samples = 0;
uint64_t g_prev_frames = 0;
bool g_have_prev_frames = false;

std::mutex g_snap_mutex;
Snapshot g_snap;

} // namespace

bool enabled() { return g_enabled.load(std::memory_order_relaxed); }

void set_enabled(bool on) {
  if (on == enabled())
    return;
  lua_State *L = theLua().lua_state();
  if (on) {
    g_enabled.store(true, std::memory_order_relaxed);
    // "f": function-name sampling mode, "i10": 10 ms interval
    luaJIT_profile_start(L, "fi10", &profile_cb, nullptr);
    SPDLOG_DEBUG("wmtk: lua profiler started (interval={}ms)",
                 kSampleIntervalMs);
  } else {
    g_enabled.store(false, std::memory_order_relaxed);
    luaJIT_profile_stop(L);
    SPDLOG_DEBUG("wmtk: lua profiler stopped");
  }
}

void reset() { g_reset.store(true, std::memory_order_release); }

void sample_tick(uint64_t frame_no, bool rebase) {
  const bool reset_now = g_reset.exchange(false, std::memory_order_acq_rel);
  RawSample rs;
  if (reset_now) {
    // Drop queued pre-reset samples, clear stats and frame baseline
    while (pop_raw(rs)) {
    }
    g_agg.clear();
    g_total_samples = 0;
    g_dropped.store(0, std::memory_order_relaxed);
    g_prev_frames = frame_no;
    g_have_prev_frames = true;
    rebase = true;
  } else {
    while (pop_raw(rs)) {
      Agg &a = g_agg[std::string(rs.name)];
      a.samples += rs.samples;
      g_total_samples += rs.samples;
    }
  }
  if (rebase) {
    for (auto &kv : g_agg) {
      kv.second.prev_samples = kv.second.samples;
      kv.second.samples_per_frame = 0;
      kv.second.rate_init = false;
    }
    g_prev_frames = frame_no;
    g_have_prev_frames = true;
  }

  const uint64_t d_frames = (g_have_prev_frames && frame_no >= g_prev_frames)
                                ? frame_no - g_prev_frames
                                : 0;

  Snapshot snap;
  snap.frame_no = frame_no;
  snap.sampled = true;
  snap.enabled = enabled();
  snap.total_samples = g_total_samples;
  snap.dropped_samples = g_dropped.load(std::memory_order_relaxed);
  snap.rows.reserve(g_agg.size());

  for (auto &kv : g_agg) {
    const std::string &name = kv.first;
    Agg &a = kv.second;
    const uint64_t d_samples =
        a.samples >= a.prev_samples ? a.samples - a.prev_samples : a.samples;
    a.prev_samples = a.samples;
    if (d_frames > 0) {
      const double inst =
          static_cast<double>(d_samples) / static_cast<double>(d_frames);
      if (a.rate_init)
        a.samples_per_frame += 0.5 * (inst - a.samples_per_frame);
      else {
        a.samples_per_frame = inst;
        a.rate_init = true;
      }
    }
    FuncProfile row;
    row.name = name;
    row.samples = a.samples;
    row.samples_per_frame = a.samples_per_frame;
    row.ms_per_frame =
        a.samples_per_frame * static_cast<double>(kSampleIntervalMs);
    snap.rows.push_back(std::move(row));
  }
  std::sort(snap.rows.begin(), snap.rows.end(),
            [](const FuncProfile &a, const FuncProfile &b) {
              if (a.samples != b.samples)
                return a.samples > b.samples;
              return a.name < b.name;
            });

  {
    std::lock_guard<std::mutex> lock(g_snap_mutex);
    g_snap = std::move(snap);
  }
  g_prev_frames = frame_no;
  g_have_prev_frames = true;
}

Snapshot snapshot() {
  std::lock_guard<std::mutex> lock(g_snap_mutex);
  return g_snap;
}

} // namespace lua_profiler
