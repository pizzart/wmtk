// core.cpp - engine/hook initialization thread (DllMain), frame tick and
// WndProc glue. Low-level hook installers live in hooks/, UI in ui/, mods in
// mod/; this file wires them to the engine lifetime

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

// clang-format off
#include <windows.h>
// clang-format on

#include "core/core.h"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <string>

#include <imgui.h>
#include <imgui_impl_win32.h>

#include <spdlog/spdlog.h>

#include "api/common/game_api.h"
#include "api/lua/bind.h"
#include "api/lua/lua_state.h"
#include "core/addr.h"
#include "hooks/hooks.h"
#include "main.h"
#include "mod/mod_hooks.h"
#include "mod/mod_runtime.h"
#include "ui/console/console.h"
#include "ui/ui.h"

using std::string;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd,
                                                             UINT msg,
                                                             WPARAM wParam,
                                                             LPARAM lParam);

namespace wmtk_core {
namespace {
std::wstring g_module_dir;
} // namespace

void set_module_dir(const wchar_t *dir) { g_module_dir = dir ? dir : L""; }

const std::wstring &module_dir() { return g_module_dir; }

void init() {
  if (!we::resolve_exe_module())
    return;
  static bool done = false;
  if (done)
    return;
  done = true;

  we::init_globals();
  we::init_functions();
  lua_state::init();
}

} // namespace wmtk_core

// Per-frame Lua tick: hooks.on_frame(dt) then any due wmtk.defer coroutines
static void lua_frame_tick(double dt) {
  if (!mod_runtime::scripts_loaded())
    return;
  call_lua(HookId::Frame, dt);
  wmtk_bind::tick_deferred(theLua());
  game_api::tick_teleport();
  // FPU snapshot diagnostic sampled every 16th frame (was per-frame)
  static uint32_t fpu_sample_ctr = 0;
  if ((++fpu_sample_ctr & 15) == 0) {
    static uint16_t last_cw = 0x027f;
    static uint16_t last_top = 0;
    static uint32_t last_mx = 0x1f80;
    uint16_t cw = 0, sw = 0;
    uint32_t mx = 0;
    uint8_t env[28]{};
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    __asm__ volatile("stmxcsr %0" : "=m"(mx));
    __asm__ volatile("fnstenv %0" : "=m"(env));
    uint16_t tag = 0;
    std::memcpy(&tag, env + 8, 2);
    uint16_t top = (sw >> 11) & 7;
    if (cw != last_cw || top != last_top || mx != last_mx || tag != 0xFFFF) {
      SPDLOG_DEBUG("wmtk: FPU after frame cw=0x{:04X} sw=0x{:04X} "
                   "tag=0x{:04X} top={} mxcsr=0x{:08X}",
                   cw, sw, tag, top, mx);
      last_cw = cw;
      last_top = top;
      last_mx = mx;
    }
  }

  // Drain observed TSC commands (capped per frame) into the log + on_command
  // hook; refresh producer gate so the hook stops queuing when unused
  wmtk_hooks::set_tsc_consumer(g_log_tsc_commands ||
                               has_lua_hook(HookId::Command));
  string cmd;
  for (int i = 0; i < 256 && wmtk_hooks::pop_tsc_command(cmd); ++i) {
    if (g_log_tsc_commands)
      SPDLOG_INFO("tsc> {}", cmd);
    call_lua(HookId::Command, cmd.c_str());
  }
}

// Called every IDirect3DDevice9::Present, before the real Present
void wmtk_frame() {
  // Idempotent orchestrator: logging/crash/core/ui init early, mod loading
  // once the engine globals are live, UI device init once device+hwnd exist.
  // Runs even before ImGui is up so Lua logic isn't gated on the overlay
  wmtk_main_init();

  if (!ui::is_ready()) {
    if (we::g_d3d_device != nullptr && we::g_hwnd != nullptr)
      ui::imgui_init();
    else {
      lua_frame_tick(0.0);
      return;
    }
  }

  ui::update_device_state();
  if (!ui::device_ready()) {
    // Still give Lua a chance to run its frame logic even if the overlay
    // can't draw this frame
    lua_frame_tick(0.0);
    return;
  }

  // Per-frame Lua tick
  static auto last = std::chrono::steady_clock::now();
  auto now = std::chrono::steady_clock::now();
  double dt = std::chrono::duration<double>(now - last).count();
  last = now;
  lua_frame_tick(dt);

  ui::frame(mod_runtime::scripts_loaded());
}

