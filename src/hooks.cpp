// wmtk hooks: dinput8.dll proxy + DX9 vtable/IAT hooks.
//
// SecuROM-safe: we never write to WALL-E.exe's .text/.rdata code. The only
// exe modification is the IAT slot for d3d9!Direct3DCreate9 (data, writable),
// and all render hooks are COM vtable pointer swaps on heap objects.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <d3d9.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include <spdlog/spdlog.h>

#include <deque>
#include <mutex>
#include <string>
#include <vector>

#include <tlhelp32.h>

#include "addr.h"
#include "hooks.h"
#include "mem.h"
#include "patch_asm.h"

using std::string;

// Implemented in wmtk.cpp
void wmtk_frame();                    // called from the Present hook
namespace wmtk_bind { int flush_exec_queue(); }  // drains queued wmtk.exec cmds
void wmtk_reset_pre();                // before IDirect3DDevice9::Reset
void wmtk_reset_post();               // after  IDirect3DDevice9::Reset
bool wmtk_handle_wndproc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam); // true = handled
void wmtk_set_module_path(const wchar_t* dir);
void wmtk_shutdown();

namespace {

// ---------------------------------------------------------------------------
// dinput8 proxy export
// ---------------------------------------------------------------------------

using DirectInput8Create_t = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
DirectInput8Create_t g_real_direct_input8_create = nullptr;

HRESULT WINAPI DirectInput8Create_proxy(HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter)
{
    if (g_real_direct_input8_create == nullptr)
    {
        wchar_t sysdir[MAX_PATH];
        GetSystemDirectoryW(sysdir, MAX_PATH);
        wcscat_s(sysdir, L"\\dinput8.dll");
        HMODULE real = LoadLibraryW(sysdir);
        if (real != nullptr)
            g_real_direct_input8_create = reinterpret_cast<DirectInput8Create_t>(GetProcAddress(real, "DirectInput8Create"));
    }
    if (g_real_direct_input8_create == nullptr)
        return E_FAIL;
    return g_real_direct_input8_create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

// ---------------------------------------------------------------------------
// Generic IAT hook on WALL-E.exe
// ---------------------------------------------------------------------------

// Replace the IAT entry for `func` imported from `dll_name` inside `module`.
// Returns the original function pointer via orig_out.
bool iat_hook(HMODULE module, const char* dll_name, const char* func_name, void* new_fn, void** orig_out)
{
    if (module == nullptr || new_fn == nullptr)
        return false;

    void* target = nullptr;
    {
        char lower[64];
        size_t n = strlen(dll_name);
        if (n >= sizeof(lower)) return false;
        for (size_t i = 0; i <= n; ++i) lower[i] = static_cast<char>(tolower(static_cast<unsigned char>(dll_name[i])));
        HMODULE dll = GetModuleHandleA(lower);
        if (dll == nullptr) dll = LoadLibraryA(lower);
        if (dll == nullptr) return false;
        target = reinterpret_cast<void*>(GetProcAddress(dll, func_name));
        if (target == nullptr) return false;
    }

    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(module);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<uint8_t*>(module) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    auto& dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (dir.VirtualAddress == 0) return false;

    auto* desc = reinterpret_cast<IMAGE_IMPORT_DESCRIPTOR*>(
        reinterpret_cast<uint8_t*>(module) + dir.VirtualAddress);

    for (; desc->Name != 0; ++desc)
    {
        const char* name = reinterpret_cast<const char*>(
            reinterpret_cast<uint8_t*>(module) + desc->Name);
        if (_stricmp(name, dll_name) != 0)
            continue;

        auto* oft = reinterpret_cast<IMAGE_THUNK_DATA32*>(
            reinterpret_cast<uint8_t*>(module) +
            (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
        auto* ft = reinterpret_cast<IMAGE_THUNK_DATA32*>(
            reinterpret_cast<uint8_t*>(module) + desc->FirstThunk);

        for (size_t i = 0; oft[i].u1.AddressOfData != 0; ++i)
        {
            if (oft[i].u1.Ordinal & IMAGE_ORDINAL_FLAG32)
                continue;
            auto* ibn = reinterpret_cast<IMAGE_IMPORT_BY_NAME*>(
                reinterpret_cast<uint8_t*>(module) + oft[i].u1.AddressOfData);
            if (strcmp(reinterpret_cast<const char*>(ibn->Name), func_name) != 0)
                continue;

            void** slot = reinterpret_cast<void**>(&ft[i].u1.Function);
            DWORD old_protect = 0;
            if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old_protect))
                return false;
            if (orig_out != nullptr)
                *orig_out = *slot;
            *slot = new_fn;
            VirtualProtect(slot, sizeof(void*), old_protect, &old_protect);
            return true;
        }
        return false; // dll found but function not in its thunk list
    }
    return false;
}

// ---------------------------------------------------------------------------
// COM vtable swap helper
// ---------------------------------------------------------------------------

// Copy a COM object's vtable and replace selected slots.
// `object` is the COM interface pointer; we patch its vptr in place.
template <size_t N>
void** vtable_clone(void* object)
{
    void** vtbl = *reinterpret_cast<void***>(object);
    void** copy = static_cast<void**>(malloc(N * sizeof(void*)));
    memcpy(copy, vtbl, N * sizeof(void*));
    *reinterpret_cast<void***>(object) = copy;
    return copy;
}

// IDirect3D9 vtable indices (d3d9.h order)
constexpr int kVtbl_CreateDevice = 16;

// IDirect3DDevice9 vtable indices
constexpr int kVtbl_Reset   = 16;
constexpr int kVtbl_Present = 17;

// IDirect3D9::CreateDevice
using CreateDevice_t = HRESULT(WINAPI*)(IDirect3D9*, UINT, D3DDEVTYPE, HWND, DWORD, D3DPRESENT_PARAMETERS*, IDirect3DDevice9**);
CreateDevice_t g_orig_create_device = nullptr;
void** g_d3d9_vtbl_copy = nullptr;

// IDirect3DDevice9::Present / Reset
using Present_t = HRESULT(WINAPI*)(IDirect3DDevice9*, CONST RECT*, CONST RECT*, HWND, CONST RGNDATA*);
using Reset_t   = HRESULT(WINAPI*)(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
Present_t g_orig_present = nullptr;
Reset_t   g_orig_reset   = nullptr;
void**    g_device_vtbl_copy = nullptr;

HWND g_orig_wndproc_owner = nullptr;
WNDPROC g_orig_wndproc = nullptr;

// Forward declarations (defined below).
HRESULT WINAPI Present_hook(IDirect3DDevice9*, CONST RECT*, CONST RECT*, HWND, CONST RGNDATA*);
HRESULT WINAPI Reset_hook(IDirect3DDevice9*, D3DPRESENT_PARAMETERS*);
LRESULT WINAPI WndProc_hook(HWND, UINT, WPARAM, LPARAM);

// Subclass the game window so ImGui gets input and ~ toggles the overlay.
// Safe to call every frame; no-ops once installed.
void wmtk_ensure_input_hook()
{
    if (g_orig_wndproc != nullptr || we::g_hwnd == nullptr)
        return;
    g_orig_wndproc_owner = we::g_hwnd;
    g_orig_wndproc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(we::g_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WndProc_hook)));
    if (g_orig_wndproc != nullptr)
        SPDLOG_INFO("wmtk: WndProc subclassed on hwnd=0x{:X}", static_cast<unsigned>(reinterpret_cast<uintptr_t>(we::g_hwnd)));
    else
        SPDLOG_WARN("wmtk: SetWindowLongPtrW failed (err={})", GetLastError());
}

HRESULT WINAPI CreateDevice_hook(IDirect3D9* self, UINT adapter, D3DDEVTYPE devtype, HWND hwnd,
                                  DWORD flags, D3DPRESENT_PARAMETERS* pp, IDirect3DDevice9** out)
{
    // Games often pass a NULL focus window; the real render window lives in
    // the present parameters.
    HWND effective_hwnd = hwnd;
    if (effective_hwnd == nullptr && pp != nullptr)
        effective_hwnd = pp->hDeviceWindow;

    HRESULT hr = g_orig_create_device(self, adapter, devtype, hwnd, flags, pp, out);
    if (SUCCEEDED(hr) && out != nullptr && *out != nullptr)
    {
        we::g_hwnd = effective_hwnd;
        we::g_d3d_device = *out;
        we::g_device_lost = false;

        SPDLOG_INFO("wmtk: D3D9 device created hwnd=0x{:X} (focus=0x{:X}) dev=0x{:X}",
                    static_cast<unsigned>(reinterpret_cast<uintptr_t>(effective_hwnd)),
                    static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)),
                    static_cast<unsigned>(reinterpret_cast<uintptr_t>(*out)));

