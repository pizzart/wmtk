#pragma once

// UI subsystem: ImGui/DX9 overlay lifecycle (console lives in ui/console/)
extern bool g_show_overlay;

namespace ui {

// Idempotent: create ImGui context and base IO/style config (no device needed)
void init();

// Attach Win32 + DX9 backends once device/hwnd are known
void imgui_init();

void frame(bool scripts_loaded);
void reset_pre();
void reset_post();
void shutdown();
bool is_ready();
bool device_ready();
// True when an ImGui frame must be built this Present: overlay shown
// (on_imgui hooks only dispatch then — see call_lua/HookId::ImGui).
// Gates frame build + Win32 WndProc feed
// (feeding without frames would grow the ImGui event queue unbounded)
bool imgui_active();
void update_device_state();
void update_cursor_policy();
void update_dpi();

} // namespace ui
