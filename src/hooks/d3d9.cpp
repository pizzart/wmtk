// d3d9.cpp - DX9 hooks: IDirect3D9::CreateDevice vtable swap (device
// creation tracking, WndProc subclass install) plus Present/Reset hooks
// driving wmtk_frame and the ImGui device-object lifecycle

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d9.h>

#include <cstdint>

#include <spdlog/spdlog.h>

#include "addr.h"
#include "hooks.h"
#include "hooks_internal.h"
#include "mem.h"

// Implemented in wmtk.cpp
void wmtk_frame(); // called from the Present hook
namespace wmtk_bind {
int flush_exec_queue();
} // namespace wmtk_bind
void wmtk_reset_pre();  // before IDirect3DDevice9::Reset
void wmtk_reset_post(); // after  IDirect3DDevice9::Reset

using std::string;

namespace {

// IDirect3D9 vtable indices (d3d9.h order)
constexpr int kVtbl_CreateDevice = 16;

// IDirect3DDevice9 vtable indices
constexpr int kVtbl_Reset = 16;
constexpr int kVtbl_Present = 17;

// IDirect3D9::CreateDevice
using CreateDevice_t = HRESULT(WINAPI *)(IDirect3D9 *, UINT, D3DDEVTYPE, HWND,
                                         DWORD, D3DPRESENT_PARAMETERS *,
                                         IDirect3DDevice9 **);
CreateDevice_t g_orig_create_device = nullptr;
void **g_d3d9_vtbl_copy = nullptr;

// IDirect3DDevice9::Present / Reset
using Present_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, CONST RECT *,
                                    CONST RECT *, HWND, CONST RGNDATA *);
using Reset_t = HRESULT(WINAPI *)(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);
Present_t g_orig_present = nullptr;
Reset_t g_orig_reset = nullptr;
void **g_device_vtbl_copy = nullptr;

// Forward declarations (defined below)
HRESULT WINAPI Present_hook(IDirect3DDevice9 *, CONST RECT *, CONST RECT *,
                            HWND, CONST RGNDATA *);
HRESULT WINAPI Reset_hook(IDirect3DDevice9 *, D3DPRESENT_PARAMETERS *);

HRESULT WINAPI CreateDevice_hook(IDirect3D9 *self, UINT adapter,
                                 D3DDEVTYPE devtype, HWND hwnd, DWORD flags,
                                 D3DPRESENT_PARAMETERS *pp,
                                 IDirect3DDevice9 **out) {
  // Games often pass a NULL focus window; the real render window lives in
  // the present parameters
  HWND effective_hwnd = hwnd;
  if (effective_hwnd == nullptr && pp != nullptr)
    effective_hwnd = pp->hDeviceWindow;

  HRESULT hr =
      g_orig_create_device(self, adapter, devtype, hwnd, flags, pp, out);
  if (SUCCEEDED(hr) && out != nullptr && *out != nullptr) {
    we::g_hwnd = effective_hwnd;
    we::g_d3d_device = *out;
    we::g_device_lost = false;

    SPDLOG_DEBUG(
        "wmtk: D3D9 device created hwnd=0x{:X} (focus=0x{:X}) dev=0x{:X}",
        static_cast<unsigned>(addr_of(effective_hwnd)),
        static_cast<unsigned>(addr_of(hwnd)),
        static_cast<unsigned>(addr_of(*out)));

    // Swap the device vtable (every device object; same class -> same
    // original function pointers)
    void **copy = vtable_clone<130>(*out);
    if (g_orig_present == nullptr)
      g_orig_present = reinterpret_cast<Present_t>(copy[kVtbl_Present]);
    if (g_orig_reset == nullptr)
      g_orig_reset = reinterpret_cast<Reset_t>(copy[kVtbl_Reset]);
    copy[kVtbl_Present] = reinterpret_cast<void *>(&Present_hook);
    copy[kVtbl_Reset] = reinterpret_cast<void *>(&Reset_hook);
    g_device_vtbl_copy = copy;

    wmtk_ensure_input_hook();
  }
  return hr;
}

