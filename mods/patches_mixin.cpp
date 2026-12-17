// patches_mixin.cpp - C handlers for mixin.inject_c calls in patches.lua
// Lives beside patches.lua (mods/), compiled into the core DLL
// (see CMakeLists add_library). One handler rewrites GetMainPlayer's slot
// argument by caller return address, replacing ~20 hand-built cave binds:
//   p2panels binds      -> panel want/saved (slot42 activator)
//   leveltransition     -> entering pawn index (edi=&handle at head)
//   rtctransition binds -> RTC activator index while valid, else 0

#include <algorithm>
#include <spdlog/spdlog.h>
#include <cstdint>
#include <vector>

#include "addr.h"
#include "mem.h"
#include "mixin.h"
#include "wmtk/mixin_api.h"

namespace {

using mixin::kPanelActive;
using mixin::kPanelSaved;
using mixin::kPanelWant;

// RTC state block offsets (state_block("rtc", 256), shared with patches.lua)
constexpr int kRtcIdx = 0;
constexpr int kRtcValid = 1;

std::vector<uintptr_t> g_gwants;
std::vector<uintptr_t> g_lsaves;
std::vector<uintptr_t> g_rtcs;
uintptr_t g_leveltrans_ret = 0;

std::vector<uintptr_t> resolve_sorted(const uint32_t *prefs, size_t n) {
  std::vector<uintptr_t> out;
  out.reserve(n);
  for (size_t i = 0; i < n; ++i)
    out.push_back(addr_of(we::at(prefs[i])));
  std::sort(out.begin(), out.end());
  return out;
}

bool in_set(const std::vector<uintptr_t> &set, uintptr_t v) {
  return std::binary_search(set.begin(), set.end(), v);
}

int32_t clamp3(uint8_t v) { return v <= 3 ? v : 0; }

int gmp_bind(WmtkHookCtx *ctx) {
  const uintptr_t ra = ctx->return_addr;
  if (in_set(g_gwants, ra) || in_set(g_lsaves, ra)) {
    const auto *panel =
        static_cast<const uint8_t *>(mixin::state_block("p2panel", 64));
    uint8_t v = in_set(g_gwants, ra) ? panel[kPanelWant] : panel[kPanelSaved];
    wmtk_ctx_set_arg(ctx, 0, static_cast<uint32_t>(clamp3(v)));
    return WMTK_ACT_PASS;
  }
  if (in_set(g_rtcs, ra)) {
    const auto *rtc =
        static_cast<const uint8_t *>(mixin::state_block("rtc", 256));
    uint32_t slot =
        (rtc[kRtcValid] != 0 && rtc[kRtcIdx] <= 3) ? rtc[kRtcIdx] : 0;
    wmtk_ctx_set_arg(ctx, 0, slot);
    return WMTK_ACT_PASS;
  }
  if (ra == g_leveltrans_ret) {
    // edi = &entering handle (callee-saved, intact at callee head)
    uint32_t slot = 0;
    uint32_t handle = 0;
    void *lvl = we::level();
    if (lvl != nullptr && we::resolve_handle != nullptr &&
        mem_read<uint32_t>(ctx->edi, handle) && handle != 0) {
      uint32_t pawn = we::resolve_handle(lvl, &handle);
      uint32_t flags = 0;
      uint32_t idx = 0;
      if (pawn != 0 && mem_read<uint32_t>(pawn + 0x5c, flags) &&
          (flags & 8) != 0 && mem_read<uint32_t>(pawn + 0x128, idx) && idx <= 3)
        slot = idx;
    }
    wmtk_ctx_set_arg(ctx, 0, slot);
    return WMTK_ACT_PASS;
  }
  return WMTK_ACT_PASS;
}

// RTC capture: slot36/38/ev6380/inside entry hooks. These fire on the
// volume/physics thread, so they must not enter Lua (old asm caves ran
// inline on the calling thread). Resolves the entering pawn and stores
// actidx/valid/armed into the rtc state block (offsets: idx0 valid1
// ctr2 locked3 armed4 site5); kind36 also checks vol+0x70 already-fired
int rtc_capture_impl(WmtkHookCtx *ctx, int kind, int site_id) {
  SPDLOG_WARN("wmtk.rtcdbg: cap{} entry ecx=0x{:X}", kind, ctx->ecx);
  auto *blk = static_cast<uint8_t *>(mixin::state_block("rtc", 256));
  if (kind == 36) {
    uint8_t fired = 0;
    if (!mem_read<uint8_t>(ctx->ecx + 0x70, fired) || fired != 0)
      return WMTK_ACT_PASS;
  }
  if (blk[3] != 0 || blk[76] != 0) // locked / ending
    return WMTK_ACT_PASS;
  const uint32_t handle_ptr = wmtk_ctx_arg(ctx, 0);
  SPDLOG_WARN("wmtk.rtcdbg: cap{} handle_ptr=0x{:X} ecx=0x{:X}", kind,
              handle_ptr, ctx->ecx);
  uint32_t handle = 0;
  void *lvl = we::level();
  if (lvl == nullptr || we::resolve_handle == nullptr ||
      !mem_read<uint32_t>(handle_ptr, handle) || handle == 0)
    return WMTK_ACT_PASS;
  const uint32_t pawn = we::resolve_handle(lvl, &handle);
  uint32_t flags = 0;
  uint32_t idx = 0;
  if (pawn == 0 || !mem_read<uint32_t>(pawn + 0x5c, flags) ||
      (flags & 8) == 0 || !mem_read<uint32_t>(pawn + 0x128, idx) || idx > 3)
    return WMTK_ACT_PASS;
  SPDLOG_WARN("wmtk.rtcdbg: cap{} pawn=0x{:X} idx={}", kind, pawn, idx);
  blk[0] = static_cast<uint8_t>(idx);
  blk[1] = 1;
  blk[4] = 1;
  blk[5] = static_cast<uint8_t>(site_id);
  blk[2] = static_cast<uint8_t>(blk[2] + 1);
  return WMTK_ACT_PASS;
}

int rtc_cap36(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 36, 1); }
int rtc_cap38(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 38, 2); }
int rtc_cap6380(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 6380, 3); }
int rtc_capinside(WmtkHookCtx *ctx) { return rtc_capture_impl(ctx, 37, 4); }