        // Swap the device vtable (every device object; same class -> same
        // original function pointers).
        void** copy = vtable_clone<130>(*out);
        if (g_orig_present == nullptr)
            g_orig_present = reinterpret_cast<Present_t>(copy[kVtbl_Present]);
        if (g_orig_reset == nullptr)
            g_orig_reset   = reinterpret_cast<Reset_t>(copy[kVtbl_Reset]);
        copy[kVtbl_Present] = reinterpret_cast<void*>(&Present_hook);
        copy[kVtbl_Reset]   = reinterpret_cast<void*>(&Reset_hook);
        g_device_vtbl_copy = copy;

        wmtk_ensure_input_hook();
    }
    return hr;
}

static bool g_present_logged = false;

HRESULT WINAPI Present_hook(IDirect3DDevice9* self, CONST RECT* src, CONST RECT* dst, HWND dst_wnd, CONST RGNDATA* dirty)
{
    if (!g_present_logged)
    {
        g_present_logged = true;
        SPDLOG_INFO("wmtk: first Present (dev=0x{:X})", static_cast<unsigned>(reinterpret_cast<uintptr_t>(self)));
    }
    wmtk_frame();
    HRESULT hr = g_orig_present(self, src, dst, dst_wnd, dirty);
    // Run queued engine commands here — after Present returns, outside any
    // D3D call. Executing split/world commands from inside Present deadlocks.
    wmtk_bind::flush_exec_queue();
    return hr;
}

