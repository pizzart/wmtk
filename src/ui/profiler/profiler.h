#pragma once

// Profiler tab of the unified wmtk window (ui.cpp draw_overlay_window),
// with Lua and Mixin subtabs. Profiling runs only while this tab is
// selected and the overlay is open. A detached worker thread snapshots
// mixin counters and drains the lua_profiler ring every 200ms while
// active, computes per-frame averages (EMA) and publishes snapshots; all
// ImGui stays on the render thread

namespace ui {
namespace profiler {

// True while the Profiler tab is the selected tab of the wmtk window;
// synced by the tab bar in draw_overlay_window and set immediately by
// request_visible (wmtk.profiler_open)
extern bool g_visible;

// Select the Profiler (on) or Console (off) tab on the next window draw
void request_visible(bool on);
// Pending select request for draw_overlay_window: -1 none, 0 Console,
// 1 Profiler (consumed on read)
int take_tab_request();

// Rendered-frame counter tick (called once per ui::frame). Also lazily
// starts the profiler worker thread and toggles profiling with visibility
void tick_frame();

// Profiler tab content (Lua/Mixin subtabs); caller owns the window/tab item
void draw_tab();

} // namespace profiler
} // namespace ui
