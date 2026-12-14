#!/usr/bin/env python3
# Frida harness for WALL-E under Wine/Bottles (freat wine.py method).
#
# Host-side frida attach to a Wine process fails (ptrace_scope=1 +
# "unable to locate ntdll loader TLS routines" from the linux/x64
# agent on the 32-bit target). Working recipe:
#   1. Run frida-server *windows-x86* (32-bit, must match target arch)
#      inside the bottle's Wine prefix: wine frida-server-...exe --listen
#      (the x86_64 server fails TLS-routine lookup on the ia32 target;
#       frida >= 17.30.2 falls back to file injection on Wine ntdll)
#   2. Launch the game via bottles-cli (handles DXVK/Vulkan env that
#      plain wine lacks): bottles-cli run -b WALL-E --program WALL-E
#   3. Python client connects as remote device, attaches by Windows pid
#
# Usage: python3 tools/frida_wall_e.py [--sample 30] [--no-launch]
#   --no-launch: attach to already-running WALL-E.exe (server still started)
# Hooks installed (offsets are VA-0x400000):
#   GetPtr 0x586a70, GetNbPlayer 0x6b2240, IsPlayerDead-ish 0x6b9820 (ret &0xff tallied)
import argparse, lzma, os, signal, socket, subprocess, sys, time
from urllib.request import urlretrieve

import frida

GAME_DIR = "/home/pizzart/.local/share/bottles/bottles/WALL-E/drive_c/Program Files (x86)/WALL-E/WALL-E"
BOTTLE = "/home/pizzart/.local/share/bottles/bottles/WALL-E"
WINE_BIN = "/home/pizzart/.local/share/Steam/compatibilitytools.d/GE-Proton11-9-x86_64/files/bin/wine"
SERVER_X86 = "/tmp/opencode/frida-server-17.31.1-windows-x86.exe"
FRIDA_VER = "17.31.1"  # must match installed python frida version


def ensure_server_exe():
    if os.path.exists(SERVER_X86):
        return SERVER_X86
    url = f"https://github.com/frida/frida/releases/download/{FRIDA_VER}/frida-server-{FRIDA_VER}-windows-x86.exe.xz"
    print("downloading x86 frida-server...", flush=True)
    urlretrieve(url, SERVER_X86 + ".xz")
    with lzma.open(SERVER_X86 + ".xz", "rb") as f:
        data = f.read()
    open(SERVER_X86, "wb").write(data)
    return SERVER_X86


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sample", type=int, default=30, help="sampling seconds")
    ap.add_argument("--no-launch", action="store_true", help="game already running")
    args = ap.parse_args()

    env = dict(os.environ)
    env["WINEPREFIX"] = BOTTLE

    with socket.socket() as s:
        s.bind(("", 0))
        port = s.getsockname()[1]

    server_exe = ensure_server_exe()
    server = subprocess.Popen(
        [WINE_BIN, server_exe, "--listen", f"127.0.0.1:{port}"],
        env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
    )
    print(f"frida-server (x86, wine) pid={server.pid} port={port}", flush=True)

    dev = None
    for i in range(30):
        try:
            dev = frida.get_device_manager().add_remote_device(f"127.0.0.1:{port}")
            dev.enumerate_processes()
            break
        except Exception:
            time.sleep(2)
    if dev is None:
        print("FAIL: remote device never ready")
        server.terminate()
        sys.exit(1)

    game_proc = None
    if not args.no_launch:
        game_proc = subprocess.Popen(
            ["bottles-cli", "run", "-b", "WALL-E", "--program", "WALL-E"],
            env=env, cwd=GAME_DIR, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        print("bottles-cli pid:", game_proc.pid, flush=True)

    game_pid = None
    for i in range(75):
        time.sleep(2)
        try:
            for p in dev.enumerate_processes():
                if p.name.lower() == "wall-e.exe":
                    game_pid = p.pid
                    break
        except Exception:
            pass
        if game_pid:
            break
    print("remote WALL-E pid:", game_pid, flush=True)
    if not game_pid:
        print("FAIL: WALL-E.exe not found via remote device")
        server.terminate()
        sys.exit(1)

    session = dev.attach(game_pid)
    js = r"""
const mods = Process.enumerateModules();
let main = null;
for (const m of mods) { if (m.name.toUpperCase().indexOf('WALL-E') >= 0) main = m; }
send({type:'arch', arch: Process.arch, nmods: mods.length});
send({type:'main', name: main ? main.name : null, base: main ? main.base.toString() : null});
let hits = { getptr: 0, nb: 0, dead: 0, deadRet: {} };
function hook(off, key, withRet) {
  if (!main) { send({type:'nomain'}); return; }
  try {
    Interceptor.attach(main.base.add(off), {
      onEnter: function(args) { hits[key]++; },
      onLeave: function(ret) { if (withRet) { const v = ret.toInt32() & 0xff; hits.deadRet[v] = (hits.deadRet[v]||0)+1; } }
    });
    send({type:'hooked', off: '0x'+off.toString(16)});
  } catch(e) { send({type:'hookerr', off: '0x'+off.toString(16), err: ''+e}); }
}
hook(0x586a70 - 0x400000, 'getptr', false);  // HandleManager_Z::GetPtr
hook(0x6b2240 - 0x400000, 'nb', false);      // ScriptManager_G::GetNbPlayer
hook(0x6b9820 - 0x400000, 'dead', true);     // IsPlayerDead branch fn (panel trigger gate)
setInterval(function(){ send({type:'stats', hits: hits}); }, 3000);
"""
    script = session.create_script(js)
    script.on("message", lambda m, d: print("MSG:", m.get("payload", m), flush=True))
    script.load()
    print(f"sampling {args.sample}s...", flush=True)
    time.sleep(args.sample)
    try:
        script.unload()
    except Exception:
        pass
    session.detach()
    try:
        dev.kill(game_pid)
    except Exception as e:
        print("remote kill err", e)
    time.sleep(2)
    if game_proc:
        game_proc.terminate()
    server.terminate()
    print("done")


if __name__ == "__main__":
    main()