HRESULT WINAPI Reset_hook(IDirect3DDevice9* self, D3DPRESENT_PARAMETERS* pp)
{
    wmtk_reset_pre();
    HRESULT hr = g_orig_reset(self, pp);
    wmtk_reset_post();
    we::g_device_lost = FAILED(hr);
    return hr;
}

// ---------------------------------------------------------------------------
// D3D9 creation hooks
// ---------------------------------------------------------------------------

using Direct3DCreate9_t = IDirect3D9*(WINAPI*)(UINT);
Direct3DCreate9_t g_orig_d3d_create9 = nullptr;

void hook_d3d9_object(IDirect3D9* obj)
{
    if (obj == nullptr || g_d3d9_vtbl_copy != nullptr)
        return;
    g_d3d9_vtbl_copy = vtable_clone<32>(obj);
    g_orig_create_device = reinterpret_cast<CreateDevice_t>(g_d3d9_vtbl_copy[kVtbl_CreateDevice]);
    g_d3d9_vtbl_copy[kVtbl_CreateDevice] = reinterpret_cast<void*>(&CreateDevice_hook);
}

IDirect3D9* WINAPI Direct3DCreate9_hook(UINT sdk)
{
    IDirect3D9* obj = g_orig_d3d_create9(sdk);
    hook_d3d9_object(obj);
    return obj;
}

