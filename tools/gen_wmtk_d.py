#!/usr/bin/env python3
"""Generate wmtk.d.lua, fns.d.lua and vars.d.lua — LuaLS annotations for the
wmtk Lua API.

Parses the sol2 registration calls in src/api/lua/bind.cpp,
src/api/common/patch_asm.cpp, src/api/common/mixin.cpp and
src/api/lua/imgui_bind.cpp
(set_function / create_table_with / table aliases / constant tables) and emits
Lua stub files that lua-language-server can index for completion, hover and
diagnostics:
  * wmtk.d.lua  — API bindings, classes and helper types
  * fns.d.lua   — named function constants (wmtk.fns) + alias types
  * vars.d.lua  — named global/local constants (wmtk.vars)

Usage:  python3 tools/gen_wmtk_d.py [-o .lua/wmtk.d.lua]

fns.d.lua and vars.d.lua are written next to wmtk.d.lua (wmtk/.lua by
default).

The output is a *stub*: constant table fields carry the real enum values
parsed from imgui.h (0 when unparsable) with the original C++ enum name in
a comment. Regenerate after changing bindings.
"""

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CPP_FILES = [
    ROOT / "src" / "api" / "lua" / "bind.cpp",
    ROOT / "src" / "api" / "common" / "input_api.cpp",
    ROOT / "src" / "api" / "common" / "names_api.cpp",
    ROOT / "src" / "api" / "common" / "patch_asm.cpp",
    ROOT / "src" / "api" / "common" / "mixin.cpp",
    ROOT / "src" / "api" / "lua" / "imgui_bind.cpp",
]
IMGUI_H = ROOT / "lib" / "imgui" / "imgui" / "imgui.h"
DEFAULT_OUT = ROOT / ".lua" / "wmtk.d.lua"

MAX_DOC_LINES = 14

_ENUM_VALUES = None
_ENUM_BITSHIFT = set()  # enumerators defined with a << in their expression


def _eval_enum_expr(expr, values):
    expr = expr.split("//")[0].strip()

    def sub(mm):
        n = mm.group(0)
        if n not in values:
            raise KeyError(n)
        return str(values[n])

    try:
        e = re.sub(r"\bImGui\w+\b", sub, expr)
    except KeyError:
        return None
    if not re.fullmatch(r"[0-9a-fA-FxX\s<<>>|&~()+\-*]+", e):
        return None
    try:
        return int(eval(e, {}, {}))
    except Exception:
        return None


def enum_values():
    """Enumerator name -> int value, parsed from lib/imgui/imgui/imgui.h.

    Sequential values are inferred; explicit expressions (shifts, ors,
    references to earlier enumerators) are evaluated. Unknown -> absent.
    """
    global _ENUM_VALUES
    if _ENUM_VALUES is not None:
        return _ENUM_VALUES
    values = {}
    text = IMGUI_H.read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r"enum\s+(ImGui\w+)(?:\s*:\s*\w+)?\s*\{", text):
        line_start = text.rfind("\n", 0, m.start()) + 1
        if text[line_start : m.start()].strip().startswith("//"):
            continue
        body = text[m.end() : text.index("};", m.end())]
        # Strip comments, then split enumerators on commas (several may
        # share a line); value expressions contain no commas
        joined = " ".join(ln.split("//")[0] for ln in body.splitlines())
        prev = -1
        for seg in joined.split(","):
            lm = re.search(r"(ImGui\w+)\s*(?:=\s*(.+))?$", seg.strip())
            if not lm:
                continue
            name, expr = lm.group(1), lm.group(2)
            if expr is None:
                val = prev + 1
            else:
                refs = re.findall(r"\bImGui\w+\b", expr)
                if (
                    "<<" in expr
                    or re.fullmatch(r"\(?\s*0[xX][0-9a-fA-F]+\s*\)?", expr.strip())
                    or (refs and all(r in _ENUM_BITSHIFT for r in refs))
                ):
                    _ENUM_BITSHIFT.add(name)
                val = _eval_enum_expr(expr.strip(), values)
                if val is None:
                    val = prev + 1
            values[name] = val
            prev = val
    _ENUM_VALUES = values
    return values


def write_if_changed(path, text):
    # Avoid bumping mtime when content is unchanged: lua_signatures.h is
    # a compile input, so a rewrite alone would force dependents (console.cpp)
    # to rebuild even though nothing actually changed
    try:
        if path.read_text(encoding="utf-8") == text:
            return False
    except OSError:
        pass
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(text, encoding="utf-8")
    return True


def _clean_comment_line(line):
    """Strip '//' from a comment line; None for non-comments/decoration."""
    s = line.strip()
    if not s.startswith("//"):
        return None
    s = s[2:].strip()
    if not s or re.fullmatch(r"[-–—=*\s]+", s):
        return None
    if re.match(r"^-{2,}.*-{2,}$", s):  # "-- section ----" separators
        return None
    return s


def _clean_doc_fragment(text):
    """Clean an already-extracted comment fragment (no '//' prefix)."""
    s = text.strip()
    if not s or re.fullmatch(r"[-–—=*\s]+", s):
        return None
    return s


def load_imgui_docs():
    """imgui.h function name -> doc text (block above + trailing comment)."""
    docs = {}
    try:
        lines = IMGUI_H.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return docs
    for i, l in enumerate(lines):
        if not re.match(r"\s*IMGUI_API\b", l):
            continue
        m = re.search(r"\b([A-Za-z_]\w*)\s*\(", l)
        if not m:
            continue
        name = m.group(1)
        if name in ("IMGUI_API",):
            continue
        parts = []
        # contiguous // block directly above the declaration
        k = i - 1
        while k >= 0:
            c = _clean_comment_line(lines[k])
            if c is None:
                break
            parts.append(c)
            k -= 1
        parts.reverse()
        # trailing // comment on the decl (may wrap a few lines)
        j = i
        while j < len(lines) and j < i + 4:
            if "//" in lines[j]:
                c = _clean_doc_fragment(lines[j].split("//", 1)[1])
                if c:
                    parts.append(c)
            if ";" in lines[j]:
                break
            j += 1
        if parts:
            doc = "\n".join(parts[:MAX_DOC_LINES])
            if name not in docs or len(doc) > len(docs[name]):
                docs[name] = doc
    return docs


_IMGUI_DOCS = None


def imgui_doc(fname):
    global _IMGUI_DOCS
    if _IMGUI_DOCS is None:
        _IMGUI_DOCS = load_imgui_docs()
    return _IMGUI_DOCS.get(fname, "")


# ---------------------------------------------------------------------------
# C++ -> Lua type mapping
# ---------------------------------------------------------------------------


def split_top(s, seps=","):
    """Split on top-level separators, respecting <>, (), {} and strings."""
    out, depth, cur, i = [], 0, [], 0
    pairs = {"<": ">", "(": ")", "{": "}", "[": "]"}
    closers = set(pairs.values())
    while i < len(s):
        c = s[i]
        if c in "\"'":
            q = c
            cur.append(c)
            i += 1
            while i < len(s) and s[i] != q:
                if s[i] == "\\":
                    cur.append(s[i])
                    i += 1
                cur.append(s[i])
                i += 1
            if i < len(s):
                cur.append(s[i])
                i += 1
            continue
        if c in pairs:
            depth += 1
        elif c in closers:
            depth -= 1
        if c in seps and depth == 0:
            out.append("".join(cur).strip())
            cur = []
        else:
            cur.append(c)
        i += 1
    if cur:
        out.append("".join(cur).strip())
    return [x for x in out if x]


