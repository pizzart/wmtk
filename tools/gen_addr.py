#!/usr/bin/env python3
"""Regenerate the named-address table in src/core/addr.h from data/.

Sources (data/ is the single home for name data):
  * data/name_map.json  - Mac matcher matches (pc_addr -> mac_name)
  * data/name_map.txt   - kuna --define-function lines; appended curated
                          renames override earlier lines for the same VA
  * data/globals.json   - renamed dat_ globals (canonical g_ names)

Writes entries between the GENERATED markers inside kNamedAddresses.
Hand-kept legacy short names outside the markers are untouched.

Usage: python3 tools/gen_addr.py
"""

import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ADDR_H = ROOT / "src" / "core" / "addr.h"
BEGIN = "// BEGIN GENERATED NAMES (tools/gen_addr.py - do not edit)"
END = "// END GENERATED NAMES"

LINE_RE = re.compile(r"^(0x[0-9a-fA-F]+)\s*=\s*(\S+)\s*$")


def cstr(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def load_functions():
    by_addr = {}
    priority = {}
    matches = json.loads((ROOT / "data" / "name_map.json").read_text())
    # Curated / Mac-map matches outrank guess-harvest names for the same
    # symbol (clones and interior fragments often reuse canonical names)
    for m in matches.get("matches", []):
        addr = int(m["pc_addr"], 16)
        name = m["mac_name"]
        by_addr[addr] = name
        if m.get("phase") == "guesses" or m.get("tier") == "guess":
            rank = 1
        elif m.get("tier") == "bad" or m.get("conflict"):
            rank = 0
        else:
            rank = 2
        key = (addr, name)
        if rank > priority.get(key, -1):
            priority[key] = rank
    txt = ROOT / "data" / "name_map.txt"
    if txt.exists():
        for line in txt.read_text().splitlines():
            m = LINE_RE.match(line.strip())
            if m:
                addr = int(m.group(1), 16)
                name = m.group(2)
                by_addr[addr] = name  # last wins
                priority.setdefault((addr, name), 2)
    # For a name shared by several addresses, keep only the unique
    # highest-priority entry; ties stay ambiguous and are all kept
    by_name = {}
    for addr, name in by_addr.items():
        by_name.setdefault(name, []).append(addr)
    out = []
    for addr, name in by_addr.items():
        addrs = by_name[name]
        if len(addrs) > 1:
            best = max(priority.get((a, name), 2) for a in addrs)
            top = [a for a in addrs if priority.get((a, name), 2) == best]
            if len(top) == 1 and addr != top[0]:
                continue
        out.append((addr, name))
    return sorted(out)


def load_globals():
    g = json.loads((ROOT / "data" / "globals.json").read_text())
    return sorted((int(e["va"], 16), e["name"]) for e in g)


def main():
    fns = load_functions()
    gls = load_globals()
    lines = [
        BEGIN,
        f"    // {len(fns)} functions (data/name_map.json + name_map.txt), "
        f"{len(gls)} globals (data/globals.json)",
    ]
    for va, name in gls:
        lines.append(f'    {{"{cstr(name)}", 0x{va:x}, true}},')
    for va, name in fns:
        lines.append(f'    {{"{cstr(name)}", 0x{va:x}, false}},')
    lines.append(f"    {END}")
    block = "\n".join(lines) + "\n"

    text = ADDR_H.read_text()
    i = text.index(BEGIN)
    j = text.index(END) + len(END)
    # swallow trailing newline of END line so replacement stays tight
    if text[j:j + 1] == "\n":
        j += 1
    ADDR_H.write_text(text[:i] + block + text[j:])
    print(f"addr.h: {len(fns)} functions, {len(gls)} globals")


if __name__ == "__main__":
    sys.exit(main())
