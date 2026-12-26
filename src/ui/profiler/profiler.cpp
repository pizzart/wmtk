// profiler.cpp - ImGui profiler window with Lua + Mixin tabs.
// A detached sampler thread (started on first tick_frame) snapshots mixin
// counters and drains the lua_profiler ring every 200ms while the window is
// active, computes per-frame averages (EMA) and publishes sorted snapshots
// under mutexes; draw() (render thread) only renders the snapshots.
// Profiling (mixin inline counters + LuaJIT sampler) is enabled only while
// the window is visible and the overlay is open, and disabled on hide

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <imgui.h>

#include "api/common/lua_profiler.h"
#include "api/common/mixin.h"
#include "ui/profiler/profiler.h"
#include "ui/ui.h"

namespace ui {
namespace profiler {

bool g_visible = false;
int g_tab_request = -1; // pending tab select for draw_overlay_window

namespace {

std::atomic<uint64_t> g_frame_no = 0;
bool g_lua_want = true; // Lua tab profiling checkbox (enabled on open)

// --- sampler thread state (thread -> published snapshot -> draw)

struct SampleRow {
  mixin::InjectProfile prof;
  double calls_per_frame = 0; // EMA of delta calls / delta frames
  double ns_per_frame = 0;    // EMA of delta bridge ns / delta frames
};

struct Published {
  std::vector<SampleRow> rows; // sorted by total_ns desc
  uint64_t frame_no = 0;
  double total_calls_per_frame = 0;
  bool sampled = false;
};

std::mutex g_pub_mutex;
Published g_published;

struct PrevCounters {
  uint64_t calls = 0;
  uint64_t total_ns = 0;
  double calls_per_frame = 0;
  double ns_per_frame = 0;
  bool seen = false;
};

void sampler_loop() {
  using namespace std::chrono_literals;
  std::unordered_map<int, PrevCounters> prev;
  uint64_t prev_frames = 0;
  bool have_prev_frames = false;
  bool lua_rebase = true;
  auto next_due = std::chrono::steady_clock::now();

  for (;;) {
    const bool active = g_visible && g_show_overlay;
    if (!active) {
      prev.clear();
      have_prev_frames = false;
      lua_rebase = true;
      std::this_thread::sleep_for(100ms);
      continue;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < next_due) {
      auto wait = next_due - now;
      if (wait > 100ms)
        wait = 100ms;
      std::this_thread::sleep_for(wait);
      continue;
    }
    next_due = now + 200ms;

    const uint64_t frames = g_frame_no.load(std::memory_order_relaxed);
    const uint64_t d_frames =
        have_prev_frames && frames >= prev_frames ? frames - prev_frames : 0;

    // Lua profiler: drain ring + aggregate + publish on this worker
    // thread; skipped (stale snapshot kept) while Lua profiling is off
    if (lua_profiler::enabled()) {
      lua_profiler::sample_tick(frames, lua_rebase);
      lua_rebase = false;
    } else {
      lua_rebase = true;
    }

    Published pub;
    pub.frame_no = frames;
    pub.sampled = true;
    for (auto &p : mixin::profile_snapshot()) {
      PrevCounters &pc = prev[p.id];
      // Counter went backwards (profile_reset) or new inject: the whole
      // current value is the delta since reset/first sight
      const uint64_t d_calls =
          pc.seen && p.calls >= pc.calls ? p.calls - pc.calls : p.calls;
      const uint64_t d_ns = pc.seen && p.total_ns >= pc.total_ns
                                ? p.total_ns - pc.total_ns
                                : p.total_ns;
      double cpf = 0, npf = 0;
      if (d_frames > 0) {
        cpf = static_cast<double>(d_calls) / static_cast<double>(d_frames);
        npf = static_cast<double>(d_ns) / static_cast<double>(d_frames);
      }
      if (pc.seen && d_frames > 0) {
        pc.calls_per_frame += 0.5 * (cpf - pc.calls_per_frame);
        pc.ns_per_frame += 0.5 * (npf - pc.ns_per_frame);
      } else {
        pc.calls_per_frame = cpf;
        pc.ns_per_frame = npf;
      }
      pc.calls = p.calls;
      pc.total_ns = p.total_ns;
      pc.seen = true;

      SampleRow row;
      row.prof = std::move(p);
      row.calls_per_frame = pc.calls_per_frame;
      row.ns_per_frame = pc.ns_per_frame;
      pub.total_calls_per_frame += row.calls_per_frame;
      pub.rows.push_back(std::move(row));
    }
    std::sort(pub.rows.begin(), pub.rows.end(),
              [](const SampleRow &a, const SampleRow &b) {
                if (a.prof.total_ns != b.prof.total_ns)
                  return a.prof.total_ns > b.prof.total_ns;
                return a.prof.calls > b.prof.calls;
              });

    {
      std::lock_guard<std::mutex> lock(g_pub_mutex);
      g_published = std::move(pub);
    }
    prev_frames = frames;
    have_prev_frames = true;
  }
}

// --- formatting helpers

void fmt_us(char *buf, size_t cap, double ns) {
  if (ns >= 1000000.0)
    std::snprintf(buf, cap, "%.3f ms", ns / 1e6);
  else if (ns >= 1000.0)
    std::snprintf(buf, cap, "%.2f us", ns / 1e3);
  else
    std::snprintf(buf, cap, "%.0f ns", ns);
}

void fmt_calls(char *buf, size_t cap, double n) {
  if (n >= 1000000.0)
    std::snprintf(buf, cap, "%.2fM", n / 1e6);
  else if (n >= 1000.0)
    std::snprintf(buf, cap, "%.1fk", n / 1e3);
  else
    std::snprintf(buf, cap, "%.2f", n);
}

void fmt_count(char *buf, size_t cap, uint64_t n) {
  fmt_calls(buf, cap, static_cast<double>(n));
  // plain integers below 1000 read better without decimals
  if (n < 1000)
    std::snprintf(buf, cap, "%llu", static_cast<unsigned long long>(n));
}

// --- profiler window state (per tab)

struct MixinTabState {
  bool hide_zero = true;
  char filter[128] = {};
};

struct LuaTabState {
  char filter[128] = {};
};

MixinTabState g_mixin_state;
LuaTabState g_lua_state;

// --- Lua tab

void draw_lua_tab() {
  bool on = lua_profiler::enabled();
  if (ImGui::Checkbox("Profiling##Lua", &on)) {
    g_lua_want = on;
    lua_profiler::set_enabled(on);
  }
  ImGui::SameLine();
  if (ImGui::Button("Reset##Lua"))
    lua_profiler::reset();
  ImGui::SameLine();
  ImGui::SetNextItemWidth(180.0f);
  ImGui::InputTextWithHint("##LuaFilter", "Filter...", g_lua_state.filter,
                           sizeof(g_lua_state.filter));

  lua_profiler::Snapshot snap = lua_profiler::snapshot();
  const double total_ms =
      static_cast<double>(snap.total_samples) * lua_profiler::kSampleIntervalMs;
  char time_buf[64];
  fmt_us(time_buf, sizeof(time_buf), total_ms * 1e6);
  ImGui::Text("%zu functions, %llu samples (~%s), dropped %llu (frame %llu)",
              snap.rows.size(),
              static_cast<unsigned long long>(snap.total_samples), time_buf,
              static_cast<unsigned long long>(snap.dropped_samples),
              static_cast<unsigned long long>(snap.frame_no));
  if (ImGui::IsItemHovered())
    ImGui::SetTooltip("LuaJIT statistical sampler, ~%d ms/sample (timer "
                      "thread); ring drain, aggregation and per-frame rates "
                      "run on the profiler worker thread",
                      lua_profiler::kSampleIntervalMs);
  ImGui::Separator();

  const ImGuiTableFlags flags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
      ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate;
  if (ImGui::BeginTable("##LuaProfiles", 6, flags)) {
    ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Samples", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthFixed, 64.0f);
    ImGui::TableSetupColumn("Total", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableSetupColumn("Smp/f", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn("Time/f", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableHeadersRow();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Samples: cumulative sampled hits. Total: samples * "
                        "%d ms. Smp/f, Time/f: per-frame averages over the "
                        "sampler interval (200ms), EMA-smoothed",
                        lua_profiler::kSampleIntervalMs);

    std::vector<const lua_profiler::FuncProfile *> sorted;
    sorted.reserve(snap.rows.size());
    for (const auto &r : snap.rows) {
      if (g_lua_state.filter[0] != '\0' &&
          r.name.find(g_lua_state.filter) == std::string::npos)
        continue;
      sorted.push_back(&r);
    }
    if (ImGuiTableSortSpecs *sorts = ImGui::TableGetSortSpecs()) {
      if (sorts->SpecsCount > 0) {
        const ImGuiTableColumnSortSpecs *s = &sorts->Specs[0];
        const bool asc = s->SortDirection == ImGuiSortDirection_Ascending;
        const uint64_t share_total = snap.total_samples;
        std::sort(
            sorted.begin(), sorted.end(),
            [s, asc, share_total](const lua_profiler::FuncProfile *a,
                                  const lua_profiler::FuncProfile *b) {
              int cmp = 0;
              switch (s->ColumnIndex) {
              case 0:
                cmp = a->name.compare(b->name);
                break;
              case 1:
                cmp = a->samples == b->samples
                          ? 0
                          : (a->samples < b->samples ? -1 : 1);
                break;
              case 2:
                if (share_total != 0) {
                  const double sa = 100.0 * static_cast<double>(a->samples) /
                                    static_cast<double>(share_total);
                  const double sb = 100.0 * static_cast<double>(b->samples) /
                                    static_cast<double>(share_total);
                  cmp = sa == sb ? 0 : (sa < sb ? -1 : 1);
                }
                break;
              case 3:
                cmp = a->samples == b->samples
                          ? 0
                          : (a->samples < b->samples ? -1 : 1);
                break;
              case 4:
                cmp = a->samples_per_frame == b->samples_per_frame
                          ? 0
                          : (a->samples_per_frame < b->samples_per_frame ? -1
                                                                         : 1);
                break;
              case 5:
                cmp = a->ms_per_frame == b->ms_per_frame
                          ? 0
                          : (a->ms_per_frame < b->ms_per_frame ? -1 : 1);
                break;
              default:
                break;
              }
              return asc ? cmp < 0 : cmp > 0;
            });
      }
    }

    int shown = 0;
    for (const auto rp : sorted) {
      const auto &r = *rp;
      if (g_lua_state.filter[0] != '\0' &&
          r.name.find(g_lua_state.filter) == std::string::npos)
        continue;
      ++shown;

      char c_samples[24], c_share[24], c_total[32], c_spf[24], c_tpf[32];
      fmt_count(c_samples, sizeof(c_samples), r.samples);
      const double share = snap.total_samples != 0
                               ? 100.0 * static_cast<double>(r.samples) /
                                     static_cast<double>(snap.total_samples)
                               : 0.0;
      std::snprintf(c_share, sizeof(c_share), "%.1f%%", share);
      const double row_ms =
          static_cast<double>(r.samples) * lua_profiler::kSampleIntervalMs;
      fmt_us(c_total, sizeof(c_total), row_ms * 1e6);
      fmt_calls(c_spf, sizeof(c_spf), r.samples_per_frame);
      fmt_us(c_tpf, sizeof(c_tpf), r.ms_per_frame * 1e6);

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(r.name.c_str());
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(c_samples);
      ImGui::TableSetColumnIndex(2);
      ImGui::TextUnformatted(c_share);
      ImGui::TableSetColumnIndex(3);
      ImGui::TextUnformatted(c_total);
      ImGui::TableSetColumnIndex(4);
      ImGui::TextUnformatted(c_spf);
      ImGui::TableSetColumnIndex(5);
      ImGui::TextUnformatted(c_tpf);
    }
    ImGui::EndTable();
    if (shown == 0)
      ImGui::TextUnformatted(!snap.sampled
                                 ? (lua_profiler::enabled()
                                        ? "Waiting for first sample..."
                                        : "Lua profiling off")
                                 : "No Lua samples yet");
  }
}

// --- Mixin tab

void draw_mixin_tab() {
  bool on = mixin::profile_enabled();
  if (ImGui::Checkbox("Profiling##Mixin", &on))
    mixin::set_profile_enabled(on);
  ImGui::SameLine();
  if (ImGui::Button("Reset##Mixin"))
    mixin::profile_reset();
  ImGui::SameLine();
  ImGui::Checkbox("Hide zero##Mixin", &g_mixin_state.hide_zero);
  ImGui::SameLine();
  ImGui::SetNextItemWidth(180.0f);
  ImGui::InputTextWithHint("##MixinFilter", "Filter...", g_mixin_state.filter,
                           sizeof(g_mixin_state.filter));

  Published pub;
  {
    std::lock_guard<std::mutex> lock(g_pub_mutex);
    pub = g_published;
  }

  uint64_t tot_calls = 0;
  uint64_t tot_ns = 0;
  uint64_t tot_pass = 0;
  for (const auto &r : pub.rows) {
    tot_calls += r.prof.calls;
    tot_ns += r.prof.total_ns;
    tot_pass += r.prof.passthrough;
  }
  char buf_a[64], buf_b[32];
  fmt_us(buf_a, sizeof(buf_a), static_cast<double>(tot_ns));
  fmt_calls(buf_b, sizeof(buf_b), pub.total_calls_per_frame);
  ImGui::Text("%zu injects, %llu calls, %llu passthrough, total %s, %s "
              "calls/frame (frame %llu)",
              pub.rows.size(), static_cast<unsigned long long>(tot_calls),
              static_cast<unsigned long long>(tot_pass), buf_a, buf_b,
              static_cast<unsigned long long>(pub.frame_no));
  ImGui::Separator();

  const ImGuiTableFlags flags =
      ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersOuter |
      ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
      ImGuiTableFlags_Sortable | ImGuiTableFlags_SortTristate;
  if (ImGui::BeginTable("##MixinProfiles", 12, flags)) {
    ImGui::TableSetupColumn("Inject", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 52.0f);
    ImGui::TableSetupColumn("Handler", ImGuiTableColumnFlags_WidthFixed,
                            120.0f);
    ImGui::TableSetupColumn("Site", ImGuiTableColumnFlags_WidthFixed, 76.0f);
    ImGui::TableSetupColumn("Calls", ImGuiTableColumnFlags_WidthFixed, 64.0f);
    ImGui::TableSetupColumn("Calls/f", ImGuiTableColumnFlags_WidthFixed, 72.0f);
    ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthFixed, 56.0f);
    ImGui::TableSetupColumn("Total", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableSetupColumn("Time/f", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableSetupColumn("Avg", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableSetupColumn("Max", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableSetupColumn("Last", ImGuiTableColumnFlags_WidthFixed, 84.0f);
    ImGui::TableHeadersRow();
    if (ImGui::IsItemHovered())
      ImGui::SetTooltip("Calls/f and Time/f: per-frame averages over the "
                        "sampler interval (200ms), EMA-smoothed");

    std::vector<const SampleRow *> sorted;
    sorted.reserve(pub.rows.size());
    for (const auto &row : pub.rows) {
      const auto &r = row.prof;
      if (g_mixin_state.hide_zero && r.calls == 0 && r.passthrough == 0)
        continue;
      if (g_mixin_state.filter[0] != '\0' &&
          r.label.find(g_mixin_state.filter) == std::string::npos &&
          r.handler.find(g_mixin_state.filter) == std::string::npos)
        continue;
      sorted.push_back(&row);
    }
    if (ImGuiTableSortSpecs *sorts = ImGui::TableGetSortSpecs()) {
      if (sorts->SpecsCount > 0) {
        const ImGuiTableColumnSortSpecs *s = &sorts->Specs[0];
        const bool asc = s->SortDirection == ImGuiSortDirection_Ascending;
        std::sort(
            sorted.begin(), sorted.end(),
            [s, asc](const SampleRow *a, const SampleRow *b) {
              int cmp = 0;
              switch (s->ColumnIndex) {
              case 0:
                cmp = a->prof.label.compare(b->prof.label);
                break;
              case 1:
                cmp = a->prof.mode == b->prof.mode
                          ? 0
                          : (a->prof.mode < b->prof.mode ? -1 : 1);
                break;
              case 2:
                cmp = a->prof.handler.compare(b->prof.handler);
                break;
              case 3:
                cmp = a->prof.site == b->prof.site
                          ? 0
                          : (a->prof.site < b->prof.site ? -1 : 1);
                break;
              case 4:
                cmp = a->prof.calls == b->prof.calls
                          ? 0
                          : (a->prof.calls < b->prof.calls ? -1 : 1);
                break;
              case 5:
                cmp = a->calls_per_frame == b->calls_per_frame
                          ? 0
                          : (a->calls_per_frame < b->calls_per_frame ? -1 : 1);
                break;
              case 6:
                cmp =
                    a->prof.passthrough == b->prof.passthrough
                        ? 0
                        : (a->prof.passthrough < b->prof.passthrough ? -1 : 1);
                break;
              case 7:
                cmp = a->prof.total_ns == b->prof.total_ns
                          ? 0
                          : (a->prof.total_ns < b->prof.total_ns ? -1 : 1);
                break;
              case 8:
                cmp = a->ns_per_frame == b->ns_per_frame
                          ? 0
                          : (a->ns_per_frame < b->ns_per_frame ? -1 : 1);
                break;
              case 9: {
                double avga = a->prof.calls
                                  ? static_cast<double>(a->prof.total_ns) /
                                        static_cast<double>(a->prof.calls)
                                  : 0.0;
                double avgb = b->prof.calls
                                  ? static_cast<double>(b->prof.total_ns) /
                                        static_cast<double>(b->prof.calls)
                                  : 0.0;
                cmp = avga == avgb ? 0 : (avga < avgb ? -1 : 1);
                break;
              }
              case 10:
                cmp = a->prof.max_ns == b->prof.max_ns
                          ? 0
                          : (a->prof.max_ns < b->prof.max_ns ? -1 : 1);
                break;
              case 11:
                cmp = a->prof.last_ns == b->prof.last_ns
                          ? 0
                          : (a->prof.last_ns < b->prof.last_ns ? -1 : 1);
                break;
              default:
                break;
              }
              return asc ? cmp < 0 : cmp > 0;
            });
      }
    }

    int shown = 0;
    for (const auto rp : sorted) {
      const auto &row = *rp;
      const auto &r = row.prof;
      if (g_mixin_state.hide_zero && r.calls == 0 && r.passthrough == 0)
        continue;
      if (g_mixin_state.filter[0] != '\0' &&
          r.label.find(g_mixin_state.filter) == std::string::npos &&
          r.handler.find(g_mixin_state.filter) == std::string::npos)
        continue;
      ++shown;

      char site_buf[16];
      if (r.site != 0)
        std::snprintf(site_buf, sizeof(site_buf), "0x%X",
                      static_cast<unsigned int>(r.site));
      else
        std::snprintf(site_buf, sizeof(site_buf), "-");

      const double avg = r.calls != 0 ? static_cast<double>(r.total_ns) /
                                            static_cast<double>(r.calls)
                                      : 0;
      char c_calls[24], c_cpf[24], c_pass[24], c_tot[32], c_tpf[32], c_avg[32],
          c_max[32], c_last[32];
      fmt_count(c_calls, sizeof(c_calls), r.calls);
      fmt_calls(c_cpf, sizeof(c_cpf), row.calls_per_frame);
      fmt_count(c_pass, sizeof(c_pass), r.passthrough);
      fmt_us(c_tot, sizeof(c_tot), static_cast<double>(r.total_ns));
      fmt_us(c_tpf, sizeof(c_tpf), row.ns_per_frame);
      fmt_us(c_avg, sizeof(c_avg), avg);
      fmt_us(c_max, sizeof(c_max), static_cast<double>(r.max_ns));
      fmt_us(c_last, sizeof(c_last), static_cast<double>(r.last_ns));

      ImGui::TableNextRow();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(r.label.c_str());
      if (ImGui::IsItemHovered())
        ImGui::SetTooltip("id=%d func=0x%X site=0x%X\n%s", r.id,
                          static_cast<unsigned int>(r.func),
                          static_cast<unsigned int>(r.site), r.label.c_str());
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(mixin::profile_mode_name(r.mode));
      ImGui::TableSetColumnIndex(2);
      ImGui::TextUnformatted(r.handler.empty() ? "-" : r.handler.c_str());
      ImGui::TableSetColumnIndex(3);
      ImGui::TextUnformatted(site_buf);
      ImGui::TableSetColumnIndex(4);
      ImGui::TextUnformatted(c_calls);
      ImGui::TableSetColumnIndex(5);
      ImGui::TextUnformatted(c_cpf);
      ImGui::TableSetColumnIndex(6);
      ImGui::TextUnformatted(c_pass);
      ImGui::TableSetColumnIndex(7);
      ImGui::TextUnformatted(c_tot);
      ImGui::TableSetColumnIndex(8);
      ImGui::TextUnformatted(c_tpf);
      ImGui::TableSetColumnIndex(9);
      ImGui::TextUnformatted(c_avg);
      ImGui::TableSetColumnIndex(10);
      ImGui::TextUnformatted(c_max);
      ImGui::TableSetColumnIndex(11);
      ImGui::TextUnformatted(c_last);
    }
    ImGui::EndTable();
    if (shown == 0)
      ImGui::TextUnformatted(
          !pub.sampled
              ? "Waiting for first sample..."
              : (pub.rows.empty() ? "No mixins installed" : "No rows match"));
  }
}

} // namespace

void tick_frame() {
  // Called only from ui::frame on the Present (main) thread
  static bool started = false;
  if (!started) {
    started = true;
    std::thread(sampler_loop).detach();
  }
  g_frame_no.fetch_add(1, std::memory_order_relaxed);

  // Enable profiling only while the Profiler tab is selected and the
  // overlay open; leaving the tab / closing the overlay turns both off
  const bool active = g_visible && g_show_overlay;
  static bool was_active = false;
  if (active != was_active) {
    if (active) {
      mixin::set_profile_enabled(true);
      if (g_lua_want)
        lua_profiler::set_enabled(true);
    } else {
      mixin::set_profile_enabled(false);
      lua_profiler::set_enabled(false);
    }
    was_active = active;
  }
}

void request_visible(bool on) {
  g_visible = on;
  g_tab_request = on ? 1 : 0;
}

int take_tab_request() {
  const int req = g_tab_request;
  g_tab_request = -1;
  return req;
}

void draw_tab() {
  if (ImGui::BeginTabBar("##ProfilerTabs")) {
    if (ImGui::BeginTabItem("Lua")) {
      draw_lua_tab();
      ImGui::EndTabItem();
    }
    if (ImGui::BeginTabItem("Mixin")) {
      draw_mixin_tab();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
}

} // namespace profiler
} // namespace ui