def map_cpp_type(t):
    """Map a C++ parameter type to a LuaLS type string."""
    t = t.strip()
    opt = False
    m = re.fullmatch(
        r"(?:const\s+)?sol::optional\s*<\s*(.+?)\s*>\s*(?:const\s*)?&?", t
    )
    if m:
        opt = True
        t = m.group(1).strip()
    if (
        "std::string" in t
        or re.search(r"\bstring\b", t)
        or "const char*" in t
        or "char *" in t
        or "const char *" in t
    ):
        ty = "string"
    elif re.search(r"\bbool\b", t):
        ty = "boolean"
    elif re.search(
        r"\b(u?int\d+_t|int|long|short|float|double|size_t|"
        r"uintptr_t|intptr_t|unsigned)\b",
        t,
    ):
        ty = "number"
    elif "sol::table" in t:
        ty = "table"
    elif "sol::function" in t:
        ty = "function"
    else:  # sol::object, sol::variadic, unknown
        ty = "any"
    return ty + ("?" if opt else "")


def map_ret_type(t):
    """Map a C++ trailing return type to Lua return annotation(s)."""
    t = t.strip()
    if not t or t == "void":
        return []
    m = re.fullmatch(r"sol::optional\s*<\s*(.+?)\s*>", t)
    if m:
        tm = re.fullmatch(r"std::tuple\s*<\s*(.+?)\s*>", m.group(1).strip())
        if tm:
            return [map_cpp_type(x) + "?" for x in split_top(tm.group(1))]
        return [map_cpp_type(m.group(1)) + "?"]
    m = re.fullmatch(r"std::tuple\s*<\s*(.+?)\s*>", t)
    if m:
        return [map_cpp_type(x) for x in split_top(m.group(1))]
    m = re.fullmatch(r"std::tuple<\s*double\s*,\s*double\s*>", t)
    if m:
        return ["number", "number"]
    return [map_cpp_type(t)]


# Helpers whose return expr is a bare call — known Lua-visible types.
KNOWN_CALL_RETURNS = {
    "exec_command": "boolean",
    "exec_console_command": "boolean",
    "exec_dispatch_command": "boolean",
    "teleport_impl": "number",
    "clear_dialog_agents": "number",
    "world_obj_valid": "boolean",
    "we::engine_ready": "boolean",
    "wmtk_overlay_visible": "boolean",
    "named_addr": "number",
    "field_ptr_impl": "number",
    "field_get_impl": "number",
    "find_code_cave": "number",
    "as_addr": "number",
    "pack_u32": "string",
    "hex_bytes": "string",
    "encode_jmp": "string",
    "encode_jz": "string",
    "encode_nop": "string",
    "mem_write": "boolean",
    "protect_write": "boolean",
}

BOOL_NAMES = {
    "changed",
    "edited",
    "valid",
    "ok",
    "visible",
    "active",
    "open",
    "success",
    "enabled",
    "pressed",
    "clicked",
    "b",
}
NUM_NAMES = {
    "picked",
    "cur",
    "idx",
    "col",
    "count",
    "n",
    "i",
    "handle",
    "addr",
    "address",
    "value",
    "result",
    "code",
    "errno",
    "r",
    "g",
    "bl",
    "al",
    "x",
    "y",
    "z",
    "w",
}
STR_NAMES = {
    "preview",
    "committed",
    "cmd",
    "name",
    "label",
    "id",
    "text",
    "str",
    "world",
    "status",
    "s",
    "out_str",
    "line",
}
TABLE_NAMES = {"out", "result", "tbl", "ret"}

# ImGui functions that return void — `return ImGui::X(...)` means no value.
IMGUI_VOID = {
    "Text",
    "TextUnformatted",
    "TextColored",
    "TextDisabled",
    "TextWrapped",
    "BulletText",
    "LabelText",
    "SeparatorText",
    "Separator",
    "Spacing",
    "Dummy",
    "Indent",
    "Unindent",
    "SameLine",
    "NewLine",
    "Bullet",
    "TreePop",
    "Columns",
    "NextColumn",
    "SetColumnWidth",
    "SetCursorPos",
    "SetCursorScreenPos",
    "SetKeyboardFocusHere",
    "SetItemDefaultFocus",
    "SetNextItemWidth",
    "PushTextWrapPos",
    "PopTextWrapPos",
    "SetScrollX",
    "SetScrollY",
    "SetScrollHereX",
    "SetScrollHereY",
    "SetScrollFromPosX",
    "SetScrollFromPosY",
    "OpenPopup",
    "OpenPopupOnItemClick",
    "CloseCurrentPopup",
    "SetItemTooltip",
    "SetNextWindowPos",
    "SetNextWindowSize",
    "SetNextWindowCollapsed",
    "SetNextWindowFocus",
    "SetNextWindowBgAlpha",
    "SetNextWindowScroll",
    "SetNextWindowSizeConstraints",
    "TableNextRow",
    "TableSetColumnIndex",
    "TableHeadersRow",
    "EndCombo",
    "EndTable",
    "EndTabItem",
    "EndTabBar",
    "EndMenu",
    "EndMainMenuBar",
    "EndChild",
    "EndPopup",
    "EndTooltip",
    "End",
    "PopStyleColor",
    "PopStyleVar",
    "PushStyleColor",
    "PushStyleVar",
    "BeginTable",  # placeholder, real check below
}
IMGUI_VOID.discard("BeginTable")

# ImGui getters returning numbers.
IMGUI_NUM_GETS = {
    "GetScrollX",
    "GetScrollY",
    "GetScrollMaxX",
    "GetScrollMaxY",
    "GetTextLineHeight",
    "GetTextLineHeightWithSpacing",
    "GetFrameHeight",
    "GetFrameHeightWithSpacing",
    "GetFontSize",
    "GetColumnsCount",
    "GetItemRectMin",
    "GetItemRectMax",
    "GetItemRectSize",
    "GetCursorPos",
    "GetCursorScreenPos",
    "GetWindowPos",
    "GetWindowSize",
    "GetContentRegionAvail",
    "CalcTextSize",
}


def infer_expr_type(expr):
    """Infer Lua return type(s) of a C++ return expression. [] = void."""
    e = expr.strip().rstrip(";").strip()
    if not e or e == "{}":
        return []

    # std::make_tuple(a, b, ...) / { a, b } -> multiple returns
    m = re.match(r"std::make_tuple\s*\(", e)
    if m:
        inner = e[m.end() - 1 :]
        inner = inner[1 : matching_paren(inner) - 1] if inner.startswith("(") else inner
        args = split_top(inner.rstrip(")"))
        if args:
            out = []
            for a in args:
                out.extend(infer_expr_type(a) or ["any"])
            return out
        return ["any"]
    if e.startswith("{"):
        inner = e[1 : e.rfind("}")]
        if "=" in inner:  # { r=.., g=.. } -> table
            return ["table"]
        args = split_top(inner)
        return ["number"] * max(1, len(args))

    # bare helper call
    m = re.fullmatch(r"([\w:]+)\s*\(", e + "(") if not e.endswith(")") else None
    call = re.match(r"^([\w:]+)\s*\(", e)
    if call and e.endswith(")") and "::" not in call.group(1):
        fn = call.group(1)
        if fn in KNOWN_CALL_RETURNS:
            return [KNOWN_CALL_RETURNS[fn]]
    if "::" in e:
        for k, v in KNOWN_CALL_RETURNS.items():
            if k in e:
                return [v]

    # input_text_run -> (changed, text)
    if "input_text_run" in e:
        return ["boolean", "string"]
    if "ImGui::GetIO" in e and "DeltaTime" in e:
        return ["number"]
    if "ImGui::" in e:
        fname = re.search(r"ImGui::(\w+)", e).group(1)
        if re.fullmatch(r"ImGui::\w+\s*\(.*\)", e) and fname in IMGUI_VOID:
            return []
        if fname in IMGUI_NUM_GETS:
            return (
                ["number", "number"]
                if fname
                in {
                    "GetItemRectMin",
                    "GetItemRectMax",
                    "GetItemRectSize",
                    "GetCursorPos",
                    "GetCursorScreenPos",
                    "GetWindowPos",
                    "GetWindowSize",
                    "GetContentRegionAvail",
                    "CalcTextSize",
                }
                else ["number"]
            )
        return ["boolean"]
    if e in ("true", "false") or re.match(r"^(true|false)\b", e):
        return ["boolean"]
    if re.search(r"==|!=|<=|>=|&&|\|\|", e) or e.startswith("!"):
        return ["boolean"]
    if (
        "std::string" in e
        or re.search(r"\bstring\b", e)
        or "hex_bytes" in e
        or ".c_str()" in e
        or "pack_u32" in e
        or "encode_" in e
    ):
        return ["string"]
    if (
        re.search(
            r"\bstatic_cast<\s*(double|float|int|uint\d+_t|int\d+_t|"
            r"size_t|uintptr_t|intptr_t)\b",
            e,
        )
        or "obj_num" in e
        or "obj_int" in e
        or "as_addr" in e
    ):
        return ["number"]
    if "sol::table" in e or "lua.create_table" in e or "sol::state" in e:
        return ["table"]
    if "sol::optional" in e:
        return ["any"]
    if "mem_read" in e or "mem_write" in e:
        return ["boolean"] if "mem_write" in e else ["number"]
    if "input_text_run" in e:
        return ["boolean", "string"]

    tail = e.split(".")[-1].split("(")[0].strip()
    if tail in BOOL_NAMES:
        return ["boolean"]
    if tail in NUM_NAMES:
        return ["number"]
    if tail in STR_NAMES:
        return ["string"]
    if tail in TABLE_NAMES:
        return ["table"]
    if re.fullmatch(r"[a-zA-Z_]\w*", e):
        return ["any"]
    if re.match(r"^-?\d", e):
        return ["number"]
    return ["any"]


