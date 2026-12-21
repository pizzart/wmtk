#pragma once

// Profiler overlay window with Lua and Mixin tabs. Drawn from ui::frame()
// while visible; toggled from the console Options menu and closable via its
// title-bar X. Opening it enables profiling (off again when hidden/overlay
// closed). A detached worker thread snapshots mixin counters and drains the
// lua_profiler ring every 200ms while active, computes per-frame averages
// (EMA) and publishes snapshots; all ImGui stays on the render thread

namespace ui {
namespace profiler {

extern bool g_visible;

// Rendered-frame counter tick (called once per ui::frame). Also lazily
// starts the profiler worker thread and toggles profiling with visibility
void tick_frame();

void draw();

} // namespace profiler
} // namespace ui
