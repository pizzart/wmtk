// ui.cpp - ImGui/DX9 overlay lifecycle: context/device init, frame render,
// reset/shutdown, cursor policy and mouse polling

#include <cstdint>
#include <cstring>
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
static float g_dpi_scale = 1.0f;
static float g_framebuffer_scale_x = 1.0f;
static float g_framebuffer_scale_y = 1.0f;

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

static void update_hidpi() {
  if (!g_imgui_context)
    return;

  ImGuiIO &io = ImGui::GetIO();
  ImGuiStyle &style = ImGui::GetStyle();

  float scale = 1.0f;
  if (we::g_hwnd != nullptr)
    scale = ImGui_ImplWin32_GetDpiScaleForHwnd(we::g_hwnd);
  if (scale < 0.5f)
    scale = 0.5f;
  if (scale > 4.0f)
    scale = 4.0f;

  if (scale != g_dpi_scale) {
    style.ScaleAllSizes(scale / g_dpi_scale);
    g_dpi_scale = scale;
  }
  style.FontScaleDpi = g_dpi_scale;
  style.FontScaleMain = 1.0f;

  RECT rect{};
  if (we::g_hwnd != nullptr && GetClientRect(we::g_hwnd, &rect)) {
    const float width = static_cast<float>(rect.right - rect.left);
    const float height = static_cast<float>(rect.bottom - rect.top);
    if (width > 0.0f && height > 0.0f)
      io.DisplaySize = ImVec2(width, height);
  }

  g_framebuffer_scale_x = g_dpi_scale;
  g_framebuffer_scale_y = g_dpi_scale;
  if (IDirect3DDevice9 *dev =
          static_cast<IDirect3DDevice9 *>(we::g_d3d_device)) {
    IDirect3DSwapChain9 *swap = nullptr;
    if (SUCCEEDED(dev->GetSwapChain(0, &swap)) && swap != nullptr) {
      D3DPRESENT_PARAMETERS pp;
      std::memset(&pp, 0, sizeof pp);
      pp.SwapEffect = D3DSWAPEFFECT_DISCARD;
      if (SUCCEEDED(swap->GetPresentParameters(&pp)) &&
          pp.BackBufferWidth > 0 && pp.BackBufferHeight > 0 &&
          io.DisplaySize.x > 0.0f && io.DisplaySize.y > 0.0f) {
        g_framebuffer_scale_x =
            static_cast<float>(pp.BackBufferWidth) / io.DisplaySize.x;
        g_framebuffer_scale_y =
            static_cast<float>(pp.BackBufferHeight) / io.DisplaySize.y;
      }
      swap->Release();
    }
  }
  io.DisplayFramebufferScale =
      ImVec2(g_framebuffer_scale_x, g_framebuffer_scale_y);
}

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

  // TestCooperativeLevel is a driver call: poll every 30th frame while
  // Ready (reset hook + g_device_lost flag already track losses), every
  // frame otherwise (lost flag set / not-yet-ready recovery)
  static uint32_t test_calls = 0;
  static HRESULT last_test_result = D3D_OK;
  const bool do_test = we::g_device_lost ||
                       g_dx9_state.last_state != WMTKDX9DeviceState::Ready ||
                       (++test_calls % 30) == 0;
  HRESULT test_result = last_test_result;
  if (do_test) {
    test_result = dev->TestCooperativeLevel();
    last_test_result = test_result;
  }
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