def matching_paren(s):
    """Index just past the ')' matching s[0]=='(' ."""
    depth = 0
    for i, c in enumerate(s):
        if c == "(":
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 0:
                return i + 1
    return len(s)


def find_matching_brace(text, start):
    """Index just past the '}' matching text[start]=='{', skipping strings."""
    depth = 0
    i = start
    n = len(text)
    while i < n:
        c = text[i]
        if c in "\"'":
            q = c
            i += 1
            while i < n and text[i] != q:
                if text[i] == "\\":
                    i += 1
                i += 1
        elif c == "/" and i + 1 < n and text[i + 1] == "/":
            while i < n and text[i] != "\n":
                i += 1
            continue
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return i + 1
        i += 1
    return n


# ---------------------------------------------------------------------------
# parsing
# ---------------------------------------------------------------------------

FUNC_RE = re.compile(
    r'(\w+)\s*\.\s*set_function\(\s*"(\w+)"\s*,\s*\[([^\]]*)\]\s*'
    r"(?:\((.*?)\))?\s*(?:->\s*([^{]+?))?\s*\{",
    re.S,
)


OBJECT_HELPER_TYPES = {
    "as_addr": "number|table",
    "obj_num": "number",
    "obj_int": "number",
    "as_key": "number|string",
    "resolve_action_obj": "number|string",
    "resolve_target": "number|string",
    "install_inject": "number|string",
    "defer_impl": "function|string",
    "opt_str": "string",
}
OBJECT_TYPE_ORDER = ("number", "string", "boolean", "table", "function")


def _obj_member_check(name, op, method, inner):
    n = re.escape(name)
    return re.search(
        rf"\b{n}\s*(?:\.|->)\s*{method}\s*<\s*{inner}\s*>\s*\(",
        op,
    )


def infer_object_type(name, body):
    """Infer Lua type(s) of a sol::object parameter from lambda body usage."""
    if not body:
        return "any"
    n = re.escape(name)
    types = set()
    for fn, ty in OBJECT_HELPER_TYPES.items():
        if re.search(rf"\b{fn}\s*\([^)]*\b{n}\b", body):
            types.update(ty.split("|"))
    if _obj_member_check(name, body, "(?:is|as)", r"(?:std::)?string") or re.search(
        rf"\b{n}\s*\.\s*as\s*<\s*const\s+char\s*\*\s*>", body
    ):
        types.add("string")
    if _obj_member_check(
        name, body, "(?:is|as)", r"(?:double|int|int64_t|float|size_t)"
    ):
        types.add("number")
    if _obj_member_check(name, body, "(?:is|as)", r"bool"):
        types.add("boolean")
    if _obj_member_check(name, body, "(?:is|as)", r"sol::table"):
        types.add("table")
    if _obj_member_check(name, body, "(?:is|as)", r"sol::function"):
        types.add("function")
    if not types:
        return "any"
    return "|".join(t for t in OBJECT_TYPE_ORDER if t in types)


def parse_params(params, body=""):
    """-> list of (lua_name, lua_type, optional)."""
    out = []
    for i, p in enumerate(split_top(params)):
        p = p.strip()
        if not p:
            continue
        m = re.match(r"^(.*?)\s+([A-Za-z_]\w*)$", p, re.S) or re.match(
            r"^(.*?[*&])\s*([A-Za-z_]\w*)$", p, re.S
        )
        if m:
            typ, name = m.group(1).strip(), m.group(2)
        else:
            typ, name = p, f"arg{i + 1}"
        if typ in ("sol::this_state", "sol::state_view", "sol::this_state_tag"):
            continue  # injected by sol2, not a Lua-visible argument
        om = re.fullmatch(
            r"(?:const\s+)?sol::optional\s*<\s*(.+?)\s*>\s*(?:const\s*)?&?", typ
        )
        inner = om.group(1).strip() if om else typ
        clean = re.sub(r"\s+", " ", re.sub(r"\b(const|volatile)\b", "", inner).replace("&", "")).strip()
        if clean == "sol::object":
            lua_ty = infer_object_type(name, body)
            if om:
                lua_ty += "?"
        else:
            lua_ty = map_cpp_type(typ)
        out.append((name, lua_ty, lua_ty.endswith("?")))
    return out


