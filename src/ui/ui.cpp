// ui.cpp - ImGui/DX9 overlay lifecycle: context/device init, frame render,
// reset/shutdown, cursor policy and mouse polling

#include <cstdint>
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <d3d9.h>

#include <imgui.h>
#include <imgui_impl_dx9.h>
#include <imgui_impl_win32.h>

#include <spdlog/spdlog.h>

#include "core/addr.h"
#include "mod/mod_hooks.h"
#include "ui/console/console.h"
#include "ui/profiler/profiler.h"
#include "ui/ui.h"

bool g_show_overlay = false;
static bool g_imgui_ready = false;
static bool g_imgui_context = false;

namespace {

// --- DX9 device-state tracking (kept from fmtk)

enum class WMTKDX9DeviceState : uint8_t {
  Unknown,
  Ready,
  Lost,
  Unavailable,
};

struct WMTKDX9StateTracker {
  WMTKDX9DeviceState last_state = WMTKDX9DeviceState::Unknown;
  bool imgui_device_objects_valid = false;
};

WMTKDX9StateTracker g_dx9_state{};

static void update_imgui_cursor_policy() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  ImGuiIO &io = ImGui::GetIO();
  // Let the game own the OS cursor and draw an ImGui cursor only when overlay
  // is open
  io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
  io.MouseDrawCursor = g_show_overlay;
}

static const char *dx9_device_state_to_string(WMTKDX9DeviceState state) {
  switch (state) {
  case WMTKDX9DeviceState::Ready:
    return "ready";
  case WMTKDX9DeviceState::Lost:
    return "lost";
  case WMTKDX9DeviceState::Unavailable:
    return "unavailable";
  case WMTKDX9DeviceState::Unknown:
  default:
    return "unknown";
  }
}

static WMTKDX9DeviceState get_dx9_device_state(HRESULT test_result,
                                               bool engine_device_lost) {
  if (engine_device_lost || test_result == D3DERR_DEVICELOST ||
      test_result == D3DERR_DEVICENOTRESET)
    return WMTKDX9DeviceState::Lost;
  if (test_result == D3D_OK)
    return WMTKDX9DeviceState::Ready;
  return WMTKDX9DeviceState::Unavailable;
}

static void update_dx9_imgui_device_state() {
  if (ImGui::GetCurrentContext() == nullptr)
    return;

  IDirect3DDevice9 *dev = static_cast<IDirect3DDevice9 *>(we::g_d3d_device);
  if (dev == nullptr) {
    if (g_dx9_state.last_state != WMTKDX9DeviceState::Unavailable) {
      SPDLOG_WARN("DX9 transition: {} -> {}",
                  dx9_device_state_to_string(g_dx9_state.last_state),
                  dx9_device_state_to_string(WMTKDX9DeviceState::Unavailable));
      g_dx9_state.last_state = WMTKDX9DeviceState::Unavailable;
    }
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects (device unavailable)");
    }
    return;
  }

  HRESULT test_result = dev->TestCooperativeLevel();
  if (we::g_device_lost && test_result == D3D_OK) {
    SPDLOG_WARN(
        "DX9: device_lost was set while device is ready; clearing stale flag");
    we::g_device_lost = false;
  }

  WMTKDX9DeviceState next_state =
      get_dx9_device_state(test_result, we::g_device_lost);
  if (next_state != g_dx9_state.last_state) {
    SPDLOG_DEBUG("DX9 transition: {} -> {} (TestCooperativeLevel=0x{:08X}, "
                 "device_lost={})",
                 dx9_device_state_to_string(g_dx9_state.last_state),
                 dx9_device_state_to_string(next_state),
                 static_cast<unsigned int>(test_result),
                 we::g_device_lost ? 1 : 0);
    g_dx9_state.last_state = next_state;
  }

  if (next_state == WMTKDX9DeviceState::Lost ||
      next_state == WMTKDX9DeviceState::Unavailable) {
    if (g_dx9_state.imgui_device_objects_valid) {
      ImGui_ImplDX9_InvalidateDeviceObjects();
      g_dx9_state.imgui_device_objects_valid = false;
      SPDLOG_INFO("DX9 ImGui: invalidated device objects");
    }
    return;
  }

  if (next_state == WMTKDX9DeviceState::Ready &&
      !g_dx9_state.imgui_device_objects_valid) {
    if (ImGui_ImplDX9_CreateDeviceObjects()) {
      g_dx9_state.imgui_device_objects_valid = true;
      SPDLOG_INFO("DX9 ImGui: recreated device objects");
    } else {
      SPDLOG_WARN("DX9 ImGui: failed to recreate device objects");
    }
  }
}

