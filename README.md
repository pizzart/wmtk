# wmtk — WALL-E Modding ToolKit

Forked from [widberg/fmtk](https://github.com/widberg/fmtk) (FUEL Modding
Toolkit, same Zouna engine family). wmtk injects into **WALL-E** (2008,
Asobo/Zouna) as a `dinput8.dll` proxy and provides:

- ImGui/DX9 overlay console (toggle with `` ` `` / tilde)
- Lua scripting (LuaJIT + sol2) with thin memory/command primitives
- `mods/coop.lua`: local split-screen co-op built entirely in Lua on top
  of the engine's own `SwitchGameToMUlti` / `AddGamePlayer` /
  `PlayLevelMulti` script commands
- `mods/patches.lua`: in-memory engine crash fixes
- Any other `mods/*.lua` files are loaded as extra mods

## Repository layout

```
wmtk/           C++ sources (wmtk.cpp UI core, hooks.cpp injection,
                lua/bind.cpp Lua primitives, addr.h versioned addresses)
mods/           Lua mods loaded at startup: coop.lua (co-op logic),
                patches.lua (engine crash fixes), plus any user mods
lib/            imgui, LuaJIT, sol2, spdlog, d3d9_headers
```

## Building

The primary build is **GitHub Actions on `windows-latest`** (same approach as
upstream fmtk: widberg LLVM clang-cl + Ninja). See
[Building on Linux](#building-on-linux).

### CI build (recommended)

1. Push this repo to GitHub.
2. The `Build` workflow produces `dinput8.dll` as a build artifact.
3. Download the artifact.

### Building on Linux

You cannot build the Windows DLL natively on Linux; cross-compile instead.
Two options:

#### Option A — mingw-w64 cross-compile (simplest)

```sh
# Arch: sudo pacman -S mingw-w64-gcc cmake ninja git
# Debian/Ubuntu: sudo apt install mingw-w64 cmake ninja-build git

git clone --recurse-submodules <your-wmtk-repo> wmtk
cd wmtk

cmake -B build-mingw -G Ninja \
  -DCMAKE_TOOLCHAIN_FILE=cmake/mingw-toolchain.cmake \
  -DCMAKE_BUILD_TYPE=RelWithDebInfo \
  -DLUAJIT_DISABLE_SSE2=ON   # required: LuaJIT x86 wants SSE2 or 387 FPMATH
cmake --build build-mingw
# produces build-mingw/dinput8.dll
```

Notes:

- `cmake/mingw-toolchain.cmake` selects `i686-w64-mingw32-gcc/g++`, sets
  `CMAKE_SYSTEM_VERSION` (required by LuaJIT's cmake) and links the CRT
  statically.
- `-DLUAJIT_DISABLE_SSE2=ON` is **required** on this CMake/LuaJIT combo —
  without it configure fails with `FUCK!` (LuaJIT x86 requires either SSE2
  or the 387 FPU path; this build takes the 387 path).
- mingw-w64 ships `libd3d9.a`, `libdinput8.a`, `libxinput.a`, `libdbghelp.a`
  and `libdwmapi.a` import libs — all linked automatically.
- `./check.sh` runs clang-format over `src/` + clang-tidy (`tools/run_clang_tidy.py`,
  changed `.cpp` files only, `--fix`) before building (`--dry-run` writes nothing;
  `--format-only`/`--tidy-only` to split)

#### Option B — clang-cl cross-compile (closest to upstream)

Upstream uses widberg's LLVM nightly (`clang-cl`/`lld-link`, target
`i386-pc-win32-msvc`). On Linux you can use stock LLVM/Clang with
`--target=i386-pc-windows-msvc` plus MSVC/Windows SDK headers and libs
(e.g. via `xwin` or a mounted Windows SDK), then:

```sh
cmake -B build-clang -G Ninja \
  -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
  -DCMAKE_EXE_LINKER_FLAGS="--target=i386-pc-windows-msvc" \
  -DCMAKE_SHARED_LINKER_FLAGS="--target=i386-pc-windows-msvc"
cmake --build build-clang
```

This is more setup; prefer Option A or CI unless mingw hits a LuaJIT issue.

### Installing

Copy the built `dinput8.dll` next to `WALL-E.exe` (in the Bottles/Wine prefix)
and copy the `mods/` folder next to it. The DLL loads every `*.lua` in
`<dll_dir>\mods\` (falling back to `./mods`) — `coop.lua` and `patches.lua`
are the bundled mods; add your own there too.

The DLL exports `DirectInput8Create` and forwards it to the real
`System32\dinput8.dll`, so the game runs normally with the toolkit loaded.
No bytes of `WALL-E.exe` are patched (SecuROM-safe): hooks are an IAT entry
swap for `d3d9!Direct3DCreate9` plus COM vtable swaps on the D3D9 objects.

## Using

- `` ` `` (tilde): toggle the ImGui overlay.
- **wmtk Console** window: `TSC` input executes engine script commands,
  `Lua` input evaluates Lua.
- **wmtk Co-op** window: `Enable 2P/3P/4P` buttons (or
  `wmtk.enable_coop(n)` in the Lua console) drive the co-op state machine in
  `mods/coop.lua`.

### Lua API (thin primitives)

```lua
wmtk.exec("SwitchGameToMUlti TU_EARTH 2")   -- run a TSC command
wmtk.engine_ready()                        -- engine globals live?
wmtk.current_world()                       -- active level name (nil if unknown)
wmtk.set_world("TU_EARTH")                 -- override / wmtk.set_world(nil) to reset
wmtk.addr("tsc_state")                     -- VA of a named global/function
wmtk.ptr("tsc_state")                      -- dereferenced pointer
wmtk.g.level()                             -- current level record object
wmtk.mem.read_u32(addr) / write_u32(addr, v) / read_str / read_bytes ...
wmtk.patch.jmp/jz/nop/u32/hex(...)         -- x86 patch encoders
wmtk.patch.code_cave(n)                    -- executable scratch space
wmtk.hwnd() / wmtk.d3d_device()

function wmtk.on_init() end        -- once, engine globals live
function wmtk.on_frame(dt) end     -- every rendered frame
```

All multiplayer logic (state machine, per-level RTC/mission-end fixes) lives
in `mods/*.lua` — not in C++. World detection and patch encoding are C++
primitives (`wmtk.current_world()`, `wmtk.patch.*`).

## Status

Early development. Known-good target so far: getting the DLL to load and the
overlay to appear (M1–M2). Co-op on `MP_RACE`-style missions and story-level
fixes are milestones M4–M5; see the plan for details.