def parse_file(path):
    """Return (funcs, consts, table_funcs) for one cpp file.

    funcs:      [(lua_path, name, [params], [ret_types])]
    consts:     [(lua_path, key, cpp_expr)]   constant table entries
    """
    text = path.read_text(encoding="utf-8", errors="replace")
    srclines = text.split("\n")

    def cpp_doc_above(pos):
        """Contiguous // comment block directly above byte offset pos."""
        k = text.count("\n", 0, pos) - 1
        parts = []
        while k >= 0:
            c = _clean_comment_line(srclines[k])
            if c is None:
                break
            parts.append(c)
            k -= 1
        parts.reverse()
        return "\n".join(parts[:MAX_DOC_LINES])

    # ---- pass 1: variable -> lua path -------------------------------------
    var_path = {}
    for m in re.finditer(r'lua\["(\w+)"\]\s*=\s*(\w+)\s*;', text):
        var_path[m.group(2)] = m.group(1)
    for m in re.finditer(r'(\w+)\s*=\s*lua\["(\w+)"\]', text):
        var_path[m.group(1)] = m.group(2)
    for m in re.finditer(r"(\w+)\s*=\s*(\w+)\.as<sol::table>", text):
        if m.group(2) in var_path:
            var_path[m.group(1)] = var_path[m.group(2)]

    # X["k"] = Y  where X has a path and Y is a var -> alias Y under X.k
    # also X["k"] = lua.create_table*() -> sub-path
    changed = True
    while changed:
        changed = False
        for m in re.finditer(
            r'([A-Za-z_]\w*(?:\s*\[\s*"\w+"\s*\])*)\s*\[\s*"(\w+)"\s*\]'
            r"\s*=\s*([A-Za-z_]\w*)\s*;",
            text,
        ):
            parent_expr, key, rhs = m.groups()
            parent = resolve_path_expr(parent_expr, var_path)
            if parent is None or not rhs or not rhs[0].islower():
                continue
            new = f"{parent}.{key}"
            if var_path.get(rhs) != new:
                var_path[rhs] = new
                changed = True
        # also: parent["k"] = lua.create_table()  -> record subtable path
        for m in re.finditer(
            r'([A-Za-z_]\w*)\s*\[\s*"(\w+)"\s*\]\s*=\s*lua\.create_table', text
        ):
            parent = var_path.get(m.group(1))
            if parent:
                var_path[f"__anon_{m.start()}"] = f"{parent}.{m.group(2)}"

    # ---- pass 2: functions --------------------------------------------------
    funcs = []
    for m in FUNC_RE.finditer(text):
        var, name, cap, params, ret = m.groups()
        path = var_path.get(var)
        if path is None:
            continue
        # body for inference
        body_start = m.end() - 1  # at '{'
        body_end = find_matching_brace(text, body_start)
        body = text[body_start:body_end]

        rets = None
        if ret:
            rets = map_ret_type(ret)
        if rets is None:
            rexprs = re.findall(r"\breturn\s+([^;]+);", body, re.S)
            lists = [t for t in (infer_expr_type(r) for r in rexprs) if t]
            if not lists:
                rets = []
            elif all(l == lists[0] for l in lists):
                rets = lists[0]
            else:
                rets = ["any"]
        params_l = parse_params(params or "", body)
        if re.search(r"\bsol::variadic_args\b", params or ""):
            # wmtk.call accepts an optional opts table as second argument
            vty = (
                "number|string|boolean|table"
                if name == "call"
                else "number|string|boolean"
            )
            params_l = [("target", "number|string", False), ("...", vty, False)]

        # documentation: // block above the set_function, plus imgui.h docs
        # for wmtk.ui.* (looked up via the ImGui:: call in the body)
        doc = cpp_doc_above(m.start())
        im = re.search(r"ImGui::(\w+)", body)
        if im:
            idoc = imgui_doc(im.group(1))
            if idoc and idoc != doc:
                doc = (doc + "\n" + idoc) if doc else idoc
        doc = "\n".join(doc.split("\n")[:MAX_DOC_LINES])

        funcs.append((f"{path}.{name}", params_l, rets or [], doc))

    # ---- pass 3: create_table_with (wmtk.g) ---------------------------------
    for m in re.finditer(
        r'([A-Za-z_]\w*)\s*\[\s*"(\w+)"\s*\]\s*=\s*lua\.create_table_with\((.*?)\)\s*;',
        text,
        re.S,
    ):
        var, key, argstr = m.groups()
        path = var_path.get(var)
        if path is None:
            continue
        base = f"{path}.{key}"
        # split top-level args: "name", lambda, "name2", lambda2 ...
        args = split_top(argstr)
        i = 0
        while i + 1 < len(args):
            km = re.match(r'^"(\w+)"$', args[i])
            if not km:
                i += 1
                continue
            lam = args[i + 1]
            lm = re.match(
                r"\s*\[([^\]]*)\]\s*\((.*?)\)\s*(?:->\s*([^{]+?))?\s*\{", lam, re.S
            )
            if lm:
                _, params, ret = lm.groups()
                rets = map_ret_type(ret) if ret else ["number"]
                gdoc = G_DOCS.get(km.group(1), "Current global object pointer.")
                funcs.append(
                    (f"{base}.{km.group(1)}", parse_params(params), rets, gdoc)
                )
            i += 2

    # ---- pass 4: constant table entries  VAR["k"] = SomeEnum ---------------
    consts = []
    for m in re.finditer(
        r'([A-Za-z_]\w*)\s*\[\s*"(\w+)"\s*\]\s*=\s*'
        r"(?:static_cast<[^>]+>\()?\s*([A-Za-z_]\w*(?:::\w+)*)\s*\)?\s*;",
        text,
    ):
        var, key, rhs = m.groups()
        # only enum-style constants (ImGuiCol_*, ImGuiStyleVar_*, ...)
        if not (rhs[0].isupper() or "::" in rhs):
            continue
        path = var_path.get(var)
        if path is None:
            continue
        consts.append((f"{path}.{key}", rhs))

    # ---- pass 5: lua wrapper functions in R"LUA(...)LUA" --------------------
    wrappers = []
    for lm in re.finditer(r'R"LUA\((.*?)\)LUA"', text, re.S):
        body = lm.group(1)
        for wm in re.finditer(
            r"ui\.(\w+)\s*=\s*function\s*\(([^)]*)\)(.*?)"
            r"(?=ui\.\w+\s*=\s*function|\Z)",
            body,
            re.S,
        ):
            name, params, wbody = wm.groups()
            plist = []
            for i, p in enumerate([x.strip() for x in params.split(",") if x.strip()]):
                if p == "...":
                    plist.append(("...", "any", False))
                    continue
                ty = WRAPPER_PARAM_TYPES.get(p, "any")
                optional = bool(
                    re.search(rf"\b{re.escape(p)}\s+or\s+", wbody)
                    or re.search(rf"\b{re.escape(p)}\s*[=~]=\s*nil\b", wbody)
                )
                if optional and not ty.endswith("?"):
                    ty += "?"
                plist.append((p, ty, optional))
            # return inference for wrappers
            rets = []
            if "t.changed" in wbody and "return {" in wbody:
                rets = ["table", "boolean"]
            elif re.search(r"\breturn\b", wbody):
                rexpr = re.search(r"\breturn\s+([^\n]+)", wbody)
                if rexpr:
                    rets = infer_expr_type(rexpr.group(1)) or []
            wrappers.append(
                (f"wmtk.ui.{name}", plist, rets, WRAPPER_DOCS.get(name, ""))
            )

    # key_names() -> ui.key table (built in a loop, not key["x"]=)
    if "key_names" in text:
        for km in re.finditer(r'add\("(\w+)",\s*(ImGuiKey_\w+)\)', text):
            consts.append((f"wmtk.ui.key.{km.group(1)}", km.group(2)))

    return funcs + wrappers, consts


def resolve_path_expr(expr, var_path):
    """Resolve 'wmtk' or 'ui' or 'wmtk["x"]' style expr to a lua path."""
    expr = expr.strip()
    # ident possibly followed by ["k"] chains
    m = re.match(r'^([A-Za-z_]\w*)((?:\s*\[\s*"\w+"\s*\])*)$', expr)
    if not m:
        return None
    base, chains = m.groups()
    path = var_path.get(base)
    if path is None:
        return None
    for km in re.finditer(r'\[\s*"(\w+)"\s*\]', chains):
        path += "." + km.group(1)
    return path


# ---------------------------------------------------------------------------
# emit
# ---------------------------------------------------------------------------

