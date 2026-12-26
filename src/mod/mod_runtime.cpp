// mod_runtime.cpp - mod discovery, per-mod sandbox, conf/data/mod require API
//
// Layout:
//   mods/<name>.lua               flat single-file mod
//   mods/<name>/_META.lua         folder metadata (returns table)
//   mods/<name>/init.lua          default entry (override via _META.init)
//
// Entry returns { _wmtk = { hooks = { ... } }, <exports...> }.
// Top-level keys minus _wmtk become wmtk.mods[name] / require_mod result.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <shellapi.h>

#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "api/common/action_api.h"
#include "api/lua/lua_state.h"
#include "api/native/mod_native.h"
#include "core/addr.h"
#include "core/core.h"
#include "mod/mod_hooks.h"
#include "mod/mod_runtime.h"
#include "trace/trace.h"

using std::string;
using std::vector;
using std::wstring;

std::vector<ModHookFns> g_mod_hooks;

namespace mod_runtime {
namespace {

constexpr uint32_t kPreferredBase = 0x400000;
bool g_scripts_loaded = false;
bool g_no_sandbox = false;

bool sandbox_disabled() { return g_no_sandbox; }

bool has_cli_flag(const vector<string> &args, const char *flag) {
  for (const auto &a : args)
    if (a == flag)
      return true;
  return false;
}

// --- path helpers

wstring utf8_to_wide(const string &s) {
  if (s.empty())
    return {};
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                              nullptr, 0);
  if (n <= 0)
    return {};
  wstring out(static_cast<size_t>(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                      out.data(), n);
  return out;
}

string wide_to_utf8(const wstring &w) {
  if (w.empty())
    return {};
  int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                              nullptr, 0, nullptr, nullptr);
  if (n <= 0)
    return {};
  string out(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()),
                      out.data(), n, nullptr, nullptr);
  return out;
}

wstring lowercase(wstring s) {
  for (auto &c : s)
    c = static_cast<wchar_t>(towlower(c));
  return s;
}

wstring strip_trailing_slash(wstring s) {
  while (s.size() > 3 && (s.back() == L'\\' || s.back() == L'/'))
    s.pop_back();
  return s;
}

wstring normalize_abs(const wstring &path, const wstring &base) {
  wstring combined = path;
  if (!(path.size() >= 2 && path[1] == L':') &&
      !(path.size() >= 1 && (path[0] == L'\\' || path[0] == L'/'))) {
    if (!base.empty())
      combined = strip_trailing_slash(base) + L"\\" + path;
  }
  wchar_t buf[MAX_PATH * 4] = {};
  DWORD n = GetFullPathNameW(combined.c_str(),
                             static_cast<DWORD>(std::size(buf)), buf, nullptr);
  if (n == 0 || n >= std::size(buf))
    return {};
  return strip_trailing_slash(wstring(buf, n));
}

bool is_abs_input(const wstring &p) {
  return (p.size() >= 2 && p[1] == L':') ||
         (!p.empty() && (p[0] == L'\\' || p[0] == L'/'));
}

wstring exe_dir_w() {
  wchar_t buf[MAX_PATH * 4] = {};
  DWORD n =
      GetModuleFileNameW(nullptr, buf, static_cast<DWORD>(std::size(buf)));
  if (n == 0)
    return {};
  wstring p(buf, n);
  const size_t pos = p.find_last_of(L"\\/");
  if (pos == wstring::npos)
    return {};
  return p.substr(0, pos);
}

bool path_within(const wstring &child, const wstring &root) {
  if (child.empty() || root.empty())
    return false;
  wstring c = lowercase(strip_trailing_slash(child));
  wstring r = lowercase(strip_trailing_slash(root));
  if (c == r)
    return true;
  if (r.size() >= 1 && r.back() == L'\\')
    return c.rfind(r, 0) == 0;
  return c.size() > r.size() && c[r.size()] == L'\\' && c.rfind(r, 0) == 0;
}

