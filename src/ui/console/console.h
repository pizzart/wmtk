#pragma once

// Console tab of the unified wmtk window (log view, TSC/Lua inputs),
// drawn by ui.cpp draw_overlay_window; draw_options renders the Options
// menu in the window menu bar (outside the tabs) and draw_popup renders
// the input completion popup as its own window after the main window ends
extern bool g_log_tsc_commands;

namespace ui {
namespace console {

void draw_tab();
void draw_options();
void draw_popup();

} // namespace console
} // namespace ui