API_CLASSES = """---@alias WmtkNamedAddress string|WmtkVar|WmtkStructField

---@alias WmtkCType
---| "void"
---| "i8"
---| "u8"
---| "bool"
---| "uchar"
---| "i16"
---| "u16"
---| "i32"
---| "u32"
---| "i64"
---| "u64"
---| "ptr"
---| "f32"
---| "float"
---| "f64"
---| "double"

---@alias WmtkCallConv
---| "cdecl"
---| "thiscall"
---| "stdcall"
---| "fastcall"

---@alias WmtkCallArg number|string|boolean

---@class WmtkCallOpts
---@field conv? WmtkCallConv
---@field this? number|WmtkNamedAddress
---@field ret? WmtkCType

--- Struct field descriptor (wmtk.structs.<Class>.<field>): byte offset +
--- declared type within a struct, for wmtk.field_ptr / wmtk.field_get.
---@class WmtkStructField
---@field struct string
---@field field string
---@field offset integer
---@field type string

--- Variable descriptor (wmtk.vars.g.<name> / wmtk.vars.l.<name>): address
--- is the preferred VA (for locals: the owning function VA), type is
--- "global" or "local". Accepted anywhere an address/name is taken.
---@class WmtkVar
---@field name string
---@field address integer
---@field type string

---@alias WmtkReg
---| "eax"
---| "ebx"
---| "ecx"
---| "edx"
---| "esi"
---| "edi"
---| "ebp"

---@class WmtkInjectArg
---@field type? WmtkCType
---@field idx? number

---@class WmtkInjectLocal
---@field type? WmtkCType
---@field reg? WmtkReg
---@field stack? string
---@field global? WmtkNamedAddress
---@field off? number

---@class WmtkInjectField
---@field type? WmtkCType
---@field off? number
---@field base? string

--- mixin.inject / mixin.inject_c spec. `at` selects the applicable fields:
--- - head (default) / return: hook target entry/epilogue. `args` = stack
---   args by idx (thiscall this is ctx.this), `ret` = return type, `addr` =
---   offset from target (number or "+0x.." string), `expect_len`/`expect` = stolen
---   span (replayed), `conv`/`stack_bytes` = fake-return cleanup
---   (auto-detected when nil), plus `locals`/`fields` cells.
--- - addr: hook interior address. `addr`: number = offset from target fn,
---   "+0x90" = local offset, "0xfb043009" = global VA. `expect_len` (>=5,
---   boundary-extended) / `expect` guard the stolen span (default expect_len 5). Default replays
---   stolen insns after the callback; `redirect=true` consumes them (callback
---   must replicate). `locals`/`fields` cells. ctx:exit(addr) jumps to addr
---   at any mode (wmtk.addr("Name") + 0xOFF for interior labels); bare
---   ctx:exit() at head/return cancels (fake return).
--- - call: nth direct call to `target` (callee name or VA) inside host fn
---   (first inject arg). `shift` = before (default: bridge, then relocated
---   call) or after (call, then bridge). `nth` 0-based, -1 = last.
---   `call_args` = callee stack args (arg0 at esp; exclusive with `args`).
---   `call_ret` = callee return type (default i32 when shift=after; ctx.ret
---   seeded). `ret` is the host function return type (not callee).
---   `redirect` (before only) skips the call. `expect` = prefix guard.
--- - inst: nth instruction matching `target` inside host fn. `target`:
---   mnemonic ("mov", case-insensitive), text form "mov eax, 0x5a"
---   (mnemonic + register/immediate/[mem] operands), byte-string prefix
---   ("\\x99" style), or opcode byte number. `shift`/`nth` as call (0-based);
---   `call_ret` = return value type after instruction / skipped call (i32
---   when shift=after); `ret` = host function return type.
---   default executes the insn (before: after callback; after: before
---   callback), `redirect` (before only, insn len>=5) skips it.
--- Unwind: `unwind=true` on addr/call/inst enables ctx:flow{} cancel to
---   restore the host function's head snapshot (regs/flags/retaddr, stack
---   cleanup) and return to caller like longjmp; a capture-only head hook
---   is installed automatically (or reuses an existing head hook). On a
---   head spec `unwind=true` marks that head hook as snapshot capture.
---   Side effects already done are not undone; x87 state not restored.
--- Context flow: ctx:flow{} or ctx:flow{ret=v} = cancel (head/return:
---   fake-return / set ret; addr/call/inst: unwind with unwind=true, else
---   error). ctx:flow{addr=a} jumps to a; ctx:flow{addr=a, ret=v} = old
---   ctx:exit(a, v) (jump + ret cell write).
--- Guards: mixin.guard(target, spec, guard[, fn]) installs guard checks
--- separately at the same site, default priority 100, chained ahead of
--- mixins); mixin.inject/inject_c reject spec.guard.
--- Common: `expect` guard at site = raw byte string (contains non-printable
---   bytes) OR assembly text matched against instruction(s) at site
---   (e.g. "mov eax,ecx", "mov eax,[ecx+8]", "push esi; mov eax,ecx";
---   same operand matcher as inst target); `locals` (reg/stack) and `fields`
---   (this/arg-relative) cells, ctx fields/methods per WmtkMixinCtx.

---@class WmtkFlowOpts
---@field addr? number|WmtkNamedAddress
---@field ret? number

---@class WmtkGuardCheck
---@field type? WmtkCType
---@field idx? number
---@field reg? string
---@field stack? string
---@field cmp? WmtkGuardCmp|string
---@field value? number
---@field exit? boolean
---@field addr? number|string

---@class WmtkInjectSpecHeadReturn
---@field at? "head"|"return"
---@field conv? WmtkCallConv
---@field ret? WmtkCType
---@field addr? number|string
---@field expect_len? number
---@field expect? string
---@field stack_bytes? number
---@field unwind? boolean
---@field priority? number
---@field args? table<string, WmtkCType|WmtkInjectArg>
---@field locals? table<string, WmtkReg|WmtkInjectLocal>
---@field fields? table<string, WmtkInjectField>

---@class WmtkInjectSpecAddr
---@field at? "addr"
---@field addr? number|string
---@field expect_len? number
---@field expect? string
---@field redirect? boolean
---@field unwind? boolean
---@field priority? number
---@field locals? table<string, WmtkReg|WmtkInjectLocal>
---@field fields? table<string, WmtkInjectField>

---@class WmtkInjectSpecCall
---@field at? "call"
---@field target? number|WmtkNamedAddress
---@field shift? "before"|"after"
---@field nth? number
---@field redirect? boolean
---@field unwind? boolean
---@field ret? WmtkCType
---@field call_ret? WmtkCType
---@field conv? WmtkCallConv
---@field stack_bytes? number
---@field expect? string
---@field call_args? table<string, WmtkCType|WmtkInjectArg>
---@field priority? number
---@field locals? table<string, WmtkReg|WmtkInjectLocal>
---@field fields? table<string, WmtkInjectField>

---@class WmtkInjectSpecInst
---@field at? "inst"
---@field target? string|number
---@field shift? "before"|"after"
---@field nth? number
---@field redirect? boolean
---@field unwind? boolean
---@field ret? WmtkCType
---@field call_ret? WmtkCType
---@field conv? WmtkCallConv
---@field stack_bytes? number
---@field expect? string
---@field expect_len? number
---@field priority? number
---@field locals? table<string, WmtkReg|WmtkInjectLocal>
---@field fields? table<string, WmtkInjectField>

---@alias WmtkInjectSpec WmtkInjectSpecHeadReturn|WmtkInjectSpecAddr|WmtkInjectSpecCall|WmtkInjectSpecInst

---@class WmtkMixinInfo
---@field mode integer
---@field priority integer
---@field redirect boolean
---@field site number
---@field func number
---@field cont number
---@field id integer
---@field label string
---@field shift? "before"|"after"
---@field nth? integer
---@field call_target? number

---@class WmtkMixinCtx
---@field this number
---@field return_addr number
---@field ret number
---@field params table
---@field mi WmtkMixinInfo
---@field cancel fun(self: WmtkMixinCtx, v?: number)
---@field exit fun(self: WmtkMixinCtx, addr?: number|WmtkNamedAddress, v?: number)
---@field flow fun(self: WmtkMixinCtx, opts?: WmtkFlowOpts)
---@field jump fun(self: WmtkMixinCtx, target: number|WmtkNamedAddress, off?: number)
---@field set fun(self: WmtkMixinCtx, name: string, v: number)
---@field [string] number
"""

# wmtk.g.* accessor docs (create_table_with entries).
G_DOCS = {
    "tsc_state": "TSC script state object.",
    "g_scriptManager": "ScriptManager_G singleton (game_data).",
    "gData": "HandleManager_Z singleton (level/GetPtr this).",
    "renderer": "Renderer object.",
    "split_mgr": "Split-screen manager object.",
    "fade_mgr": "Fade manager object.",
}

WRAPPER_PARAM_TYPES = {
    "f": "string",
    "format": "string",
    "label": "string",
    "l": "string",
    "hint": "string",
    "s": "string",
    "text": "string",
    "id": "string",
    "name": "string",
    "c": "number|table",
    "col": "number|table",
    "idx": "number",
    "flags": "number",
}