bool file_exists_w(const wstring &p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool dir_exists_w(const wstring &p) {
  DWORD a = GetFileAttributesW(p.c_str());
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool ensure_dir_w(const wstring &path) {
  if (path.empty())
    return false;
  if (dir_exists_w(path))
    return true;
  wstring cur;
  for (size_t i = 0; i < path.size(); ++i) {
    wchar_t c = path[i];
    cur.push_back(c);
    if ((c == L'\\' || c == L'/') && cur.size() > 3) {
      if (!cur.empty() && cur.back() == L':')
        continue;
      CreateDirectoryW(strip_trailing_slash(cur).c_str(), nullptr);
    }
  }
  CreateDirectoryW(strip_trailing_slash(path).c_str(), nullptr);
  return dir_exists_w(path);
}

bool resolve_inside(const wstring &base, const string &rel_s, wstring &out) {
  if (rel_s.empty())
    return false;
  wstring rel = utf8_to_wide(rel_s);
  if (rel.empty() || is_abs_input(rel))
    return false;
  // reject explicit .. components and drive-like sequences
  size_t start = 0;
  while (start <= rel.size()) {
    size_t end = rel.find_first_of(L"\\/", start);
    if (end == wstring::npos)
      end = rel.size();
    wstring part = rel.substr(start, end - start);
    if (part == L"..")
      return false;
    if (end == rel.size())
      break;
    start = end + 1;
  }
  out = normalize_abs(rel, base);
  if (out.empty() || !path_within(out, base) ||
      lowercase(out) == lowercase(strip_trailing_slash(base)))
    return false;
  return true;
}

// --- shared refs (original Lua globals saved before mod envs shadow them)

struct SharedRefs {
  bool init = false;
  int wmtk = LUA_NOREF;
  int io_open = LUA_NOREF;
  int io_lines = LUA_NOREF;
  int io_input = LUA_NOREF;
  int io_output = LUA_NOREF;
  int os_remove = LUA_NOREF;
  int os_rename = LUA_NOREF;
  int ffi_load = LUA_NOREF;
  int load = LUA_NOREF;
  int loadstring = LUA_NOREF;
  int require = LUA_NOREF;
};
SharedRefs g_refs;

void save_ref(lua_State *L, const char *tbl, const char *field) {
  lua_getglobal(L, tbl);
  if (!lua_istable(L, -1)) {
    lua_pop(L, 1);
    return;
  }
  lua_getfield(L, -1, field);
  lua_remove(L, -2);
  if (lua_isnil(L, -1))
    lua_pop(L, 1);
}

int save_ref_from_top(lua_State *L) { return luaL_ref(L, LUA_REGISTRYINDEX); }

void init_refs(lua_State *L) {
  if (g_refs.init)
    return;
  g_refs.init = true;

  lua_getglobal(L, "wmtk");
  if (lua_istable(L, -1)) {
    lua_pushvalue(L, -1);
    g_refs.wmtk = save_ref_from_top(L);
  }
  lua_pop(L, 1);

  auto ref_field = [&](const char *tbl, const char *field) -> int {
    lua_getglobal(L, tbl);
    if (!lua_istable(L, -1)) {
      lua_pop(L, 1);
      return LUA_NOREF;
    }
    lua_getfield(L, -1, field);
    lua_remove(L, -2);
    if (lua_isnil(L, -1)) {
      lua_pop(L, 1);
      return LUA_NOREF;
    }
    return save_ref_from_top(L);
  };
  g_refs.io_open = ref_field("io", "open");
  g_refs.io_lines = ref_field("io", "lines");
  g_refs.io_input = ref_field("io", "input");
  g_refs.io_output = ref_field("io", "output");
  g_refs.os_remove = ref_field("os", "remove");
  g_refs.os_rename = ref_field("os", "rename");
  g_refs.ffi_load = ref_field("ffi", "load");
  g_refs.load = ref_field("_G", "load");
  g_refs.loadstring = ref_field("_G", "loadstring");
  g_refs.require = ref_field("_G", "require");
}

void push_ref(lua_State *L, int ref) {
  if (ref == LUA_NOREF)
    lua_pushnil(L);
  else
    lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
}

// --- mod runtime state

struct ModRuntime {
  string name;
  bool is_folder = false;
  bool loaded = false;
  bool failed = false;
  wstring mod_dir_w; // folder mod: mods/<name>; flat: mods dir
  wstring entry_w;
  wstring data_w;
  wstring conf_w;
  vector<string> deps;
  vector<string> dlls;

  int env_ref = LUA_NOREF;
  int exports_ref = LUA_NOREF;
  int local_loaded_ref = LUA_NOREF;
};

vector<std::unique_ptr<ModRuntime>> g_runtimes;
std::unordered_map<string, ModRuntime *> g_by_name;

wstring conf_path_for(const string &name) {
  return exe_dir_w() + L"\\.wmtk\\conf\\mods\\" + utf8_to_wide(name) + L".lua";
}
wstring data_dir_for(const string &name) {
  return exe_dir_w() + L"\\.wmtk\\data\\" + utf8_to_wide(name);
}

bool resolve_mod_path(ModRuntime *rt, lua_State *L, int idx, bool write,
                      wstring &out, string &err) {
  if (lua_type(L, idx) != LUA_TSTRING) {
    err = "path must be a string";
    return false;
  }
  string s = lua_tostring(L, idx);
  wstring rel = utf8_to_wide(s);
  if (rel.empty()) {
    err = "empty path";
    return false;
  }
  auto allowed = [&](const wstring &p) -> bool {
    const wstring mods_root =
        rt->is_folder ? normalize_abs(L"..", rt->mod_dir_w) : rt->mod_dir_w;
    if (write) {
      if (rt->is_folder && path_within(p, rt->mod_dir_w))
        return true;
      if (lowercase(p) == lowercase(rt->conf_w))
        return true;
      if (path_within(p, rt->data_w))
        return true;
      return false;
    }
    if (path_within(p, mods_root))
      return true;
    if (lowercase(p) == lowercase(rt->conf_w))
      return true;
    if (path_within(p, rt->data_w))
      return true;
    return false;
  };

  wstring cand = normalize_abs(rel, rt->mod_dir_w);
  if (!cand.empty() && allowed(cand)) {
    out = cand;
    return true;
  }
  if (!is_abs_input(rel)) {
    wstring cand2 = normalize_abs(rel, exe_dir_w());
    if (!cand2.empty() && allowed(cand2)) {
      out = cand2;
      return true;
    }
  }
  err = "path outside allowed mod roots: " + s;
  return false;
}

int raise_path_error(lua_State *L, const string &err) {
  return luaL_error(L, "wmtk sandbox: %s", err.c_str());
}

// --- config table serialize / load

void append_escaped(string &out, const char *s, size_t n) {
  out.push_back('"');
  for (size_t i = 0; i < n; ++i) {
    unsigned char c = static_cast<unsigned char>(s[i]);
    switch (c) {
    case '\\':
      out += "\\\\";
      break;
    case '"':
      out += "\\\"";
      break;
    case '\n':
      out += "\\n";
      break;
    case '\r':
      out += "\\r";
      break;
    case '\t':
      out += "\\t";
      break;
    default:
      if (c < 32 || c == 127) {
        char buf[8];
        std::snprintf(buf, sizeof(buf), "\\%03u", static_cast<unsigned>(c));
        out += buf;
      } else {
        out.push_back(static_cast<char>(c));
      }
    }
  }
  out.push_back('"');
}

int abs_index(lua_State *L, int idx) {
  if (idx > 0 || idx <= LUA_REGISTRYINDEX)
    return idx;
  return lua_gettop(L) + idx + 1;
}

bool serialize_value(lua_State *L, int idx, string &out, int depth,
                     std::set<const void *> &seen, string &err) {
  idx = abs_index(L, idx);
  if (depth > 64) {
    err = "config table nested too deep";
    return false;
  }
  switch (lua_type(L, idx)) {
  case LUA_TNIL:
    out += "nil";
    return true;
  case LUA_TBOOLEAN:
    out += lua_toboolean(L, idx) ? "true" : "false";
    return true;
  case LUA_TNUMBER: {
    double v = lua_tonumber(L, idx);
    if (!std::isfinite(v)) {
      err = "non-finite number in config";
      return false;
    }
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.17g", v);
    out += buf;
    return true;
  }
  case LUA_TSTRING: {
    size_t n = 0;
    const char *s = lua_tolstring(L, idx, &n);
    append_escaped(out, s, n);
    return true;
  }
  case LUA_TTABLE: {
    const void *ptr = lua_topointer(L, idx);
    if (seen.count(ptr)) {
      err = "cyclic config table";
      return false;
    }
    seen.insert(ptr);
    const int base = lua_gettop(L);
    const int saved = lua_gettop(L);
    std::vector<std::pair<string, string>> entries;

    lua_pushvalue(L, idx);
    const int iter = lua_gettop(L);
    lua_pushnil(L);
    while (lua_next(L, iter) != 0) {
      // key at -2, value at -1
      string key_text;
      int kt = lua_type(L, -2);
      if (kt == LUA_TSTRING) {
        size_t n = 0;
        const char *s = lua_tolstring(L, -2, &n);
        key_text = "[";
        append_escaped(key_text, s, n);
        key_text += ']';
      } else if (kt == LUA_TNUMBER) {
        double v = lua_tonumber(L, -2);
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.17g", v);
        key_text = "[";
        key_text += buf;
        key_text += ']';
      } else {
        err = "unsupported config table key type";
        lua_settop(L, saved);
        seen.erase(ptr);
        return false;
      }
      string val_text;
      if (!serialize_value(L, -1, val_text, depth + 1, seen, err)) {
        lua_settop(L, saved);
        seen.erase(ptr);
        return false;
      }
      entries.emplace_back(std::move(key_text), std::move(val_text));
      lua_pop(L, 1); // pop value, key remains for lua_next
    }
    lua_settop(L, base);
    seen.erase(ptr);
    std::sort(entries.begin(), entries.end(),
              [](const auto &a, const auto &b) { return a.first < b.first; });
    out += '{';
    for (const auto &e : entries) {
      out += e.first;
      out += " = ";
      out += e.second;
      out += ", ";
    }
    out += '}';
    return true;
  }
  default:
    err = "unsupported value type in config (only plain data allowed)";
    return false;
  }
}

void push_deep_copy(lua_State *L, int idx, int depth = 0) {
  idx = abs_index(L, idx);
  if (depth > 64) {
    lua_pushnil(L);
    return;
  }
  if (!lua_istable(L, idx)) {
    lua_pushvalue(L, idx);
    return;
  }
  lua_newtable(L);
  const int dst = lua_gettop(L);
  lua_pushvalue(L, idx);
  const int iter = lua_gettop(L);
  lua_pushnil(L);
  while (lua_next(L, iter) != 0) {
    // key -2, value -1
    lua_pushvalue(L, -2);
    push_deep_copy(L, -2, depth + 1);
    lua_rawset(L, dst);
    lua_pop(L, 1); // pop value, key remains
  }
  lua_pop(L, 1); // iterator table
  // dst is now top
}

bool is_array_table(lua_State *L, int idx) {
  idx = abs_index(L, idx);
  if (!lua_istable(L, idx))
    return false;
  const int n = static_cast<int>(lua_objlen(L, idx));
  if (n <= 0)
    return false;
  int count = 0;
  lua_pushvalue(L, idx);
  const int iter = lua_gettop(L);
  lua_pushnil(L);
  while (lua_next(L, iter) != 0) {
    bool ok = false;
    if (lua_type(L, -2) == LUA_TNUMBER) {
      double d = lua_tonumber(L, -2);
      int k = static_cast<int>(d);
      ok = (d == static_cast<double>(k) && k >= 1 && k <= n);
    }
    lua_pop(L, 1);
    if (!ok) {
      lua_pop(L, 2);
      return false;
    }
    ++count;
  }
  lua_pop(L, 1);
  return count == n;
}

void merge_into(lua_State *L, int dst_idx, int src_idx) {
  dst_idx = abs_index(L, dst_idx);
  src_idx = abs_index(L, src_idx);
  lua_pushvalue(L, src_idx);
  const int iter = lua_gettop(L);
  lua_pushnil(L);
  while (lua_next(L, iter) != 0) {
    const int val_idx = lua_gettop(L);
    const int key_idx = val_idx - 1;
    lua_pushvalue(L, key_idx);
    lua_rawget(L, dst_idx);
    const int dst_val_idx = lua_gettop(L);
    if (lua_istable(L, val_idx) && lua_istable(L, dst_val_idx) &&
        !is_array_table(L, val_idx)) {
      merge_into(L, dst_val_idx, val_idx);
      lua_pop(L, 1);
    } else {
      lua_pop(L, 1);
      lua_pushvalue(L, key_idx);
      push_deep_copy(L, val_idx);
      lua_rawset(L, dst_idx);
    }
    lua_pop(L, 1); // pop value, key remains for lua_next
  }
  lua_pop(L, 1); // iterator table
}

// --- per-mod Lua wrappers (raw C API with runtime lightuserdata upvalue)

ModRuntime *upvalue_mod(lua_State *L) {
  return static_cast<ModRuntime *>(lua_touserdata(L, lua_upvalueindex(1)));
}

bool push_env(lua_State *L, ModRuntime *rt) {
  if (rt == nullptr || rt->env_ref == LUA_NOREF)
    return false;
  lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
  return true;
}

// Returns true if local module file exists and loaded ok; leaves result on
// stack. Sets found=false when no local file matches.
bool load_local_module(lua_State *L, ModRuntime *rt, const string &name,
                       bool &found) {
  found = false;
  if (name.empty())
    return false;
  string rel = name;
  std::replace(rel.begin(), rel.end(), '.', '/');
  if (!sandbox_disabled() &&
      (rel.find("..") != string::npos || rel[0] == '/' || rel[0] == '\\'))
    return false;
  if (rel.size() < 4 || rel.compare(rel.size() - 4, 4, ".lua") != 0)
    rel += ".lua";
  wstring path = normalize_abs(utf8_to_wide(rel), rt->mod_dir_w);
  if (path.empty() || !file_exists_w(path) ||
      (!sandbox_disabled() &&
       (!path_within(path, rt->mod_dir_w) ||
        lowercase(path) == lowercase(strip_trailing_slash(rt->mod_dir_w)))))
    return false;
  found = true;

  const int base = lua_gettop(L);
  push_ref(L, rt->local_loaded_ref);
  lua_getfield(L, -1, name.c_str());
  if (!lua_isnil(L, -1)) {
    // cached result (may be boolean true for nil-returning modules)
    lua_remove(L, -2);
    return true;
  }
  lua_pop(L, 2);

  const string path_u8 = wide_to_utf8(path);
  if (luaL_loadfile(L, path_u8.c_str()) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    string msg = err != nullptr ? err : "load failed";
    lua_pop(L, 1);
    luaL_error(L, "require local '%s': %s", name.c_str(), msg.c_str());
    return true;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
  lua_setfenv(L, -2);
  if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    string msg = err != nullptr ? err : "runtime error";
    lua_pop(L, 1);
    luaL_error(L, "require local '%s': %s", name.c_str(), msg.c_str());
    return true;
  }
  if (lua_isnil(L, -1)) {
    lua_pop(L, 1);
    lua_pushboolean(L, 1);
  }
  // cache result
  push_ref(L, rt->local_loaded_ref);
  lua_pushstring(L, name.c_str());
  lua_pushvalue(L, -3);
  lua_rawset(L, -3);
  lua_pop(L, 1);
  // result remains on top
  if (lua_gettop(L) != base + 1)
    lua_settop(L, base + 1);
  return true;
}

int push_mod_exports(lua_State *L, ModRuntime *rt, const string &name) {
  auto it = g_by_name.find(name);
  if (it == g_by_name.end())
    return luaL_error(L, "mod '%s' is not installed", name.c_str());
  bool declared = sandbox_disabled();
  for (const auto &d : rt->deps)
    if (d == name) {
      declared = true;
      break;
    }
  if (!declared)
    return luaL_error(L,
                      "mod '%s' requires mod '%s' without declaring it in "
                      "_META.deps",
                      rt->name.c_str(), name.c_str());
  ModRuntime *dep = it->second;
  if (dep->failed || !dep->loaded)
    return luaL_error(L, "mod '%s' failed to load", name.c_str());
  if (dep->exports_ref == LUA_NOREF) {
    lua_pushnil(L);
    return 1;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, dep->exports_ref);
  return 1;
}

int l_require_local(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  const char *name = luaL_checkstring(L, 1);
  bool found = false;
  load_local_module(L, rt, name, found);
  if (!found)
    return luaL_error(L, "local module '%s' not found", name);
  return 1;
}

int l_require_mod(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  const char *name = luaL_checkstring(L, 1);
  return push_mod_exports(L, rt, name);
}

int l_require(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  const char *name = luaL_checkstring(L, 1);
  bool found = false;
  load_local_module(L, rt, name, found);
  if (found)
    return 1;
  if (g_by_name.find(name) != g_by_name.end())
    return push_mod_exports(L, rt, name);
  if (sandbox_disabled()) {
    int real_require = g_refs.require;
    if (real_require != LUA_NOREF) {
      const int base = lua_gettop(L);
      push_ref(L, real_require);
      lua_pushvalue(L, 1);
      if (lua_pcall(L, 1, LUA_MULTRET, 0) != LUA_OK)
        return lua_error(L);
      return lua_gettop(L) - base;
    }
  }
  return push_mod_exports(L, rt, name);
}

int l_write_conf(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (lua_gettop(L) < 1 || !lua_istable(L, 1)) {
    lua_pushnil(L);
    lua_pushliteral(L, "write_conf expects a table");
    return 2;
  }
  string text = "return ";
  string err;
  std::set<const void *> seen;
  if (!serialize_value(L, 1, text, 0, seen, err)) {
    SPDLOG_WARN("wmtk.write_conf[{}]: {}", rt->name, err);
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
  }
  text += '\n';
  ensure_dir_w(rt->conf_w.substr(0, rt->conf_w.find_last_of(L"\\/")));
  const wstring tmp = rt->conf_w + L".tmp";
  FILE *f = _wfopen(tmp.c_str(), L"wb");
  if (f == nullptr) {
    SPDLOG_WARN("wmtk.write_conf[{}]: cannot write conf", rt->name);
    lua_pushnil(L);
    lua_pushliteral(L, "cannot open conf file for writing");
    return 2;
  }
  bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
  std::fclose(f);
  if (!ok || !MoveFileExW(tmp.c_str(), rt->conf_w.c_str(),
                          MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    DeleteFileW(tmp.c_str());
    SPDLOG_WARN("wmtk.write_conf[{}]: write failed", rt->name);
    lua_pushnil(L);
    lua_pushliteral(L, "conf write failed");
    return 2;
  }
  const string path = wide_to_utf8(rt->conf_w);
  lua_pushlstring(L, path.data(), path.size());
  return 1;
}

int l_load_conf(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  const int base = lua_gettop(L);
  bool has_defaults = base >= 1 && lua_istable(L, 1);
  if (base >= 1 && !lua_isnil(L, 1) && !lua_istable(L, 1))
    SPDLOG_WARN("wmtk.load_conf[{}]: defaults must be a table; ignoring",
                rt->name);
  if (has_defaults)
    push_deep_copy(L, 1);
  else
    lua_newtable(L);
  const int result_idx = lua_gettop(L);

  if (file_exists_w(rt->conf_w)) {
    const string path = wide_to_utf8(rt->conf_w);
    if (luaL_loadfile(L, path.c_str()) != LUA_OK) {
      const char *err = lua_tostring(L, -1);
      SPDLOG_WARN("wmtk.load_conf[{}]: parse failed ({})", rt->name,
                  err != nullptr ? err : "?");
      lua_pop(L, 1);
    } else {
      lua_newtable(L);
      lua_setfenv(L, -2);
      if (lua_pcall(L, 0, 1, 0) != LUA_OK) {
        const char *err = lua_tostring(L, -1);
        SPDLOG_WARN("wmtk.load_conf[{}]: load failed ({})", rt->name,
                    err != nullptr ? err : "?");
        lua_pop(L, 1);
      } else if (lua_istable(L, -1)) {
        merge_into(L, result_idx, lua_gettop(L));
        lua_pop(L, 1);
      } else {
        SPDLOG_WARN("wmtk.load_conf[{}]: conf must return a table", rt->name);
        lua_pop(L, 1);
      }
    }
  }
  // move result to top? It is already top after balanced pops above.
  return 1;
}

int l_data_dir(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (!ensure_dir_w(rt->data_w)) {
    SPDLOG_WARN("wmtk.data_dir[{}]: failed to create {}", rt->name,
                wide_to_utf8(rt->data_w));
    lua_pushnil(L);
    lua_pushliteral(L, "cannot create data dir");
    return 2;
  }
  string p = wide_to_utf8(rt->data_w);
  lua_pushlstring(L, p.data(), p.size());
  return 1;
}

// --- io/os/ffi wrappers

bool path_from_arg(lua_State *L, int idx, bool write, wstring &out) {
  ModRuntime *rt = upvalue_mod(L);
  string err;
  if (!resolve_mod_path(rt, L, idx, write, out, err))
    return false;
  return true;
}

int l_io_open(lua_State *L) {
  bool write = false;
  if (lua_gettop(L) >= 2 && lua_type(L, 2) == LUA_TSTRING) {
    string mode = lua_tostring(L, 2);
    write = mode.find_first_of("wa+") != string::npos;
  }
  wstring out;
  if (!path_from_arg(L, 1, write, out)) {
    string err = "path outside allowed mod roots";
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
  }
  string p = wide_to_utf8(out);
  const int base = lua_gettop(L);
  push_ref(L, g_refs.io_open);
  lua_pushlstring(L, p.data(), p.size());
  if (base >= 2)
    lua_pushvalue(L, 2);
  else
    lua_pushliteral(L, "r");
  if (lua_pcall(L, 2, 2, 0) != LUA_OK)
    return lua_error(L);
  return 2;
}

int l_io_lines(lua_State *L) {
  const int base = lua_gettop(L);
  push_ref(L, g_refs.io_lines);
  for (int i = 1; i <= base; ++i) {
    if (i == 1 && lua_type(L, 1) == LUA_TSTRING) {
      wstring out;
      if (!path_from_arg(L, 1, false, out))
        return raise_path_error(L, "path outside allowed mod roots");
      string p = wide_to_utf8(out);
      lua_pushlstring(L, p.data(), p.size());
    } else {
      lua_pushvalue(L, i);
    }
  }
  if (lua_pcall(L, base, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_io_input_output(lua_State *L, bool output) {
  const int base = lua_gettop(L);
  push_ref(L, output ? g_refs.io_output : g_refs.io_input);
  for (int i = 1; i <= base; ++i) {
    if (i == 1 && lua_type(L, 1) == LUA_TSTRING) {
      wstring out;
      if (!path_from_arg(L, 1, output, out))
        return raise_path_error(L, "path outside allowed mod roots");
      string p = wide_to_utf8(out);
      lua_pushlstring(L, p.data(), p.size());
    } else {
      lua_pushvalue(L, i);
    }
  }
  if (lua_pcall(L, base, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_io_input(lua_State *L) { return l_io_input_output(L, false); }
int l_io_output(lua_State *L) { return l_io_input_output(L, true); }

int l_os_remove(lua_State *L) {
  wstring out;
  if (!path_from_arg(L, 1, true, out))
    return raise_path_error(L, "path outside allowed mod roots");
  string p = wide_to_utf8(out);
  const int base = lua_gettop(L);
  push_ref(L, g_refs.os_remove);
  lua_pushlstring(L, p.data(), p.size());
  if (lua_pcall(L, 1, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_os_rename(lua_State *L) {
  wstring a, b;
  if (!path_from_arg(L, 1, true, a) || !path_from_arg(L, 2, true, b))
    return raise_path_error(L, "path outside allowed mod roots");
  string pa = wide_to_utf8(a), pb = wide_to_utf8(b);
  const int base = lua_gettop(L);
  push_ref(L, g_refs.os_rename);
  lua_pushlstring(L, pa.data(), pa.size());
  lua_pushlstring(L, pb.data(), pb.size());
  if (lua_pcall(L, 2, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_ffi_load(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (lua_type(L, 1) != LUA_TSTRING)
    return luaL_error(L, "ffi.load expects a library name");
  string name = lua_tostring(L, 1);
  wstring rel = utf8_to_wide(name);
  if (rel.empty() || is_abs_input(rel))
    return luaL_error(L, "ffi.load: only local mod DLLs allowed");
  wstring path = normalize_abs(rel, rt->mod_dir_w);
  if (path.empty() || !path_within(path, rt->mod_dir_w) ||
      lowercase(path) == lowercase(strip_trailing_slash(rt->mod_dir_w)))
    return luaL_error(L, "ffi.load: path outside mod folder");
  if (!file_exists_w(path) && path.find(L'.') == wstring::npos) {
    wstring with_ext = path + L".dll";
    if (file_exists_w(with_ext))
      path = with_ext;
  }
  string p = wide_to_utf8(path);
  const int base = lua_gettop(L);
  push_ref(L, g_refs.ffi_load);
  lua_pushlstring(L, p.data(), p.size());
  for (int i = 2; i <= base; ++i)
    lua_pushvalue(L, i);
  if (lua_pcall(L, base, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_ffi_c_index(lua_State *L) {
  return luaL_error(L, "wmtk sandbox: ffi.C disabled; load a local DLL with "
                       "ffi.load");
}

// --- loadfile / dofile / load / loadstring

bool load_chunk_checked(lua_State *L, ModRuntime *rt, const string &path_u8,
                        string &err) {
  if (luaL_loadfile(L, path_u8.c_str()) != LUA_OK) {
    const char *e = lua_tostring(L, -1);
    err = e != nullptr ? e : "load failed";
    lua_pop(L, 1);
    return false;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
  lua_setfenv(L, -2);
  return true;
}

int l_loadfile(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (lua_type(L, 1) != LUA_TSTRING) {
    lua_pushnil(L);
    lua_pushliteral(L, "loadfile expects a path");
    return 2;
  }
  string p;
  if (sandbox_disabled()) {
    p = lua_tostring(L, 1);
  } else {
    wstring out;
    string err;
    if (!resolve_mod_path(rt, L, 1, false, out, err)) {
      lua_pushnil(L);
      lua_pushstring(L, err.c_str());
      return 2;
    }
    p = wide_to_utf8(out);
  }
  string err;
  if (!load_chunk_checked(L, rt, p, err)) {
    lua_pushnil(L);
    lua_pushstring(L, err.c_str());
    return 2;
  }
  return 1;
}

int l_dofile(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  string p;
  if (sandbox_disabled()) {
    p = lua_tostring(L, 1);
  } else {
    wstring out;
    string err;
    if (!resolve_mod_path(rt, L, 1, false, out, err))
      return raise_path_error(L, err);
    p = wide_to_utf8(out);
  }
  const int base = lua_gettop(L);
  string err;
  if (!load_chunk_checked(L, rt, p, err))
    return luaL_error(L, "dofile: %s", err.c_str());
  if (lua_pcall(L, 0, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  return lua_gettop(L) - base;
}

int l_load(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (!sandbox_disabled() && lua_type(L, 1) == LUA_TSTRING) {
    size_t n = 0;
    const char *s = lua_tolstring(L, 1, &n);
    if (n > 0 && s[0] == '\x1b')
      return luaL_error(L, "wmtk sandbox: binary chunks are not allowed");
  }
  if (!sandbox_disabled() && lua_type(L, 3) == LUA_TSTRING) {
    string mode = lua_tostring(L, 3);
    if (mode.find('b') != string::npos)
      return luaL_error(L, "wmtk sandbox: binary chunks are not allowed");
  }
  const int base = lua_gettop(L);
  push_ref(L, g_refs.load);
  for (int i = 1; i <= base; ++i)
    lua_pushvalue(L, i);
  if (lua_pcall(L, base, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  const int nret = lua_gettop(L) - base;
  if (nret >= 1 && lua_isfunction(L, base + 1)) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
    lua_setfenv(L, base + 1);
  }
  return nret;
}

int l_loadstring(lua_State *L) {
  ModRuntime *rt = upvalue_mod(L);
  if (!sandbox_disabled() && lua_type(L, 1) == LUA_TSTRING) {
    size_t n = 0;
    const char *s = lua_tolstring(L, 1, &n);
    if (n > 0 && s[0] == '\x1b')
      return luaL_error(L, "wmtk sandbox: binary chunks are not allowed");
  }
  const int base = lua_gettop(L);
  push_ref(L, g_refs.loadstring);
  lua_pushvalue(L, 1);
  if (lua_pcall(L, 1, LUA_MULTRET, 0) != LUA_OK)
    return lua_error(L);
  const int nret = lua_gettop(L) - base;
  if (nret >= 1 && lua_isfunction(L, base + 1)) {
    lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
    lua_setfenv(L, base + 1);
  }
  return nret;
}

int l_wmtk_index(lua_State *L) {
  // upvalue 1 = runtime, upvalue 2 = shared wmtk table (via ref pushed as
  // lightuserdata? use registry ref)
  ModRuntime *rt = static_cast<ModRuntime *>(lua_touserdata(L, 1));
  (void)rt;
  if (lua_type(L, 2) == LUA_TSTRING) {
    const char *k = lua_tostring(L, 2);
    if (strcmp(k, "mods") == 0 && !sandbox_disabled()) {
      lua_pushnil(L);
      return 1;
    }
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, g_refs.wmtk);
  lua_pushvalue(L, 2);
  lua_gettable(L, -2);
  lua_remove(L, -2);
  return 1;
}

void set_cfunc(lua_State *L, int table_idx, const char *name, lua_CFunction fn,
               ModRuntime *rt) {
  table_idx = abs_index(L, table_idx);
  if (rt != nullptr) {
    lua_pushlightuserdata(L, rt);
    lua_pushcclosure(L, fn, 1);
  } else {
    lua_pushcfunction(L, fn);
  }
  lua_setfield(L, table_idx, name);
}

// Copy a table's fields into a fresh table at top of stack (string keys)
void copy_table_shallow(lua_State *L, int src_idx) {
  src_idx = abs_index(L, src_idx);
  lua_newtable(L);
  const int dst = lua_gettop(L);
  lua_pushvalue(L, src_idx);
  const int iter = lua_gettop(L);
  lua_pushnil(L);
  while (lua_next(L, iter) != 0) {
    // key -2, value -1
    lua_pushvalue(L, -2);
    lua_pushvalue(L, -2);
    lua_rawset(L, dst);
    lua_pop(L, 1);
  }
  lua_pop(L, 1); // iterator table
}

int make_mod_env(ModRuntime *rt) {
  lua_State *L = theLua().lua_state();
  const int base = lua_gettop(L);

  lua_newtable(L); // env
  const int env = lua_gettop(L);
  lua_pushvalue(L, env);
  lua_setfield(L, env, "_G");
  rt->local_loaded_ref = LUA_NOREF;
  lua_newtable(L);
  rt->local_loaded_ref = save_ref_from_top(L);

  static const char *kCopyGlobals[] = {
      "assert", "error",        "ipairs",       "next",      "pairs",
      "pcall",  "xpcall",       "select",       "tonumber",  "tostring",
      "type",   "unpack",       "rawget",       "rawset",    "rawequal",
      "rawlen", "getmetatable", "setmetatable", "print",     "collectgarbage",
      "string", "table",        "math",         "coroutine", "bit32",
      "bit",    "utf8",         "asm",          "mixin",
  };
  for (const char *name : kCopyGlobals) {
    lua_getglobal(L, name);
    if (!lua_isnil(L, -1))
      lua_setfield(L, env, name);
    else
      lua_pop(L, 1);
  }
  if (sandbox_disabled()) {
    static const char *kExtraGlobals[] = {"debug", "package", "jit"};
    for (const char *name : kExtraGlobals) {
      lua_getglobal(L, name);
      if (!lua_isnil(L, -1))
        lua_setfield(L, env, name);
      else
        lua_pop(L, 1);
    }
  }

  // per-mod wmtk proxy: blocks mods, context-bound functions
  lua_newtable(L);
  const int wproxy = lua_gettop(L);
  lua_newtable(L);
  lua_pushlightuserdata(L, rt);
  lua_pushcclosure(L, l_wmtk_index, 1);
  lua_setfield(L, -2, "__index");
  lua_setmetatable(L, wproxy);
  set_cfunc(L, wproxy, "write_conf", l_write_conf, rt);
  set_cfunc(L, wproxy, "load_conf", l_load_conf, rt);
  set_cfunc(L, wproxy, "data_dir", l_data_dir, rt);
  set_cfunc(L, wproxy, "require_mod", l_require_mod, rt);
  set_cfunc(L, wproxy, "require_local", l_require_local, rt);
  lua_setfield(L, env, "wmtk");

  // require
  set_cfunc(L, env, "require", l_require, rt);
  set_cfunc(L, env, "load", l_load, rt);
  set_cfunc(L, env, "loadstring", l_loadstring, rt);
  set_cfunc(L, env, "loadfile", l_loadfile, rt);
  set_cfunc(L, env, "dofile", l_dofile, rt);

  // io wrapper (copy real io then override path funcs)
  lua_getglobal(L, "io");
  if (lua_istable(L, -1)) {
    if (sandbox_disabled()) {
      lua_pushvalue(L, -1);
      lua_setfield(L, env, "io");
    } else {
      copy_table_shallow(L, -1);
      const int wr = lua_gettop(L);
      set_cfunc(L, wr, "open", l_io_open, rt);
      set_cfunc(L, wr, "lines", l_io_lines, rt);
      set_cfunc(L, wr, "input", l_io_input, rt);
      set_cfunc(L, wr, "output", l_io_output, rt);
      lua_pushnil(L);
      lua_setfield(L, wr, "popen");
      lua_pushnil(L);
      lua_setfield(L, wr, "tmpfile");
      lua_setfield(L, env, "io");
      lua_pop(L, 1); // wrapper
    }
    lua_pop(L, 1); // real io
  } else {
    lua_pop(L, 1);
  }

  // os wrapper
  lua_getglobal(L, "os");
  if (lua_istable(L, -1)) {
    if (sandbox_disabled()) {
      lua_pushvalue(L, -1);
      lua_setfield(L, env, "os");
    } else {
      copy_table_shallow(L, -1);
      const int wr = lua_gettop(L);
      set_cfunc(L, wr, "remove", l_os_remove, rt);
      set_cfunc(L, wr, "rename", l_os_rename, rt);
      lua_pushnil(L);
      lua_setfield(L, wr, "execute");
      lua_pushnil(L);
      lua_setfield(L, wr, "tmpname");
      lua_pushnil(L);
      lua_setfield(L, wr, "getenv");
      lua_setfield(L, env, "os");
      lua_pop(L, 1); // wrapper
    }
    lua_pop(L, 1); // real os
  } else {
    lua_pop(L, 1);
  }

  // ffi wrapper: keep ffi, restrict load, shadow C
  lua_getglobal(L, "ffi");
  if (lua_istable(L, -1)) {
    if (sandbox_disabled()) {
      lua_pushvalue(L, -1);
      lua_setfield(L, env, "ffi");
    } else {
      lua_newtable(L);
      const int wr = lua_gettop(L);
      lua_pushvalue(L, -2);
      const int real = lua_gettop(L);
      lua_pushnil(L);
      while (lua_next(L, real) != 0) {
        if (lua_type(L, -2) == LUA_TSTRING) {
          const char *k = lua_tostring(L, -2);
          if (strcmp(k, "load") != 0 && strcmp(k, "C") != 0) {
            lua_pushvalue(L, -2);
            lua_pushvalue(L, -2);
            lua_rawset(L, wr);
          }
        }
        lua_pop(L, 1);
      }
      lua_pop(L, 1); // real
      set_cfunc(L, wr, "load", l_ffi_load, rt);
      // ffi.C error proxy
      lua_newtable(L);
      const int ctab = lua_gettop(L);
      lua_newtable(L);
      lua_pushcfunction(L, l_ffi_c_index);
      lua_setfield(L, -2, "__index");
      lua_setmetatable(L, ctab);
      lua_setfield(L, wr, "C");
      lua_setfield(L, env, "ffi");
      lua_pop(L, 1); // wrapper
    }
    lua_pop(L, 1); // real ffi
  } else {
    lua_pop(L, 1);
  }

  rt->env_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  lua_settop(L, base);
  return rt->env_ref;
}

// --- metadata / entry

bool resolve_entry(const wstring &mod_dir, const string &rel_s, wstring &out) {
  return resolve_inside(mod_dir, rel_s, out) && file_exists_w(out);
}

struct ModCandidate {
  string name;
  bool is_folder = false;
  wstring dir_w; // folder path (folder) or mods dir (flat)
  wstring entry_w;
  wstring init_rel_w; // relative path for entry
  string init_rel;
  vector<string> deps;
  vector<string> dlls;
};

bool parse_meta(lua_State *L, const wstring &meta_path, const string &name,
                ModCandidate &cand) {
  const int base = lua_gettop(L);
  string p = wide_to_utf8(meta_path);
  lua_pushcfunction(L, &lua_state::traceback_msgh);
  const int msgh = lua_gettop(L);
  if (luaL_loadfile(L, p.c_str()) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk: ignoring folder mod '{}': _META.lua load failed ({})",
                name, err != nullptr ? err : "?");
    lua_settop(L, base);
    return false;
  }
  lua_newtable(L);
  lua_setfenv(L, -2);
  if (lua_pcall(L, 0, 1, msgh) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk: ignoring folder mod '{}': _META.lua error ({})", name,
                err != nullptr ? err : "?");
    lua_settop(L, base);
    return false;
  }
  lua_remove(L, msgh);
  if (!lua_istable(L, -1)) {
    SPDLOG_WARN("wmtk: ignoring folder mod '{}': _META.lua must return a table",
                name);
    lua_settop(L, base);
    return false;
  }
  const int tbl = lua_gettop(L);

  // unknown keys
  lua_pushvalue(L, tbl);
  const int iter = lua_gettop(L);
  lua_pushnil(L);
  while (lua_next(L, iter) != 0) {
    if (lua_type(L, -2) == LUA_TSTRING) {
      const char *k = lua_tostring(L, -2);
      if (strcmp(k, "deps") != 0 && strcmp(k, "init") != 0 &&
          strcmp(k, "dlls") != 0)
        SPDLOG_WARN("wmtk: mod '{}' _META unknown key '{}'", name, k);
    }
    lua_pop(L, 1);
  }
  lua_pop(L, 1); // iter

  lua_getfield(L, tbl, "deps");
  if (!lua_isnil(L, -1)) {
    if (!lua_istable(L, -1)) {
      SPDLOG_WARN("wmtk: mod '{}' _META.deps is not a table", name);
    } else {
      const int n = static_cast<int>(lua_objlen(L, -1));
      for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, -1, i);
        if (lua_type(L, -1) == LUA_TSTRING) {
          string d = lua_tostring(L, -1);
          if (d.size() > 4 && _stricmp(d.c_str() + d.size() - 4, ".lua") == 0)
            d.resize(d.size() - 4);
          if (std::find(cand.deps.begin(), cand.deps.end(), d) ==
              cand.deps.end())
            cand.deps.push_back(d);
        } else {
          SPDLOG_WARN("wmtk: mod '{}' _META.deps[{}] is not a string", name, i);
        }
        lua_pop(L, 1);
      }
    }
  }
  lua_pop(L, 1);

  cand.init_rel = "init.lua";
  lua_getfield(L, tbl, "init");
  if (!lua_isnil(L, -1)) {
    if (lua_type(L, -1) == LUA_TSTRING) {
      cand.init_rel = lua_tostring(L, -1);
    } else {
      SPDLOG_WARN("wmtk: mod '{}' _META.init is not a string", name);
    }
  }
  lua_pop(L, 1);

  lua_getfield(L, tbl, "dlls");
  if (!lua_isnil(L, -1)) {
    if (!lua_istable(L, -1)) {
      SPDLOG_WARN("wmtk: mod '{}' _META.dlls is not a table", name);
    } else {
      const int n = static_cast<int>(lua_objlen(L, -1));
      for (int i = 1; i <= n; ++i) {
        lua_rawgeti(L, -1, i);
        if (lua_type(L, -1) == LUA_TSTRING)
          cand.dlls.push_back(lua_tostring(L, -1));
        else
          SPDLOG_WARN("wmtk: mod '{}' _META.dlls[{}] is not a string", name, i);
        lua_pop(L, 1);
      }
    }
  }
  lua_pop(L, 1);

  lua_settop(L, base);
  return true;
}

bool parse_entry_return(lua_State *L, ModRuntime *rt, int result_idx,
                        ModHookFns &hooks_out, bool &has_hooks) {
  has_hooks = false;
  if (!lua_istable(L, result_idx)) {
    if (!lua_isnil(L, result_idx))
      SPDLOG_WARN("wmtk: mod '{}' entry must return a table", rt->name);
    return true;
  }
  const int tbl = abs_index(L, result_idx);

  lua_getfield(L, tbl, "_wmtk");
  if (!lua_isnil(L, -1)) {
    if (!lua_istable(L, -1)) {
      SPDLOG_WARN("wmtk: mod '{}' _wmtk must be a table", rt->name);
    } else {
      const int wt = lua_gettop(L);
      // unknown _wmtk keys
      lua_pushvalue(L, wt);
      const int iter = lua_gettop(L);
      lua_pushnil(L);
      while (lua_next(L, iter) != 0) {
        if (!(lua_type(L, -2) == LUA_TSTRING &&
              strcmp(lua_tostring(L, -2), "hooks") == 0))
          SPDLOG_WARN("wmtk: mod '{}' _wmtk unknown key", rt->name);
        lua_pop(L, 1);
      }
      lua_pop(L, 1); // iter

      lua_getfield(L, wt, "hooks");
      if (!lua_isnil(L, -1)) {
        if (!lua_istable(L, -1)) {
          SPDLOG_WARN("wmtk: mod '{}' _wmtk.hooks must be a table", rt->name);
        } else {
          lua_pushvalue(L, -1);
          const int hi = lua_gettop(L);
          lua_pushnil(L);
          while (lua_next(L, hi) != 0) {
            // key -2, value -1
            const char *k =
                lua_type(L, -2) == LUA_TSTRING ? lua_tostring(L, -2) : nullptr;
            const HookId id =
                k != nullptr ? hook_id_from_name(k) : HookId::Count;
            if (id == HookId::Count) {
              SPDLOG_WARN("wmtk: mod '{}' unknown hook '{}'", rt->name,
                          k != nullptr ? k : "?");
            } else if (lua_type(L, -1) != LUA_TFUNCTION) {
              SPDLOG_WARN("wmtk: mod '{}' hook '{}' is not a function",
                          rt->name, k);
            } else {
              sol::object obj(L, lua_gettop(L));
              sol::function fn = obj.as<sol::function>();
              if (fn.valid()) {
                *slot_for(hooks_out, id) = fn;
                hooks_out.has[hook_index(id)] = true;
                has_hooks = true;
              }
            }
            lua_pop(L, 1);
          }
          lua_pop(L, 1); // hi copy
        }
      }
      lua_pop(L, 1); // hooks
    }
  }
  lua_pop(L, 1); // _wmtk

  // strip _wmtk; remaining table is exports
  lua_pushnil(L);
  lua_setfield(L, tbl, "_wmtk");
  lua_pushvalue(L, tbl);
  rt->exports_ref = save_ref_from_top(L);

  // wmtk.mods[name] = exports
  lua_rawgeti(L, LUA_REGISTRYINDEX, g_refs.wmtk);
  if (lua_istable(L, -1)) {
    lua_getfield(L, -1, "mods");
    if (lua_istable(L, -1)) {
      lua_pushstring(L, rt->name.c_str());
      lua_rawgeti(L, LUA_REGISTRYINDEX, rt->exports_ref);
      lua_rawset(L, -3);
    }
    lua_pop(L, 1);
  }
  lua_pop(L, 1);
  return true;
}

bool run_entry(ModRuntime *rt, bool &has_hooks) {
  lua_State *L = theLua().lua_state();
  const int base = lua_gettop(L);
  string entry = wide_to_utf8(rt->entry_w);
  lua_pushcfunction(L, &lua_state::traceback_msgh);
  const int msgh = lua_gettop(L);
  if (luaL_loadfile(L, entry.c_str()) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_ERROR("wmtk: mod '{}' entry load failed: {}", rt->name,
                 err != nullptr ? err : "?");
    lua_settop(L, base);
    rt->failed = true;
    return false;
  }
  lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
  lua_setfenv(L, -2);
  if (lua_pcall(L, 0, 1, msgh) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_ERROR("wmtk: mod '{}' entry error:\n{}", rt->name,
                 err != nullptr ? err : "?");
    lua_settop(L, base);
    rt->failed = true;
    return false;
  }
  lua_remove(L, msgh);

  // _META in entry warns but load continues
  lua_rawgeti(L, LUA_REGISTRYINDEX, rt->env_ref);
  lua_getfield(L, -1, "_META");
  if (!lua_isnil(L, -1))
    SPDLOG_WARN("wmtk: mod '{}' entry contains _META (ignored; use _META.lua)",
                rt->name);
  lua_pop(L, 2);

  ModHookFns hooks;
  hooks.name = rt->name;
  bool parsed_hooks = false;
  parse_entry_return(L, rt, lua_gettop(L), hooks, parsed_hooks);
  if (parsed_hooks) {
    g_mod_hooks.push_back(std::move(hooks));
    action_api::refresh_lua_listener();
  }
  lua_settop(L, base);
  has_hooks = parsed_hooks;
  return true;
}

void load_native_dlls(ModRuntime *rt) {
  if (rt->dlls.empty())
    return;
  mod_native::set_current_mod(rt->name, wide_to_utf8(rt->mod_dir_w),
                              wide_to_utf8(rt->data_w),
                              wide_to_utf8(rt->conf_w));
  static WmtkApi api{};
  mod_native::fill_api(&api);
  for (const string &rel : rt->dlls) {
    wstring path;
    if (sandbox_disabled()) {
      path = normalize_abs(utf8_to_wide(rel), rt->mod_dir_w);
      if (path.empty() || !file_exists_w(path)) {
        if (!is_abs_input(utf8_to_wide(rel)))
          path = normalize_abs(utf8_to_wide(rel), exe_dir_w());
      }
      if (path.empty() || !file_exists_w(path)) {
        SPDLOG_WARN("wmtk: dll '{}' of mod '{}' not found; skipped", rel,
                    rt->name);
        continue;
      }
    } else {
      if (!resolve_inside(rt->mod_dir_w, rel, path)) {
        SPDLOG_WARN("wmtk: dll '{}' of mod '{}' outside mod folder; skipped",
                    rel, rt->name);
        continue;
      }
      if (!file_exists_w(path)) {
        SPDLOG_WARN("wmtk: dll '{}' of mod '{}' not found; skipped", rel,
                    rt->name);
        continue;
      }
    }
    HMODULE h = LoadLibraryW(path.c_str());
    if (h == nullptr) {
      SPDLOG_WARN("wmtk: dll '{}' of mod '{}' load failed (error {})", rel,
                  rt->name, GetLastError());
      continue;
    }
    FARPROC proc = GetProcAddress(h, "wmtk_dll_register");
    if (proc == nullptr)
      proc = GetProcAddress(h, "_wmtk_dll_register");
    if (proc == nullptr) {
      SPDLOG_WARN(
          "wmtk: dll '{}' of mod '{}' has no wmtk_dll_register export; skipped",
          rel, rt->name);
      FreeLibrary(h);
      continue;
    }
    auto reg = reinterpret_cast<WmtkDllRegisterFn>(proc);
    reg(&api);
    SPDLOG_DEBUG("wmtk: dll '{}' of mod '{}' loaded", rel, rt->name);
  }
}

void parse_entry_candidate(lua_State *L, ModCandidate &c) {
  if (c.is_folder) {
    wstring meta = c.dir_w + L"\\_META.lua";
    if (!parse_meta(L, meta, c.name, c))
      return;
    wstring entry;
    if (!resolve_entry(c.dir_w, c.init_rel, entry)) {
      SPDLOG_WARN("wmtk: ignoring folder mod '{}': entry '{}' not found",
                  c.name, c.init_rel);
      return;
    }
    c.entry_w = entry;
  } else {
    if (!file_exists_w(c.entry_w)) {
      SPDLOG_WARN("wmtk: mod file '{}' vanished", c.name);
      return;
    }
  }
}

string strip_lua_ext(const string &name) {
  if (name.size() > 4) {
    string tail = name.substr(name.size() - 4);
    for (auto &c : tail)
      c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    if (tail == ".lua")
      return name.substr(0, name.size() - 4);
  }
  return name;
}

} // namespace

void warn_no_context(const char *fn, const char *arg) {
  if (arg != nullptr && *arg != '\0')
    SPDLOG_WARN("wmtk.{}({}): only available inside a mod", fn, arg);
  else
    SPDLOG_WARN("wmtk.{}: only available inside a mod", fn);
}

void load_all_mods(const wstring &mods_dir_w) {
  lua_State *L = theLua().lua_state();
  init_refs(L);

  const wstring mods_root = normalize_abs(mods_dir_w, L"");
  if (mods_root.empty()) {
    SPDLOG_WARN("wmtk: cannot resolve mods dir");
    return;
  }

  // enumerate entries
  struct DirEnt {
    string name;
    bool is_dir;
    wstring full_w;
  };
  vector<DirEnt> ents;
  WIN32_FIND_DATAW fd;
  HANDLE h = FindFirstFileW((mods_root + L"\\*").c_str(), &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0)
        continue;
      string name = wide_to_utf8(fd.cFileName);
      bool is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
      if (!is_dir) {
        string lower = name;
        for (auto &c : lower)
          c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
        if (lower.size() < 5 || lower.compare(lower.size() - 4, 4, ".lua") != 0)
          continue;
      }
      ents.push_back({name, is_dir, mods_root + L"\\" + fd.cFileName});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
  }
  std::sort(ents.begin(), ents.end(),
            [](const DirEnt &a, const DirEnt &b) { return a.name < b.name; });

  vector<ModCandidate> cands;
  std::set<string> seen_names;
  for (const auto &e : ents) {
    ModCandidate c;
    c.is_folder = e.is_dir;
    if (e.is_dir) {
      c.name = e.name;
      c.dir_w = e.full_w;
      wstring meta = c.dir_w + L"\\_META.lua";
      if (!file_exists_w(meta)) {
        SPDLOG_WARN("wmtk: ignoring folder mod '{}': missing _META.lua",
                    c.name);
        continue;
      }
    } else {
      c.name = strip_lua_ext(e.name);
      c.dir_w = mods_root;
      c.entry_w = e.full_w;
    }
    if (c.name.empty())
      continue;
    if (seen_names.count(c.name)) {
      SPDLOG_WARN("wmtk: duplicate mod '{}' (later entry skipped)", c.name);
      continue;
    }
    parse_entry_candidate(L, c);
    if (c.is_folder && c.entry_w.empty())
      continue;
    seen_names.insert(c.name);
    cands.push_back(std::move(c));
  }
  if (cands.empty()) {
    SPDLOG_INFO("wmtk: no Lua mods found in {}", wide_to_utf8(mods_root));
    return;
  }

  // create runtime objects
  vector<ModRuntime *> nodes;
  g_runtimes.clear();
  g_by_name.clear();
  for (auto &c : cands) {
    auto rt = std::make_unique<ModRuntime>();
    rt->name = c.name;
    rt->is_folder = c.is_folder;
    rt->mod_dir_w = c.dir_w;
    rt->entry_w = c.entry_w;
    rt->deps = c.deps;
    rt->dlls = c.dlls;
    rt->conf_w = conf_path_for(c.name);
    rt->data_w = data_dir_for(c.name);
    ModRuntime *p = rt.get();
    g_runtimes.push_back(std::move(rt));
    g_by_name[p->name] = p;
    nodes.push_back(p);
  }

  // topo sort
  std::unordered_map<string, int> index_by_name;
  for (int i = 0; i < static_cast<int>(nodes.size()); ++i)
    index_by_name[nodes[i]->name] = i;
  vector<vector<int>> deps_idx(nodes.size());
  for (int i = 0; i < static_cast<int>(nodes.size()); ++i) {
    for (const auto &d : nodes[i]->deps) {
      auto it = index_by_name.find(d);
      if (it == index_by_name.end()) {
        SPDLOG_WARN(
            "wmtk: mod '{}' depends on '{}', which is not installed; loading "
            "anyway",
            nodes[i]->name, d);
        continue;
      }
      deps_idx[i].push_back(it->second);
    }
  }
  vector<int> state(nodes.size(), 0);
  vector<int> stack;
  vector<int> order;
  std::function<void(int)> visit = [&](int i) {
    state[i] = 1;
    stack.push_back(i);
    for (int d : deps_idx[i]) {
      if (state[d] == 1) {
        string cycle;
        for (auto it = std::find(stack.begin(), stack.end(), d);
             it != stack.end(); ++it) {
          if (!cycle.empty())
            cycle += " -> ";
          cycle += nodes[*it]->name;
        }
        SPDLOG_WARN("wmtk: cyclic mod dependency: {} -> {}; breaking the cycle",
                    cycle, nodes[d]->name);
      } else if (state[d] == 0) {
        visit(d);
      }
    }
    stack.pop_back();
    state[i] = 2;
    order.push_back(i);
  };
  for (int i = 0; i < static_cast<int>(nodes.size()); ++i)
    if (state[i] == 0)
      visit(i);

  string names;
  for (int i : order) {
    if (!names.empty())
      names += ", ";
    names += nodes[i]->name;
  }
  SPDLOG_DEBUG("wmtk: mod load order: {}", names);

  for (int i : order) {
    ModRuntime *rt = nodes[i];
    SPDLOG_DEBUG("wmtk: loading mod '{}' entry {}", rt->name,
                 wide_to_utf8(rt->entry_w));
    mod_native::set_current_mod(rt->name, wide_to_utf8(rt->mod_dir_w),
                                wide_to_utf8(rt->data_w),
                                wide_to_utf8(rt->conf_w));
    load_native_dlls(rt);
    make_mod_env(rt);
    bool has_hooks = false;
    if (run_entry(rt, has_hooks)) {
      rt->loaded = true;
      SPDLOG_INFO("wmtk: mod {} loaded", rt->name);
    }
  }
}

wstring join_mod_path(const wstring &dir, const wchar_t *name) {
  if (dir.empty())
    return name;
  if (dir.back() == L'\\' || dir.back() == L'/')
    return dir + name;
  return dir + L"\\" + name;
}

vector<string> command_line_args() {
  vector<string> args;
  int wargc = 0;
  LPWSTR *wargv = CommandLineToArgvW(GetCommandLineW(), &wargc);
  if (wargv != nullptr) {
    for (int i = 0; i < wargc; ++i)
      args.push_back(wide_to_utf8(wargv[i]));
    LocalFree(static_cast<void *>(wargv));
  }
  return args;
}

bool scripts_loaded() { return g_scripts_loaded; }

bool init() {
  if (g_scripts_loaded)
    return true;
  if (!we::engine_ready())
    return false;

  sol::state &lua = theLua();

  // Pass command-line args to a Lua global (scripts may inspect it)
  auto args = command_line_args();
  auto argt = lua.create_table();
  for (size_t i = 0; i < args.size(); ++i)
    argt[i + 1] = args[i];
  lua["arg"] = argt;
  g_no_sandbox = has_cli_flag(args, "--no-sandbox");
  if (g_no_sandbox)
    SPDLOG_WARN("wmtk: mod sandbox disabled (--no-sandbox)");
  trace::install(args); // no-op unless --trace present (see trace.cpp)

  // Load every mod from <dll_dir>\mods (fallback: .\mods)
  std::wstring mods_dir;
  if (!wmtk_core::module_dir().empty())
    mods_dir = join_mod_path(wmtk_core::module_dir(), L"mods");
  if (mods_dir.empty() ||
      GetFileAttributesW(mods_dir.c_str()) == INVALID_FILE_ATTRIBUTES)
    mods_dir = L"mods";
  if (GetFileAttributesW(mods_dir.c_str()) != INVALID_FILE_ATTRIBUTES)
    load_all_mods(mods_dir);
  else
    SPDLOG_WARN(
        "wmtk: no mods/ directory found; toolkit primitives still available");

  g_scripts_loaded = true;

  // Fire every mod's returned _wmtk.hooks.on_init() in load order
  {
    int n_init = 0;
    for (auto &mh : g_mod_hooks)
      if (mh.on_init.is<sol::function>())
        ++n_init;
    SPDLOG_DEBUG("wmtk: {} mod on_init hook(s) registered", n_init);
  }
  call_lua(HookId::Init);
  return true;
}

} // namespace mod_runtime
