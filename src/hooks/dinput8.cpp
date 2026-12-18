// dinput8.cpp - DirectInput8 proxy export plus device hooks for the
// optional input-consumption feature (see hooks.h): IDirectInput8 and
// device vtable swaps (GetDeviceState/GetDeviceData zeroed while
// consuming), XInputGetState and GetCursorPos IAT hooks

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <dinput.h>

#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

#include <spdlog/spdlog.h>

#include "core/addr.h"
#include "hooks/hooks.h"
#include "hooks/hooks_internal.h"
#include "ui/ui.h"
#include "core/mem.h"

using std::string;

namespace {

// --- dinput8 proxy export

using DirectInput8Create_t = HRESULT(WINAPI *)(HINSTANCE, DWORD, REFIID,
                                               LPVOID *, LPUNKNOWN);
DirectInput8Create_t g_real_direct_input8_create = nullptr;
void hook_di8_object(void *obj); // defined with the device hooks below

HRESULT WINAPI DirectInput8Create_proxy(HINSTANCE hinst, DWORD dwVersion,
                                        REFIID riidltf, LPVOID *ppvOut,
                                        LPUNKNOWN punkOuter) {
  if (g_real_direct_input8_create == nullptr) {
    wchar_t sysdir[MAX_PATH];
    GetSystemDirectoryW(sysdir, MAX_PATH);
    wcscat_s(sysdir, L"\\dinput8.dll");
    HMODULE real = LoadLibraryW(sysdir);
    if (real != nullptr)
      g_real_direct_input8_create = reinterpret_cast<DirectInput8Create_t>(
          GetProcAddress(real, "DirectInput8Create"));
  }
  if (g_real_direct_input8_create == nullptr)
    return E_FAIL;
  SPDLOG_DEBUG("wmtk: DirectInput8Create (proxy) called");
  const HRESULT hr =
      g_real_direct_input8_create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
  if (SUCCEEDED(hr) && ppvOut != nullptr && *ppvOut != nullptr)
    hook_di8_object(*ppvOut); // forward-declared below (device hooks)
  return hr;
}

// --- DirectInput device hooks (optional input consumption)
//
// The proxy swaps IDirectInput8::CreateDevice (index 3); devices it
// returns get cloned vtables with GetDeviceState (9) / GetDeviceData (10)
// replaced. While consuming, state reads return empty (DI_OK + zeros)
// so the game sees no keys/buttons/axes from DirectInput devices

bool g_consume_input = false;

bool consume_active() { return wmtk_hooks::consume_input() && g_show_overlay; }

using DICreateDevice_t = HRESULT(WINAPI *)(void *, const GUID &, void **,
                                           LPUNKNOWN);
using DIGetDeviceState_t = HRESULT(WINAPI *)(void *, DWORD, void *);
using DIGetDeviceData_t = HRESULT(WINAPI *)(void *, DWORD, void *, DWORD *,
                                            DWORD);
using DIQueryInterface_t = HRESULT(WINAPI *)(void *, const GUID &, void **);
using DIAcquire_t = HRESULT(WINAPI *)(void *);
using DIPoll_t = HRESULT(WINAPI *)(void *);

// Per-object originals: keyboard/mouse/gamepad are distinct COM classes
// with different GetDeviceState implementations, so a single captured
// pointer (from whichever device was created first) breaks the others.
// Keyed by the interface pointer the game calls through (QI may adjust
// it, and real QI resets the vptr to the real vtable - hence the QI
// hooks below re-hook whatever QI hands back)
struct DIOrigPair {
  DIGetDeviceState_t state;
  DIGetDeviceData_t data;
  DIQueryInterface_t qi;
  DIAcquire_t acquire;
  DIPoll_t poll;
  bool logged_state = false; // first-call diagnostic sampling (debug)
  bool logged_data = false;
  bool logged_acquire = false;
  bool logged_poll = false;
};
std::unordered_map<void *, DIOrigPair> g_di_orig;
std::unordered_set<void *> g_di_miss_logged; // one debug log per unknown dev
struct DI8OrigPair {
  DICreateDevice_t create;
  DIQueryInterface_t qi;
};
std::unordered_map<void *, DI8OrigPair> g_di8_orig;

constexpr int kDI8_CreateDevice = 3;
constexpr int kDIDev_GetDeviceState = 9;
constexpr int kDIDev_GetDeviceData = 10;
constexpr int kDIDev_Acquire = 7;
constexpr int kDIDev_Poll = 25;

const GUID kIID_DirectInput8A = {
    0xBF798030,
    0x483A,
    0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
const GUID kIID_DirectInput8W = {
    0xBF798031,
    0x483A,
    0x4DA2,
    {0xAA, 0x99, 0x5D, 0x64, 0xED, 0x36, 0x97, 0x00}};
const GUID kIID_DirectInputDevice8A = {
    0x54D41080,
    0xDC15,
    0x4833,
    {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};
const GUID kIID_DirectInputDevice8W = {
    0x54D41081,
    0xDC15,
    0x4833,
    {0xA4, 0x1B, 0x74, 0x8F, 0x73, 0xA3, 0x81, 0x79}};

bool guid_eq(const GUID &a, const GUID &b) {
  return memcmp(&a, &b, sizeof(GUID)) == 0;
}

void hook_di_device(void *dev);
void hook_di8_object(void *obj);

HRESULT WINAPI DIGetDeviceState_hook(void *self, DWORD cb_data, void *data) {
  const auto it = g_di_orig.find(self);
  if (consume_active()) {
    if (data != nullptr)
      memset(data, 0, cb_data);
    return DI_OK;
  }
  if (it == g_di_orig.end()) {
    if (g_di_miss_logged.insert(self).second)
      SPDLOG_DEBUG("wmtk: DI GetDeviceState unregistered dev=0x{:X} cb={} "
                   "- zeroing (map miss)",
                   static_cast<unsigned>(addr_of(self)), cb_data);
    if (data != nullptr)
      memset(data, 0, cb_data);
    return DI_OK;
  }
  const HRESULT hr = it->second.state(self, cb_data, data);
  if (!it->second.logged_state) {
    it->second.logged_state = true;
    const int *ints = static_cast<const int *>(data);
    SPDLOG_DEBUG("wmtk: DI GetDeviceState dev=0x{:X} cb={} hr=0x{:X} "
                 "first=[{}, {}, {}, {}]",
                 static_cast<unsigned>(addr_of(self)), cb_data,
                 static_cast<unsigned>(hr),
                 data != nullptr && cb_data >= 4 ? ints[0] : 0,
                 data != nullptr && cb_data >= 8 ? ints[1] : 0,
                 data != nullptr && cb_data >= 12 ? ints[2] : 0,
                 data != nullptr && cb_data >= 16 ? ints[3] : 0);
  }
  return hr;
}

HRESULT WINAPI DIGetDeviceData_hook(void *self, DWORD cb_obj, void *data,
                                    DWORD *inout, DWORD flags) {
  const auto it = g_di_orig.find(self);
  if (consume_active()) {
    if (inout != nullptr)
      *inout = 0;
    return DI_OK;
  }
  if (it == g_di_orig.end()) {
    if (g_di_miss_logged.insert(self).second)
      SPDLOG_DEBUG("wmtk: DI GetDeviceData unregistered dev=0x{:X} "
                   "- zeroing (map miss)",
                   static_cast<unsigned>(addr_of(self)));
    if (inout != nullptr)
      *inout = 0;
    return DI_OK;
  }
  const HRESULT hr = it->second.data(self, cb_obj, data, inout, flags);
  if (!it->second.logged_data) {
    it->second.logged_data = true;
    SPDLOG_DEBUG("wmtk: DI GetDeviceData dev=0x{:X} hr=0x{:X} count={}",
                 static_cast<unsigned>(addr_of(self)),
                 static_cast<unsigned>(hr), inout != nullptr ? *inout : 0);
  }
  return hr;
}

HRESULT WINAPI DIDeviceQueryInterface_hook(void *self, const GUID &riid,
                                           void **ppv) {
  const auto it = g_di_orig.find(self);
  if (it == g_di_orig.end() || ppv == nullptr)
    return E_NOINTERFACE;
  SPDLOG_DEBUG("wmtk: DI device QI dev=0x{:X} riid={:08X}",
               static_cast<unsigned>(addr_of(self)), riid.Data1);
  const HRESULT hr = it->second.qi(self, riid, ppv);
  if (SUCCEEDED(hr) && *ppv != nullptr &&
      (guid_eq(riid, kIID_DirectInputDevice8A) ||
       guid_eq(riid, kIID_DirectInputDevice8W)))
    hook_di_device(*ppv); // QI reset the vptr to the real one: re-hook
  return hr;
}

HRESULT WINAPI DIAcquire_hook(void *self) {
  const auto it = g_di_orig.find(self);
  if (it == g_di_orig.end())
    return DI_OK;
  if (!it->second.logged_acquire) {
    it->second.logged_acquire = true;
    SPDLOG_DEBUG("wmtk: DI Acquire dev=0x{:X}",
                 static_cast<unsigned>(addr_of(self)));
  }
  return it->second.acquire(self);
}

HRESULT WINAPI DIPoll_hook(void *self) {
  const auto it = g_di_orig.find(self);
  if (it == g_di_orig.end())
    return DI_OK;
  if (!it->second.logged_poll) {
    it->second.logged_poll = true;
    SPDLOG_DEBUG("wmtk: DI Poll dev=0x{:X}",
                 static_cast<unsigned>(addr_of(self)));
  }
  return it->second.poll(self);
}

void hook_di_device(void *dev) {
  if (dev == nullptr)
    return;
  void **vtbl = *reinterpret_cast<void ***>(dev);
  if (vtbl[kDIDev_GetDeviceState] ==
      reinterpret_cast<void *>(&DIGetDeviceState_hook))
    return; // already hooked (QI returned this same pointer)
  void **copy = vtable_clone<31>(dev); // full Device8 vtbl (Poll = 25)
  g_di_orig[dev] = {
      reinterpret_cast<DIGetDeviceState_t>(copy[kDIDev_GetDeviceState]),
      reinterpret_cast<DIGetDeviceData_t>(copy[kDIDev_GetDeviceData]),
      reinterpret_cast<DIQueryInterface_t>(copy[0]),
      reinterpret_cast<DIAcquire_t>(copy[kDIDev_Acquire]),
      reinterpret_cast<DIPoll_t>(copy[kDIDev_Poll])};
  copy[0] = reinterpret_cast<void *>(&DIDeviceQueryInterface_hook);
  copy[kDIDev_Acquire] = reinterpret_cast<void *>(&DIAcquire_hook);
  copy[kDIDev_GetDeviceState] =
      reinterpret_cast<void *>(&DIGetDeviceState_hook);
  copy[kDIDev_GetDeviceData] = reinterpret_cast<void *>(&DIGetDeviceData_hook);
  copy[kDIDev_Poll] = reinterpret_cast<void *>(&DIPoll_hook);
  SPDLOG_DEBUG("wmtk: hooked DI device dev=0x{:X} state=0x{:X} data=0x{:X}",
               static_cast<unsigned>(addr_of(dev)),
               static_cast<unsigned>(addr_of(g_di_orig[dev].state)),
               static_cast<unsigned>(addr_of(g_di_orig[dev].data)));
}

HRESULT WINAPI DICreateDevice_hook(void *self, const GUID &guid, void **out,
                                   LPUNKNOWN outer) {
  SPDLOG_DEBUG("wmtk: IDirectInput8::CreateDevice called "
               "guid={:08X}-{:04X}-{:04X}-{:02X}{:02X}",
               guid.Data1, guid.Data2, guid.Data3, guid.Data4[0],
               guid.Data4[1]);
  const auto it = g_di8_orig.find(self);
  if (it == g_di8_orig.end()) {
    SPDLOG_DEBUG("wmtk: CreateDevice via unhooked DI8 object 0x{:X}",
                 static_cast<unsigned>(addr_of(self)));
    return E_FAIL;
  }
  const HRESULT hr = it->second.create(self, guid, out, outer);
  if (SUCCEEDED(hr) && out != nullptr && *out != nullptr) {
    SPDLOG_DEBUG(
        "wmtk: DI device created guid={:08X}-{:04X}-{:04X}-{:02X}{:02X} "
        "dev=0x{:X}",
        guid.Data1, guid.Data2, guid.Data3, guid.Data4[0], guid.Data4[1],
        static_cast<unsigned>(addr_of(*out)));
    hook_di_device(*out);
  }
  return hr;
}

HRESULT WINAPI DI8QueryInterface_hook(void *self, const GUID &riid,
                                      void **ppv) {
  const auto it = g_di8_orig.find(self);
  if (it == g_di8_orig.end() || ppv == nullptr)
    return E_NOINTERFACE;
  const HRESULT hr = it->second.qi(self, riid, ppv);
  if (SUCCEEDED(hr) && *ppv != nullptr &&
      (guid_eq(riid, kIID_DirectInput8A) || guid_eq(riid, kIID_DirectInput8W)))
    hook_di8_object(*ppv); // QI reset the vptr to the real one: re-hook
  return hr;
}

void hook_di8_object(void *obj) {
  if (obj == nullptr)
    return;
  void **vtbl = *reinterpret_cast<void ***>(obj);
  if (vtbl[kDI8_CreateDevice] == reinterpret_cast<void *>(&DICreateDevice_hook))
    return; // already hooked (QI returned this same pointer)
  void **copy = vtable_clone<11>(obj); // IDirectInput8 vtbl: 11 entries
  g_di8_orig[obj] = {
      reinterpret_cast<DICreateDevice_t>(copy[kDI8_CreateDevice]),
      reinterpret_cast<DIQueryInterface_t>(copy[0])};
  copy[0] = reinterpret_cast<void *>(&DI8QueryInterface_hook);
  copy[kDI8_CreateDevice] = reinterpret_cast<void *>(&DICreateDevice_hook);
  SPDLOG_DEBUG("wmtk: hooked IDirectInput8 object 0x{:X}",
               static_cast<unsigned>(addr_of(obj)));
}

// IAT variant of the proxy export: catches the game calling through its
// import slot even if the loader resolved System32's dinput8 for it. Orig
// may be our own exported proxy (hook_di8_object is idempotent via the
// already-hooked vtable check) or the real System32 function
DirectInput8Create_t g_orig_direct_input8_create_iat = nullptr;

HRESULT WINAPI DirectInput8Create_iat_hook(HINSTANCE hinst, DWORD version,
                                           REFIID riid, LPVOID *ppv_out,
                                           LPUNKNOWN outer) {
  SPDLOG_DEBUG("wmtk: DirectInput8Create (IAT) called");
  if (g_orig_direct_input8_create_iat == nullptr)
    return E_FAIL;
  const HRESULT hr =
      g_orig_direct_input8_create_iat(hinst, version, riid, ppv_out, outer);
  if (SUCCEEDED(hr) && ppv_out != nullptr && *ppv_out != nullptr)
    hook_di8_object(*ppv_out);
  return hr;
}

// XInputGetState (ordinal 2 import): report no device while consuming
using XInputGetState_t = DWORD(WINAPI *)(DWORD, void *);
XInputGetState_t g_orig_xinput_get_state = nullptr;

DWORD WINAPI XInputGetState_hook(DWORD user, void *state) {
  if (consume_active())
    return ERROR_DEVICE_NOT_CONNECTED;
  return g_orig_xinput_get_state(user, state);
}

// GetCursorPos: return the last unconsumed position while consuming
// (mouse-look deltas stay zero instead of jumping to a corner)
using GetCursorPos_t = BOOL(WINAPI *)(POINT *);
GetCursorPos_t g_orig_get_cursor_pos = nullptr;
POINT g_last_cursor_pos{};
bool g_last_cursor_valid = false;

BOOL WINAPI GetCursorPos_hook(POINT *pt) {
  if (consume_active() && g_last_cursor_valid) {
    *pt = g_last_cursor_pos;
    return TRUE;
  }
  const BOOL ok = g_orig_get_cursor_pos(pt);
  if (ok && pt != nullptr) {
    g_last_cursor_pos = *pt;
    g_last_cursor_valid = true;
  }
  return ok;
}

} // namespace

void install_di_hooks(HMODULE exe) {
  void *orig = nullptr;
  if (iat_hook_ordinal(exe, "XINPUT1_3.dll", 2,
                       reinterpret_cast<void *>(&XInputGetState_hook), &orig)) {
    g_orig_xinput_get_state = reinterpret_cast<XInputGetState_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked XInputGetState (ordinal 2)");
  } else {
    SPDLOG_WARN("wmtk: XInputGetState ordinal hook failed");
  }

  orig = nullptr;
  if (iat_hook(exe, "user32.dll", "GetCursorPos",
               reinterpret_cast<void *>(&GetCursorPos_hook), &orig)) {
    g_orig_get_cursor_pos = reinterpret_cast<GetCursorPos_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked user32!GetCursorPos");
  } else {
    SPDLOG_WARN("wmtk: GetCursorPos hook failed");
  }

  orig = nullptr;
  if (iat_hook(exe, "dinput8.dll", "DirectInput8Create",
               reinterpret_cast<void *>(&DirectInput8Create_iat_hook), &orig)) {
    g_orig_direct_input8_create_iat =
        reinterpret_cast<DirectInput8Create_t>(orig);
    SPDLOG_DEBUG("wmtk: hooked dinput8!DirectInput8Create (IAT)");
  }
}

namespace wmtk_hooks {

void set_consume_input(bool on) { g_consume_input = on; }

bool consume_input() { return g_consume_input; }

} // namespace wmtk_hooks

// Exported via src/dinput8.def (undecorated name for the game's import)
extern "C" HRESULT WINAPI DirectInput8Create(HINSTANCE hinst, DWORD dwVersion,
                                             REFIID riidltf, LPVOID *ppvOut,
                                             LPUNKNOWN punkOuter) {
  return DirectInput8Create_proxy(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}