using Direct3DCreate9Ex_t = HRESULT(WINAPI*)(UINT, IDirect3D9Ex**);
Direct3DCreate9Ex_t g_orig_d3d_create9ex = nullptr;

HRESULT WINAPI Direct3DCreate9Ex_hook(UINT sdk, IDirect3D9Ex** out)
{
    HRESULT hr = g_orig_d3d_create9ex(sdk, out);
    if (SUCCEEDED(hr))
        hook_d3d9_object(reinterpret_cast<IDirect3D9*>(*out)); // IDirect3D9Ex extends IDirect3D9
    return hr;
}

// ---------------------------------------------------------------------------
// WndProc subclass
// ---------------------------------------------------------------------------

LRESULT WINAPI WndProc_hook(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (wmtk_handle_wndproc(hWnd, msg, wParam, lParam))
        return 0;
    return CallWindowProcW(g_orig_wndproc, hWnd, msg, wParam, lParam);
}

// ---------------------------------------------------------------------------
// Init thread
// ---------------------------------------------------------------------------

void init_thread()
{
    // Wait for d3d9.dll (imported at load, but be defensive) and for the exe
    // image to be fully mapped.
    for (int i = 0; i < 1200; ++i) // ~60s max
    {
        if (GetModuleHandleW(L"d3d9.dll") != nullptr && we::resolve_exe_module())
            break;
        Sleep(50);
    }

    we::init_globals();
    we::init_functions();

    // Our own module dir -> where mods/ live.
    wchar_t path[MAX_PATH];
    HMODULE self = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&init_thread), &self);
    if (self != nullptr && GetModuleFileNameW(self, path, MAX_PATH) != 0)
    {
        wchar_t* slash = wcsrchr(path, L'\\');
        if (slash != nullptr) *slash = L'\0';
        wmtk_set_module_path(path);
    }

    HMODULE exe = GetModuleHandleW(L"WALL-E.exe");
    if (exe == nullptr)
    {
        SPDLOG_ERROR("wmtk: WALL-E.exe module not found");
        return;
    }

    void* orig = nullptr;
    if (iat_hook(exe, "d3d9.dll", "Direct3DCreate9", reinterpret_cast<void*>(&Direct3DCreate9_hook), &orig))
    {
        g_orig_d3d_create9 = reinterpret_cast<Direct3DCreate9_t>(orig);
        SPDLOG_INFO("wmtk: hooked d3d9!Direct3DCreate9");
    }
    else
    {
        SPDLOG_WARN("wmtk: IAT hook for Direct3DCreate9 failed");
    }

    orig = nullptr;
    if (iat_hook(exe, "d3d9.dll", "Direct3DCreate9Ex", reinterpret_cast<void*>(&Direct3DCreate9Ex_hook), &orig))
    {
        g_orig_d3d_create9ex = reinterpret_cast<Direct3DCreate9Ex_t>(orig);
        SPDLOG_INFO("wmtk: hooked d3d9!Direct3DCreate9Ex");
    }

    SPDLOG_INFO("wmtk: hooks installed (tsc_state=0x{:08X})",
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(we::tsc_state())));
}

DWORD WINAPI init_thread_proc(LPVOID)
{
    init_thread();
    return 0;
}

} // namespace


// ---------------------------------------------------------------------------
// TSC command hook — observes EVERY command line that reaches the engine's
// script-command parser sub_476580 (see install_tsc_command_hook below).
// Moved here from bind.cpp: like the DX9 hooks, it patches the game process
// and feeds the frame loop (wmtk.cpp drains pop_tsc_command()).
// ---------------------------------------------------------------------------