// RTC latch hooks as C handlers: EndRTC/Start can be reached from Lua
// via KillRTC/exec inside a deferred coroutine - entering the main Lua
// stack from there corrupts the coroutine. State writes only, no Lua
int rtc_start_latch(WmtkHookCtx *ctx) {
  (void)ctx;
  auto *blk = static_cast<uint8_t *>(mixin::state_block("rtc", 256));
  blk[3] = 1;
  blk[76] = 0;
  blk[7] = 0;
  blk[75] = 0;
  if (blk[4] != 0)
    blk[4] = 0;
  else
    blk[1] = 0;
  return WMTK_ACT_PASS;
}

int rtc_end_head(WmtkHookCtx *ctx) {
  (void)ctx;
  auto *blk = static_cast<uint8_t *>(mixin::state_block("rtc", 256));
  blk[3] = 0;
  blk[76] = 1;
  blk[4] = 0;
  blk[7] = 0;
  blk[75] = 0;
  return WMTK_ACT_PASS;
}

int rtc_end_ret(WmtkHookCtx *ctx) {
  (void)ctx;
  auto *blk = static_cast<uint8_t *>(mixin::state_block("rtc", 256));
  blk[1] = 0;
  blk[3] = 0;
  blk[4] = 0;
  blk[76] = 0;
  blk[7] = 0;
  blk[75] = 0;
  return WMTK_ACT_PASS;
}

// basev31 (UnSetUpMission head): clear activator camobj fixed state at
// template end. C handler because this fires per-template during level
// unload - Lua callback latency there races teardown order and a
// following template's ChangeState lands on a destroyed dialog
typedef uint32_t (*GmpFn)(void *, int) WMTK_THISCALL;
typedef uint32_t (*NbFn)();
typedef uint32_t (*Slot34Fn)(void *, int) WMTK_THISCALL;

