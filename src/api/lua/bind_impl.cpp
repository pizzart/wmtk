// bind_impl.cpp - Lua-specific implementations behind the wmtk.* bindings.
// Common C++ implementations live in api/common/; this file only holds Lua
// conversions (debug tables, snippet execution, memory-scan tables, deferred
// coroutines). bind.cpp registers them.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <spdlog/spdlog.h>

#include <chrono>
#include <cstring>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#define SOL_ALL_SAFETIES_ON 1
#define SOL_USING_CXX_LUA_JIT 1
#define SOL_EXCEPTIONS_SAFE_PROPAGATION 1
#define SOL_DEFAULT_PASS_ON_ERROR 1
#include <sol/sol.hpp>

#include "api/common/game_api.h"
#include "api/common/mem_scan.h"
#include "api/common/snippets.h"
#include "api/lua/bind_impl.h"
#include "api/lua/lua_state.h"
#include "core/addr.h"
#include "core/mem.h"

using std::string;

namespace wmtk_bind {

// Debug dump of the player chain + candidate position fields
sol::table debug_player_impl(sol::this_state ts, int slot0) {
  auto lua = sol::state_view(ts);
  auto t = lua.create_table();
  t["ok"] = false;
  uintptr_t player = 0, mid = 0, agent = 0, entity = 0;
  if (!game_api::player_chain(slot0, player, mid, agent, entity))
    return t;
  t["ok"] = true;
  t["world"] = to_num(player);
  t["mid"] = to_num(mid);
  t["agent"] = to_num(agent);
  t["entity"] = to_num(entity);
  t["count"] = game_api::player_count();

  uint32_t pawn = 0;
  PlayerAgent::read_pawn(agent, pawn);
  t["pawn"] = to_num(pawn);

  // "Current position" mirror globals used by camera/LOD/AI code
  auto mirror = lua.create_table();
  const uintptr_t posbase = addr_of(we::at(0x8f4968));
  for (int i = 0; i < 3; ++i) {
    float f = 0;
    mem_read<float>(posbase + i * 4, f);
    mirror[i + 1] = f;
  }
  t["mirror"] = mirror;

  if (entity != 0) {
    // Candidate A: entity -> +0x78 pointer -> +0x30/0x34/0x38 floats
    // (the pattern used for dummy/spawn position reads in sub_613354)
    uint32_t t78 = 0;
    if (mem_read<uint32_t>(entity + 0x78, t78) && t78 != 0) {
      auto tp = lua.create_table();
      for (int i = 0; i < 3; ++i) {
        float f = 0;
        mem_read<float>(t78 + 0x30 + i * 4, f);
        tp[i + 1] = f;
      }
      t["ent_t"] = tp;
      t["ent_t_ptr"] = to_num(t78);
    }
    // Candidate B: floats directly at entity+0x30/0x34/0x38
    auto dp = lua.create_table();
    for (int i = 0; i < 3; ++i) {
      float f = 0;
      mem_read<float>(entity + 0x30 + i * 4, f);
      dp[i + 1] = f;
    }
    t["ent_direct"] = dp;
  }

  // Authoritative position (from CreaturesMove_G::Update)
  //   node = *(*(agent + 0x4a8) + 0x78);  pos = node + 0x30/0x34/0x38
  // copied each frame into agent+0x9e8/0x9ec/0x9f0
  uint32_t p4a8 = 0, node = 0;
  if (PlayerAgent::read_wrapper(agent, p4a8) && p4a8 != 0 &&
      SceneNodeWrapper::read_node(p4a8, node) && node != 0) {
    auto tp = lua.create_table();
    Vector3f pos{};
    SceneNode::read_pos(node, pos);
    tp[1] = pos.x;
    tp[2] = pos.y;
    tp[3] = pos.z;
    t["auth"] = tp;
    t["auth_node"] = to_num(node);
    // dump 0x60 bytes around the position for velocity/neighbor analysis
    auto around = lua.create_table();
    for (int i = -8; i < 16; ++i) {
      float f = 0;
      mem_read<float>(node + 0x30 + i * 4, f);
      around[i + 9] = f;
    }
    t["auth_around"] = around;
  }
  t["p4a8"] = to_num(p4a8);
  return t;
}

sol::object load_snip_impl(sol::this_state ts, const std::string &name) {
  sol::state_view lua(ts);
  lua_State *L = lua.lua_state();
  std::optional<std::string> text = snippets::read(name);
  if (!text) {
    return sol::make_object(lua, sol::nil);
  }
  const int base = lua_gettop(L);
  const std::string srcname = "@.wmtk/snips/" + name;
  lua_pushcfunction(L, &lua_state::traceback_msgh);
  const int msgh = lua_gettop(L);
  if (luaL_loadbufferx(L, text->data(), text->size(), srcname.c_str(),
                       nullptr) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk.load_snip('{}'):\n{}", name,
                err != nullptr ? err : "(lua error)");
    lua_settop(L, base);
    return sol::make_object(lua, *text);
  }
  if (lua_pcall(L, 0, LUA_MULTRET, msgh) != LUA_OK) {
    const char *err = lua_tostring(L, -1);
    SPDLOG_WARN("wmtk.load_snip('{}'):\n{}", name,
                err != nullptr ? err : "(lua error)");
    lua_settop(L, base);
    return sol::make_object(lua, sol::nil);
  }
  lua_remove(L, msgh);
  const int nret = lua_gettop(L) - base;
  if (nret <= 0) {
    return sol::make_object(lua, true);
  }
  sol::object first = sol::object(L, base + 1);
  lua_settop(L, base);
  return first;
}