namespace wmtk_hooks {

namespace {

// ---------------------------------------------------------------------------
// TSC command hook — observes EVERY command line that reaches the engine's
// script-command parser sub_476580 (VA 0x476580, thiscall:
// ecx = tsc_state, [esp+4] = cmd string, [esp+8] = flags).
//
// Both wmtk.exec (exec_script) and wmtk.exec_console (ConsoleInterp ->
// sub_4e1000 -> sub_476ac0 -> sub_476580) funnel through this one function,
// along with every mission/TSC script emitter, so a single site covers all
// command sources.
//
// A JMP inside sub_476580 redirects through a code cave that calls
// tsc_observe_cmd(edi) — edi is the cmd pointer the engine itself just
// loaded. The string is queued; wmtk.cpp drains it into the console log
// ("tsc> ...", gated by the "Log TSC Commands" option) and into
// wmtk.hooks.on_command(cmd) for mods.
// ---------------------------------------------------------------------------

std::deque<string> g_tsc_cmd_queue;
std::mutex g_tsc_cmd_mutex;
bool g_tsc_cmd_hook_installed = false;

void tsc_observe_cmd(const char *cmd) {
  if (cmd == nullptr || *cmd == '\0')
    return;
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (g_tsc_cmd_queue.size() >= 4096)
    g_tsc_cmd_queue.pop_front();
  g_tsc_cmd_queue.emplace_back(cmd);
}


} // namespace

void install_tsc_command_hook() {
  if (g_tsc_cmd_hook_installed)
    return;
  we::resolve_exe_module();
  if (we::g_exe_module == nullptr)
    return;

  // Hook INSIDE sub_476580 at 0x4765b4 — right after the function itself has
  // loaded EDI = cmd pointer (MOV EDI,[ESP+0x4018] at 0x4765ad). At this
  // point EDI is guaranteed to be the command string and the 16KB stack
  // frame is established, so the stub never depends on caller arg layout.
  //
  // Patched bytes (exactly 5, one JMP):
  //   8B C7    MOV EAX,EDI
  //   8D 50 01 LEA EDX,[EAX+1]        ; strlen-loop setup
  // Resume at 0x4765b9 (LEA ESP,[ESP] alignment nop).
  const uintptr_t site = reinterpret_cast<uintptr_t>(we::at(0x4765b4));

  // Already patched (e.g. a previous install attempt succeeded).
  uint8_t b0 = 0;
  if (mem_read<uint8_t>(site, b0) && b0 == 0xE9) {
    g_tsc_cmd_hook_installed = true;
    return;
  }

  uint32_t w0 = 0;
  if (!mem_read<uint32_t>(site, w0) || w0 != 0x508DC78B ||
      !mem_read<uint8_t>(site + 4, b0) || b0 != 0x01) {
    SPDLOG_WARN("wmtk: tsc hook site bytes unexpected at 0x{:08X}", site);
    return;
  }

  const uintptr_t cave = patch_asm::find_code_cave(64);
  if (cave == 0) {
    SPDLOG_WARN("wmtk: tsc hook: no code cave");
    return;
  }

  // Cave stub — calls tsc_observe_cmd(edi) with a realigned stack, then
  // replays the two relocated instructions and jumps back.
  //
  //   55                push ebp
  //   8B EC             mov ebp,esp
  //   83 E4 F0          and esp,-16        ; dynamic realign (4-byte ABI)
  //   83 EC 0C          sub esp,0xC
  //   57                push edi            ; arg = cmd
  //   B8 <observe>      mov eax,imm32
  //   FF D0             call eax            ; callee sees esp%16==12
  //   C9                leave               ; esp/ebp restored exactly
  //   8B C7             mov eax,edi         ; replay relocated insns
  //   8D 50 01          lea edx,[eax+1]
  //   E9 <rel32>        jmp site+5
  const uintptr_t observe = reinterpret_cast<uintptr_t>(&tsc_observe_cmd);
  string code;
  code += "\x55";                                            // push ebp
  code += "\x8B\xEC";                                        // mov ebp,esp
  code += "\x83\xE4\xF0";                                    // and esp,-16
  code += "\x83\xEC\x0C";                                    // sub esp,0xC
  code += "\x57";                                            // push edi (arg)
  code += patch_asm::encode_mov_imm(0, static_cast<uint32_t>(observe)); // mov eax,imm32
  code += "\xFF\xD0";                                        // call eax
  code += "\xC9";                                            // leave
  code += "\x8B\xC7";                                        // mov eax,edi
  code += "\x8D\x50\x01";                                    // lea edx,[eax+1]
  code += patch_asm::encode_jmp(cave + code.size(), site + 5);          // jmp back

  if (!patch_asm::protect_write(cave, code.data(), code.size())) {
    SPDLOG_WARN("wmtk: tsc hook: cave write failed");
    return;
  }

  // The site patch is a non-atomic 5-byte write — suspend the other threads
  // briefly so none can execute a half-written JMP.
  std::vector<HANDLE> held;
  HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
  if (snap != INVALID_HANDLE_VALUE) {
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    for (BOOL ok = Thread32First(snap, &te); ok; ok = Thread32Next(snap, &te)) {
      if (te.th32OwnerProcessID == pid && te.th32ThreadID != self) {
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME, FALSE, te.th32ThreadID);
        if (h != nullptr) {
          if (SuspendThread(h) != static_cast<DWORD>(-1))
            held.push_back(h);
          else
            CloseHandle(h);
        }
      }
    }
    CloseHandle(snap);
  }