static bool g_present_logged = false;

HRESULT WINAPI Present_hook(IDirect3DDevice9 *self, CONST RECT *src,
                            CONST RECT *dst, HWND dst_wnd,
                            CONST RGNDATA *dirty) {
  if (!g_present_logged) {
    g_present_logged = true;
    SPDLOG_DEBUG("wmtk: first Present (dev=0x{:X})",
                 static_cast<unsigned>(addr_of(self)));
  }
  wmtk_frame();
  HRESULT hr = g_orig_present(self, src, dst, dst_wnd, dirty);
  // Run queued engine commands here - after Present returns, outside any
  // D3D call. Executing split/world commands from inside Present deadlocks
  wmtk_bind::flush_exec_queue();
  return hr;
}

HRESULT WINAPI Reset_hook(IDirect3DDevice9 *self, D3DPRESENT_PARAMETERS *pp) {
  wmtk_reset_pre();
  HRESULT hr = g_orig_reset(self, pp);
  wmtk_reset_post();
  we::g_device_lost = FAILED(hr);
  return hr;
}

// --- D3D9 creation hooks

using Direct3DCreate9_t = IDirect3D9 *(WINAPI *)(UINT);
Direct3DCreate9_t g_orig_d3d_create9 = nullptr;

void hook_d3d9_object(IDirect3D9 *obj) {
  if (obj == nullptr || g_d3d9_vtbl_copy != nullptr)
    return;
  g_d3d9_vtbl_copy = vtable_clone<32>(obj);
  g_orig_create_device =
      reinterpret_cast<CreateDevice_t>(g_d3d9_vtbl_copy[kVtbl_CreateDevice]);
  g_d3d9_vtbl_copy[kVtbl_CreateDevice] =
      reinterpret_cast<void *>(&CreateDevice_hook);
}

IDirect3D9 *WINAPI Direct3DCreate9_hook(UINT sdk) {
  IDirect3D9 *obj = g_orig_d3d_create9(sdk);
  hook_d3d9_object(obj);
  return obj;
}

using Direct3DCreate9Ex_t = HRESULT(WINAPI *)(UINT, IDirect3D9Ex **);
Direct3DCreate9Ex_t g_orig_d3d_create9ex = nullptr;

HRESULT WINAPI Direct3DCreate9Ex_hook(UINT sdk, IDirect3D9Ex **out) {
  HRESULT hr = g_orig_d3d_create9ex(sdk, out);
  if (SUCCEEDED(hr))
    hook_d3d9_object(reinterpret_cast<IDirect3D9 *>(
        *out)); // IDirect3D9Ex extends IDirect3D9
  return hr;
}

} // namespace

void install_d3d_hooks(HMODULE exe) {
  void *orig = nullptr;
  if (iat_hook(exe, "d3d9.dll", "Direct3DCreate9",
               reinterpret_cast<void *>(&Direct3DCreate9_hook), &orig)) {
    g_orig_d3d_create9 = reinterpret_cast<Direct3DCreate9_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked d3d9!Direct3DCreate9");
  } else {
    SPDLOG_WARN("wmtk: IAT hook for Direct3DCreate9 failed");
  }

  orig = nullptr;
  if (iat_hook(exe, "d3d9.dll", "Direct3DCreate9Ex",
               reinterpret_cast<void *>(&Direct3DCreate9Ex_hook), &orig)) {
    g_orig_d3d_create9ex = reinterpret_cast<Direct3DCreate9Ex_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked d3d9!Direct3DCreate9Ex");
  }
}

void wmtk_d3d_restore_vtable() {
  if (g_device_vtbl_copy != nullptr && we::g_d3d_device != nullptr) {
    // Restore original Present/Reset entries (object may be gone; this is
    // only safe while the process is still up)
    g_device_vtbl_copy[kVtbl_Present] =
        reinterpret_cast<void *>(g_orig_present);
    g_device_vtbl_copy[kVtbl_Reset] = reinterpret_cast<void *>(g_orig_reset);
  }
}
