#!/usr/bin/env python3
"""Generate trace_rvas.txt for wmtk.trace bulk hooking.

Reads a kuna `functions` JSON (e.g. <game>/.decomp/fns.json, addresses are
preferred-image VAs) and writes one hex RVA per line (VA - 0x400000),
sorted and deduplicated. trace.cpp reads this file from .wmtk/traces next
to WALL-E.exe when launched with --trace.

Usage:
  python3 tools/gen_trace_rvas.py --fns <fns.json> --out <.wmtk/traces/trace_rvas.txt>

Note: the kuna list also contains mid-function split blocks, not only true
entries. Entry hooks are transparent on those too, they just log as calls
to that RVA (name application shows the containing function + offset).
"""
import argparse
import json
import sys

PREFERRED_BASE = 0x400000


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--fns", required=True, help="kuna functions JSON")
    ap.add_argument("--out", required=True, help="output trace_rvas.txt")
    args = ap.parse_args()

    with open(args.fns) as f:
        data = json.load(f)
    rvas = sorted({fn["address"] - PREFERRED_BASE
                   for fn in data["functions"]
                   if fn["address"] >= PREFERRED_BASE})
    with open(args.out, "w") as f:
        for rva in rvas:
            f.write(f"{rva:x}\n")
    print(f"gen_trace_rvas: wrote {len(rvas)} RVAs to {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