uint32_t camobj_of(uint32_t idx) {
  void *gd = we::game_data();
  void *lvl = we::level();
  if (gd == nullptr || lvl == nullptr || we::resolve_handle == nullptr)
    return 0;
  auto gmp = reinterpret_cast<GmpFn>(we::at(0x6b3740));
  const uint32_t mid = gmp(gd, static_cast<int>(idx));
  if (mid == 0)
    return 0;
  const uint32_t agent =
      we::resolve_handle(lvl, ptr_at<const uint32_t>(mid + 0x70));
  if (agent == 0)
    return 0;
  uint32_t pawn = 0;
  if (!mem_read<uint32_t>(agent + 0x4a4, pawn) || pawn == 0)
    return 0;
  const uint32_t entity =
      we::resolve_handle(lvl, ptr_at<const uint32_t>(pawn + 0x58));
  if (entity == 0)
    return 0;
  uint32_t cell = 0;
  if (!mem_read<uint32_t>(entity + 0x118, cell) || cell == 0)
    return 0;
  const uint32_t user =
      we::resolve_handle(lvl, ptr_at<const uint32_t>(cell + idx * 4));
  if (user == 0)
    return 0;
  uint32_t vt = 0;
  if (!mem_read<uint32_t>(user, vt) || vt != addr_of(we::at(0x7b3874)))
    return 0;
  uint32_t fn = 0;
  if (!mem_read<uint32_t>(vt + 0x88, fn) || fn != addr_of(we::at(0x401210)))
    return 0;
  const uint32_t field = reinterpret_cast<Slot34Fn>(fn)(ptr_at<void>(user), -1);
  if (field == 0)
    return 0;
  return we::resolve_handle(lvl, ptr_at<const uint32_t>(field));
}

int cam_clear_unsetup(WmtkHookCtx *ctx) {
  auto *panel = static_cast<uint8_t *>(mixin::state_block("p2panel", 64));
  const uint8_t param = static_cast<uint8_t>(wmtk_ctx_arg(ctx, 0));
  if (param != 0 && panel[kPanelActive] == 0)
    return WMTK_ACT_PASS;
  auto nb_fn = reinterpret_cast<NbFn>(we::at(0x6b2240));
  if (nb_fn == nullptr || nb_fn() < 2)
    return WMTK_ACT_PASS;
  panel[kPanelActive] = 0;
  const uint32_t want = panel[kPanelWant] <= 3 ? panel[kPanelWant] : 0;
  const uint32_t cam = camobj_of(want);
  if (cam != 0) {
    mem_write<uint32_t>(cam + 0xd4, 0xd);
    mem_write<uint32_t>(cam + 0xd8, 0);
    mem_write<uint8_t>(cam + 0xdc, 0);
    mem_write<uint32_t>(cam + 0x4e0, 0);
    mem_write<uint32_t>(cam + 0x4e4, 0);
    mem_write<uint32_t>(cam + 0x4ec, 0);
    for (int i = 0; i < 25; ++i)
      mem_write<uint32_t>(cam + 0xe0 + i * 4, 0);
  }
  return WMTK_ACT_PASS;
}

} // namespace

namespace patches_mixin {

void register_handlers() {
  static constexpr uint32_t kGwantsPref[] = {
      0x6d6aa1, 0x6d9a16, 0x6d9a8b, 0x6dd0e3, 0x6e3628, 0x6e38d0, 0x6e3a65,
      0x6e7db0, 0x6eb4e1, 0x6ebf62, 0x6ec021, 0x6ec8c1, 0x6ed347, 0x6ed996,
      0x6f08c7, 0x6f1a07, 0x6f1a7e, 0x6fee23, 0x7003a4, 0x700c07,
  };
  static constexpr uint32_t kLSavesPref[] = {0x6e3aef, 0x6e3b05, 0x6e3b3f};
  static constexpr uint32_t kRtcsPref[] = {
      0x694ca7, 0x695ad6, 0x696c8a, 0x696e91, 0x6999f0, 0x699a2c, 0x699b91,
      0x69b5e7, 0x69b649, 0x69b6a7, 0x69c981, 0x69c9a4, 0x69d4a2, 0x69ec86,
  };
  g_gwants = resolve_sorted(kGwantsPref, std::size(kGwantsPref));
  g_lsaves = resolve_sorted(kLSavesPref, std::size(kLSavesPref));
  g_rtcs = resolve_sorted(kRtcsPref, std::size(kRtcsPref));
  g_leveltrans_ret = addr_of(we::at(0x6c51c1));
  mixin::register_c("gmp_bind", &gmp_bind);
  mixin::register_c("rtc_cap36", &rtc_cap36);
  mixin::register_c("rtc_cap38", &rtc_cap38);
  mixin::register_c("rtc_cap6380", &rtc_cap6380);
  mixin::register_c("rtc_capinside", &rtc_capinside);
  mixin::register_c("rtc_start_latch", &rtc_start_latch);
  mixin::register_c("rtc_end_head", &rtc_end_head);
  mixin::register_c("rtc_end_ret", &rtc_end_ret);
  mixin::register_c("cam_clear_unsetup", &cam_clear_unsetup);
}

} // namespace patches_mixin