// Poll the mouse directly: while the engine's modal menu owns the mouse
// our hwnd gets no WM_MOUSE* messages to feed ImGui
void poll_imgui_mouse() {
  if (we::g_hwnd == nullptr || GetForegroundWindow() != we::g_hwnd)
    return;

  ImGuiIO &io = ImGui::GetIO();

  POINT pt{};
  if (GetCursorPos(&pt) && ScreenToClient(we::g_hwnd, &pt))
    io.AddMousePosEvent(static_cast<float>(pt.x), static_cast<float>(pt.y));

  static const int vk_buttons[] = {VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
                                   VK_XBUTTON1, VK_XBUTTON2};
  for (int i = 0; i < 5; ++i)
    io.AddMouseButtonEvent(i, (GetAsyncKeyState(vk_buttons[i]) & 0x8000) != 0);
}

} // namespace

namespace ui {

// Create the ImGui context + config (safe before the D3D device exists)
void init() {
  if (g_imgui_context)
    return;
  IMGUI_CHECKVERSION();
  ImGui::CreateContext();
  ImGuiIO &io = ImGui::GetIO();
  // ini lives in .wmtk/conf with the other wmtk state (logs/snips/traces)
  CreateDirectoryA(".wmtk", nullptr);
  CreateDirectoryA(".wmtk\\conf", nullptr);
  io.IniFilename = ".wmtk\\conf\\imgui.ini";
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
  io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;
  // Window moves from the title bar only: dragging on empty space (log
  // text is not an item) must reach drag-selection, not window move
  io.ConfigWindowsMoveFromTitleBarOnly = true;

  ImGuiStyle &style = ImGui::GetStyle();
  ImGui::StyleColorsDark();
  // style.FontSizeBase = 14.0f;
  g_imgui_context = true;
  SPDLOG_DEBUG("wmtk: ImGui context initialized");
}

// Attach Win32/DX9 backends once the game window and device exist
void imgui_init() {
  if (!g_imgui_context)
    init();
  ImGui_ImplWin32_Init(we::g_hwnd);
  ImGui_ImplDX9_Init(static_cast<IDirect3DDevice9 *>(we::g_d3d_device));
  update_imgui_cursor_policy();
  g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
  g_dx9_state.imgui_device_objects_valid = true;
  update_dx9_imgui_device_state();
  g_imgui_ready = true;

  SPDLOG_INFO("wmtk: ImGui initialized");
}

void frame(bool scripts_loaded) {
  // Profiler per-frame averages + lazy sampler-thread start
  profiler::tick_frame();
  update_imgui_cursor_policy();

  // Start the Dear ImGui frame
  ImGui_ImplDX9_NewFrame();
  ImGui_ImplWin32_NewFrame();
  poll_imgui_mouse();
  ImGui::NewFrame();

  if (g_show_overlay) {
    ui::console::draw();
    ui::profiler::draw();
  }

  // Lua UI hook: mods draw ImGui widgets here (wmtk.ui bindings). Runs
  // every rendered frame so mods can do always-on HUDs too
  if (scripts_loaded)
    call_lua("on_imgui");

  // Rendering
  ImGui::EndFrame();
  ImGui::Render();
  ImGui_ImplDX9_RenderDrawData(ImGui::GetDrawData());
}

// Called before/after IDirect3DDevice9::Reset
void reset_pre() {
  if (g_imgui_ready && g_dx9_state.imgui_device_objects_valid)
    ImGui_ImplDX9_InvalidateDeviceObjects();
}

void reset_post() {
  if (g_imgui_ready && g_dx9_state.last_state == WMTKDX9DeviceState::Ready)
    g_dx9_state.imgui_device_objects_valid =
        ImGui_ImplDX9_CreateDeviceObjects();
}

// Best-effort shutdown on DLL_PROCESS_DETACH
void shutdown() {
  if (g_imgui_ready) {
    update_dx9_imgui_device_state();
    g_dx9_state.last_state = WMTKDX9DeviceState::Unknown;
    g_dx9_state.imgui_device_objects_valid = false;
    ImGui_ImplDX9_Shutdown();
    ImGui_ImplWin32_Shutdown();
    g_imgui_ready = false;
  }
  if (g_imgui_context) {
    ImGui::DestroyContext();
    g_imgui_context = false;
  }
}

bool is_ready() { return g_imgui_ready; }

bool device_ready() {
  return g_dx9_state.last_state == WMTKDX9DeviceState::Ready &&
         g_dx9_state.imgui_device_objects_valid;
}

void update_device_state() { update_dx9_imgui_device_state(); }

void update_cursor_policy() { update_imgui_cursor_policy(); }

} // namespace ui