# Docs for the Lua-side wrappers installed by the R"LUA(...)" block.
WRAPPER_DOCS = {
    "text": "Draw text. f is a string.format format string (raw if no args).",
    "text_colored": "Draw colored text. c is a {r,g,b,a} table or color args.",
    "text_disabled": "Draw disabled (greyed) text.",
    "text_wrapped": "Draw wrapped text.",
    "bullet_text": "Draw a bullet followed by text.",
    "label_text": "Draw a label followed by text, aligned like value+label widgets.",
    "separator_text": "Draw a separator with centered text.",
    "push_style_color": "Push a style color. idx is a ui.col.* constant; color is {r,g,b,a} or numbers.",
    "color_edit4": "Color picker. col is {r,g,b,a}; returns (color_table, changed).",
}

# Table-level docs emitted above each `path = {}` / literal assignment.
TABLE_DOCS = {
    "wmtk": "wmtk toolkit Lua API.",
    "wmtk.mem": "Raw memory read/write primitives.",
    "wmtk.input": "Action input hook: block/override raw action values per input slot.",
    "asm": "x86 asm encoders: jmp/jz/call/lea/mov forms encode bytes, hex formats, code_cave finds space. asm.build (wmtk-coop mods/asm.lua) adds a label-resolving builder.",
    "wmtk.g": "Current global object pointers (call to get the address).",
    "wmtk.fns": "Named function constants, nested by class with free functions under g.",
    "wmtk.vars": "Named variable constants: globals under g, locals under l.",
    "wmtk.mods": "Loaded mod exports keyed by mod name (console access; per-mod exports tables).",
    "wmtk.log": "Logging to the wmtk log (spdlog backend).",
    "wmtk.ui": "Dear ImGui bindings — call inside a mod on_imgui hook.",
    "wmtk.ui.io": "ImGui IO state (delta time, mouse, capture flags).",
    "wmtk.ui.key": "ImGuiKey constants for ui.is_key_*/ui.io.",
    "wmtk.ui.col": "ImGuiCol_* style color constants for push_style_color.",
    "wmtk.ui.style_var": "ImGuiStyleVar_* constants for push_style_var.",
    "wmtk.ui.window_flags": "ImGuiWindowFlags_* for ui.begin/ui.begin_child.",
    "wmtk.ui.child_flags": "ImGuiChildFlags_* for ui.begin_child.",
    "wmtk.ui.input_text_flags": "ImGuiInputTextFlags_* for ui.input_text*.",
    "wmtk.ui.cond": "ImGuiCond_* for SetNextWindow* conditions.",
    "wmtk.ui.dir": "ImGuiDir_* for ui.arrow_button.",
    "wmtk.ui.tree_node_flags": "ImGuiTreeNodeFlags_* for ui.tree_node/collapsing_header.",
    "wmtk.log.level": "spdlog level constants for wmtk.log.log().",
}

LUA_KEYWORDS = {
    "and",
    "break",
    "do",
    "else",
    "elseif",
    "end",
    "false",
    "for",
    "function",
    "goto",
    "if",
    "in",
    "local",
    "nil",
    "not",
    "or",
    "repeat",
    "return",
    "then",
    "true",
    "until",
    "while",
}


def sanitize(name):
    return name + "_" if name in LUA_KEYWORDS else name


NAMED_ADDR_H = ROOT / "src" / "core" / "addr.h"
NAMED_ADDRESS_ALIAS = "WmtkNamedAddress"

# Functions/params taking either an address or a named-address string.
ADDRESS_NAME_PARAMS = {
    "wmtk.call": ("target",),
    "wmtk.call_thiscall": ("target",),
    "wmtk.call_cdecl": ("target",),
    "wmtk.addr": ("name",),
    "wmtk.ptr": ("name",),
    "mixin.inject": ("target",),
    "mixin.inject_c": ("target",),
    "mixin.guard": ("target",),
    "mixin.bytes": ("addr",),
    "mixin.resolve": ("name",),
}

PARAM_TYPE_OVERRIDES = {
    ("wmtk.field_ptr", "ptr"): "number|table",
    ("wmtk.field_ptr", "field"): "WmtkStructField|WmtkVar|table|string|number",
    ("wmtk.field_ptr", "field_name"): "string",
    ("wmtk.field_get", "ptr"): "number|table",
    ("wmtk.field_get", "field"): "WmtkStructField|WmtkVar|table|string|number",
    ("wmtk.field_get", "field_name"): "string",
    ("mixin.inject", "spec"): "WmtkInjectSpec",
    ("mixin.inject", "fn"): "fun(ctx: WmtkMixinCtx)",
    ("mixin.inject_c", "spec"): "WmtkInjectSpec",
    ("mixin.guard", "spec"): "WmtkInjectSpec",
    ("mixin.guard", "guard"): "table<string, WmtkGuardCheck>",
    ("mixin.guard", "fn"): "fun(ctx: WmtkMixinCtx)?",
}

CALL_FUNCS = ("wmtk.call", "wmtk.call_thiscall", "wmtk.call_cdecl")
CALL_ARG_TYPE = "WmtkCallArg"
CALL_MAX_ARGS = 4


def load_named_entries():
    """Entries in we::kNamedAddresses as (va, type, canonical, aliases)."""
    try:
        text = NAMED_ADDR_H.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return []
    try:
        pool_start = text.index("kNamedAddressNamePool[] = {")
        pool_end = text.index("};", pool_start)
        table_start = text.index("kNamedAddresses[] = {")
        table_end = text.index("};", table_start)
    except ValueError:
        return []
    pool = []
    for m in re.finditer(r'"((?:[^"\\]|\\.)*)"', text[pool_start:pool_end]):
        pool.append(re.sub(r"\\(.)", r"\1", m.group(1)))
    entries = []
    entry_re = re.compile(
        r'\{\s*"((?:[^"\\]|\\.)*)"\s*,\s*0x([0-9a-fA-F]+)\s*,\s*'
        r"(?:(?:nullptr|&kNamedAddressNamePool\[(\d+)\])\s*,\s*(\d+)\s*,\s*)?"
        r"NamedAddressType::(\w+)\s*\}"
    )
    for m in entry_re.finditer(text[table_start:table_end]):
        name = re.sub(r"\\(.)", r"\1", m.group(1))
        va = int(m.group(2), 16)
        aliases = []
        if m.group(3) is not None:
            start = int(m.group(3))
            count = int(m.group(4))
            aliases = pool[start : min(start + count, len(pool))]
        entries.append((va, m.group(5), name, aliases))
    return entries


def split_function_name(name):
    """Split at the last top-level `::`, keeping template/nested-class `::`."""
    depth = 0
    sep = -1
    i = 0
    while i < len(name):
        c = name[i]
        if c == "<":
            depth += 1
        elif c == ">":
            depth = max(0, depth - 1)
        elif depth == 0 and name.startswith("::", i):
            sep = i
            i += 2
            continue
        i += 1
    if sep < 0:
        return None, name
    return name[:sep], name[sep + 2 :]


def named_alias_type(name):
    """LuaLS type name for a function group: :: becomes . and odd chars -> _."""
    base = name.replace("::", ".")
    base = re.sub(r"[^A-Za-z0-9_.]", "_", base)
    if not base or not (base[0].isalpha() or base[0] == "_"):
        base = "_" + base
    return base