bool wmtk_handle_wndproc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
  if (!ui::is_ready())
    return false;

  ui::update_cursor_policy();

  if (msg == WM_DPICHANGED || msg == WM_SIZE)
    ui::update_dpi();

  if (g_show_overlay && msg == WM_SETCURSOR) {
    static HCURSOR arrow = LoadCursor(nullptr, IDC_ARROW);
    SetCursor(arrow);
    return true;
  }

  // Let ImGui process the message (updates io state), but only swallow
  // it ourselves below when capturing/consuming - returning true here
  // unconditionally starved the game of mouse messages (mouse look is
  // message/GetCursorPos-driven in this engine, keyboard is DI-polled)
  // Feed ImGui only when frames are being built (overlay/HUD hook):
  // queued events are consumed per NewFrame, feeding while hidden
  // would grow the event queue unbounded. ~ toggle below still works
  bool gui_handled = false;
  if (ui::imgui_active())
    gui_handled = ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam);

  ImGuiIO &io = ImGui::GetIO();
  if (!io.WantTextInput) {
    switch (msg) {
    case WM_KEYDOWN:
      if (wParam == VK_OEM_3 && (lParam & 0x40000000) == 0) {
        g_show_overlay = !g_show_overlay;
        ui::update_cursor_policy();
        return true;
      }
      break;
    default:
      break;
    }
  }

  // Consume Input option: swallow window input messages so the game never
  // sees them (DirectInput/XInput reads are zeroed in hooks.cpp). Runs
  // after the ~ toggle above, so the overlay can always be dismissed
  if (wmtk_hooks::consume_input() && g_show_overlay) {
    switch (msg) {
    case WM_KEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYDOWN:
    case WM_SYSKEYUP:
    case WM_CHAR:
    case WM_SYSCHAR:
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONUP:
    case WM_LBUTTONDBLCLK:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_RBUTTONDBLCLK:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MBUTTONDBLCLK:
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
    case WM_XBUTTONDBLCLK:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_INPUT:
      return true;
    default:
      break;
    }
  }

  // Not consuming: forward messages the overlay did not capture (mouse
  // over the game area, keys outside text inputs) so mouse look via
  // window messages keeps working with the overlay open
  if (gui_handled && (io.WantCaptureMouse || io.WantCaptureKeyboard))
    return true;

  return false;
}

namespace {

// --- Init thread

void init_thread() {
  // Wait for d3d9.dll (imported at load, but be defensive) and for the exe
  // image to be fully mapped
  for (int i = 0; i < 1200; ++i) // ~60s max
  {
    if (GetModuleHandleW(L"d3d9.dll") != nullptr && we::resolve_exe_module())
      break;
    Sleep(50);
  }

  // Our own module dir -> where mods/ live
  wchar_t path[MAX_PATH];
  HMODULE self = nullptr;
  GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                         GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                     reinterpret_cast<LPCWSTR>(&init_thread), &self);
  if (self != nullptr && GetModuleFileNameW(self, path, MAX_PATH) != 0) {
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash != nullptr)
      *slash = L'\0';
    wmtk_core::set_module_dir(path);
  }

  // Create logger + Lua state now (idempotent; wmtk_frame calls it too):
  // engine init creates DirectInput devices before the first Present, and
  // hook-install logs made before the logger existed went to spdlog's
  // default stdout logger and were lost from the file/view
  wmtk_main_init();

  wmtk_hooks::install();
}

DWORD WINAPI init_thread_proc(LPVOID) {
  init_thread();
  return 0;
}

} // namespace

// --- dllmain

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved) {
  if (reason == DLL_PROCESS_ATTACH) {
    DisableThreadLibraryCalls(hinst);
    HANDLE t = CreateThread(nullptr, 0, &init_thread_proc, nullptr, 0, nullptr);
    if (t != nullptr)
      CloseHandle(t);
  } else if (reason == DLL_PROCESS_DETACH) {
    wmtk_hooks::shutdown();
  }
  return TRUE;
}
