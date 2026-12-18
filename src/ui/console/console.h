#pragma once

// Console overlay window (log view, TSC/Lua inputs). Drawn from ui::frame()
extern bool g_log_tsc_commands;

namespace ui {
namespace console {

void draw();

} // namespace console
} // namespace ui