// Unified wmtk window: Console and Profiler tabs (Profiler keeps its own
// Lua/Mixin subtabs). Profiler tab selection syncs profiler::g_visible
// (profiling gate), and a pending request_visible selects the tab once.
// Window menu bar (outside the tabs): View menu (tab toggles + Mods
// sub-menu, per-mod on_imgui enable), then console Options menu
void draw_overlay_window() {
  static bool show_console_tab = true;
  static bool show_profiler_tab = true;
  static int selected_tab = 0; // last drawn tab: 0 Console, 1 Profiler

  ImGui::SetNextWindowSize(ImVec2(940, 620), ImGuiCond_FirstUseEver);
  if (!ImGui::Begin("wmtk", &g_show_overlay, ImGuiWindowFlags_MenuBar)) {
    ImGui::End();
    return;
  }

  // Menu bar: View (extra inline padding via label spaces — menubar
  // items auto-fit their label, so padding stays symmetric; padded
  // popup window), then Options (auto-fit, label symmetric/centered)
  if (ImGui::BeginMenuBar()) {
    const float view_pad = ImGui::GetStyle().FramePadding.x * 2.0f;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(view_pad, view_pad * 0.75f));
    if (ImGui::BeginMenu("  View  ")) {
      ImGui::MenuItem("Console", nullptr, &show_console_tab);
      ImGui::MenuItem("Profiler", nullptr, &show_profiler_tab);
      if (ImGui::BeginMenu("Mods")) {
        bool any = false;
        for (auto &mh : g_mod_hooks) {
          if (!mh.has[hook_index(HookId::ImGui)])
            continue; // only mods drawing ImGui get a toggle
          any = true;
          ImGui::MenuItem(mh.name.empty() ? "(unnamed)" : mh.name.c_str(),
                          nullptr, &mh.imgui_enabled);
        }
        if (!any)
          ImGui::MenuItem("(none)", nullptr, false, false);
        ImGui::EndMenu();
      }
      ImGui::EndMenu();
    }
    ImGui::PopStyleVar();
    ui::console::draw_options();
    ImGui::EndMenuBar();
  }

  const int tab_req = ui::profiler::take_tab_request();
  bool force_console = false, force_profiler = false;
  if (tab_req == 0) {
    show_console_tab = true;
    force_console = true;
  } else if (tab_req == 1) {
    show_profiler_tab = true;
    force_profiler = true;
  }
  // A tab hidden this frame cannot stay selected: fall back to the other
  if (!show_console_tab && selected_tab == 0 && show_profiler_tab)
    force_profiler = true;
  if (!show_profiler_tab && selected_tab == 1 && show_console_tab)
    force_console = true;

  bool profiler_tab = false;
  if (ImGui::BeginTabBar("##MainTabs")) {
    if (show_console_tab &&
        ImGui::BeginTabItem("Console", nullptr,
                            force_console ? ImGuiTabItemFlags_SetSelected
                                          : 0)) {
      selected_tab = 0;
      ui::console::draw_tab();
      ImGui::EndTabItem();
    }
    if (show_profiler_tab &&
        ImGui::BeginTabItem("Profiler", nullptr,
                            force_profiler ? ImGuiTabItemFlags_SetSelected
                                           : 0)) {
      selected_tab = 1;
      profiler_tab = true;
      ui::profiler::draw_tab();
      ImGui::EndTabItem();
    }
    ImGui::EndTabBar();
  }
  ui::profiler::g_visible = profiler_tab;

  ImGui::End();
  ui::console::draw_popup();
}

} // namespace

namespace ui {

// Create the ImGui context + config (safe before the D3D device exists)
void init() {
  if (g_imgui_context)
    return;
  IMGUI_CHECKVERSION();
  ImGui_ImplWin32_EnableDpiAwareness();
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
  // style.FontSizeBase = 16.0f;
  style.FontScaleDpi = 1.0f;
  style.FontScaleMain = 1.0f;
  g_imgui_context = true;
  g_dpi_scale = 1.0f;
  update_hidpi();
  SPDLOG_DEBUG("wmtk: ImGui context initialized");
}

// Attach Win32/DX9 backends once the game window and device exist
void imgui_init() {
  if (!g_imgui_context)
    init();
  ImGui_ImplWin32_Init(we::g_hwnd);
  ImGui_ImplDX9_Init(static_cast<IDirect3DDevice9 *>(we::g_d3d_device));
  update_hidpi();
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
  update_hidpi();
  update_imgui_cursor_policy();

  // Nothing draws without the overlay or an on_imgui HUD hook: skip the
  // whole ImGui frame (backend NewFrames, mouse poll, Render) -- the
  // ~ toggle runs in WndProc, so the first shown frame still builds
  if (!imgui_active())
    return;

  // Start the Dear ImGui frame
  ImGui_ImplDX9_NewFrame();
  ImGui_ImplWin32_NewFrame();
  poll_imgui_mouse();
  ImGui::NewFrame();

  if (g_show_overlay)
    draw_overlay_window();

  // Lua UI hook: mods draw ImGui widgets here (wmtk.ui bindings).
  // call_lua only dispatches while the overlay is shown and the mod is
  // enabled (View > Mods), so no always-on HUDs with the overlay closed
  if (scripts_loaded)
    call_lua(HookId::ImGui);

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
  update_hidpi();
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

bool imgui_active() { return g_show_overlay; }

bool device_ready() {
  return g_dx9_state.last_state == WMTKDX9DeviceState::Ready &&
         g_dx9_state.imgui_device_objects_valid;
}

void update_device_state() { update_dx9_imgui_device_state(); }

void update_cursor_policy() { update_imgui_cursor_policy(); }
void update_dpi() { update_hidpi(); }

} // namespace ui
