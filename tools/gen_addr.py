#!/usr/bin/env python3
"""Regenerate the named-address table in src/core/addr.h from data/*.txt.

Sources (data/ is the single home for name data):
  * data/fns.txt      - function VA -> canonical name + aliases
  * data/globals.txt  - global pointer-variable VA -> name
  * data/locals.txt   - owning function VA -> local-variable names

Line format: 0xADDR = Name1, Name2, ...
Fills the generated alias pool + kNamedAddresses entries between the markers
in src/core/addr.h. Hand-kept legacy names outside the markers are untouched.

Usage: python3 tools/gen_addr.py
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DATA = ROOT / "data"
ADDR_H = ROOT / "src" / "core" / "addr.h"
POOL_BEGIN = "// BEGIN GENERATED NAME POOL (tools/gen_addr.py - do not edit)"
POOL_END = "// END GENERATED NAME POOL"
TABLE_BEGIN = "// BEGIN GENERATED NAMES (tools/gen_addr.py - do not edit)"
TABLE_END = "// END GENERATED NAMES"

LINE_RE = re.compile(r"^\s*(0x[0-9a-fA-F]+)\s*=\s*(.+?)\s*$")


def cstr(s):
    return s.replace("\\", "\\\\").replace('"', '\\"')


def load_table(filename):
    rows = []
    for line in (DATA / filename).read_text().splitlines():
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        m = LINE_RE.match(line)
        if not m:
            raise ValueError(f"{filename}: malformed line: {line!r}")
        va = int(m.group(1), 16)
        names = [n.strip() for n in m.group(2).split(", ")]
        names = [n for n in names if n]
        if not names:
            raise ValueError(f"{filename}: no names: {line!r}")
        rows.append((va, names))
    return sorted(rows, key=lambda row: row[0])


def replace_block(text, begin, end, body):
    i = text.index(begin) + len(begin)
    j = text.index(end, i)
    return text[:i] + "\n" + body + "\n    " + text[j:]


def main():
    globals_rows = load_table("globals.txt")
    fn_rows = load_table("fns.txt")
    local_rows = load_table("locals.txt")

    pool = []
    table_lines = []
    sections = [
        ("Global", globals_rows),
        ("Function", fn_rows),
        ("Local", local_rows),
    ]
    for kind, rows in sections:
        for va, names in rows:
            primary = names[0]
            aliases = names[1:]
            if aliases:
                start = len(pool)
                pool.extend(aliases)
                table_lines.append(
                    f'    {{"{cstr(primary)}", 0x{va:x}, '
                    f"&kNamedAddressNamePool[{start}], {len(aliases)}, "
                    f"NamedAddressType::{kind}}},"
                )
            else:
                table_lines.append(
                    f'    {{"{cstr(primary)}", 0x{va:x}, nullptr, 0, '
                    f"NamedAddressType::{kind}}},"
                )

    pool_lines = [f'    "{cstr(name)}",' for name in pool]
    table_body = "\n".join(
        [
            f"    // {len(globals_rows)} globals (data/globals.txt)",
            f"    // {len(fn_rows)} functions (data/fns.txt)",
            f"    // {len(local_rows)} local-name entries (data/locals.txt)",
            *table_lines,
        ]
    )
    pool_body = "\n".join(pool_lines)

    text = ADDR_H.read_text()
    text = replace_block(text, POOL_BEGIN, POOL_END, pool_body)
    text = replace_block(text, TABLE_BEGIN, TABLE_END, table_body)
    ADDR_H.write_text(text)
    print(
        f"addr.h: {len(fn_rows)} functions ({len(pool)} aliases), "
        f"{len(globals_rows)} globals, {len(local_rows)} local-name entries"
    )


if __name__ == "__main__":
    sys.exit(main())