def build_named_tables(entries):
    fns = {}
    vars_g = {}
    vars_l = {}
    alias_types = []
    used_alias_types = {}
    for va, typ, canonical, aliases in entries:
        names = [canonical] + aliases
        if typ == "Function":
            alias_type = None
            if aliases:
                base = named_alias_type(canonical)
                alias_type = base
                if (
                    alias_type in used_alias_types
                    and used_alias_types[alias_type] != va
                ):
                    alias_type = f"{base}_{va:x}"
                    n = 2
                    while (
                        alias_type in used_alias_types
                        and used_alias_types[alias_type] != va
                    ):
                        alias_type = f"{base}_{va:x}_{n}"
                        n += 1
                used_alias_types[alias_type] = va
                alias_types.append((alias_type, names))
            for name in names:
                cls, member = split_function_name(name)
                key = cls if cls is not None else "g"
                fns.setdefault(key, {})[member] = (name, alias_type)
        elif typ == "Global":
            for name in names:
                vars_g[name] = (va, "global")
        elif typ == "Local":
            for name in names:
                vars_l[name] = (va, "local")
    return fns, vars_g, vars_l, alias_types


def lua_string(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def lua_key(s):
    if re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", s) and s not in LUA_KEYWORDS:
        return s
    return f"[{lua_string(s)}]"


def apply_address_name_alias(funcs):
    """Use named-address alias and named table types for API parameters."""
    out = []
    for path, params, rets, doc in funcs:
        targets = ADDRESS_NAME_PARAMS.get(path, ())
        new_params = []
        for n, t, o in params:
            override = PARAM_TYPE_OVERRIDES.get((path, n))
            if override:
                t = override
            elif n in targets and "string" in t.split("|"):
                parts = [p for p in t.split("|") if p != "string"]
                parts.append(NAMED_ADDRESS_ALIAS)
                t = "|".join(parts)
            new_params.append((n, t, o))
        out.append((path, new_params, rets, doc))
    return out


def call_signature_params():
    """Compact one-line param summary for the console tooltip."""
    ps = [
        ("target", f"number|{NAMED_ADDRESS_ALIAS}", False),
        ("opts", "WmtkCallOpts?", True),
    ]
    ps += [(f"a{i + 1}", f"{CALL_ARG_TYPE}?", True) for i in range(CALL_MAX_ARGS)]
    return ps


def emit_api(path_funcs, consts, out):
    # group functions by table path
    tables = {}  # path -> {"funcs": [...], "consts": [...]}

    def ensure(path):
        parts = path.split(".")
        for i in range(1, len(parts) + 1):
            p = ".".join(parts[:i])
            tables.setdefault(p, {"funcs": [], "consts": [], "sub": set()})
            if i > 1:
                tables[".".join(parts[: i - 1])]["sub"].add(parts[i - 1])

    for fpath, params, rets, doc in path_funcs:
        parent, _, name = fpath.rpartition(".")
        ensure(parent)
        tables[parent]["funcs"].append((name, params, rets, doc))

    for cpath, rhs in consts:
        parent, _, key = cpath.rpartition(".")
        ensure(parent)
        tables[parent]["consts"].append((key, rhs))

    # console-facing mod exports registry
    ensure("wmtk.mods")
    # mod return / metadata contract classes (mods live outside core)
    mod_classes = """---@class WmtkModHooks
---@field on_init? fun()
---@field on_frame? fun(dt: number)
---@field on_imgui? fun()
---@field on_command? fun(cmd: string)
---@field on_action? fun(slot: number, action: number, held: boolean, value: number)

---@class WmtkModInternal
---@field hooks? WmtkModHooks

---@class WmtkMod
---@field _wmtk? WmtkModInternal

---@class WmtkModMeta
---@field deps? string[]
---@field init? string
---@field dlls? string[]
"""

    lines = []
    a = lines.append
    a("---@meta")
    a("-- wmtk.d.lua — GENERATED by tools/gen_wmtk_d.py; do not edit.")
    a("-- EmmyLua annotations for the wmtk Lua API (wmtk.* bindings + wmtk.ui).")
    a("-- Regenerate: python3 tools/gen_wmtk_d.py")
    a("--")
    a("-- Place this file where lua-language-server indexes it")
    a("-- (e.g. workspace.library in .luarc.json, or a lua/ source dir).")
    a("")
    for line in mod_classes.splitlines():
        a(line)
    a("")
    for line in API_CLASSES.splitlines():
        a(line)
    a("")

    emitted_tables = set()

    def emit_table(path):
        if path in emitted_tables:
            return
        emitted_tables.add(path)
        info = tables.get(path, {"funcs": [], "consts": [], "sub": set()})
        # emit children first? parents must exist before field access.
        # emit this table's own decl
        if path in TABLE_DOCS:
            a(f"--- {TABLE_DOCS[path]}")
        if path == "wmtk":
            a("---@class wmtk")
            a("wmtk = {}")
        else:
            parent, _, leaf = path.rpartition(".")
            if parent:
                emit_table(parent)
            if not info["consts"]:
                a(f"{path} = {{}}")
        # constants -> literal fields (real enum values where parsed)
        if info["consts"]:
            if path in TABLE_DOCS:
                a(f"--- {TABLE_DOCS[path]}")
            if path == "mixin.cmp":
                a("---@enum WmtkGuardCmp")
            a(f"{path} = {{")
            for key, rhs in sorted(info["consts"]):
                k = f'["{key}"]' if key in LUA_KEYWORDS else key
                v = enum_values().get(rhs)
                if v is None and rhs.startswith("Inject::Guard"):
                    v = {"GuardGt": 0, "GuardGe": 1, "GuardEq": 2,
                         "GuardLt": 3, "GuardLe": 4, "GuardNe": 5}.get(
                        rhs.rsplit("::", 1)[1], 0)
                if v is None and rhs.startswith("spdlog::level::"):
                    v = {"trace": 0, "debug": 1, "info": 2, "warn": 3,
                         "err": 4, "critical": 5, "off": 6}.get(
                        rhs.rsplit("::", 1)[1], 0)
                if v is None:
                    lit = "0"
                elif rhs in _ENUM_BITSHIFT and v >= 0:
                    lit = f"0b{v:b}"  # bitshift-defined flags read as binary
                else:
                    lit = str(v)
                a(f"    {k} = {lit}, -- {rhs}")
            a("}")
        for name, params, rets, doc in sorted(info["funcs"]):
            lua_path = f"{path}.{name}"
            if lua_path in CALL_FUNCS:
                if doc:
                    for dl in doc.split("\n"):
                        a(f"--- {dl}")
                rtype = rets[0] if len(rets) == 1 else (
                    "(" + ", ".join(rets) + ")" if rets else "any"
                )
                a(f"---@param target number|{NAMED_ADDRESS_ALIAS}")
                a("---@param opts? WmtkCallOpts")
                for i in range(1, CALL_MAX_ARGS + 1):
                    a(f"---@param a{i}? {CALL_ARG_TYPE}")
                a(f"---@return {rtype}")
                arglist = ", ".join(
                    ["target", "opts"]
                    + [f"a{i}" for i in range(1, CALL_MAX_ARGS + 1)]
                )
                a(f"function {lua_path}({arglist}) end")
                a("")
                continue
            sparams = [(sanitize(p[0]), p[1]) for p in params]
            if doc:
                for dl in doc.split("\n"):
                    a(f"--- {dl}")
            for pname, ptype in sparams:
                a(f"---@param {pname} {ptype}")
            for r in rets:
                a(f"---@return {r}")
            arglist = ", ".join(p[0] for p in sparams)
            a(f"function {lua_path}({arglist}) end")
            a("")
        for sub in sorted(info["sub"]):
            emit_table(f"{path}.{sub}")

    emit_table("wmtk")
    # top-level tables outside wmtk (e.g. asm from patch_asm.cpp)
    for root in sorted(tables):
        if "." not in root and root != "wmtk":
            emit_table(root)

    write_if_changed(Path(out), "\n".join(lines) + "\n")
    print(f"wrote {out} ({len(lines)} lines)")


def emit_fns(fns_tables, named_alias_types, out):
    lines = []
    a = lines.append
    a("---@meta")
    a("-- fns.d.lua — GENERATED by tools/gen_wmtk_d.py; do not edit.")
    a("-- EmmyLua annotations for wmtk.fns (named function constants).")
    a("-- Regenerate: python3 tools/gen_wmtk_d.py")
    a("")
    for alias_type, names in sorted(named_alias_types):
        a(f"---@alias {alias_type}")
        for name in names:
            esc = name.replace("\\", "\\\\").replace('"', '\\"')
            a(f"---| '\"{esc}\"'")
        a("")
    if "wmtk.fns" in TABLE_DOCS:
        a(f"--- {TABLE_DOCS['wmtk.fns']}")
    a("wmtk.fns = {")
    for cls in sorted(fns_tables):
        a(f"    {lua_key(cls)} = {{")
        for member in sorted(fns_tables[cls]):
            name, alias_type = fns_tables[cls][member]
            if alias_type:
                a(f"        ---@type {alias_type}")
            a(f"        {lua_key(member)} = {lua_string(name)},")
        a("    },")
    a("}")
    write_if_changed(Path(out), "\n".join(lines) + "\n")
    print(f"wrote {out} ({len(lines)} lines)")


def emit_vars(vars_g, vars_l, out):
    lines = []
    a = lines.append
    a("---@meta")
    a("-- vars.d.lua — GENERATED by tools/gen_wmtk_d.py; do not edit.")
    a("-- EmmyLua annotations for wmtk.vars (named global/local constants).")
    a("-- Regenerate: python3 tools/gen_wmtk_d.py")
    a("")
    if "wmtk.vars" in TABLE_DOCS:
        a(f"--- {TABLE_DOCS['wmtk.vars']}")
    a("wmtk.vars = {")
    a("    g = {")
    for name in sorted(vars_g):
        va, typ = vars_g[name]
        a("        ---@type WmtkVar")
        a(f"        {lua_key(name)} = {{ name = {lua_string(name)}, "
          f"address = 0x{va:x}, type = {lua_string(typ)} }},")
    a("    },")
    a("    l = {")
    for name in sorted(vars_l):
        va, typ = vars_l[name]
        a("        ---@type WmtkVar")
        a(f"        {lua_key(name)} = {{ name = {lua_string(name)}, "
          f"address = 0x{va:x}, type = {lua_string(typ)} }},")
    a("    },")
    a("}")
    write_if_changed(Path(out), "\n".join(lines) + "\n")
    print(f"wrote {out} ({len(lines)} lines)")


def parse_lua_mods():
    """Global functions defined by mods/*.lua.

    Same tuple shape as C++ bindings: (path, [(name, type, optional)],
    rets, doc). Lua-defined params carry no type info -> "any".
    """
    funcs = []
    mods_dir = ROOT / "mods"
    if not mods_dir.is_dir():
        return funcs
    for f in sorted(mods_dir.glob("*.lua")):
        text = f.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(
            r"(?m)^function\s+([A-Za-z_][\w.]*)\s*\(([^)]*)\)", text
        ):
            path = m.group(1)
            if path.startswith("wmtk.hooks."):
                continue
            ps = [
                (p.strip(), "any", False)
                for p in m.group(2).split(",")
                if p.strip()
            ]
            funcs.append((path, ps, [], ""))
    seen, out = set(), []
    for fn in funcs:
        if fn[0] not in seen:
            seen.add(fn[0])
            out.append(fn)
    return out


def format_signature(path, params, rets):
    parts = ["..." if n == "..." and t == "any" else f"{n}: {t}" for n, t, _ in params]
    sig = f"{path}({', '.join(parts)})"
    if len(rets) == 1:
        sig += f" -> {rets[0]}"
    elif len(rets) > 1:
        sig += " -> (" + ", ".join(rets) + ")"
    return sig


def cpp_str(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


def signature_entry_lines(name, sig):
    # Exploded entry form (clang-format stable; see gen_tsc_commands.py)
    lines = ["    {", f"        {cpp_str(name)},"]
    words = cpp_str(sig)[1:-1].split(" ")
    pieces = [w + " " for w in words[:-1]] + [words[-1]] if words else [""]
    cur = ""
    for piece in pieces:
        if cur and 8 + 1 + len(cur) + len(piece) + 1 > 80:
            lines.append(f'        "{cur}"')
            cur = piece
        else:
            cur += piece
    lines.append(f'        "{cur}",')
    lines.append("    },")
    return lines


def emit_signatures_header(all_funcs, out_path):
    """src/api/lua/lua_signatures.h: {name, signature} table for the Lua console
    input tooltip (deduped by path, first wins)."""
    lines = [
        "#pragma once",
        "",
        "// Lua-visible function signatures for the console input tooltip",
        "// Generated by tools/gen_wmtk_d.py (binding sources + mods/*.lua)",
        "// Do not edit this file directly",
        "namespace wmtk_sig {",
        "",
        "struct LuaSignature {",
        "  const char *name;",
        "  const char *signature;",
        "};",
        "",
        "inline constexpr LuaSignature kLuaSignatures[] = {",
    ]
    seen = set()
    for path, params, rets, _doc in all_funcs:
        if path in seen:
            continue
        seen.add(path)
        sig_params = call_signature_params() if path in CALL_FUNCS else params
        lines += signature_entry_lines(
            path, format_signature(path, sig_params, rets)
        )
    lines += ["};", "", "} // namespace wmtk_sig", ""]
    write_if_changed(out_path, "\n".join(lines))


def main():
    out = DEFAULT_OUT
    args = sys.argv[1:]
    if "-o" in args:
        i = args.index("-o")
        out = Path(args[i + 1])
        del args[i : i + 2]
    all_funcs, all_consts = [], []
    for f in CPP_FILES:
        funcs, consts = parse_file(f)
        print(f"{f.name}: {len(funcs)} functions, {len(consts)} constants")
        all_funcs += funcs
        all_consts += consts

    # wmtk.log is registered in log_api.cpp via nested lua.create_table_with +
    # C function pointers — a shape the parser doesn't cover. Declared
    # manually here (signatures from lua_log_impl/lua_log_any).
    log_doc = "Write a message to the wmtk log (string.format args)."
    fmt_params = [("format", "string", False), ("...", "any", False)]
    for n in ("trace", "debug", "info", "warn", "error", "critical"):
        all_funcs.append((f"wmtk.log.{n}", list(fmt_params), [], log_doc))
    all_funcs.append(
        (
            "wmtk.log.log",
            [("level", "number", False)] + list(fmt_params),
            [],
            "Write a message at the given level (see wmtk.log.level).",
        )
    )
    for n in ("trace", "debug", "info", "warn", "err", "critical", "off"):
        all_consts.append((f"wmtk.log.level.{n}", f"spdlog::level::{n}"))

    # wmtk.wait is defined by a safe_script Lua block in bind.cpp — the
    # parser can't see it, so declare it manually.
    all_funcs.append(
        (
            "wmtk.thread.wait",
            [("sec", "number", False)],
            [],
            "Wait `sec` seconds. Inside a wmtk.defer coroutine this "
            "yields (non-blocking, resumes next due frame); on the "
            "main thread it really sleeps.",
        )
    )

    all_funcs = apply_address_name_alias(all_funcs)
    named_entries = load_named_entries()
    fns_tables, vars_g, vars_l, named_alias_types = build_named_tables(
        named_entries
    )
    out = Path(out)
    emit_api(all_funcs, all_consts, out)
    emit_fns(fns_tables, named_alias_types, out.with_name("fns.d.lua"))
    emit_vars(vars_g, vars_l, out.with_name("vars.d.lua"))

    lua_funcs = parse_lua_mods()
    emit_signatures_header(all_funcs + lua_funcs, ROOT / "src" / "api" / "lua" / "lua_signatures.h")
    print(f"lua_signatures.h: {len(all_funcs) + len(lua_funcs)} signatures")


if __name__ == "__main__":
    main()