  const bool ok = patch_asm::protect_write(site, patch_asm::encode_jmp(site, cave).data(), 5);

  for (HANDLE h : held) {
    ResumeThread(h);
    CloseHandle(h);
  }

  if (!ok) {
    SPDLOG_WARN("wmtk: tsc hook: site write failed");
    return;
  }

  g_tsc_cmd_hook_installed = true;
  SPDLOG_DEBUG("wmtk: tsc command hook installed site=0x{:08X} cave=0x{:08X}",
               site, cave);
}

// Pop the next command observed by the cave stub (main thread only).
// Returns false when nothing new arrived since the last call.
bool pop_tsc_command(string &out) {
  std::lock_guard<std::mutex> lock(g_tsc_cmd_mutex);
  if (g_tsc_cmd_queue.empty())
    return false;
  out = std::move(g_tsc_cmd_queue.front());
  g_tsc_cmd_queue.pop_front();
  return true;
}


} // namespace wmtk_hooks

// ---------------------------------------------------------------------------
// dllmain / exports
// ---------------------------------------------------------------------------

// Exported via src/dinput8.def (undecorated name for the game's import).
extern "C" HRESULT WINAPI DirectInput8Create(
    HINSTANCE hinst, DWORD dwVersion, REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter)
{
    return DirectInput8Create_proxy(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}

BOOL WINAPI DllMain(HINSTANCE hinst, DWORD reason, LPVOID reserved)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hinst);
        HANDLE t = CreateThread(nullptr, 0, &init_thread_proc, nullptr, 0, nullptr);
        if (t != nullptr) CloseHandle(t);
    }
    else if (reason == DLL_PROCESS_DETACH)
    {
        wmtk_hooks::shutdown();
    }
    return TRUE;
}

namespace wmtk_hooks {

bool install()
{
    return true; // install() is driven by DllMain -> init_thread
}

void shutdown()
{
    wmtk_shutdown();
    // Best effort: restore WndProc if we still own it.
    if (g_orig_wndproc != nullptr && g_orig_wndproc_owner != nullptr)
    {
        SetWindowLongPtrW(g_orig_wndproc_owner, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(g_orig_wndproc));
        g_orig_wndproc = nullptr;
    }
    if (g_device_vtbl_copy != nullptr && we::g_d3d_device != nullptr)
    {
        // Restore original Present/Reset entries (object may be gone; this is
        // only safe while the process is still up).
        g_device_vtbl_copy[kVtbl_Present] = reinterpret_cast<void*>(g_orig_present);
        g_device_vtbl_copy[kVtbl_Reset]   = reinterpret_cast<void*>(g_orig_reset);
    }
}

} // namespace wmtk_hooks