// --- Deferred coroutines
// tick_deferred resumes due ones each frame; a yielded number is a delay
// in seconds (wmtk.wait)
struct DeferredCo {
  sol::object co;
  double resume_at = 0.0; // steady_clock seconds; <= now means due
};

std::vector<DeferredCo> g_deferred;

double steady_now() {
  return std::chrono::duration<double>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Resumes every deferred coroutine that is due. Called once per frame from
// wmtk_frame (next to on_frame). Runs on the main thread - same constraint
// as on_frame: no ImGui widget calls here
void tick_deferred(sol::state &lua) {
  if (g_deferred.empty())
    return;
  const double now = steady_now();
  // Skip coroutine table lookups entirely when nothing is due
  bool any_due = false;
  for (const DeferredCo &dc : g_deferred) {
    if (dc.resume_at <= now) {
      any_due = true;
      break;
    }
  }
  if (!any_due)
    return;
  sol::protected_function resume = lua["coroutine"]["resume"];
  sol::protected_function status = lua["coroutine"]["status"];

  for (size_t i = g_deferred.size(); i-- > 0;) {
    DeferredCo &dc = g_deferred[i];
    if (dc.resume_at > now)
      continue;

    auto r = resume(dc.co);
    if (!r.valid()) {
      auto err = r.get<sol::error>();
      SPDLOG_ERROR("wmtk.defer: resume crashed: {}\n  lua stack:\n{}",
                   err.what(), lua_state::stack_str(lua.lua_state(), 16, 0));
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // coroutine.resume -> (ok, yielded...) | (false, errmsg). Extract
    // values immediately - the result object pops its stack on destruction
    int idx = 0;
    bool okv = false;
    double delay = 0.0;
    string errmsg;
    for (auto obj : r) {
      if (idx == 0) {
        okv = obj.is<bool>() && obj.as<bool>();
      } else if (idx == 1) {
        if (obj.is<double>() || obj.is<int>()) {
          delay = obj.as<double>();
        } else {
          sol::protected_function tostring = lua["tostring"];
          auto tr = tostring(obj);
          errmsg = tr.valid() ? tr.get<string>() : string("?");
        }
      }
      ++idx;
    }
    if (!okv) {
      SPDLOG_ERROR("wmtk.defer: {}",
                   errmsg.empty() ? "coroutine error" : errmsg);
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    sol::object st = status(dc.co);
    if (st.is<string>() && st.as<string>() == "dead") {
      g_deferred.erase(g_deferred.begin() + static_cast<long>(i));
      continue;
    }

    // First yielded value, if numeric, is a delay in seconds
    dc.resume_at = delay > 0.0 ? now + delay : now;
  }
}

sol::table scan_pattern_impl(sol::state_view lua, double x, double y, double z,
                             double tol, const char *kind) {
  const bool is_f64 = std::strcmp(kind, "f64") == 0;
  const mem_scan::ScanResult res = mem_scan::scan_pattern(x, y, z, tol, is_f64);
  auto t = lua.create_table();
  auto addrs = lua.create_table();
  for (size_t i = 0; i < res.addrs.size(); ++i)
    addrs[static_cast<int>(i) + 1] = to_num(res.addrs[i]);
  t["addrs"] = addrs;
  t["count"] = to_num(res.count);
  t["kept"] = to_num(res.addrs.size());
  t["capped"] = res.capped;
  return t;
}

sol::object defer_impl(sol::this_state ts, const sol::object &fn) {
  auto lua = sol::state_view(ts);
  // Wrap fn in xpcall(debug.traceback) so coroutine errors carry the
  // full Lua stack; yields pass through xpcall on LuaJIT unchanged.
  auto wrap_tb = [&lua](const sol::object &f) -> sol::object {
    lua_State *L = lua.lua_state();
    const int base = lua_gettop(L);
    sol::object wrapped = f;
    if (luaL_loadstring(L, "return function(f)\n"
                           "  return function(...)\n"
                           "    local function h(m) return "
                           "debug.traceback(m, 2) end\n"
                           "    local r = { xpcall(f, h, ...) }\n"
                           "    if not r[1] then error(r[2], 0) end\n"
                           "    return unpack(r, 2)\n"
                           "  end\n"
                           "end") == LUA_OK &&
        lua_pcall(L, 0, 1, 0) == LUA_OK) {
      f.push();
      if (lua_pcall(L, 1, 1, 0) == LUA_OK)
        wrapped = sol::object(L, -1);
    }
    lua_settop(L, base);
    return wrapped;
  };
  sol::object co;
  if (fn.is<string>()) {
    auto lr = lua.load(fn.as<string>());
    if (!lr.valid()) {
      auto err = lr.get<sol::error>();
      SPDLOG_WARN("wmtk.defer: load failed: {}\n  lua stack:\n{}", err.what(),
                  lua_state::stack_str(lua.lua_state(), 16, 0));
      return sol::object();
    }
    // protected_function owns a registry ref - must stay alive through
    // coroutine.create (the coroutine then holds its own reference)
    sol::protected_function pf = lr.get<sol::protected_function>();
    sol::object wrapped = wrap_tb(sol::object(pf));
    co = lua["coroutine"]["create"](wrapped);
  } else if (fn.is<sol::function>()) {
    sol::object wrapped = wrap_tb(fn);
    co = lua["coroutine"]["create"](wrapped);
  } else {
    SPDLOG_WARN("wmtk.thread.defer: expected function or code string");
    return sol::object();
  }
  g_deferred.push_back({co, 0.0});
  return co;
}

namespace {

struct FieldInfo {
  uint32_t offset = 0;
  string type = "uint32_t";
  bool ok = false;
  bool absolute = false; // offset holds a preferred VA (var descriptor)
};

// Unique struct field by bare field name (ambiguous names rejected)
const we::StructField *find_field_by_name(const string &name) {
  const we::StructField *hit = nullptr;
  for (const auto &f : we::kStructFields) {
    if (name == f.field_name) {
      if (hit != nullptr)
        return nullptr;
      hit = &f;
    }
  }
  return hit;
}

// Field arg forms:
// - wmtk.structs.<Class>.<field> table ({struct=, field=, offset=, type=})
// - wmtk.vars.* var table ({name=, address=, type=}): absolute preferred
//   VA, or bare field-name lookup when no address key
// - "Class.field" / "Class::field" string, or bare field name (unique)
// - raw byte offset number (type defaults uint32_t)
FieldInfo parse_field(const sol::object &field) {
  FieldInfo info;
  if (field.is<sol::table>()) {
    sol::table t = field.as<sol::table>();
    sol::object off = t["offset"];
    sol::object addr = t["address"];
    sol::object typ = t["type"];
    if (typ.valid() && typ.is<string>() && typ.as<string>() != "global" &&
        typ.as<string>() != "local")
      info.type = typ.as<string>();
    if (off.valid() && (off.is<double>() || off.is<int64_t>())) {
      info.offset = static_cast<uint32_t>(as_addr(off));
      info.ok = true;
      return info;
    }
    if (addr.valid() && (addr.is<double>() || addr.is<int64_t>())) {
      info.offset = static_cast<uint32_t>(as_addr(addr));
      info.absolute = true;
      info.ok = true;
      return info;
    }
    sol::object sname = t["struct"];
    sol::object fname = t["field"];
    if (sname.valid() && fname.valid() && sname.is<string>() &&
        fname.is<string>()) {
      if (const we::StructField *f = we::find_struct_field(
              sname.as<string>().c_str(), fname.as<string>().c_str())) {
        info.offset = f->offset;
        info.type = f->type;
        info.ok = true;
      }
      return info;
    }
    sol::object name = t["name"];
    if (name.valid() && name.is<string>()) {
      if (const we::StructField *f = find_field_by_name(name.as<string>())) {
        info.offset = f->offset;
        info.type = f->type;
        info.ok = true;
      }
    }
    return info;
  }
  if (field.is<string>()) {
    string s = field.as<string>();
    std::size_t sep = s.rfind('.');
    std::size_t sep_len = 1;
    if (sep == string::npos) {
      sep = s.rfind("::");
      sep_len = 2;
    }
    if (sep != string::npos) {
      if (const we::StructField *f = we::find_struct_field(
              s.substr(0, sep).c_str(), s.substr(sep + sep_len).c_str())) {
        info.offset = f->offset;
        info.type = f->type;
        info.ok = true;
      }
      return info;
    }
    if (const we::StructField *f = find_field_by_name(s)) {
      info.offset = f->offset;
      info.type = f->type;
      info.ok = true;
    }
    return info;
  }
  if (field.is<double>() || field.is<int64_t>()) {
    info.offset = static_cast<uint32_t>(as_addr(field));
    info.ok = true;
  }
  return info;
}

// Three-arg forms: (base, wmtk.structs.<Class> table, "field") and
// (base, "Class", "field"). Falls back to parsing `field` alone.
FieldInfo parse_field_args(const sol::object &field, const sol::object &extra) {
  if (extra.valid() && extra.is<string>()) {
    string fname = extra.as<string>();
    if (field.is<sol::table>()) {
      sol::object sub = field.as<sol::table>()[fname];
      if (sub.valid())
        return parse_field(sub);
    } else if (field.is<string>()) {
      if (const we::StructField *f = we::find_struct_field(
              field.as<string>().c_str(), fname.c_str())) {
        FieldInfo info;
        info.offset = f->offset;
        info.type = f->type;
        info.ok = true;
        return info;
      }
    }
  }
  return parse_field(field);
}

} // namespace

double field_ptr_impl(const sol::object &ptr, const sol::object &field,
                      const sol::object &extra) {
  if (!field.valid() && !extra.valid()) {
    // Single-arg: descriptor alone (var table -> its address, field
    // table -> its offset)
    FieldInfo info = parse_field(ptr);
    if (!info.ok)
      return 0.0;
    return info.absolute ? to_num(pref_to_runtime(info.offset))
                         : to_num(info.offset);
  }
  uintptr_t base = as_addr(ptr);
  FieldInfo info = parse_field_args(field, extra);
  if (!info.ok || (base == 0 && !info.absolute))
    return 0.0;
  return info.absolute ? to_num(pref_to_runtime(info.offset))
                       : to_num(base + info.offset);
}

// Field value by declared type (pointer types read as uintptr_t, unknown
// types as uint32_t); 0 on unreadable/invalid, like wmtk.mem reads
double field_get_impl(const sol::object &ptr, const sol::object &field,
                      const sol::object &extra) {
  FieldInfo info;
  uintptr_t addr = 0;
  if (!field.valid() && !extra.valid()) {
    // Single-arg: descriptor alone (var table -> value at its address,
    // field table -> value at its offset from base 0)
    info = parse_field(ptr);
    if (!info.ok)
      return 0.0;
    addr = info.absolute ? pref_to_runtime(info.offset) : info.offset;
  } else {
    uintptr_t base = as_addr(ptr);
    info = parse_field_args(field, extra);
    if (!info.ok || (base == 0 && !info.absolute))
      return 0.0;
    addr = info.absolute ? pref_to_runtime(info.offset) : base + info.offset;
  }
  const string &t = info.type;
  if (t == "float") {
    float v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "double") {
    double v = 0;
    return mem_read(addr, v) ? v : 0.0;
  }
  if (t == "bool" || t == "uint8_t" || t == "char") {
    uint8_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "int8_t") {
    int8_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "uint16_t") {
    uint16_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "int16_t") {
    int16_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "int32_t" || t == "int") {
    int32_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "uint64_t") {
    uint64_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t == "int64_t") {
    int64_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
  }
  if (t.find('*') != string::npos) {
    uintptr_t v = 0;
    return mem_read(addr, v) ? to_num(v) : 0.0;
  }
  uint32_t v = 0;
  return mem_read(addr, v) ? static_cast<double>(v) : 0.0;
}

} // namespace wmtk_bind
