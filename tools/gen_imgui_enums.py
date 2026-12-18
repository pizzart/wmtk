import re, sys

"""Regenerate the ImGui enum constant tables in src/api/lua/imgui_bind.cpp from
lib/imgui/imgui/imgui.h (ui.slider_flags, ui.table_flags, ... plus missing
entries for the hand-written tables and extra ui.key names).

Idempotent: enums whose ui.<table> already exists are skipped, and
extensions only add keys not already present. Run after updating the
imgui submodule:  python3 tools/gen_imgui_enums.py --apply
Not wired into the build - the tables are checked-in source.
"""

from pathlib import Path

WMTK = str(Path(__file__).resolve().parent.parent)
imgui_h = open(f"{WMTK}/lib/imgui/imgui/imgui.h", encoding="utf-8").read()
bind = open(f"{WMTK}/src/api/lua/imgui_bind.cpp", encoding="utf-8").read()

def snake(s):
    s = re.sub(r"([A-Z]+)([A-Z][a-z])", r"\1_\2", s)
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", s)
    return s.lower().rstrip('_')

# parse enum definitions: enum NAME[: type] { ... };
enums = {}  # enum name (ImGuiX_) -> [enumerator names in order]
for m in re.finditer(r"enum\s+(ImGui\w+)(?:\s*:\s*\w+)?\s*\{", imgui_h):
    line_start = imgui_h.rfind("\n", 0, m.start()) + 1
    if imgui_h[line_start:m.start()].strip().startswith("//"):
        continue  # commented-out legacy enum
    name = m.group(1)
    start = m.end()
    end = imgui_h.index("};", start)
    body = imgui_h[start:end]
    items = []
    for lm in re.finditer(r"(?m)^\s*(ImGui\w+)\s*(?:=|,)", body):
        items.append(lm.group(1))
    if items:
        enums[name] = items
print("enums found:", len(enums))
for n, items in enums.items():
    print(f"  {n}: {len(items)}")

def key_of(enum_name, enumerator):
    prefix = enum_name + "_"
    if enumerator.startswith(prefix):
        return snake(enumerator[len(prefix):])
    return None  # anomaly

# existing tables: enum name -> (var, ui key, existing keys)
existing = {}
for var, table in [("col", "col"), ("sv", "style_var"), ("wf", "window_flags"),
                   ("cf", "child_flags"), ("itf", "input_text_flags"),
                   ("cond", "cond"), ("dir", "dir"), ("tnf", "tree_node_flags")]:
    keys = set(re.findall(rf'\b{var}\["([^"]+)"\]', bind))
    existing[var] = (table, keys)
enum_to_var = {
    "ImGuiCol_": "col", "ImGuiStyleVar_": "sv", "ImGuiWindowFlags_": "wf",
    "ImGuiChildFlags_": "cf", "ImGuiInputTextFlags_": "itf",
    "ImGuiCond_": "cond", "ImGuiDir": "dir", "ImGuiTreeNodeFlags_": "tnf",
}
# enum keys in imgui.h have trailing _ in definitions except Dir/Key/SortDirection/Source/SelectionRequestType
# normalize lookup by stripping trailing _ for defs without it

# enumerate all definition names as they appear
print("\nenum def names:", sorted(enums.keys()))
anomalies = []
planned_new = {}   # ui table name -> [(key, enumerator)]
planned_ext = {}   # var -> [(key, enumerator)]
for enum_name, items in enums.items():
    # find this enum's ui table/var
    var = None
    for en, v in enum_to_var.items():
        if enum_name.rstrip("_") == en.rstrip("_"):
            var = v
            break
    base = enum_name.rstrip("_")
    if base.startswith("ImGui"):
        base = base[5:]
    table = snake(base)
    if enum_name.rstrip("_") in ("ImGuiDir", "ImGuiCond"):
        continue  # already complete
    if enum_name.rstrip("_") == "ImGuiKey":
        continue  # handled via key_names below
    entries = []
    seen_keys = set(existing[var][1]) if var else set()
    for full in items:
        k = key_of(enum_name.rstrip("_") if enum_name.endswith("_") else enum_name + "_", full) \
            if full.startswith(enum_name.rstrip("_") + "_") else None
        # simpler: strip longest matching prefix enum_name or enum_name+_
        k = None
        for pref in (enum_name + "_", enum_name):
            if full.startswith(pref):
                k = snake(full[len(pref):])
                break
        if k is None:
            anomalies.append((enum_name, full))
            continue
        if k in seen_keys:
            continue
        seen_keys.add(k)
        entries.append((k, full))
    if var:
        if entries:
            planned_ext[var] = entries
    elif f'ui["{table}"]' not in bind:
        planned_new[table] = entries

print("\nanomalies (enumerator w/o enum prefix):", anomalies[:10], "count", len(anomalies))
print("\nnew tables:")
for t, e in planned_new.items():
    print(f"  ui.{t}: {len(e)} entries")
print("\nextensions:")
for v, e in planned_ext.items():
    print(f"  {v} ({existing[v][0]}): +{len(e)} entries")

# key_names additions
key_enum = next((v for k, v in enums.items() if k.rstrip("_") == "ImGuiKey"), [])
existing_key_literals = set(re.findall(r'add\("([^"]+)"', bind))
def loop_covered(k):
    return (len(k) == 1 and (k.isalpha() or k.isdigit())) or re.fullmatch(r"f([1-9]|1[0-2])", k)
key_adds = []
for full in key_enum:
    if full.startswith("ImGuiKey_"):
        k = snake(full[len("ImGuiKey_"):])
    elif full.startswith("ImGuiMod_"):
        k = snake(full[len("ImGui"):])  # mod_ctrl etc.
    else:
        anomalies.append(("ImGuiKey", full))
        continue
    if k in existing_key_literals or loop_covered(k):
        continue
    existing_key_literals.add(k)
    key_adds.append((k, full))
print(f"\nkey_names additions: {len(key_adds)} (of {len(key_enum)} ImGuiKey enumerators)")

if "--apply" not in sys.argv:
    print("\nDRY RUN - rerun with --apply")
    sys.exit(0)

# ---- apply ----
out = bind
# extensions: insert before ui["<table>"] = <var>;
for var, entries in planned_ext.items():
    table = existing[var][0]
    marker = f'ui["{table}"] = {var};'
    assert out.count(marker) == 1, marker
    lines = "".join(f'  {var}["{k}"] = {full};\n' for k, full in entries)
    out = out.replace(marker, lines + "  " + marker, 1)
print("extensions inserted")

# key_names additions before "    return t;\n  }();"
marker = "    return t;\n  }();"
assert out.count(marker) == 1
lines = "".join(f'    add("{k}", {full});\n' for k, full in key_adds)
lines = "".join(f'    add("{k}", {full});\n' for k, full in key_adds)
out = out.replace(marker, lines + marker, 1)
print("key_names extended")

# new tables before Lua-side wrappers comment
marker = "  // --- Lua-side convenience wrappers"
assert out.count(marker) == 1
blocks = []
for table, entries in planned_new.items():
    var = table
    b = [f"  auto {var} = lua.create_table();"]
    b += [f'  {var}["{k}"] = {full};' for k, full in entries]
    b += [f'  ui["{table}"] = {var};', ""]
    blocks.append("\n".join(b))
out = out.replace(marker, "\n".join(blocks) + "\n" + marker, 1)
print("new tables inserted:", len(planned_new))

open(f"{WMTK}/src/api/lua/imgui_bind.cpp", "w", encoding="utf-8").write(out)
print("written")
