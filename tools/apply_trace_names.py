#!/usr/bin/env python3
"""Apply decompilation names to a wmtk trace log, offline.

Reads trace.jsonl (raw RVA hex in "f"/"c" fields, as written by trace.cpp)
and writes annotated JSONL: adds "fn_name" and "caller_name". Name sources,
in order of precedence: name_map.txt (`0xADDR = Name` lines, VA based),
then fns.json (`functions[].name` by VA). Unmatched addresses get
"0x<rva>" as the name. Caller name = nearest preceding function start.

Usage:
  python3 tools/apply_trace_names.py --trace <trace.jsonl> \
      --name-map <name_map.txt> --fns <fns.json> --out <trace_named.jsonl>
Any of --name-map/--fns may be omitted.
"""
import argparse
import bisect
import gzip
import json
import subprocess
import sys

PREFERRED_BASE = 0x400000


def open_trace(path):
    """Open a trace log: plain JSONL, .gz, or .zst (by magic bytes)"""
    with open(path, "rb") as f:
        magic = f.read(4)
    if magic == b"\x28\xb5\x2f\xfd":  # zstd frame
        try:
            from compression import zstd as _zstd
            return _zstd.open(path, "rt", encoding="utf-8", errors="replace")
        except ImportError:
            proc = subprocess.Popen(
                ["zstd", "-dc", path], stdout=subprocess.PIPE,
                text=True, encoding="utf-8", errors="replace")
            return proc.stdout
    if magic[:2] == b"\x1f\x8b":  # gzip
        return gzip.open(path, "rt", encoding="utf-8", errors="replace")
    return open(path, encoding="utf-8", errors="replace")


def load_names(name_map_path, fns_path):
    names = {}
    if fns_path:
        with open(fns_path) as f:
            for fn in json.load(f)["functions"]:
                names[fn["address"] - PREFERRED_BASE] = fn["name"]
    if name_map_path:
        with open(name_map_path) as f:
            for line in f:
                addr_hex, sep, name = line.partition(" = ")
                name = name.strip()
                if not sep or not name:
                    continue
                try:
                    va = int(addr_hex.strip(), 16)
                except ValueError:
                    continue
                names[va - PREFERRED_BASE] = name
    return names


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--trace", required=True, help="input trace.jsonl")
    ap.add_argument("--out", required=True, help="output annotated JSONL")
    ap.add_argument("--name-map", default=None, help="name_map.txt")
    ap.add_argument("--fns", default=None, help="kuna fns.json")
    args = ap.parse_args()

    names = load_names(args.name_map, args.fns)
    starts = sorted(names)

    def name_of(rva):
        if rva in names:
            return names[rva]
        i = bisect.bisect_right(starts, rva) - 1
        if i >= 0:
            return f"{names[starts[i]]}+0x{rva - starts[i]:x}"
        return f"0x{rva:x}"

    n_in = n_out = 0
    with open_trace(args.trace) as fin, open(args.out, "w") as fout:
        try:
            for line in fin:
                n_in += 1
                line = line.strip()
                if not line:
                    continue
                try:
                    rec = json.loads(line)
                except json.JSONDecodeError:
                    fout.write(line + "\n")
                    continue
                if "f" in rec:
                    try:
                        rec["fn_name"] = name_of(int(rec["f"], 16))
                    except ValueError:
                        pass
                if "c" in rec:
                    try:
                        rec["caller_name"] = name_of(int(rec["c"], 16))
                    except ValueError:
                        pass
                fout.write(json.dumps(rec) + "\n")
                n_out += 1
        except (EOFError, OSError) as ex:
            # Truncated .zst (game killed before writer closed the frame):
            # everything sync-flushed so far is already written out
            print(f"apply_trace_names: truncated stream after {n_in} "
                  f"lines ({ex})", file=sys.stderr)
    print(f"apply_trace_names: {n_out}/{n_in} lines annotated -> {args.out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
