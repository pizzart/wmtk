// mixin.cpp - tiered mixin library (see mixin.h / include/wmtk/mixin_api.h)
// Tier 1: head/return boundary hooks (typed args/ret)
// Tier 2: addr sites with named locals (reg/stack/field/global cells)
// Tier 3: call sites (nth direct call to target, shift before/after)
// Tier 4: raw register cells (locals spec with reg=)
// Trampoline: save flags+regs+x87 env, C++ bridge builds Lua ctx (or calls
// a registered C handler), commits snapshot cells, resumes (replay stolen
// bytes for head/return, skip for site, fake-ret for head cancel, dynamic
// jump via stack-slot target for ctx:jump/ctx:exit at sites)

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <cstddef>
#include <sol/sol.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <optional>
#include <set>
#include <map>
#include <memory>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
#include <atomic>
#include <chrono>
#include <thread>

#include "core/addr.h"
#include "api/lua/lua_state.h"
#include "core/mem.h"
#include "api/common/mixin.h"
#include "api/common/patch_asm.h"

using std::string;
using std::vector;

namespace mixin {
namespace {

constexpr int kMetaBytes = 48;
constexpr int kXSaveBytes = 240; // fsave (108) + mxcsr (4) + xmm0-7 (128)

int64_t sext8(uint8_t b) {
  return b < 0x80 ? static_cast<int64_t>(b) : static_cast<int64_t>(b) - 0x100;
}

// snapshot stack layout (esp=snap after pushes): ebp,edi,esi,ebx,edx,ecx,
// eax,flags - dword indices
enum SnapIdx : uint8_t {
  kSnapEbp = 0,
  kSnapEdi,
  kSnapEsi,
  kSnapEbx,
  kSnapEdx,
  kSnapEcx,
  kSnapEax,
  kSnapFlags
};
enum MetaIdx : uint8_t {
  kMetaAction = 0,
  kMetaTarget,
  kMetaRetLo,
  kMetaRetHi,
  kMetaHasRet,
  kMetaOrigEsp,
  kMetaReplay
};
enum class Type : uint8_t {
  Void,
  U8,
  I8,
  U16,
  I16,
  U32,
  I32,
  Ptr,
  F32,
  F64,
  I64,
  U64
};
enum class Conv : uint8_t { Cdecl, Thiscall, Stdcall, Fastcall };
enum class Mode : uint8_t { Head, Return, Addr, Call, Inst };

struct CellSpec {
  string name;
  enum Kind : uint8_t {
    Arg,
    CallArg,
    Reg,
    StackEsp,
    StackEbp,
    FieldThis,
    FieldArg,
    Global
  } kind = Arg;
  int reg_snap = -1;    // SnapIdx for Reg
  int64_t off = 0;      // byte offset (Arg: from first stack arg)
  int base_arg_off = 0; // FieldArg: byte offset of base arg
  string global_name;   // Global: named pointer-variable global
  Type type = Type::I32;
};

struct Inject;

struct BridgeCtx {
  Inject *inj;
  uint32_t *snap;
  uint32_t *meta;
};

struct Inject {
  // Profiler counters first: 8-byte aligned for Interlocked*64 on i386
  alignas(8) int64_t prof_calls = 0;
  int64_t prof_passthrough = 0;
  int64_t prof_total_ns = 0;
  int64_t prof_max_ns = 0;
  int64_t prof_last_ns = 0;
  string label; // profiler display name (target name or 0xVA), set at install
  int id = 0;
  uintptr_t func = 0; // runtime
  uintptr_t site = 0; // runtime
  uintptr_t cont = 0; // runtime resume after stolen bytes
  Mode mode = Mode::Head;
  bool callee_cleans = false; // fake EXIT emits ret stack_bytes
  bool redirect = false; // consume stolen insn(s)/call instead of replaying
  bool unwind_capture = false;  // head hook: store entry snapshot per call
  bool unwind = false;          // addr/call/inst: allow ctx:flow cancel unwind
  uintptr_t unwind_pending = 0; // per-inject buffer for unwind restore data
  bool call_after = false;      // at=call/inst: shift after vs before
  uintptr_t call_target = 0;    // runtime callee VA (at=call)
  int inst_len = 0;             // matched instruction length (at=inst)
  int call_nth = 1;
  int call_cleanup = 0; // callee cleanup bytes for call_args base (after)
  bool call_cleanup_known = false;
  Type ret_type = Type::I32;       // host function return type (head/return)
  Type call_ret_type = Type::Void; // call/inst return value type
  int stack_bytes = 0;             // callee-cleanup amount for EXIT at head
  // Priority chain at a shared site (higher runs first; guard-only
  // injects default 100, mixins/guard-with-callback default 0)
  int priority = 0;
  enum GuardCmp : uint8_t {
    GuardGt,
    GuardGe,
    GuardEq,
    GuardLt,
    GuardLe,
    GuardNe
  };
  struct GuardCheck {
    CellSpec cell;
    uint8_t cmp = GuardEq;
    double value = 0;
    bool has_exit = false;
    bool has_jump = false;
    uintptr_t jump_runtime = 0;
  };
  vector<GuardCheck> guards;
  string stolen_bytes; // owner only: site bytes for chained expect checks
  Inject *chain_next = nullptr;
  Inject *chain_head = nullptr;
  bool chain_owner = false;
  vector<CellSpec> cells;
  sol::function fn;
  bool fn_valid =
      false;       // cached fn.valid() at install (per-call probe otherwise)
  int fn_ref = -1; // registry ref for raw lua_pcall fast path (-1 = sol call)
  // Lua ctx userdata pool: one slot per nesting depth, reused across
  // calls (make_object alloc + GC per bridge call otherwise). Lua
  // callbacks run on the main thread only, so depth below is race-free
  struct CtxSlot {
    BridgeCtx bc;
    sol::object obj;
  };
  vector<std::unique_ptr<CtxSlot>> ctx_pool;
  int ctx_depth = 0;
  string handler;
  // Resolved at install (bridge would otherwise hash-lookup per call);
  // plain field: install validates handler exists before publishing
  WmtkHookHandler handler_fn = nullptr;
  sol::table params;
};

std::vector<std::unique_ptr<Inject>> g_injects;
std::shared_mutex
    g_injects_mutex; // bridge lookup (shared) vs install push (unique)
DWORD g_lua_thread =
    0; // install thread (game main); bridges elsewhere pass through
std::atomic<uint64_t> g_bridge_activity_ms =
    0; // watchdog heartbeat (temp diag)
std::atomic<bool> g_profile_enabled =
    false; // profiler timing gate (off = one relaxed load per bridge call)
std::unordered_map<string, WmtkHookHandler> g_handlers;
std::map<string, std::unique_ptr<uint8_t[]>> g_blocks;
vector<void *> g_allocs;
int g_next_id = 1;

// Id-indexed Inject* array for lock-free bridge lookup (ids sequential
// from 1). Grown under g_injects_mutex (unique) at install; old arrays
// leaked on growth so in-flight readers keep a valid snapshot. Slots
// are never cleared (injects are never removed)
std::atomic<std::atomic<Inject *> *> g_inject_by_id{nullptr};
std::atomic<size_t> g_inject_by_id_cap{0};

// Caller holds g_injects_mutex unique
void publish_inject_locked(Inject *inj) {
  if (inj == nullptr || inj->id <= 0)
    return;
  const size_t need = static_cast<size_t>(inj->id);
  size_t cap = g_inject_by_id_cap.load(std::memory_order_relaxed);
  if (need > cap) {
    size_t ncap = cap != 0 ? cap : 256;
    while (ncap < need)
      ncap *= 2;
    auto *narr = new std::atomic<Inject *>[ncap]();
    if (auto *oarr = g_inject_by_id.load(std::memory_order_relaxed))
      for (size_t i = 0; i < cap; ++i)
        narr[i].store(oarr[i].load(std::memory_order_relaxed),
                      std::memory_order_relaxed);
    g_inject_by_id_cap.store(ncap, std::memory_order_relaxed);
    g_inject_by_id.store(narr, std::memory_order_release);
    cap = ncap;
  }
  auto *arr = g_inject_by_id.load(std::memory_order_relaxed);
  if (arr != nullptr && need <= cap)
    arr[need - 1].store(inj, std::memory_order_release);
}

// --- Profiler timing -------------------------------------------------------
// RAII scope in mixin_bridge: QPC around the whole bridge body (lookup is
// excluded, callback + ctx build + handler included). Nested bridges from
// callbacks calling wmtk.call nest naturally on the stack

int64_t prof_qpc_freq() {
  static const int64_t hz = []() {
    LARGE_INTEGER f{};
    return (QueryPerformanceFrequency(&f) && f.QuadPart > 0) ? f.QuadPart
                                                             : 10000000LL;
  }();
  return hz;
}

uint64_t prof_elapsed_ns(const LARGE_INTEGER &a, const LARGE_INTEGER &b) {
  const int64_t d = b.QuadPart - a.QuadPart;
  if (d <= 0)
    return 0;
  return static_cast<uint64_t>(static_cast<double>(d) * 1000000000.0 /
                               static_cast<double>(prof_qpc_freq()));
}

void prof_record(Inject *inj, uint64_t ns, bool passthrough) {
  if (passthrough) {
    InterlockedIncrement64(reinterpret_cast<LONG64 *>(&inj->prof_passthrough));
    return;
  }
  InterlockedIncrement64(reinterpret_cast<LONG64 *>(&inj->prof_calls));
  InterlockedExchange64(reinterpret_cast<LONG64 *>(&inj->prof_last_ns),
                        static_cast<LONG64>(ns));
  InterlockedAdd64(reinterpret_cast<LONG64 *>(&inj->prof_total_ns),
                   static_cast<LONG64>(ns));
  LONG64 cur = inj->prof_max_ns;
  while (static_cast<uint64_t>(cur) < ns) {
    const LONG64 prev = InterlockedCompareExchange64(
        reinterpret_cast<LONG64 *>(&inj->prof_max_ns), static_cast<LONG64>(ns),
        cur);
    if (prev == cur)
      break;
    cur = prev;
  }
}

struct ProfScope {
  Inject *inj = nullptr;
  LARGE_INTEGER t0{};
  bool on = false;
  bool passthrough = false; // set by bridge on the non-main-thread skip path

  explicit ProfScope(Inject *i) : inj(i) {
    on = inj != nullptr && g_profile_enabled.load(std::memory_order_relaxed);
    if (on)
      QueryPerformanceCounter(&t0);
  }
  ~ProfScope() {
    if (!on || inj == nullptr)
      return;
    LARGE_INTEGER t1{};
    QueryPerformanceCounter(&t1);
    prof_record(inj, prof_elapsed_ns(t0, t1), passthrough);
  }
  ProfScope(const ProfScope &) = delete;
  ProfScope &operator=(const ProfScope &) = delete;
};

int snap_index_of(const string &reg) {
  if (reg == "ebp")
    return kSnapEbp;
  if (reg == "edi")
    return kSnapEdi;
  if (reg == "esi")
    return kSnapEsi;
  if (reg == "ebx")
    return kSnapEbx;
  if (reg == "edx")
    return kSnapEdx;
  if (reg == "ecx")
    return kSnapEcx;
  if (reg == "eax")
    return kSnapEax;
  return -1;
}

Type parse_type(const string &s) {
  if (s == "void")
    return Type::Void;
  if (s == "u8" || s == "bool" || s == "uchar")
    return Type::U8;
  if (s == "i8")
    return Type::I8;
  if (s == "u16")
    return Type::U16;
  if (s == "i16")
    return Type::I16;
  if (s == "u32")
    return Type::U32;
  if (s == "ptr")
    return Type::Ptr;
  if (s == "f32" || s == "float")
    return Type::F32;
  if (s == "f64" || s == "double")
    return Type::F64;
  if (s == "i64")
    return Type::I64;
  if (s == "u64")
    return Type::U64;
  return Type::I32;
}

int type_size(Type t) {
  switch (t) {
  case Type::F64:
  case Type::I64:
  case Type::U64:
    return 8;
  case Type::U16:
  case Type::I16:
    return 2;
  case Type::U8:
  case Type::I8:
    return 1;
  default:
    return 4;
  }
}

Conv parse_conv(const string &s) {
  if (s == "thiscall")
    return Conv::Thiscall;
  if (s == "stdcall")
    return Conv::Stdcall;
  if (s == "fastcall")
    return Conv::Fastcall;
  return Conv::Cdecl;
}

double read_typed(uintptr_t addr, Type t) {
  switch (t) {
  case Type::U8: {
    uint8_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::I8: {
    int8_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::U16: {
    uint16_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::I16: {
    int16_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::U32:
  case Type::Ptr: {
    uint32_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::I32: {
    int32_t v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::F32: {
    float v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::F64: {
    double v = 0;
    return mem_read(addr, v) ? v : 0;
  }
  case Type::I64: {
    int64_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0;
  }
  case Type::U64: {
    uint64_t v = 0;
    return mem_read(addr, v) ? static_cast<double>(v) : 0;
  }
  default:
    return 0;
  }
}

bool write_typed(uintptr_t addr, Type t, const sol::object &v) {
  double d = 0;
  if (v.is<bool>())
    d = v.as<bool>() ? 1 : 0;
  else if (v.is<double>())
    d = v.as<double>();
  else if (v.is<int64_t>())
    d = static_cast<double>(v.as<int64_t>());
  else
    return false;
  switch (t) {
  case Type::U8:
    return mem_write<uint8_t>(addr, static_cast<uint8_t>(d));
  case Type::I8:
    return mem_write<int8_t>(addr, static_cast<int8_t>(d));
  case Type::U16:
    return mem_write<uint16_t>(addr, static_cast<uint16_t>(d));
  case Type::I16:
    return mem_write<int16_t>(addr, static_cast<int16_t>(d));
  case Type::U32:
  case Type::Ptr:
    return mem_write<uint32_t>(addr, static_cast<uint32_t>(d));
  case Type::I32:
    return mem_write<int32_t>(addr, static_cast<int32_t>(d));
  case Type::F32:
    return mem_write<float>(addr, static_cast<float>(d));
  case Type::F64:
    return mem_write<double>(addr, d);
  case Type::I64:
    return mem_write<int64_t>(addr, static_cast<int64_t>(d));
  case Type::U64:
    return mem_write<uint64_t>(addr, static_cast<uint64_t>(d));
  default:
    return false;
  }
}

// Preferred VA (compiled-in registry) -> runtime address
uintptr_t runtime_of_pref(uintptr_t pref) {
  if (pref == 0 || !we::resolve_exe_module())
    return 0;
  return addr_of(we::at(pref));
}

// Runtime address inside the exe image -> preferred VA (0x400000-based)
uintptr_t pref_of_runtime(uintptr_t rt) {
  const uintptr_t base = we::g_exe_base;
  const uintptr_t size = we::g_exe_size;
  if (base != 0 && size != 0 && rt >= base && rt < base + size)
    return 0x400000 + (rt - base);
  return rt;
}

// --- error log context helpers ---------------------------------------------

const char *mode_name_cstr(Mode m) {
  switch (m) {
  case Mode::Head:
    return "head";
  case Mode::Return:
    return "return";
  case Mode::Addr:
    return "addr";
  case Mode::Call:
    return "call";
  case Mode::Inst:
    return "inst";
  }
  return "?";
}

const char *conv_name_cstr(Conv c) {
  switch (c) {
  case Conv::Cdecl:
    return "cdecl";
  case Conv::Thiscall:
    return "thiscall";
  case Conv::Stdcall:
    return "stdcall";
  case Conv::Fastcall:
    return "fastcall";
  }
  return "?";
}

const char *type_name_cstr(Type t) {
  switch (t) {
  case Type::Void:
    return "void";
  case Type::U8:
    return "u8";
  case Type::I8:
    return "i8";
  case Type::U16:
    return "u16";
  case Type::I16:
    return "i16";
  case Type::U32:
    return "u32";
  case Type::I32:
    return "i32";
  case Type::Ptr:
    return "ptr";
  case Type::F32:
    return "f32";
  case Type::F64:
    return "f64";
  case Type::I64:
    return "i64";
  case Type::U64:
    return "u64";
  }
  return "?";
}

string hex_bytes(const string &s, size_t max = 32) {
  string out;
  const size_t n = std::min(s.size(), max);
  for (size_t i = 0; i < n; ++i) {
    if (i != 0)
      out += ' ';
    out += fmt::format("{:02X}", static_cast<unsigned char>(s[i]));
  }
  if (s.size() > max)
    out += fmt::format(" ...(+{})", s.size() - max);
  return out;
}

string lua_traceback_str(lua_State *L, int level = 1) {
  return lua_state::traceback_str(L, level);
}

string describe_lua_obj_impl(const sol::object &o, int depth) {
  if (!o.valid())
    return "nil";
  switch (o.get_type()) {
  case sol::type::none:
    return "none";
  case sol::type::lua_nil:
    return "nil";
  case sol::type::boolean:
    return o.as<bool>() ? "bool(true)" : "bool(false)";
  case sol::type::number: {
    double d = o.as<double>();
    return fmt::format("number({:g} / 0x{:X})", d,
                       static_cast<uint32_t>(static_cast<int64_t>(d)));
  }
  case sol::type::string: {
    string s = o.as<string>();
    if (s.size() > 200)
      s = s.substr(0, 200) + "...";
    return "string('" + s + "')";
  }
  case sol::type::function:
    return "function";
  case sol::type::userdata:
    return "userdata";
  case sol::type::thread:
    return "thread";
  case sol::type::lightuserdata:
    return "lightuserdata";
  case sol::type::table: {
    if (depth > 1)
      return "table{...}";
    sol::table t = o.as<sol::table>();
    string fields;
    const char *keys[] = {"name",   "address", "type", "struct", "field",
                          "offset", "conv",    "this", "ret"};
    for (const char *k : keys) {
      sol::object v = t[k];
      if (!v.valid())
        continue;
      if (!fields.empty())
        fields += ',';
      fields += k;
      fields += '=';
      fields += describe_lua_obj_impl(v, depth + 1);
    }
    if (fields.empty()) {
      string ks;
      int n = 0;
      for (auto &kv : t) {
        if (n >= 8) {
          ks += ",...";
          break;
        }
        if (!ks.empty())
          ks += ',';
        ks += describe_lua_obj_impl(sol::object(kv.first), depth + 1);
        ++n;
      }
      fields = "keys{" + ks + "}";
    }
    return "table{" + fields + "}";
  }
  default:
    return "other";
  }
}

string describe_lua_obj(const sol::object &o) {
  try {
    return describe_lua_obj_impl(o, 0);
  } catch (...) {
    return "<unprintable>";
  }
}

string inject_summary(const Inject &inj) {
  string out = fmt::format(
      "mixin id={} label='{}' mode={} func=0x{:X} site=0x{:X} cont=0x{:X} "
      "priority={} redirect={} ret={} stack_bytes={} handler='{}'",
      inj.id, inj.label, mode_name_cstr(inj.mode), pref_of_runtime(inj.func),
      pref_of_runtime(inj.site), pref_of_runtime(inj.cont), inj.priority,
      inj.redirect, type_name_cstr(inj.ret_type), inj.stack_bytes, inj.handler);
  if (inj.mode == Mode::Call || inj.mode == Mode::Inst) {
    out += fmt::format(" shift={} nth={} call_target=0x{:X}",
                       inj.call_after ? "after" : "before", inj.call_nth,
                       pref_of_runtime(inj.call_target));
  }
  if (inj.fn_valid)
    out += " fn=lua";
  return out;
}

// Lua target arg: string name (unique registry lookup), var/field
// descriptor table, or number (preferred VA)
uintptr_t resolve_target(const sol::object &target, const char *what) {
  if (target.is<sol::table>()) {
    sol::table t = target.as<sol::table>();
    sol::object addr_o = t["address"];
    sol::object name_o = t["name"];
    if (!addr_o.valid() && name_o.valid() && name_o.is<string>()) {
      string name = name_o.as<string>();
      uintptr_t pref = we::resolve_named_va(name.c_str());
      if (pref == 0)
        throw sol::error(string("mixin: ") + what + " name '" + name +
                         "' not found or ambiguous (" +
                         describe_lua_obj(target) + ")");
      return runtime_of_pref(pref);
    }
  }
  if (target.is<string>()) {
    string name = target.as<string>();
    uintptr_t pref = we::resolve_named_va(name.c_str());
    if (pref == 0)
      throw sol::error(string("mixin: ") + what + " name '" + name +
                       "' not found or ambiguous (" + describe_lua_obj(target) +
                       ")");
    return runtime_of_pref(pref);
  }
  uintptr_t n = as_addr(target);
  if (n == 0)
    throw sol::error(string("mixin: ") + what + " needs name or address (got " +
                     describe_lua_obj(target) + ")");
  // Numbers are preferred VAs inside the exe image; runtime addresses
  // (in-image when rebased, or heap/vtable pointers outside it) pass
  // through unchanged - wmtk.call targets include vtable slot34 fns
  const uintptr_t base = we::g_exe_base;
  const uintptr_t size = we::g_exe_size;
  if (size != 0 && n >= base && n < base + size)
    return n;
  if (size != 0 && n >= 0x400000 && n - 0x400000 < size)
    return runtime_of_pref(n);
  return n;
}

string spec_str(const sol::table &spec, const char *key, const char *def) {
  sol::object o = spec[key];
  return o.is<string>() ? o.as<string>() : string(def);
}

int64_t spec_num(const sol::table &spec, const char *key, int64_t def) {
  sol::object o = spec[key];
  if (o.is<double>())
    return static_cast<int64_t>(o.as<double>());
  if (o.is<int64_t>())
    return o.as<int64_t>();
  return def;
}

// table_proxy::get_type() yields type::none (not lua_nil) for missing keys;
// presence must go through sol::object conversion + valid()
bool spec_has(const sol::table &spec, const char *key) {
  sol::object o = spec[key];
  return o.valid();
}

string describe_spec_subtable(const sol::table &spec, const char *key,
                              size_t cap = 600) {
  sol::object o = spec[key];
  if (!o.valid())
    return string();
  if (!o.is<sol::table>())
    return describe_lua_obj(o);
  sol::table t = o.as<sol::table>();
  string out = "{";
  for (auto &kv : t) {
    if (out.size() > cap) {
      out += ",...";
      break;
    }
    if (out.size() > 1)
      out += ',';
    out += describe_lua_obj(sol::object(kv.first));
    out += ':';
    out += describe_lua_obj(sol::object(kv.second));
  }
  out += '}';
  return out;
}

string describe_spec_for_log(const sol::table &spec, const sol::object &target,
                             const sol::function &fn, const string &handler,
                             bool is_guard) {
  try {
    string out = "target=" + describe_lua_obj(target);
    out += fn.valid() ? " fn=lua" : " fn=none";
    out += " handler='" + handler + "'";
    out += is_guard ? " guard=true" : " guard=false";
    out += " resolved_site=";
    try {
      uintptr_t rt = resolve_target(target, "target");
      out += fmt::format("0x{:X}", pref_of_runtime(rt));
    } catch (const std::exception &e) {
      out += string("unresolved(") + e.what() + ")";
    } catch (...) {
      out += "unresolved";
    }
    string keys;
    for (auto &kv : spec) {
      if (keys.size() > 300) {
        keys += ",...";
        break;
      }
      if (!keys.empty())
        keys += ',';
      keys += describe_lua_obj(sol::object(kv.first));
    }
    out += " keys=[" + keys + "]";
    const char *keys_list[] = {"at",  "addr",       "target",   "shift",
                               "nth", "expect_len", "priority", "conv",
                               "ret", "call_ret",   "redirect", "unwind"};
    for (const char *k : keys_list) {
      if (!spec_has(spec, k))
        continue;
      out += fmt::format(" {}={}", k, describe_lua_obj(spec[k]));
    }
    sol::object exp = spec["expect"];
    if (exp.valid()) {
      if (exp.is<string>()) {
        string s = exp.as<string>();
        bool printable = true;
        for (unsigned char c : s)
          if (c < 0x20 || c > 0x7e)
            printable = false;
        out += printable ? " expect_asm='" + s + "'"
                         : " expect_hex=[" + hex_bytes(s) + "]";
      } else {
        out += " expect=" + describe_lua_obj(exp);
      }
    }
    const char *subkeys[] = {"args", "call_args", "locals", "fields", "guard"};
    for (const char *k : subkeys) {
      if (!spec_has(spec, k))
        continue;
      out += fmt::format(" {}={}", k, describe_spec_subtable(spec, k));
    }
    return out;
  } catch (...) {
    return "spec=<unprintable>";
  }
}

string trim_copy(const string &s) {
  size_t b = s.find_first_not_of(" \t\r\n");
  if (b == string::npos)
    return string();
  size_t e = s.find_last_not_of(" \t\r\n");
  return s.substr(b, e - b + 1);
}

string lower_copy(const string &s) {
  string out = s;
  for (char &c : out)
    c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return out;
}

bool parse_i64_full(const string &s, int64_t &out) {
  if (s.empty())
    return false;
  char *end = nullptr;
  long long v = std::strtoll(s.c_str(), &end, 0);
  if (end != s.c_str() + s.size())
    return false;
  out = static_cast<int64_t>(v);
  return true;
}

bool parse_u64_full(const string &s, uint64_t &out) {
  if (s.empty() || s[0] == '-')
    return false;
  char *end = nullptr;
  unsigned long long v = std::strtoull(s.c_str(), &end, 0);
  if (end != s.c_str() + s.size())
    return false;
  out = static_cast<uint64_t>(v);
  return true;
}

// Numeric VA as in resolve_target: preferred-image VA -> runtime, else as-is
uintptr_t resolve_numeric_va(uint64_t v) {
  const uintptr_t base = we::g_exe_base;
  const uintptr_t size = we::g_exe_size;
  if (size != 0 && v >= base && v < base + size)
    return static_cast<uintptr_t>(v);
  if (size != 0 && v >= 0x400000 && v - 0x400000 < size)
    return runtime_of_pref(static_cast<uintptr_t>(v));
  return static_cast<uintptr_t>(v);
}

string type_str_of(const sol::table &t) {
  sol::object o = t["type"];
  return o.is<string>() ? o.as<string>() : string("i32");
}

// "esp+0x10" / "ebp-0x20" -> {is_ebp, byte offset}
bool parse_stack_ref(const string &s, bool &is_ebp, int64_t &off) {
  if (s.rfind("esp", 0) == 0) {
    is_ebp = false;
    off = s.size() > 3 ? std::stoll(s.substr(3), nullptr, 0) : 0;
    return true;
  }
  if (s.rfind("ebp", 0) == 0) {
    is_ebp = true;
    off = s.size() > 3 ? std::stoll(s.substr(3), nullptr, 0) : 0;
    return true;
  }
  return false;
}

uintptr_t orig_esp_of(const BridgeCtx &b) { return b.meta[kMetaOrigEsp]; }

uintptr_t cell_addr(const BridgeCtx &b, const CellSpec &c) {
  switch (c.kind) {
  case CellSpec::Arg:
    return orig_esp_of(b) + 4 + static_cast<uintptr_t>(c.off);
  case CellSpec::CallArg: {
    // arg0 at esp at callsite; after callee-clean call, esp moved by cleanup
    int64_t base = static_cast<int64_t>(orig_esp_of(b)) + c.off;
    if (b.inj->mode == Mode::Call && b.inj->call_after &&
        b.inj->call_cleanup_known)
      base -= b.inj->call_cleanup;
    return static_cast<uintptr_t>(base);
  }
  case CellSpec::Reg:
    return reinterpret_cast<uintptr_t>(&b.snap[c.reg_snap]);
  case CellSpec::StackEsp:
    return orig_esp_of(b) + static_cast<uintptr_t>(c.off);
  case CellSpec::StackEbp:
    return static_cast<uintptr_t>(b.snap[kSnapEbp]) +
           static_cast<uintptr_t>(c.off);
  case CellSpec::FieldThis:
    return static_cast<uintptr_t>(b.snap[kSnapEcx]) +
           static_cast<uintptr_t>(c.off);
  case CellSpec::FieldArg: {
    uint32_t base = 0;
    mem_read<uint32_t>(
        orig_esp_of(b) + 4 + static_cast<uint32_t>(c.base_arg_off), base);
    return static_cast<uintptr_t>(base) + static_cast<uintptr_t>(c.off);
  }
  case CellSpec::Global: {
    uintptr_t pref = we::resolve_named_va(c.global_name.c_str());
    if (pref == 0)
      return 0;
    uintptr_t var = runtime_of_pref(pref);
    uintptr_t obj = 0;
    mem_read(var, obj);
    return obj + static_cast<uintptr_t>(c.off);
  }
  }
  return 0;
}

string cell_value_desc(const BridgeCtx &b, const CellSpec &c) {
  const uintptr_t a = cell_addr(b, c);
  const double v = read_typed(a, c.type);
  switch (c.type) {
  case Type::F32:
  case Type::F64:
    return fmt::format("{}={:g}", c.name, v);
  case Type::I32:
    return fmt::format("{}={:d}", c.name, static_cast<int32_t>(v));
  case Type::U32:
  case Type::Ptr:
    return fmt::format("{}={} (0x{:08X})", c.name, static_cast<uint32_t>(v),
                       static_cast<uint32_t>(v));
  case Type::U8:
  case Type::I8:
  case Type::U16:
  case Type::I16:
  case Type::I64:
  case Type::U64:
  default:
    return fmt::format("{}={:g}", c.name, v);
  }
}

string bridge_summary(const BridgeCtx &b) {
  const Inject &inj = *b.inj;
  string out = inject_summary(inj);
  out +=
      fmt::format(" regs[eax=0x{:08X} ecx=0x{:08X} edx=0x{:08X} ebx=0x{:08X} "
                  "esi=0x{:08X} edi=0x{:08X} ebp=0x{:08X} esp=0x{:08X} "
                  "eflags=0x{:08X}]",
                  b.snap[kSnapEax], b.snap[kSnapEcx], b.snap[kSnapEdx],
                  b.snap[kSnapEbx], b.snap[kSnapEsi], b.snap[kSnapEdi],
                  b.snap[kSnapEbp], orig_esp_of(b), b.snap[kSnapFlags]);
  if (!inj.cells.empty()) {
    out += " cells{";
    for (size_t i = 0; i < inj.cells.size(); ++i) {
      if (i != 0)
        out += ' ';
      out += cell_value_desc(b, inj.cells[i]);
    }
    out += '}';
  }
  out += " stack[";
  for (int i = 0; i < 6; ++i) {
    uint32_t w = 0;
    if (!mem_read<uint32_t>(orig_esp_of(b) + static_cast<uintptr_t>(i) * 4, w))
      break;
    if (i != 0)
      out += ',';
    out += fmt::format("+0x{:X}:0x{:08X}", i * 4, w);
  }
  out += ']';
  return out;
}

const CellSpec *find_cell(const Inject &inj, const string &name) {
  for (const auto &c : inj.cells)
    if (c.name == name)
      return &c;
  return nullptr;
}

Type value_ret_type(const Inject &inj) {
  return (inj.mode == Mode::Call || inj.mode == Mode::Inst) ? inj.call_ret_type
                                                            : inj.ret_type;
}

void set_ret_value_as(BridgeCtx &b, const sol::object &v, Type rt) {
  double d = v.is<bool>()     ? (v.as<bool>() ? 1 : 0)
             : v.is<double>() ? v.as<double>()
                              : static_cast<double>(as_addr(v));
  switch (rt) {
  case Type::F64: {
    double x = d;
    uint64_t bits = 0;
    std::memcpy(&bits, &x, 8);
    b.meta[kMetaRetLo] = static_cast<uint32_t>(bits);
    b.meta[kMetaRetHi] = static_cast<uint32_t>(bits >> 32);
    break;
  }
  case Type::I64:
  case Type::U64: {
    uint64_t bits = static_cast<uint64_t>(static_cast<int64_t>(d));
    b.meta[kMetaRetLo] = static_cast<uint32_t>(bits);
    b.meta[kMetaRetHi] = static_cast<uint32_t>(bits >> 32);
    break;
  }
  case Type::F32: {
    float x = static_cast<float>(d);
    std::memcpy(&b.meta[kMetaRetLo], &x, 4);
    b.meta[kMetaRetHi] = 0;
    break;
  }
  default:
    b.meta[kMetaRetLo] = static_cast<uint32_t>(static_cast<int64_t>(d));
    b.meta[kMetaRetHi] = 0;
    break;
  }
  b.meta[kMetaHasRet] = 1;
}

void set_ret_value(BridgeCtx &b, const sol::object &v) {
  set_ret_value_as(b, v, value_ret_type(*b.inj));
}

double get_ret_value(const BridgeCtx &b) {
  switch (value_ret_type(*b.inj)) {
  case Type::F64: {
    uint64_t bits =
        b.meta[kMetaRetLo] | (static_cast<uint64_t>(b.meta[kMetaRetHi]) << 32);
    double x = 0;
    std::memcpy(&x, &bits, 8);
    return x;
  }
  case Type::I64:
    return static_cast<double>(static_cast<int64_t>(
        b.meta[kMetaRetLo] |
        (static_cast<uint64_t>(b.meta[kMetaRetHi]) << 32)));
  case Type::F32: {
    float x = 0;
    std::memcpy(&x, &b.meta[kMetaRetLo], 4);
    return x;
  }
  case Type::I32:
    return static_cast<int32_t>(b.meta[kMetaRetLo]);
  default:
    return b.meta[kMetaRetLo];
  }
}

bool write_named(BridgeCtx &b, const string &key, const sol::object &v) {
  if (key == "ret") {
    set_ret_value(b, v);
    return true;
  }
  if (key == "this") {
    b.snap[kSnapEcx] = static_cast<uint32_t>(as_addr(v));
    return true;
  }
  const CellSpec *c = find_cell(*b.inj, key);
  if (c == nullptr)
    return false;
  uintptr_t addr = cell_addr(b, *c);
  return addr != 0 && write_typed(addr, c->type, v);
}

// --- unwind snapshots (head capture, interior restore) -------------------

struct UnwindSnap {
  uint32_t func = 0;
  uint32_t entry_esp = 0;
  uint32_t ret_addr = 0;
  uint32_t ebx = 0, esi = 0, edi = 0, ebp = 0, eflags = 0;
  uint32_t cleanup = 0;
};
struct UnwindTls {
  UnwindSnap snaps[64];
  int depth = 0;
};
struct UnwindPending {
  uint32_t ebx, esi, edi, ebp, eflags, new_esp, eip;
};

DWORD g_unwind_tls = TLS_OUT_OF_INDEXES;

UnwindTls *unwind_tls() {
  DWORD idx = g_unwind_tls;
  if (idx == TLS_OUT_OF_INDEXES) {
    DWORD n = TlsAlloc();
    if (n == TLS_OUT_OF_INDEXES)
      return nullptr;
    if (InterlockedCompareExchange(reinterpret_cast<LONG *>(&g_unwind_tls),
                                   static_cast<LONG>(n),
                                   static_cast<LONG>(TLS_OUT_OF_INDEXES)) !=
        static_cast<LONG>(TLS_OUT_OF_INDEXES))
      TlsFree(n);
    idx = g_unwind_tls;
  }
  if (idx == TLS_OUT_OF_INDEXES)
    return nullptr;
  auto *p = static_cast<UnwindTls *>(TlsGetValue(idx));
  if (p == nullptr) {
    p = static_cast<UnwindTls *>(std::calloc(1, sizeof(UnwindTls)));
    if (p != nullptr)
      TlsSetValue(idx, p);
  }
  return p;
}

void unwind_capture_snap(uint32_t func, uint32_t entry_esp, uint32_t ret_addr,
                         uint32_t ebx, uint32_t esi, uint32_t edi, uint32_t ebp,
                         uint32_t eflags, uint32_t cleanup) {
  UnwindTls *t = unwind_tls();
  if (t == nullptr)
    return;
  while (t->depth > 0 && t->snaps[t->depth - 1].entry_esp <= entry_esp)
    --t->depth;
  if (t->depth >= 64)
    return;
  UnwindSnap &s = t->snaps[t->depth++];
  s.func = func;
  s.entry_esp = entry_esp;
  s.ret_addr = ret_addr;
  s.ebx = ebx;
  s.esi = esi;
  s.edi = edi;
  s.ebp = ebp;
  s.eflags = eflags;
  s.cleanup = cleanup;
}

const UnwindSnap *unwind_find_snap(uint32_t func, uint32_t cur_esp) {
  UnwindTls *t = unwind_tls();
  if (t == nullptr)
    return nullptr;
  for (int i = t->depth - 1; i >= 0; --i) {
    const UnwindSnap &s = t->snaps[i];
    if (s.func != func)
      continue;
    if (s.entry_esp < cur_esp || s.entry_esp - cur_esp > 0x200000)
      continue;
    return &s;
  }
  return nullptr;
}

struct MixinCtx {
  BridgeCtx *b; // into Inject::CtxSlot (stable, pool-owned)
};

sol::object ctx_index(MixinCtx &self, const string &key) {
  BridgeCtx &b = *self.b;
  sol::state_view lua = theLua();
  if (key == "this")
    return sol::make_object(lua, static_cast<double>(b.snap[kSnapEcx]));
  if (key == "return_addr") {
    if (b.inj->mode == Mode::Call || b.inj->mode == Mode::Inst)
      return sol::make_object(lua, static_cast<double>(b.inj->cont));
    uint32_t ra = 0;
    mem_read<uint32_t>(orig_esp_of(b), ra);
    return sol::make_object(lua, static_cast<double>(ra));
  }
  if (key == "mi") {
    sol::table mi = lua.create_table();
    mi["mode"] = static_cast<int>(b.inj->mode);
    mi["priority"] = b.inj->priority;
    mi["redirect"] = b.inj->redirect;
    mi["site"] = static_cast<double>(b.inj->site);
    mi["func"] = static_cast<double>(b.inj->func);
    mi["cont"] = static_cast<double>(b.inj->cont);
    mi["id"] = b.inj->id;
    mi["label"] = b.inj->label;
    if (b.inj->mode == Mode::Call || b.inj->mode == Mode::Inst) {
      mi["shift"] = b.inj->call_after ? "after" : "before";
      mi["nth"] = b.inj->call_nth;
      if (b.inj->mode == Mode::Call)
        mi["call_target"] = static_cast<double>(b.inj->call_target);
    }
    return sol::make_object(lua, mi);
  }
  if (key == "ret")
    return sol::make_object(lua, get_ret_value(b));
  if (key == "params" && b.inj->params.valid())
    return sol::make_object(lua, b.inj->params);
  const CellSpec *c = find_cell(*b.inj, key);
  if (c == nullptr)
    return sol::make_object(lua, sol::nil);
  double v = read_typed(cell_addr(b, *c), c->type);
  return sol::make_object(lua, v);
}

void ctx_new_index(MixinCtx &self, const string &key, const sol::object &v) {
  (void)write_named(*self.b, key, v);
}

void ctx_cancel(MixinCtx &self, sol::optional<double> v) {
  BridgeCtx &b = *self.b;
  if (b.inj->mode == Mode::Addr) {
    SPDLOG_ERROR("wmtk.mixin: cancel only valid at head/return/call/inst "
                 "hooks ({})",
                 bridge_summary(b));
    return;
  }
  if (b.inj->mode == Mode::Inst) {
    if (b.inj->call_after) {
      SPDLOG_ERROR("wmtk.mixin: cancel at inst only valid shift=before ({})",
                   bridge_summary(b));
      return;
    }
    if (v.has_value())
      set_ret_value(b, sol::make_object(theLua(), v.value()));
    b.meta[kMetaAction] = WMTK_ACT_SKIP_CALL;
    return;
  }
  if (b.inj->mode == Mode::Call) {
    if (b.inj->call_after) {
      SPDLOG_ERROR("wmtk.mixin: cancel at call only valid shift=before ({})",
                   bridge_summary(b));
      return;
    }
    if (v.has_value())
      set_ret_value(b, sol::make_object(theLua(), v.value()));
    b.meta[kMetaAction] = WMTK_ACT_SKIP_CALL;
    return;
  }
  if (v.has_value())
    set_ret_value(b, sol::make_object(theLua(), v.value()));
  if (b.inj->mode == Mode::Head)
    b.meta[kMetaAction] = WMTK_ACT_EXIT;
}

void ctx_exit(MixinCtx &self, const sol::object &target,
              sol::optional<double> v) {
  BridgeCtx &b = *self.b;
  if (!target.valid()) {
    if (b.inj->mode == Mode::Head || b.inj->mode == Mode::Return) {
      ctx_cancel(self, v);
      return;
    }
    SPDLOG_ERROR("wmtk.mixin: ctx:exit at addr/call/inst needs target addr "
                 "(target={}, {})",
                 describe_lua_obj(target), bridge_summary(b));
    return;
  }
  uintptr_t t = 0;
  try {
    t = resolve_target(target, "exit target");
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: ctx:exit failed: {} (target={}, {})", e.what(),
                 describe_lua_obj(target), bridge_summary(b));
    return;
  }
  if (v.has_value())
    set_ret_value(b, sol::make_object(theLua(), v.value()));
  b.meta[kMetaAction] = WMTK_ACT_JUMP;
  b.meta[kMetaTarget] = static_cast<uint32_t>(t);
}

void ctx_flow(MixinCtx &self, const sol::object &opts) {
  BridgeCtx &b = *self.b;
  bool has_addr = false, has_ret = false;
  sol::object addr_o, ret_o;
  if (opts.valid()) {
    if (!opts.is<sol::table>()) {
      SPDLOG_ERROR("wmtk.mixin: ctx:flow expects options table (got {}, {})",
                   describe_lua_obj(opts), bridge_summary(b));
      return;
    }
    sol::table t = opts.as<sol::table>();
    addr_o = t["addr"];
    ret_o = t["ret"];
    has_addr = addr_o.valid();
    has_ret = ret_o.valid();
  }
  if (!has_addr) {
    const Mode m = b.inj->mode;
    if (m == Mode::Head || m == Mode::Return) {
      if (!has_ret) {
        ctx_cancel(self, sol::nullopt);
        return;
      }
      double val = 0;
      if (ret_o.is<double>())
        val = ret_o.as<double>();
      else if (ret_o.is<bool>())
        val = ret_o.as<bool>() ? 1 : 0;
      else {
        SPDLOG_ERROR("wmtk.mixin: ctx:flow ret must be numeric (ret={}, {})",
                     describe_lua_obj(ret_o), bridge_summary(b));
        return;
      }
      ctx_cancel(self, val);
      return;
    }
    if (!b.inj->unwind || b.inj->unwind_pending == 0) {
      SPDLOG_ERROR("wmtk.mixin: ctx:flow cancel at addr/call/inst needs "
                   "unwind=true ({})",
                   bridge_summary(b));
      return;
    }
    uint32_t cur_esp = static_cast<uint32_t>(orig_esp_of(b));
    const UnwindSnap *s =
        unwind_find_snap(static_cast<uint32_t>(b.inj->func), cur_esp);
    if (s == nullptr) {
      SPDLOG_ERROR("wmtk.mixin: ctx:flow no active head snapshot for 0x{:X} "
                   "({})",
                   pref_of_runtime(b.inj->func), bridge_summary(b));
      return;
    }
    if (has_ret)
      set_ret_value_as(b, ret_o, b.inj->ret_type);
    auto *p = ptr_at<UnwindPending>(b.inj->unwind_pending);
    p->ebx = s->ebx;
    p->esi = s->esi;
    p->edi = s->edi;
    p->ebp = s->ebp;
    p->eflags = s->eflags;
    p->new_esp = s->entry_esp + 4 + s->cleanup;
    p->eip = s->ret_addr;
    b.meta[kMetaAction] = WMTK_ACT_UNWIND;
    return;
  }
  uintptr_t t = 0;
  try {
    t = resolve_target(addr_o, "flow addr");
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: ctx:flow addr failed: {} (addr={}, {})", e.what(),
                 describe_lua_obj(addr_o), bridge_summary(b));
    return;
  }
  if (has_ret)
    set_ret_value(b, ret_o);
  b.meta[kMetaAction] = WMTK_ACT_JUMP;
  b.meta[kMetaTarget] = static_cast<uint32_t>(t);
}

void ctx_jump(MixinCtx &self, const sol::object &target,
              sol::optional<double> off) {
  uintptr_t t = 0;
  try {
    t = resolve_target(target, "jump target");
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: ctx:jump failed: {} (target={}, {})", e.what(),
                 describe_lua_obj(target), bridge_summary(*self.b));
    return;
  }
  if (off.has_value())
    t += static_cast<uintptr_t>(static_cast<int64_t>(off.value()));
  self.b->meta[kMetaAction] = WMTK_ACT_JUMP;
  self.b->meta[kMetaTarget] = static_cast<uint32_t>(t);
}

void ctx_set(MixinCtx &self, const string &name, const sol::object &v) {
  (void)write_named(*self.b, name, v);
}

// --- Raw ctx __index/__new_index -------------------------------------------
// Bypass sol usertype dispatch (per-access object/string conversions) on
// the hot field path. Method names and unknown keys delegate to the
// original sol __index (saved at register_all) so bound methods and
// shadowing semantics stay identical
int g_ctx_orig_index_ref = 0;

// lua_pcall msgh for raw callback path: error object -> traceback string
int ctx_traceback_msgh(lua_State *L) { return lua_state::traceback_msgh(L); }

int ctx_index_delegate(lua_State *L) {
  lua_rawgeti(L, LUA_REGISTRYINDEX, g_ctx_orig_index_ref);
  lua_pushvalue(L, 1);
  lua_pushvalue(L, 2);
  if (lua_pcall(L, 2, 1, 0) != 0) {
    lua_pop(L, 1);
    lua_pushnil(L);
  }
  return 1;
}

int ctx_index_raw(lua_State *L) {
  // sol stores usertype values after an alignment prefix inside the
  // userdata: lua_touserdata points at the prefix, not the object --
  // extract through sol (crash-verified with host soltest)
  auto *self = sol::stack::get<MixinCtx *>(L, 1);
  const char *key = lua_tostring(L, 2);
  if (self == nullptr || self->b == nullptr || key == nullptr) {
    lua_pushnil(L);
    return 1;
  }
  BridgeCtx &b = *self->b;
  // method names shadow cells (sol usertype order): delegate
  if (std::strcmp(key, "cancel") == 0 || std::strcmp(key, "exit") == 0 ||
      std::strcmp(key, "jump") == 0 || std::strcmp(key, "set") == 0 ||
      std::strcmp(key, "flow") == 0)
    return ctx_index_delegate(L);
  if (std::strcmp(key, "this") == 0) {
    lua_pushnumber(L, b.snap[kSnapEcx]);
    return 1;
  }
  if (std::strcmp(key, "return_addr") == 0) {
    if (b.inj->mode == Mode::Call || b.inj->mode == Mode::Inst) {
      lua_pushnumber(L, static_cast<double>(b.inj->cont));
    } else {
      uint32_t ra = 0;
      mem_read<uint32_t>(orig_esp_of(b), ra);
      lua_pushnumber(L, ra);
    }
    return 1;
  }
  if (std::strcmp(key, "mi") == 0) {
    sol::table mi = theLua().create_table();
    mi["mode"] = static_cast<int>(b.inj->mode);
    mi["priority"] = b.inj->priority;
    mi["redirect"] = b.inj->redirect;
    mi["site"] = static_cast<double>(b.inj->site);
    mi["func"] = static_cast<double>(b.inj->func);
    mi["cont"] = static_cast<double>(b.inj->cont);
    mi["id"] = b.inj->id;
    mi["label"] = b.inj->label;
    if (b.inj->mode == Mode::Call || b.inj->mode == Mode::Inst) {
      mi["shift"] = b.inj->call_after ? "after" : "before";
      mi["nth"] = b.inj->call_nth;
      if (b.inj->mode == Mode::Call)
        mi["call_target"] = static_cast<double>(b.inj->call_target);
    }
    mi.push();
    return 1;
  }
  if (std::strcmp(key, "ret") == 0) {
    lua_pushnumber(L, get_ret_value(b));
    return 1;
  }
  if (std::strcmp(key, "params") == 0 && b.inj->params.valid()) {
    b.inj->params.push();
    return 1;
  }
  const CellSpec *c = find_cell(*b.inj, key);
  if (c == nullptr)
    return ctx_index_delegate(L);
  lua_pushnumber(L, read_typed(cell_addr(b, *c), c->type));
  return 1;
}

int ctx_new_index_raw(lua_State *L) {
  auto *self = sol::stack::get<MixinCtx *>(L, 1);
  const char *key = lua_tostring(L, 2);
  if (self != nullptr && self->b != nullptr && key != nullptr) {
    sol::object v(L, 3);
    (void)write_named(*self->b, key, v);
  }
  return 0;
}

// --- trampoline builder -------------------------------------------------

struct CaveBuilder {
  string code;
  uintptr_t at = 0;
  std::map<string, size_t> labels;
  vector<std::pair<size_t, string>> fixups; // opcode pos -> label

  void bytes(const char *s, size_t n) { code.append(s, n); }
  void byte(uint8_t x) { code.push_back(static_cast<char>(x)); }
  void label(const string &name) { labels[name] = code.size(); }
  void jcc(uint8_t cc2, const string &target) {
    fixups.emplace_back(code.size(),
                        target); // len patched in finish via opcode
    code.push_back('\x0F');
    code.push_back(static_cast<char>(cc2));
    code += string(4, '\0');
  }
  void jmp_label(const string &target) {
    fixups.emplace_back(code.size(), target);
    code.push_back('\xE9');
    code += string(4, '\0');
  }
  void jmp_abs(uintptr_t target) {
    code += patch_asm::encode_jmp(at + code.size(), target);
  }
  void finish() {
    for (auto &[pos, name] : fixups) {
      size_t insn_len = static_cast<uint8_t>(code[pos]) == 0x0F ? 6 : 5;
      int64_t rel = static_cast<int64_t>(at + labels[name]) -
                    static_cast<int64_t>(at + pos + insn_len);
      char buf[4];
      std::memcpy(buf, &rel, 4);
      // fixup pos is opcode start; for jcc rel32 at pos+2, jmp rel32 at pos+1
      size_t relpos = pos + (static_cast<uint8_t>(code[pos]) == 0x0F ? 2 : 1);
      std::memcpy(&code[relpos], buf, 4);
    }
  }
};

void emit_restore_regs(CaveBuilder &cb) {
  using namespace patch_asm;
  cb.code += encode_mov_rm(5, 4, 0);  // mov ebp,[esp+0]
  cb.code += encode_mov_rm(7, 4, 4);  // mov edi,[esp+4]
  cb.code += encode_mov_rm(6, 4, 8);  // mov esi,[esp+8]
  cb.code += encode_mov_rm(3, 4, 12); // mov ebx,[esp+12]
  cb.code += encode_mov_rm(2, 4, 16); // mov edx,[esp+16]
  cb.code += encode_mov_rm(1, 4, 20); // mov ecx,[esp+20]
  cb.code += encode_mov_rm(0, 4, 24); // mov eax,[esp+24]
}

void emit_pop_snapshot(CaveBuilder &cb) {
  cb.bytes("\x8D\x64\x24\x1C", 4); // lea esp,[esp+28]
  cb.byte(0x9D);                   // popfd
  cb.bytes("\x83\xC4\x30", 3);     // add esp,48
}

void emit_add_esp(CaveBuilder &cb, int n) {
  if (n <= 0)
    return;
  if (n < 128) {
    cb.bytes("\x83\xC4", 2); // add esp, imm8
    cb.byte(static_cast<uint8_t>(n));
  } else {
    cb.bytes("\x81\xC4", 2); // add esp, imm32
    cb.code += patch_asm::pack_u32(static_cast<uint32_t>(n));
  }
}

void emit_abs_mov_reg(CaveBuilder &cb, uint8_t modrm, uintptr_t addr) {
  cb.byte(0x8B);
  cb.byte(modrm); // 1D ebx, 35 esi, 3D edi, 2D ebp, 25 esp
  cb.code += patch_asm::pack_u32(static_cast<uint32_t>(addr));
}

void emit_unwind_path(CaveBuilder &cb, const Inject &inj) {
  using namespace patch_asm;
  cb.label("unwind");
  if (inj.ret_type == Type::F32)
    cb.bytes("\xD9\x44\x24\x28", 4); // fld dword [esp+40]
  else if (inj.ret_type == Type::F64)
    cb.bytes("\xDB\x44\x24\x28", 4); // fld qword [esp+40]
  else {
    cb.code += encode_mov_rm(0, 4, 40); // mov eax,[esp+40] ret_lo
    if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64)
      cb.code += encode_mov_rm(2, 4, 44); // mov edx,[esp+44]
  }
  uintptr_t p = inj.unwind_pending;
  emit_abs_mov_reg(cb, 0x1D, p + 0);  // mov ebx,[p+0]
  emit_abs_mov_reg(cb, 0x35, p + 4);  // mov esi,[p+4]
  emit_abs_mov_reg(cb, 0x3D, p + 8);  // mov edi,[p+8]
  emit_abs_mov_reg(cb, 0x2D, p + 12); // mov ebp,[p+12]
  cb.byte(0xFF);
  cb.byte(0x35); // push dword [p+16] eflags
  cb.code += pack_u32(static_cast<uint32_t>(p + 16));
  cb.byte(0x9D); // popfd
  cb.byte(0x8B);
  cb.byte(0x25); // mov esp,[p+20]
  cb.code += pack_u32(static_cast<uint32_t>(p + 20));
  cb.byte(0xFF);
  cb.byte(0x25); // jmp dword [p+24]
  cb.code += pack_u32(static_cast<uint32_t>(p + 24));
}

string build_cave(const Inject &inj, const string &stolen, uintptr_t cave_at,
                  uintptr_t bridge_addr) {
  using namespace patch_asm;
  CaveBuilder cb;
  cb.at = cave_at;
  const Type vt = (inj.mode == Mode::Inst) ? inj.call_ret_type : inj.ret_type;
  // at=inst shift=after: execute stolen span verbatim first, bridge after
  if (inj.mode == Mode::Inst && inj.call_after)
    cb.code += stolen;
  // prologue: meta block, snapshot pushes, x87/MXCSR/XMM save, call bridge
  cb.bytes("\x81\xEC\x30\x00\x00\x00", 6); // sub esp,48
  cb.byte(0x9C);                           // pushfd
  for (int r : {0, 1, 2, 3, 6, 7, 5})      // eax ecx edx ebx esi edi ebp
    cb.code += encode_push(r);
  cb.bytes("\x81\xEC\xF0\x00\x00\x00", 6); // sub esp,240
  cb.bytes("\xDD\x34\x24", 3);             // fsave [esp]
  cb.bytes("\x0F\xAE\x5C\x24\x6C", 5);     // stmxcsr [esp+108]
  // EXPERIMENT: x87/MXCSR only, no XMM save
  cb.byte(0xFC);                               // cld (bridge assumes DF=0)
  cb.bytes("\x8D\x84\x24\xF0\x00\x00\x00", 7); // lea eax,[esp+240] (snap)
  cb.code += encode_push(0);                   // push snap
  cb.byte(0x68);                               // push id
  cb.code += pack_u32(inj.id);
  cb.code += encode_call(cave_at + cb.code.size(), bridge_addr);
  cb.bytes("\x83\xC4\x08", 3); // add esp,8
  // EXPERIMENT: x87/MXCSR only, no XMM restore
  cb.bytes("\x0F\xAE\x54\x24\x6C", 5);     // ldmxcsr [esp+108]
  cb.bytes("\xDD\x24\x24", 3);             // frstor [esp]
  cb.bytes("\x81\xC4\xF0\x00\x00\x00", 6); // add esp,240
  // dispatch on meta action ([esp+32])
  if (inj.mode == Mode::Inst && !inj.call_after) {
    cb.bytes("\x83\x7C\x24\x20\x03", 5); // cmp dword [esp+32],3 (skip inst)
    cb.jcc(0x84, "skipinst");
  }
  if (inj.unwind_pending != 0) {
    cb.bytes("\x83\x7C\x24\x20\x04", 5); // cmp dword [esp+32],4 (unwind)
    cb.jcc(0x84, "unwind");
  }
  cb.bytes("\x83\x7C\x24\x20\x02", 5); // cmp dword [esp+32],2
  cb.jcc(0x82, "pass_or_exit");        // jb pass/exit below (unsigned)
  cb.jmp_label("jump");
  cb.label("pass_or_exit");
  cb.bytes("\x83\x7C\x24\x20\x01", 5); // cmp dword [esp+32],1
  cb.jcc(0x84, "exit");                // je exit
  // pass path
  cb.label("pass");
  emit_restore_regs(cb);
  cb.bytes("\x83\x7C\x24\x30\x00", 5); // cmp dword [esp+48],0 (has_ret)
  cb.jcc(0x84, "pass_no_ret");         // je skip ret load
  cb.code += encode_mov_rm(0, 4, 40);  // mov eax,[esp+40] ret_lo
  if (vt == Type::I64 || vt == Type::U64 || vt == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44); // mov edx,[esp+44] ret_hi
  cb.label("pass_no_ret");
  emit_pop_snapshot(cb);
  if ((inj.mode == Mode::Addr && inj.redirect) ||
      (inj.mode == Mode::Inst && inj.redirect && !inj.call_after)) {
    // consume stolen bytes: replay only when the bridge skipped the callback
    // (non-main thread): cmp meta replay flag at [esp-24] (meta+24,
    // esp is back at orig_esp here, meta base is orig-48+24 = -24...
    // at this point esp == orig_esp, meta replay dword at [esp-24+4];
    // simpler: test via absolute stack slot [esp-20] == meta+28? No:
    // meta base = orig_esp-48, replay flag at meta+24 = [esp-24]
    cb.bytes("\x83\x7C\x24\xE8\x00",
             5);          // cmp dword [esp-24],0 (disp8 -24 = 0xE8)
    cb.jcc(0x84, "cont"); // je cont (skip replay)
    cb.code += stolen;
    cb.label("cont");
  } else if (inj.mode == Mode::Inst && inj.call_after) {
    // stolen span already executed verbatim at cave entry
  } else {
    // not consumed: replay stolen bytes (addr/inst default, head/epilogue)
    cb.code += stolen;
  }
  cb.jmp_abs(inj.cont);
  // exit path (head cancel only; bridge validates)
  cb.label("exit");
  cb.code += encode_mov_rm(0, 4, 40);
  if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64 ||
      inj.ret_type == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44);
  if (inj.ret_type == Type::F32)
    cb.bytes("\xD9\x44\x24\x28", 4); // fld dword [esp+40]
  if (inj.ret_type == Type::F64)
    cb.bytes("\xDB\x44\x24\x28", 4); // fld qword [esp+40]
  emit_pop_snapshot(cb);
  if (inj.callee_cleans)
    cb.code += encode_ret(inj.stack_bytes);
  else
    cb.code += encode_ret(sol::nullopt);
  // jump path: restore, stack back to orig, jmp [esp-44] (meta target)
  cb.label("jump");
  emit_restore_regs(cb);
  emit_pop_snapshot(cb);
  cb.bytes("\xFF\x64\x24\xD4", 4); // jmp dword [esp-44]
  if (inj.mode == Mode::Inst && !inj.call_after) {
    // skipinst (ctx:cancel at shift=before): restore, apply ret regs,
    // pop snapshot, clean call args when matched insn is a call, resume cont
    cb.label("skipinst");
    emit_restore_regs(cb);
    cb.bytes("\x83\x7C\x24\x30\x00", 5); // cmp has_ret
    cb.jcc(0x84, "skipinst_no_ret");
    cb.code += encode_mov_rm(0, 4, 40);
    if (vt == Type::I64 || vt == Type::U64 || vt == Type::F64)
      cb.code += encode_mov_rm(2, 4, 44);
    if (vt == Type::F32)
      cb.bytes("\xD9\x44\x24\x28", 4);
    if (vt == Type::F64)
      cb.bytes("\xDB\x44\x24\x28", 4);
    cb.label("skipinst_no_ret");
    emit_pop_snapshot(cb);
    if (inj.call_cleanup_known)
      emit_add_esp(cb, inj.call_cleanup);
    cb.jmp_abs(inj.cont);
  }
  if (inj.unwind_pending != 0)
    emit_unwind_path(cb, inj);
  cb.finish();
  return cb.code;
}

// at=call cave: patches only the 5-byte E8; relocated call runs in cave
// shift=before: save -> bridge -> restore -> call target -> cont
// shift=after:  call target -> save -> bridge -> restore -> cont
string build_call_cave(const Inject &inj, uintptr_t cave_at,
                       uintptr_t bridge_addr) {
  using namespace patch_asm;
  CaveBuilder cb;
  cb.at = cave_at;
  auto emit_call_cleanup = [&]() {
    if (inj.call_cleanup_known)
      emit_add_esp(cb, inj.call_cleanup);
  };
  if (inj.call_after)
    cb.code += encode_call(cave_at, inj.call_target);
  cb.bytes("\x81\xEC\x30\x00\x00\x00", 6); // sub esp,48
  cb.byte(0x9C);                           // pushfd
  for (int r : {0, 1, 2, 3, 6, 7, 5})
    cb.code += encode_push(r);
  cb.bytes("\x81\xEC\xF0\x00\x00\x00", 6);     // sub esp,240
  cb.bytes("\xDD\x34\x24", 3);                 // fsave [esp]
  cb.bytes("\x0F\xAE\x5C\x24\x6C", 5);         // stmxcsr [esp+108]
  cb.byte(0xFC);                               // cld
  cb.bytes("\x8D\x84\x24\xF0\x00\x00\x00", 7); // lea eax,[esp+240] (snap)
  cb.code += encode_push(0);                   // push snap
  cb.byte(0x68);                               // push id
  cb.code += pack_u32(inj.id);
  cb.code += encode_call(cave_at + cb.code.size(), bridge_addr);
  cb.bytes("\x83\xC4\x08", 3);             // add esp,8
  cb.bytes("\x0F\xAE\x54\x24\x6C", 5);     // ldmxcsr [esp+108]
  cb.bytes("\xDD\x24\x24", 3);             // frstor [esp]
  cb.bytes("\x81\xC4\xF0\x00\x00\x00", 6); // add esp,240
  cb.bytes("\x83\x7C\x24\x20\x03", 5);     // cmp dword [esp+32],3 (skip call)
  cb.jcc(0x84, "skipcall");
  if (inj.unwind_pending != 0) {
    cb.bytes("\x83\x7C\x24\x20\x04", 5); // cmp dword [esp+32],4 (unwind)
    cb.jcc(0x84, "unwind");
  }
  cb.bytes("\x83\x7C\x24\x20\x02", 5); // cmp dword [esp+32],2
  cb.jcc(0x82, "pass_or_exit");
  cb.jmp_label("jump");
  cb.label("pass_or_exit");
  cb.bytes("\x83\x7C\x24\x20\x01", 5); // cmp dword [esp+32],1
  cb.jcc(0x84, "exit");
  cb.label("pass");
  emit_restore_regs(cb);
  if (inj.call_after || inj.redirect) {
    cb.bytes("\x83\x7C\x24\x30\x00", 5); // has_ret: load eax/edx from meta
    cb.jcc(0x84, "pass_no_ret");
    cb.code += encode_mov_rm(0, 4, 40);
    if (inj.call_ret_type == Type::I64 || inj.call_ret_type == Type::U64 ||
        inj.call_ret_type == Type::F64)
      cb.code += encode_mov_rm(2, 4, 44);
    cb.label("pass_no_ret");
  }
  emit_pop_snapshot(cb);
  if (!inj.call_after) {
    if (inj.redirect)
      emit_call_cleanup(); // consumed: skip call, resume cont
    else
      cb.code += encode_call(cave_at + cb.code.size(), inj.call_target);
  }
  cb.jmp_abs(inj.cont);
  cb.label("exit");
  cb.code += encode_mov_rm(0, 4, 40);
  if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64 ||
      inj.ret_type == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44);
  if (inj.ret_type == Type::F32)
    cb.bytes("\xD9\x44\x24\x28", 4);
  if (inj.ret_type == Type::F64)
    cb.bytes("\xDB\x44\x24\x28", 4);
  emit_pop_snapshot(cb);
  if (inj.callee_cleans)
    cb.code += encode_ret(inj.stack_bytes);
  else
    cb.code += encode_ret(sol::nullopt);
  cb.label("jump");
  emit_restore_regs(cb);
  emit_pop_snapshot(cb);
  cb.bytes("\xFF\x64\x24\xD4", 4); // jmp dword [esp-44]
  // skipcall (ctx:cancel at shift=before): restore, apply ret regs,
  // pop snapshot, clean callee args, resume at cont without calling
  cb.label("skipcall");
  emit_restore_regs(cb);
  cb.bytes("\x83\x7C\x24\x30\x00", 5); // cmp has_ret
  cb.jcc(0x84, "skip_no_ret");
  cb.code += encode_mov_rm(0, 4, 40);
  if (inj.call_ret_type == Type::I64 || inj.call_ret_type == Type::U64 ||
      inj.call_ret_type == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44);
  if (inj.call_ret_type == Type::F32)
    cb.bytes("\xD9\x44\x24\x28", 4);
  if (inj.call_ret_type == Type::F64)
    cb.bytes("\xDB\x44\x24\x28", 4);
  cb.label("skip_no_ret");
  emit_pop_snapshot(cb);
  emit_call_cleanup();
  cb.jmp_abs(inj.cont);
  if (inj.unwind_pending != 0)
    emit_unwind_path(cb, inj);
  cb.finish();
  return cb.code;
}

extern "C" int mixin_bridge(int id, uint32_t *snap) {
  // Meta block lives on the caller's stack (snap+32): initialize it before
  // anything else, including the thread guard below - the cave reads the
  // action unconditionally after we return
  // Watchdog heartbeat sampled per-thread every 64th call (4s staleness
  // window in watchdog dwarfs the sampling lag at normal bridge rates)
  static thread_local uint32_t bridge_calls = 0;
  if ((++bridge_calls & 63) == 0)
    g_bridge_activity_ms.store(GetTickCount64(), std::memory_order_relaxed);
  uint32_t *meta = snap + 8;
  meta[kMetaAction] = WMTK_ACT_PASS;
  meta[kMetaTarget] = 0;
  meta[kMetaRetLo] = 0;
  meta[kMetaRetHi] = 0;
  meta[kMetaHasRet] = 0;
  meta[kMetaReplay] = 0;
  meta[kMetaOrigEsp] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(snap) +
                                             32 + kMetaBytes);
  Inject *inj = nullptr;
  if (id > 0) {
    if (auto *arr = g_inject_by_id.load(std::memory_order_acquire)) {
      if (static_cast<size_t>(id) <=
          g_inject_by_id_cap.load(std::memory_order_relaxed))
        inj = arr[id - 1].load(std::memory_order_acquire);
    }
  }
  if (inj == nullptr) {
    // fallback: id-index miss (growth race) -- locked scan
    std::shared_lock lock(g_injects_mutex);
    for (auto &cand : g_injects)
      if (cand->id == id)
        inj = cand.get();
  }
  if (inj == nullptr)
    return 0;
  // Priority chain at this site (owner cave): guards/mixins in descending
  // priority order; first EXIT/JUMP action stops the chain
  Inject *owner = inj;
  for (Inject *cur = owner->chain_head != nullptr ? owner->chain_head : owner;
       cur != nullptr; cur = cur->chain_next) {
    inj = cur;
    ProfScope prof(inj);
    if (inj->mode == Mode::Head && inj->unwind_capture) {
      uint32_t entry_esp = meta[kMetaOrigEsp];
      uint32_t ret = 0;
      mem_read(entry_esp, ret);
      unwind_capture_snap(static_cast<uint32_t>(inj->func), entry_esp, ret,
                          snap[kSnapEbx], snap[kSnapEsi], snap[kSnapEdi],
                          snap[kSnapEbp], snap[kSnapFlags],
                          static_cast<uint32_t>(inj->stack_bytes));
    }
    if (inj->mode == Mode::Call || inj->mode == Mode::Inst) {
      if (inj->call_after && inj->call_ret_type != Type::Void &&
          inj->call_ret_type != Type::F32 && inj->call_ret_type != Type::F64) {
        meta[kMetaRetLo] = snap[kSnapEax];
        meta[kMetaRetHi] = snap[kSnapEdx];
        meta[kMetaHasRet] = 1;
      }
    }
    // Guard checks (any thread): fail+addr/exit stops chain, fail alone
    // skips only this inject, all-pass on guard-only inject continues chain
    if (!inj->guards.empty()) {
      BridgeCtx bc{inj, snap, meta};
      bool skip_inject = false;
      for (const auto &gc : inj->guards) {
        const double v = read_typed(cell_addr(bc, gc.cell), gc.cell.type);
        bool pass = false;
        switch (gc.cmp) {
        case Inject::GuardGt:
          pass = v > gc.value;
          break;
        case Inject::GuardGe:
          pass = v >= gc.value;
          break;
        case Inject::GuardEq:
          pass = v == gc.value;
          break;
        case Inject::GuardLt:
          pass = v < gc.value;
          break;
        case Inject::GuardLe:
          pass = v <= gc.value;
          break;
        case Inject::GuardNe:
          pass = v != gc.value;
          break;
        }
        if (!pass) {
          if (gc.has_jump) {
            meta[kMetaAction] = WMTK_ACT_JUMP;
            meta[kMetaTarget] = static_cast<uint32_t>(gc.jump_runtime);
            meta[kMetaRetLo] = 0;
            meta[kMetaRetHi] = 0;
            meta[kMetaHasRet] = 1;
            return 0;
          }
          if (gc.has_exit) {
            meta[kMetaAction] = WMTK_ACT_EXIT;
            meta[kMetaRetLo] = 0;
            meta[kMetaRetHi] = 0;
            meta[kMetaHasRet] = 1;
            return 0;
          }
          skip_inject = true;
          break;
        }
      }
      if (skip_inject)
        continue;
      if (!inj->fn_valid && inj->handler.empty())
        continue;
    }

    // Lua state is single-threaded: Lua callbacks only on the owner thread.
    // C handlers below run on any thread (they never enter the VM)
    if (inj->handler.empty() && g_lua_thread != 0 &&
        GetCurrentThreadId() != g_lua_thread) {
      // Site-mode stolen insns are normally replicated by the callback;
      // with no callback on this thread, replay them verbatim instead
      if (inj->mode == Mode::Addr ||
          (inj->mode == Mode::Inst && !inj->call_after))
        meta[kMetaReplay] = 1;
      prof.passthrough = true;
      continue;
    }

    if (!inj->handler.empty()) {
      WmtkHookHandler handler_fn = inj->handler_fn;
      if (handler_fn == nullptr) {
        const auto it = g_handlers.find(inj->handler);
        if (it == g_handlers.end())
          continue;
        handler_fn = it->second;
      }
      WmtkHookCtx hc{};
      hc.eax = snap[kSnapEax];
      hc.ecx = snap[kSnapEcx];
      hc.edx = snap[kSnapEdx];
      hc.ebx = snap[kSnapEbx];
      hc.esi = snap[kSnapEsi];
      hc.edi = snap[kSnapEdi];
      hc.ebp = snap[kSnapEbp];
      hc.eflags = snap[kSnapFlags];
      hc.orig_esp = meta[kMetaOrigEsp];
      if ((inj->mode == Mode::Call || inj->mode == Mode::Inst) &&
          inj->call_after && inj->call_ret_type != Type::Void &&
          inj->call_ret_type != Type::F32 && inj->call_ret_type != Type::F64) {
        hc.ret_lo = snap[kSnapEax];
        hc.ret_hi = snap[kSnapEdx];
        hc.has_ret = 1;
      }
      if (inj->mode == Mode::Call || inj->mode == Mode::Inst)
        hc.return_addr = static_cast<uint32_t>(inj->cont);
      else
        mem_read<uint32_t>(hc.orig_esp, hc.return_addr);
      hc.action = WMTK_ACT_PASS;
      hc.user = inj;
      handler_fn(&hc);
      snap[kSnapEax] = hc.eax;
      snap[kSnapEcx] = hc.ecx;
      snap[kSnapEdx] = hc.edx;
      snap[kSnapEbx] = hc.ebx;
      snap[kSnapEsi] = hc.esi;
      snap[kSnapEdi] = hc.edi;
      snap[kSnapEbp] = hc.ebp;
      snap[kSnapFlags] = hc.eflags;
      meta[kMetaAction] = static_cast<uint32_t>(hc.action);
      meta[kMetaTarget] = hc.jump_target;
      meta[kMetaRetLo] = hc.ret_lo;
      meta[kMetaRetHi] = hc.ret_hi;
      meta[kMetaHasRet] = static_cast<uint32_t>(hc.has_ret);
      if (meta[kMetaAction] != WMTK_ACT_PASS)
        return 0;
      meta[kMetaAction] = WMTK_ACT_PASS;
      meta[kMetaTarget] = 0;
      meta[kMetaHasRet] = 0;
      continue;
    }

    if (!inj->fn_valid)
      continue;
    sol::state_view lua = theLua();
    // Reuse per-depth ctx userdata from the inject pool (main thread
    // only reaches here); slot bc refreshed per call
    const int depth = inj->ctx_depth;
    if (depth >= static_cast<int>(inj->ctx_pool.size())) {
      auto slot = std::make_unique<Inject::CtxSlot>();
      Inject::CtxSlot *raw = slot.get();
      raw->bc = BridgeCtx{inj, snap, meta};
      raw->obj = sol::make_object(lua, MixinCtx{&raw->bc});
      inj->ctx_pool.push_back(std::move(slot));
    }
    Inject::CtxSlot &slot = *inj->ctx_pool[static_cast<size_t>(depth)];
    slot.bc = BridgeCtx{inj, snap, meta};
    struct CtxDepthGuard {
      Inject *inj;
      explicit CtxDepthGuard(Inject *i) : inj(i) { inj->ctx_depth++; }
      ~CtxDepthGuard() { inj->ctx_depth--; }
    } depth_guard(inj);
    if (inj->fn_ref >= 0) {
      // Raw pcall path: bypasses sol protected-function call machinery
      lua_State *L = lua.lua_state();
      const int base = lua_gettop(L);
      lua_pushcfunction(L, &ctx_traceback_msgh);
      const int msgh = lua_gettop(L);
      lua_rawgeti(L, LUA_REGISTRYINDEX, inj->fn_ref);
      slot.obj.push();
      if (lua_pcall(L, 1, 0, msgh) != 0) {
        const char *err = lua_tostring(L, -1);
        SPDLOG_ERROR("wmtk.mixin: callback failed: {}\n  {}",
                     err != nullptr ? err : "?", bridge_summary(slot.bc));
        meta[kMetaAction] = WMTK_ACT_PASS;
      }
      lua_settop(L, base);
    } else {
      auto result = inj->fn(slot.obj);
      if (!result.valid()) {
        sol::error err = result;
        SPDLOG_ERROR("wmtk.mixin: callback failed: {}\n  {}\n  lua "
                     "traceback:\n{}",
                     err.what(), bridge_summary(slot.bc),
                     lua_traceback_str(lua.lua_state(), 1));
        meta[kMetaAction] = WMTK_ACT_PASS;
      }
    }
    if (meta[kMetaAction] != WMTK_ACT_PASS)
      return 0;
  } // for chain
  return 0;
}

uintptr_t func_bound(uintptr_t func_pref_runtime) {
  uintptr_t bound = func_pref_runtime + 0x10000;
  uintptr_t pref = we::g_exe_base + (func_pref_runtime - we::g_exe_base);
  (void)pref;
  for (const auto &e : we::kNamedAddresses) {
    uintptr_t rt = addr_of(we::at(e.va));
    if (rt > func_pref_runtime && rt < bound)
      bound = rt;
  }
  return bound;
}

// Read n bytes at addr (empty on fault)
string read_bytes_at(uintptr_t addr, size_t n) {
  string out(n, '\0');
  for (size_t i = 0; i < n; ++i) {
    uint8_t b = 0;
    if (!mem_read<uint8_t>(addr + i, b))
      return {};
    out[i] = static_cast<char>(b);
  }
  return out;
}

// Minimal x86-32 instruction length decode for site boundary checks
bool x86_len_one(const uint8_t *p, size_t avail, size_t &len) {
  size_t i = 0;
  bool op66 = false;
  bool op67 = false;
  while (i < avail) {
    const uint8_t b = p[i];
    if (b == 0x66) {
      op66 = true;
      ++i;
      continue;
    }
    if (b == 0x67) {
      op67 = true;
      ++i;
      continue;
    }
    if (b == 0xF0 || b == 0xF2 || b == 0xF3 || b == 0x2E || b == 0x36 ||
        b == 0x3E || b == 0x26 || b == 0x64 || b == 0x65) {
      ++i;
      continue;
    }
    break;
  }
  if (i >= avail)
    return false;
  const uint8_t op = p[i++];

  // ModRM (+ SIB/displacement) byte count at offset `at`, -1 on overflow
  auto modrm_len = [&](size_t at, int &regfield) -> int {
    if (at >= avail)
      return -1;
    const uint8_t m = p[at];
    regfield = (m >> 3) & 7;
    const int mod = m >> 6;
    const int rm = m & 7;
    size_t n = 1;
    if (mod != 3) {
      if (rm == 4) { // SIB follows
        if (at + n >= avail)
          return -1;
        const uint8_t sib = p[at + n++];
        if (mod == 0 && (sib & 7) == 5)
          n += 4;
      } else if (rm == 5 && mod == 0) {
        n += 4;
      }
      if (mod == 1)
        n += 1;
      else if (mod == 2)
        n += 4;
    }
    if (at + n > avail)
      return -1;
    return static_cast<int>(n);
  };

  const size_t imm32sz = op66 ? 2 : 4;
  size_t imm = 0;
  bool modrm = false;
  int regfield = 0;

  if (op == 0x0F) {
    if (i >= avail)
      return false;
    const uint8_t op2 = p[i++];
    if (op2 == 0x38 || op2 == 0x3A) { // 3-byte opcode maps
      if (i >= avail)
        return false;
      ++i; // op3
      const int ml = modrm_len(i, regfield);
      if (ml < 0)
        return false;
      i += static_cast<size_t>(ml);
      if (op2 == 0x3A)
        ++i;
      if (i > avail)
        return false;
      len = i;
      return true;
    }
    if (op2 >= 0x80 && op2 <= 0x8F) { // jcc rel16/32
      i += imm32sz;
      if (i > avail)
        return false;
      len = i;
      return true;
    }
    if (op2 == 0x05 || op2 == 0x06 || op2 == 0x07 || op2 == 0x08 ||
        op2 == 0x09 || op2 == 0x0B || op2 == 0x30 || op2 == 0x31 ||
        op2 == 0x32 || op2 == 0x33 || op2 == 0x34 || op2 == 0x35 ||
        op2 == 0x37 || op2 == 0x77 || op2 == 0xAA || op2 == 0xA2 ||
        op2 == 0xA8 || op2 == 0xA9) {
      len = i; // singletons without ModRM
      return true;
    }
    const bool has_modrm =
        op2 == 0x00 || op2 == 0x01 || op2 == 0x02 || op2 == 0x03 ||
        op2 == 0x0D || op2 == 0x0F || (op2 >= 0x10 && op2 <= 0x17) ||
        (op2 >= 0x18 && op2 <= 0x1F) || (op2 >= 0x20 && op2 <= 0x23) ||
        (op2 >= 0x28 && op2 <= 0x2F) || (op2 >= 0x40 && op2 <= 0x4F) ||
        (op2 >= 0x50 && op2 <= 0x6F) || (op2 >= 0x70 && op2 <= 0x76) ||
        (op2 >= 0x90 && op2 <= 0x9F) || op2 == 0xA3 || op2 == 0xA4 ||
        op2 == 0xA5 || op2 == 0xAB || op2 == 0xAC || op2 == 0xAD ||
        op2 == 0xAE || op2 == 0xAF || (op2 >= 0xB0 && op2 <= 0xBF) ||
        (op2 >= 0xC0 && op2 <= 0xC7) || (op2 >= 0xD0 && op2 <= 0xFF);
    if (!has_modrm)
      return false;
    const int ml = modrm_len(i, regfield);
    if (ml < 0)
      return false;
    i += static_cast<size_t>(ml);
    if (op2 == 0x0F || op2 == 0x70 || op2 == 0x71 || op2 == 0x72 ||
        op2 == 0x73 || op2 == 0xA4 || op2 == 0xA5 || op2 == 0xAC ||
        op2 == 0xAD || op2 == 0xBA || op2 == 0xC2 || op2 == 0xC4 ||
        op2 == 0xC5 || op2 == 0xC6)
      i += 1; // imm8
    if (i > avail)
      return false;
    len = i;
    return true;
  }

  bool bad = false;
  if (op < 0x40) {
    const int sub = op & 7;
    if (sub <= 3)
      modrm = true;
    else if (sub == 4)
      imm = 1;
    else if (sub == 5)
      imm = imm32sz;
  } else if ((op >= 0x40 && op <= 0x61) || (op >= 0x6C && op <= 0x6F) ||
             (op >= 0x90 && op <= 0x9F && op != 0x9A) ||
             (op >= 0xA4 && op <= 0xA7) || (op >= 0xAA && op <= 0xAF) ||
             op == 0xC3 || op == 0xC9 || op == 0xCB || op == 0xCC ||
             op == 0xCE || op == 0xCF || op == 0xD6 || op == 0xD7 ||
             (op >= 0xEC && op <= 0xEF) || op == 0xF1 || op == 0xF4 ||
             op == 0xF5) {
    // no operands (inc/dec/push/pop, pusha/popa, ins/outs, nop/xchg,
    // string ops, ret/leave/iret/int3/into/int1, salc/xlat, in/out dx,
    // hlt/cmc)
  } else if ((op >= 0x62 && op <= 0x63) || (op >= 0x84 && op <= 0x8F) ||
             op == 0xC4 || op == 0xC5 || (op >= 0xD0 && op <= 0xD3) ||
             (op >= 0xD8 && op <= 0xDF) || op == 0xF6 || op == 0xF7 ||
             op == 0xFE || op == 0xFF) {
    modrm = true; // mov/xchg/test/group/les/lds/shift/x87/f6/f7
  } else if (op == 0x68 || op == 0xA9 || (op >= 0xB8 && op <= 0xBF) ||
             op == 0xE8 || op == 0xE9) {
    imm = imm32sz;
  } else if (op == 0x6A || (op >= 0x70 && op <= 0x7F) || op == 0xA8 ||
             (op >= 0xB0 && op <= 0xB7) || op == 0xCD || op == 0xD4 ||
             op == 0xD5 || (op >= 0xE0 && op <= 0xE7) || op == 0xEB) {
    imm = 1;
  } else if (op == 0x69 || op == 0x81 || op == 0xC7) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0x6B || op == 0x80 || op == 0x82 || op == 0x83 ||
             op == 0xC0 || op == 0xC1 || op == 0xC6) {
    modrm = true;
    imm = 1;
  } else if (op == 0xA0 || op == 0xA1 || op == 0xA2 || op == 0xA3) {
    imm = op67 ? 2 : 4; // moffs
  } else if (op == 0x9A || op == 0xEA) {
    imm = op66 ? 4 : 6; // far call/jmp ptr16:32
  } else if (op == 0xC2 || op == 0xCA) {
    imm = 2; // ret/retf imm16
  } else if (op == 0xC8) {
    imm = 3; // enter imm16, imm8
  } else {
    bad = true;
  }
  if (bad)
    return false;

  if (modrm) {
    const int ml = modrm_len(i, regfield);
    if (ml < 0)
      return false;
    i += static_cast<size_t>(ml);
    if (op == 0xF6 && (regfield == 0 || regfield == 1))
      imm = 1;
    else if (op == 0xF7 && (regfield == 0 || regfield == 1))
      imm = imm32sz;
  }
  i += imm;
  if (i > avail)
    return false;
  len = i;
  return true;
}

// Whole-instruction byte count covering at least min_len (0 on decode fail)
size_t x86_site_boundary(const uint8_t *p, size_t avail, size_t min_len) {
  size_t total = 0;
  while (total < min_len) {
    size_t one = 0;
    if (!x86_len_one(p + total, avail - total, one) || one == 0 || one > 15)
      return 0;
    total += one;
  }
  return total;
}

struct InsnRec {
  uintptr_t addr;
  size_t len;
  string bytes;
};

struct FuncScan {
  bool ok = false;       // reachable graph fully decoded
  bool tail_out = false; // path leaves function (tail jmp/indirect)
  std::set<int> rets;    // cleanup imm per reachable ret (C3=0)
  vector<std::pair<uintptr_t, uintptr_t>> calls; // (site, target)
  vector<InsnRec> insns;                         // reachable instructions
};

// CFG-reachable sweep from func entry, bounded to [func_rt, bound)
FuncScan scan_function(uintptr_t func_rt, uintptr_t bound) {
  FuncScan sc;
  std::set<uintptr_t> visited;
  vector<uintptr_t> work{func_rt};
  auto inside = [&](uintptr_t t) { return t >= func_rt && t < bound; };
  while (!work.empty()) {
    uintptr_t pc = work.back();
    work.pop_back();
    if (!inside(pc) || !visited.insert(pc).second)
      continue;
    if (visited.size() > 200000)
      return sc;
    string bytes_s = read_bytes_at(pc, 15);
    if (bytes_s.size() < 15)
      return sc;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(bytes_s.data());
    size_t len = 0;
    if (!x86_len_one(p, bytes_s.size(), len) || len == 0)
      return sc;
    size_t pf = 0;
    while (pf < len &&
           (p[pf] == 0x66 || p[pf] == 0x67 || p[pf] == 0xF0 || p[pf] == 0xF2 ||
            p[pf] == 0xF3 || p[pf] == 0x2E || p[pf] == 0x36 || p[pf] == 0x3E ||
            p[pf] == 0x26 || p[pf] == 0x64 || p[pf] == 0x65))
      ++pf;
    if (pf >= len)
      return sc;
    const uint8_t op = p[pf];
    const bool is0f = op == 0x0F;
    const uint8_t op2 =
        (is0f && pf + 1 < len) ? p[pf + 1] : static_cast<uint8_t>(0);
    sc.insns.push_back({pc, len, bytes_s.substr(0, len)});
    const uintptr_t next = pc + len;
    auto rel8_target = [&]() {
      return static_cast<uintptr_t>(static_cast<int64_t>(pc + len) +
                                    sext8(p[pf + 1]));
    };
    auto rel32_target = [&](size_t off) {
      int32_t r = 0;
      std::memcpy(&r, p + off, 4);
      return static_cast<uintptr_t>(static_cast<int64_t>(pc + len) +
                                    static_cast<int64_t>(r));
    };
    auto push_next = [&]() {
      if (inside(next))
        work.push_back(next);
      else
        sc.tail_out = true;
    };
    auto push_branch = [&](uintptr_t t, bool falls_through) {
      if (inside(t))
        work.push_back(t);
      else
        sc.tail_out = true;
      if (falls_through)
        push_next();
    };
    if (op == 0xC2) {
      int imm = (pf + 2 < len) ? (p[pf + 1] | (p[pf + 2] << 8)) : 0;
      sc.rets.insert(imm);
      continue;
    }
    if (op == 0xC3) {
      sc.rets.insert(0);
      continue;
    }
    if (op == 0xCA || op == 0xCB || op == 0xCC || op == 0xF4) {
      if (op == 0xCA || op == 0xCB)
        sc.tail_out = true;
      continue;
    }
    if (op == 0xE8) {
      sc.calls.emplace_back(pc, rel32_target(pf + 1));
      push_next();
      continue;
    }
    if (op == 0xE9) {
      push_branch(rel32_target(pf + 1), false);
      continue;
    }
    if (op == 0xEB) {
      push_branch(rel8_target(), false);
      continue;
    }
    if ((op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3)) {
      push_branch(rel8_target(), true);
      continue;
    }
    if (is0f && op2 >= 0x80 && op2 <= 0x8F) {
      push_branch(rel32_target(pf + 2), true);
      continue;
    }
    if (op == 0xFF) {
      if (pf + 1 < len) {
        int reg = (p[pf + 1] >> 3) & 7;
        if (reg == 4 || reg == 5) { // jmp indirect / far jmp
          sc.tail_out = true;
          continue;
        }
      }
      push_next();
      continue;
    }
    push_next();
  }
  sc.ok = true;
  return sc;
}

// Single reachable-ret cleanup imm, nullopt when ambiguous/unresolved
std::optional<int> detect_ret_cleanup(uintptr_t func_rt) {
  FuncScan sc = scan_function(func_rt, func_bound(func_rt));
  if (!sc.ok || sc.tail_out || sc.rets.size() != 1)
    return std::nullopt;
  return *sc.rets.begin();
}

vector<uintptr_t> find_call_sites(uintptr_t func_rt, uintptr_t call_rt) {
  FuncScan sc = scan_function(func_rt, func_bound(func_rt));
  vector<uintptr_t> out;
  for (auto &c : sc.calls)
    if (c.second == call_rt)
      out.push_back(c.first);
  std::sort(out.begin(), out.end());
  return out;
}

// --- at=inst matcher -------------------------------------------------------

struct InstMatcher {
  enum Kind : uint8_t { Mnemonic, Text, Bytes, Opcode } kind = Mnemonic;
  string mnemonic;         // canonical lowercase (Mnemonic/Text)
  vector<string> operands; // normalized tokens (Text)
  string bytes;            // byte prefix (Bytes)
  uint8_t opcode = 0;      // first opcode byte (Opcode)
};

string canon_mnemonic(const string &m) {
  if (m == "je")
    return "jz";
  if (m == "jne")
    return "jnz";
  if (m == "jae" || m == "jc")
    return "jb";
  if (m == "jnc")
    return "jnb";
  if (m == "sal")
    return "shl";
  return m;
}

size_t insn_prefix_len(const uint8_t *p, size_t len) {
  size_t pf = 0;
  while (pf < len &&
         (p[pf] == 0x66 || p[pf] == 0x67 || p[pf] == 0xF0 || p[pf] == 0xF2 ||
          p[pf] == 0xF3 || p[pf] == 0x2E || p[pf] == 0x36 || p[pf] == 0x3E ||
          p[pf] == 0x26 || p[pf] == 0x64 || p[pf] == 0x65))
    ++pf;
  return pf;
}

bool insn_has_modrm(uint8_t op, uint8_t op2) {
  if (op == 0x0F) {
    if (op2 >= 0x80 && op2 <= 0x8F)
      return false; // jcc rel32
    return !(op == 0x0F && (op2 == 0x05 || op2 == 0x0B));
  }
  if (op < 0x40)
    return (op & 7) <= 3;
  if (op == 0x62 || op == 0x63 || op == 0x69 || op == 0x6B)
    return true;
  if (op >= 0x80 && op <= 0x8F)
    return true;
  if (op == 0xC0 || op == 0xC1 || op == 0xC4 || op == 0xC5 || op == 0xC6 ||
      op == 0xC7)
    return true;
  if (op >= 0xD0 && op <= 0xD3)
    return true;
  if (op >= 0xD8 && op <= 0xDF)
    return true;
  if (op == 0xF6 || op == 0xF7 || op == 0xFE || op == 0xFF)
    return true;
  return false;
}

struct DecodedInsn {
  size_t pf = 0;
  uint8_t op = 0;
  uint8_t op2 = 0;
  bool has_modrm = false;
  uint8_t modrm = 0;
  int mod = 0;
  int reg = 0;
  int rm = 0;
  bool has_sib = false;
  uint8_t sib = 0;
  int64_t disp = 0;
  size_t disp_size = 0;
  size_t imm_off = 0;
  size_t imm_size = 0;
};

bool decode_insn_fields(const uint8_t *p, size_t len, DecodedInsn &d) {
  d.pf = insn_prefix_len(p, len);
  if (d.pf >= len)
    return false;
  d.op = p[d.pf];
  d.op2 = (d.op == 0x0F && d.pf + 1 < len) ? p[d.pf + 1] : 0;
  size_t pos = d.pf + 1 + (d.op == 0x0F ? 1 : 0);
  if (pos > len)
    return false;
  d.has_modrm = insn_has_modrm(d.op, d.op2);
  if (d.has_modrm) {
    if (pos >= len)
      return false;
    d.modrm = p[pos];
    d.mod = (d.modrm >> 6) & 3;
    d.reg = (d.modrm >> 3) & 7;
    d.rm = d.modrm & 7;
    ++pos;
    if (d.mod != 3 && d.rm == 4) {
      if (pos >= len)
        return false;
      d.has_sib = true;
      d.sib = p[pos++];
    }
    if (d.mod == 1)
      d.disp_size = 1;
    else if (d.mod == 2 || (d.mod == 0 && d.rm == 5 && !d.has_sib) ||
             (d.mod == 0 && d.has_sib && (d.sib & 7) == 5))
      d.disp_size = 4;
    if (pos + d.disp_size > len)
      return false;
    if (d.disp_size == 1)
      d.disp = sext8(p[pos]);
    else if (d.disp_size == 4) {
      int32_t v = 0;
      std::memcpy(&v, p + pos, 4);
      d.disp = v;
    }
    pos += d.disp_size;
  }
  d.imm_off = pos;
  d.imm_size = pos <= len ? len - pos : 0;
  return true;
}

string jcc_name(int cc) {
  static const char *names[] = {"jo",  "jno", "jb",  "jnb", "jz", "jnz",
                                "jbe", "ja",  "js",  "jns", "jp", "jnp",
                                "jl",  "jge", "jle", "jg"};
  return (cc >= 0 && cc < 16) ? names[cc] : string();
}

string mnemonic_of(const DecodedInsn &d) {
  static const char *grp1[] = {"add", "or",  "adc", "sbb",
                               "and", "sub", "xor", "cmp"};
  static const char *shift[] = {"rol", "ror", "rcl", "rcr",
                                "shl", "shr", "sal", "sar"};
  uint8_t op = d.op;
  if (op == 0x0F) {
    if (d.op2 >= 0x80 && d.op2 <= 0x8F)
      return jcc_name(d.op2 - 0x80);
    if (d.op2 == 0x1F)
      return "nop";
    if (d.op2 == 0xB6 || d.op2 == 0xB7)
      return "movzx";
    if (d.op2 == 0xBE || d.op2 == 0xBF)
      return "movsx";
    if (d.op2 == 0xAF)
      return "imul";
    if (d.op2 == 0xC0 || d.op2 == 0xC1)
      return "xchg";
    if (d.op2 == 0xA3)
      return "bt";
    if (d.op2 == 0xAB)
      return "bts";
    if (d.op2 == 0xB0 || d.op2 == 0xB1)
      return "cmpxchg";
    if (d.op2 >= 0x40 && d.op2 <= 0x4F)
      return string("cmov") + jcc_name(d.op2 - 0x40).substr(1);
    return string();
  }
  if (op >= 0x70 && op <= 0x7F)
    return jcc_name(op - 0x70);
  if (op >= 0x40 && op <= 0x47)
    return "inc";
  if (op >= 0x48 && op <= 0x4F)
    return "dec";
  if (op >= 0x50 && op <= 0x57)
    return "push";
  if (op >= 0x58 && op <= 0x5F)
    return "pop";
  if (op >= 0xB0 && op <= 0xBF)
    return "mov";
  if (op == 0x90)
    return "nop";
  if (op >= 0x91 && op <= 0x97)
    return "xchg";
  if (op == 0xE8)
    return "call";
  if (op == 0xE9 || op == 0xEB)
    return "jmp";
  if (op == 0x80 || op == 0x81 || op == 0x82 || op == 0x83)
    return grp1[d.reg];
  if (op < 0x40) {
    int sub = op & 7;
    if (sub <= 3)
      return grp1[(op >> 3) & 7];
    if (sub == 4 || sub == 5)
      return grp1[(op >> 3) & 7];
    return string();
  }
  switch (op) {
  case 0x88:
  case 0x89:
  case 0x8A:
  case 0x8B:
  case 0x8C:
  case 0x8E:
  case 0xC6:
  case 0xC7:
  case 0xA0:
  case 0xA1:
  case 0xA2:
  case 0xA3:
    return "mov";
  case 0x8D:
    return "lea";
  case 0x84:
  case 0x85:
  case 0xA8:
  case 0xA9:
    return "test";
  case 0x86:
  case 0x87:
    return "xchg";
  case 0x8F:
    return d.reg == 0 ? "pop" : string();
  case 0x68:
  case 0x6A:
    return "push";
  case 0x60:
    return "pusha";
  case 0x61:
    return "popa";
  case 0x69:
  case 0x6B:
    return "imul";
  case 0xC9:
    return "leave";
  case 0xC2:
  case 0xC3:
    return "ret";
  case 0xCC:
    return "int3";
  case 0xF8:
    return "clc";
  case 0xF9:
    return "stc";
  case 0xFA:
    return "cli";
  case 0xFB:
    return "sti";
  case 0xFC:
    return "cld";
  case 0xFD:
    return "std";
  case 0xFE:
    if (d.reg == 0)
      return "inc";
    if (d.reg == 1)
      return "dec";
    return string();
  case 0xFF:
    if (d.reg == 0)
      return "inc";
    if (d.reg == 1)
      return "dec";
    if (d.reg == 2 || d.reg == 3)
      return "call";
    if (d.reg == 4 || d.reg == 5)
      return "jmp";
    if (d.reg == 6)
      return "push";
    return string();
  case 0xF6:
  case 0xF7:
    switch (d.reg) {
    case 0:
      return "test";
    case 2:
      return "not";
    case 3:
      return "neg";
    case 4:
      return "mul";
    case 5:
      return "imul";
    case 6:
      return "div";
    case 7:
      return "idiv";
    default:
      return string();
    }
  default:
    break;
  }
  if (op == 0xC0 || op == 0xC1 || (op >= 0xD0 && op <= 0xD3))
    return shift[d.reg & 7];
  if (op == 0xD9) {
    if (d.mod == 3 && d.reg == 5 && d.rm == 0)
      return "fld1";
    if (d.reg == 0)
      return "fld";
    if (d.reg == 3)
      return "fstp";
  }
  return string();
}

int reg_name_index(const string &name) {
  static const std::pair<const char *, int> regs[] = {
      {"eax", 0}, {"ecx", 1}, {"edx", 2}, {"ebx", 3}, {"esp", 4}, {"ebp", 5},
      {"esi", 6}, {"edi", 7}, {"ax", 0},  {"cx", 1},  {"dx", 2},  {"bx", 3},
      {"sp", 4},  {"bp", 5},  {"si", 6},  {"di", 7},  {"al", 0},  {"cl", 1},
      {"dl", 2},  {"bl", 3},  {"ah", 4},  {"ch", 5},  {"dh", 6},  {"bh", 7},
      {"spl", 4}, {"bpl", 5}, {"sil", 6}, {"dil", 7}};
  for (auto &r : regs)
    if (name == r.first)
      return r.second;
  return -1;
}

struct MemParts {
  int base = -1;
  int index = -1;
  int scale = 1;
  int64_t disp = 0;
  bool absolute = false;
};

bool mem_parts_of(const DecodedInsn &d, MemParts &out) {
  if (!d.has_modrm || d.mod == 3)
    return false;
  if (d.has_sib) {
    out.scale = 1 << ((d.sib >> 6) & 3);
    out.index = (d.sib >> 3) & 7;
    out.base = d.sib & 7;
    if (out.index == 4) {
      out.index = -1;
      out.scale = 1;
    }
    if (d.mod == 0 && out.base == 5)
      out.base = -1;
    if (out.base == -1 && out.index == -1)
      out.absolute = true;
  } else if (d.mod == 0 && d.rm == 5) {
    out.absolute = true;
  } else {
    out.base = d.rm;
  }
  out.disp = out.absolute ? static_cast<int64_t>(static_cast<uint32_t>(d.disp))
                          : d.disp;
  return true;
}

string normalize_operand_token(const string &tok) {
  string t = lower_copy(trim_copy(tok));
  string out;
  for (char c : t)
    if (c != ' ' && c != '\t')
      out += c;
  static const char *ptrs[] = {"dwordptr", "byteptr",  "wordptr",
                               "qwordptr", "tbyteptr", "fwordptr"};
  for (const char *pre : ptrs) {
    size_t n = std::char_traits<char>::length(pre);
    if (out.compare(0, n, pre) == 0) {
      out.erase(0, n);
      break;
    }
  }
  return out;
}

bool mem_token_match(const string &tok, const DecodedInsn &d) {
  MemParts mp;
  if (!mem_parts_of(d, mp))
    return false;
  if (tok.size() < 2 || tok.front() != '[' || tok.back() != ']')
    return false;
  string inner = tok.substr(1, tok.size() - 2);
  struct Ref {
    int reg;
    int scale;
  };
  vector<Ref> refs;
  int64_t disp = 0;
  size_t i = 0;
  int sign = 1;
  while (i < inner.size()) {
    if (inner[i] == '+') {
      sign = 1;
      ++i;
      continue;
    }
    if (inner[i] == '-') {
      sign = -1;
      ++i;
      continue;
    }
    size_t j = i;
    while (j < inner.size() && inner[j] != '+' && inner[j] != '-')
      ++j;
    string term = inner.substr(i, j - i);
    i = j;
    if (term.empty())
      continue;
    size_t star = term.find('*');
    if (star != string::npos) {
      if (sign < 0)
        return false;
      int ri = reg_name_index(term.substr(0, star));
      int64_t sc = 0;
      if (ri < 0 || !parse_i64_full(term.substr(star + 1), sc))
        return false;
      refs.push_back({ri, static_cast<int>(sc)});
    } else if (reg_name_index(term) >= 0) {
      if (sign < 0)
        return false;
      refs.push_back({reg_name_index(term), 1});
    } else {
      int64_t v = 0;
      if (!parse_i64_full(term, v))
        return false;
      disp += sign * v;
    }
    sign = 1;
  }
  if (refs.empty())
    return mp.absolute && mp.disp == disp;
  if (refs.size() == 1)
    return mp.base == refs[0].reg && mp.index == -1 && mp.disp == disp;
  if (refs.size() == 2)
    return mp.disp == disp &&
           ((mp.base == refs[0].reg && mp.index == refs[1].reg &&
             mp.scale == refs[1].scale) ||
            (mp.base == refs[1].reg && mp.index == refs[0].reg &&
             mp.scale == refs[0].scale));
  return false;
}

std::set<int> insn_reg_indexes(const uint8_t *p, size_t len,
                               const DecodedInsn &d) {
  (void)p;
  (void)len;
  std::set<int> regs;
  uint8_t op = d.op;
  if ((op >= 0xB8 && op <= 0xBF) || (op >= 0x50 && op <= 0x57) ||
      (op >= 0x58 && op <= 0x5F) || (op >= 0x40 && op <= 0x4F) ||
      (op >= 0x90 && op <= 0x97))
    regs.insert(op & 7);
  if (op >= 0xA0 && op <= 0xA3)
    regs.insert(0); // moffs uses implicit eax/ax/al
  if (op < 0x40 && (op & 7) >= 4 && (op & 7) <= 5)
    regs.insert(0); // arith/test al/eax, imm8/imm32 forms
  if (d.has_modrm) {
    regs.insert(d.reg);
    if (d.mod == 3)
      regs.insert(d.rm);
    if (d.has_sib) {
      int idx = (d.sib >> 3) & 7;
      int base = d.sib & 7;
      if (idx != 4)
        regs.insert(idx);
      if (!(d.mod == 0 && base == 5))
        regs.insert(base);
    }
  }
  return regs;
}

bool operand_token_match(const string &tok, const uint8_t *p, size_t len,
                         const DecodedInsn &d, uintptr_t insn_addr) {
  if (!tok.empty() && tok[0] == '[') {
    if (mem_token_match(tok, d))
      return true;
    if (!d.has_modrm && d.imm_size == 4 && d.imm_off + 4 <= len) {
      string inner = tok.substr(1, tok.size() - 2);
      int64_t v = 0;
      if (!parse_i64_full(inner, v))
        return false;
      uint32_t u = 0;
      std::memcpy(&u, p + d.imm_off, 4);
      return static_cast<uint32_t>(v) == u;
    }
    return false;
  }
  int ri = reg_name_index(tok);
  if (ri >= 0)
    return insn_reg_indexes(p, len, d).count(ri) != 0;
  int64_t v = 0;
  if (!parse_i64_full(tok, v))
    return false;
  bool rel = d.op == 0xE8 || d.op == 0xE9 || d.op == 0xEB ||
             (d.op >= 0x70 && d.op <= 0x7F) ||
             (d.op == 0x0F && d.op2 >= 0x80 && d.op2 <= 0x8F);
  if (rel && d.imm_off + d.imm_size <= len) {
    int64_t relv = 0;
    if (d.imm_size == 1)
      relv = sext8(p[d.imm_off]);
    else if (d.imm_size == 4) {
      int32_t r = 0;
      std::memcpy(&r, p + d.imm_off, 4);
      relv = r;
    }
    uint32_t tgt =
        static_cast<uint32_t>(insn_addr + len + static_cast<uint32_t>(relv));
    if (static_cast<uint32_t>(v) == tgt)
      return true;
  }
  vector<int64_t> cand;
  if (d.has_modrm && d.disp_size > 0) {
    cand.push_back(d.disp);
    cand.push_back(static_cast<int64_t>(static_cast<uint32_t>(d.disp)));
  }
  if (d.imm_size == 1 && d.imm_off < len) {
    cand.push_back(sext8(p[d.imm_off]));
    cand.push_back(static_cast<uint8_t>(p[d.imm_off]));
  } else if (d.imm_size == 2 && d.imm_off + 2 <= len) {
    int16_t s = 0;
    uint16_t u = 0;
    std::memcpy(&s, p + d.imm_off, 2);
    std::memcpy(&u, p + d.imm_off, 2);
    cand.push_back(s);
    cand.push_back(u);
  } else if (d.imm_size == 4 && d.imm_off + 4 <= len) {
    int32_t s = 0;
    uint32_t u = 0;
    std::memcpy(&s, p + d.imm_off, 4);
    std::memcpy(&u, p + d.imm_off, 4);
    cand.push_back(s);
    cand.push_back(static_cast<int64_t>(u));
  }
  for (int64_t c : cand)
    if (c == v)
      return true;
  return false;
}

InstMatcher parse_inst_text(const string &raw) {
  InstMatcher m;
  string s = raw;
  if (s.empty())
    throw sol::error("mixin: inst pattern empty");
  bool nontext = false;
  for (unsigned char c : s)
    if (c < 0x20 || c > 0x7e)
      nontext = true;
  if (nontext) {
    m.kind = InstMatcher::Bytes;
    m.bytes = s;
    return m;
  }
  string low = lower_copy(trim_copy(s));
  if (low.empty())
    throw sol::error("mixin: inst pattern empty");
  bool allalpha = !low.empty();
  for (unsigned char c : low)
    if (!std::isalnum(c))
      allalpha = false;
  if (allalpha) {
    m.kind = InstMatcher::Mnemonic;
    m.mnemonic = canon_mnemonic(low);
    return m;
  }
  if (!std::isalpha(static_cast<unsigned char>(low[0])))
    throw sol::error("mixin: bad inst pattern '" + s + "'");
  size_t sp = low.find_first_of(" \t");
  if (sp == string::npos)
    throw sol::error("mixin: bad inst pattern '" + s + "'");
  m.mnemonic = canon_mnemonic(low.substr(0, sp));
  string rest = low.substr(sp);
  vector<string> toks;
  int depth = 0;
  size_t start = 0;
  for (size_t i = 0; i <= rest.size(); ++i) {
    if (i < rest.size() && rest[i] == '[')
      ++depth;
    if (i < rest.size() && rest[i] == ']')
      --depth;
    if (i == rest.size() || (rest[i] == ',' && depth == 0)) {
      string tok = normalize_operand_token(rest.substr(start, i - start));
      if (!tok.empty())
        toks.push_back(tok);
      start = i + 1;
    }
  }
  if (toks.empty()) {
    m.kind = InstMatcher::Mnemonic;
  } else {
    m.kind = InstMatcher::Text;
    m.operands = std::move(toks);
  }
  return m;
}

InstMatcher parse_inst_target(const sol::object &o) {
  if (o.is<double>() || o.is<int64_t>()) {
    int64_t v =
        o.is<double>() ? static_cast<int64_t>(o.as<double>()) : o.as<int64_t>();
    if (v < 0 || v > 255)
      throw sol::error("mixin: inst target opcode byte out of range");
    InstMatcher m;
    m.kind = InstMatcher::Opcode;
    m.opcode = static_cast<uint8_t>(v);
    return m;
  }
  if (!o.is<string>())
    throw sol::error("mixin: inst target needs string or opcode byte");
  return parse_inst_text(o.as<string>());
}

bool inst_matches(const InstMatcher &m, const InsnRec &rec) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(rec.bytes.data());
  size_t len = rec.len;
  if (m.kind == InstMatcher::Bytes)
    return len >= m.bytes.size() &&
           std::memcmp(p, m.bytes.data(), m.bytes.size()) == 0;
  size_t pf = insn_prefix_len(p, len);
  if (pf >= len)
    return false;
  if (m.kind == InstMatcher::Opcode)
    return p[pf] == m.opcode;
  DecodedInsn d;
  if (!decode_insn_fields(p, len, d))
    return false;
  string mn = mnemonic_of(d);
  if (mn.empty() || canon_mnemonic(mn) != m.mnemonic)
    return false;
  if (m.kind == InstMatcher::Mnemonic)
    return true;
  for (auto &tok : m.operands)
    if (!operand_token_match(tok, p, len, d, rec.addr))
      return false;
  return true;
}

vector<uintptr_t> find_inst_sites(uintptr_t func_rt, const InstMatcher &m) {
  FuncScan sc = scan_function(func_rt, func_bound(func_rt));
  vector<uintptr_t> out;
  for (auto &rec : sc.insns)
    if (inst_matches(m, rec))
      out.push_back(rec.addr);
  std::sort(out.begin(), out.end());
  return out;
}

// Ensure func has a head hook capturing unwind snapshots. Reuses an existing
// head Inject when present; otherwise installs a capture-only head hook
void ensure_unwind_head_capture(uintptr_t func_rt, int cleanup_bytes) {
  {
    std::unique_lock lock(g_injects_mutex);
    for (auto &e : g_injects) {
      if (e->mode == Mode::Head && e->site == func_rt) {
        e->unwind_capture = true;
        return;
      }
    }
  }
  string look = read_bytes_at(func_rt, 20);
  if (look.size() < 5)
    throw sol::error("mixin: unwind head capture unreadable at 0x" +
                     std::to_string(func_rt));
  const uint8_t *lp = reinterpret_cast<const uint8_t *>(look.data());
  if (lp[0] == 0xE9)
    throw sol::error("mixin: unwind head capture: entry already patched at "
                     "0x" +
                     std::to_string(func_rt));
  size_t full = x86_site_boundary(lp, look.size(), 5);
  if (full == 0 || full > look.size())
    throw sol::error("mixin: unwind head capture decode failed at 0x" +
                     std::to_string(func_rt));
  string stolen = read_bytes_at(func_rt, full);
  Inject h;
  h.id = g_next_id + 1; // distinct from the interior Inject being installed
  h.label = fmt::format("unwind-capture 0x{:X}", pref_of_runtime(func_rt));
  h.func = func_rt;
  h.site = func_rt;
  h.cont = func_rt + full;
  h.mode = Mode::Head;
  h.unwind_capture = true;
  h.ret_type = Type::Void;
  h.stack_bytes = cleanup_bytes;
  h.callee_cleans = cleanup_bytes > 0;
  string code = build_cave(h, stolen, 0, addr_of(&mixin_bridge));
  uintptr_t cave = patch_asm::find_code_cave(code.size() + 16);
  if (cave == 0)
    throw sol::error("mixin: no code cave for unwind head capture");
  code = build_cave(h, stolen, cave, addr_of(&mixin_bridge));
  if (!patch_asm::protect_write(cave, code.data(), code.size()))
    throw sol::error("mixin: cave write failed (unwind head capture)");
  {
    std::unique_lock lock(g_injects_mutex);
    g_injects.push_back(std::make_unique<Inject>(std::move(h)));
    publish_inject_locked(g_injects.back().get());
  }
  string patch =
      patch_asm::encode_jmp(func_rt, cave) + string(full - 5, '\x90');
  if (!patch_asm::protect_write(func_rt, patch.data(), patch.size()))
    throw sol::error("mixin: site write failed (unwind head capture)");
  ++g_next_id;
  SPDLOG_DEBUG("wmtk.mixin: unwind head capture site=0x{:X} cave=0x{:X}",
               func_rt, cave);
}

int install_inject_inner(const sol::object &target, const sol::table &spec,
                         const sol::function &fn, const string &handler,
                         const sol::table &params, int default_priority = 0,
                         bool is_guard = false) {
  if (!is_guard && spec_has(spec, "guard"))
    throw sol::error("mixin: spec.guard only valid via mixin.guard "
                     "(install separately at the same site)");
  if (!we::resolve_exe_module())
    throw sol::error("mixin: exe base unresolved");
  if (g_lua_thread == 0)
    g_lua_thread = GetCurrentThreadId();
  Inject inj;
  inj.id = g_next_id;
  inj.fn = fn;
  inj.fn_valid = fn.valid();
  inj.handler = handler;
  inj.params = params;

  string at = spec_str(spec, "at", "head");
  if (at == "head")
    inj.mode = Mode::Head;
  else if (at == "return")
    inj.mode = Mode::Return;
  else if (at == "addr")
    inj.mode = Mode::Addr;
  else if (at == "call")
    inj.mode = Mode::Call;
  else if (at == "inst")
    inj.mode = Mode::Inst;
  else
    throw sol::error("mixin: unknown at '" + at +
                     "' (head|return|addr|call|inst)");
  inj.func = resolve_target(target, "target");
  string target_name = target.is<string>() ? target.as<string>() : string();
  inj.label = !target_name.empty()
                  ? target_name
                  : fmt::format("0x{:X}", pref_of_runtime(inj.func));
  string conv_s = spec_str(spec, "conv", "");
  bool conv_explicit = !conv_s.empty();
  Conv conv_val = conv_explicit ? parse_conv(conv_s) : Conv::Cdecl;
  bool stack_bytes_explicit =
      spec["stack_bytes"].is<double>() || spec["stack_bytes"].is<int64_t>();
  inj.ret_type =
      parse_type(spec_str(spec, "ret",
                          (inj.mode == Mode::Addr || inj.mode == Mode::Call ||
                           inj.mode == Mode::Inst)
                              ? "void"
                              : "i32"));
  inj.call_ret_type = parse_type(spec_str(spec, "call_ret", "void"));

  int64_t addr_off = spec_num(spec, "addr", 0);
  int nth = static_cast<int>(spec_num(spec, "nth", 0));
  uintptr_t site = inj.func + static_cast<uintptr_t>(addr_off);
  {
    sol::object addr_o = spec["addr"];
    if (addr_o.is<string>()) {
      string av = trim_copy(addr_o.as<string>());
      if (!av.empty() && (av[0] == '+' || av[0] == '-')) {
        int64_t v = 0;
        if (!parse_i64_full(av.substr(1), v))
          throw sol::error("mixin: bad addr string '" + av + "'");
        site = inj.func + static_cast<uintptr_t>(av[0] == '-' ? -v : v);
      } else {
        uint64_t v = 0;
        if (!parse_u64_full(av, v))
          throw sol::error("mixin: bad addr string '" + av + "'");
        site = resolve_numeric_va(v);
      }
    }
  }
  sol::object call_target_o = spec["target"];
  string shift_s = spec_str(spec, "shift", "");
  sol::object redirect_o = spec["redirect"];
  inj.redirect = redirect_o.is<bool>() && redirect_o.as<bool>();
  sol::object unwind_o = spec["unwind"];
  bool unwind_req = unwind_o.is<bool>() && unwind_o.as<bool>();
  if (unwind_req) {
    if (inj.mode == Mode::Return)
      throw sol::error("mixin: spec.unwind only valid at head|addr|call|inst");
    if (inj.mode == Mode::Head)
      inj.unwind_capture = true;
    else
      inj.unwind = true;
  }
  if (inj.redirect && inj.mode != Mode::Addr && inj.mode != Mode::Call &&
      inj.mode != Mode::Inst)
    throw sol::error("mixin: spec.redirect only valid at=addr|call|inst");
  if (inj.mode == Mode::Call) {
    if (!call_target_o.valid())
      throw sol::error("mixin: at=call needs spec.target");
    if (!shift_s.empty() && shift_s != "before" && shift_s != "after")
      throw sol::error("mixin: shift must be before|after");
    if (spec_has(spec, "args"))
      throw sol::error("mixin: args invalid at=call, use call_args");
    inj.call_target = resolve_target(call_target_o, "call target");
    inj.call_after = shift_s == "after";
    if (inj.redirect && inj.call_after)
      throw sol::error("mixin: spec.redirect at=call only valid shift=before");
    if (inj.call_after && !spec_has(spec, "call_ret"))
      inj.call_ret_type = parse_type("i32");
    inj.call_nth = nth;
    vector<uintptr_t> sites = find_call_sites(inj.func, inj.call_target);
    int idx = nth == -1 ? static_cast<int>(sites.size()) - 1 : nth;
    if (nth < -1 || idx < 0 || idx >= static_cast<int>(sites.size()))
      throw sol::error(
          "mixin: call target not found (nth=" + std::to_string(nth) +
          ", found=" + std::to_string(sites.size()) + ")");
    site = sites[static_cast<size_t>(idx)];
  } else if (inj.mode == Mode::Inst) {
    if (!call_target_o.valid())
      throw sol::error("mixin: at=inst needs spec.target");
    if (!shift_s.empty() && shift_s != "before" && shift_s != "after")
      throw sol::error("mixin: shift must be before|after");
    if (spec_has(spec, "args"))
      throw sol::error("mixin: args invalid at=inst, use locals");
    if (spec_has(spec, "call_args"))
      throw sol::error("mixin: spec.call_args only valid at=call");
    inj.call_after = shift_s == "after";
    if (inj.redirect && inj.call_after)
      throw sol::error("mixin: spec.redirect at=inst only valid shift=before");
    if (inj.call_after && !spec_has(spec, "call_ret"))
      inj.call_ret_type = parse_type("i32");
    inj.call_nth = nth;
    InstMatcher matcher = parse_inst_target(call_target_o);
    vector<uintptr_t> sites = find_inst_sites(inj.func, matcher);
    int idx = nth == -1 ? static_cast<int>(sites.size()) - 1 : nth;
    if (nth < -1 || idx < 0 || idx >= static_cast<int>(sites.size()))
      throw sol::error(
          "mixin: inst target not found (nth=" + std::to_string(nth) +
          ", found=" + std::to_string(sites.size()) + ")");
    site = sites[static_cast<size_t>(idx)];
    string ib = read_bytes_at(site, 15);
    size_t il = 0;
    if (ib.size() < 15 ||
        !x86_len_one(reinterpret_cast<const uint8_t *>(ib.data()), ib.size(),
                     il) ||
        il == 0)
      throw sol::error("mixin: cannot decode matched instruction at 0x" +
                       std::to_string(site));
    inj.inst_len = static_cast<int>(il);
    if (inj.redirect && il < 5)
      throw sol::error(
          "mixin: redirect at=inst requires insn len>=5 (span would "
          "consume following insns)");
    if (inj.call_after && il < 5)
      SPDLOG_WARN("wmtk.mixin: inst after at 0x{:X} insn len {} <5; callback "
                  "sees state after following insns in stolen span",
                  site, il);
  } else {
    if (call_target_o.valid())
      throw sol::error("mixin: spec.target only valid at=call|inst");
    if (!shift_s.empty())
      throw sol::error("mixin: spec.shift only valid at=call");
    if (spec_has(spec, "call_args"))
      throw sol::error("mixin: spec.call_args only valid at=call");
  }
  inj.site = site;

  // Site chain: an earlier inject owning this exact site already patched
  // it. Chain this inject behind it (sorted by priority desc) instead of
  // overwriting; owner cave/bridge runs the whole chain. Same mode only
  Inject *chain_owner_ptr = nullptr;
  {
    std::shared_lock lock(g_injects_mutex);
    for (auto &cand : g_injects)
      if (cand->chain_owner && cand->site == site) {
        chain_owner_ptr = cand.get();
        break;
      }
  }
  const bool chained = chain_owner_ptr != nullptr;
  if (chained && chain_owner_ptr->mode != inj.mode)
    throw sol::error(fmt::format(
        "mixin: site 0x{:X} already hooked mode {} - chain needs same mode",
        site, static_cast<int>(chain_owner_ptr->mode)));

  string expect;
  sol::object exp_o = spec["expect"];
  if (exp_o.is<string>())
    expect = exp_o.as<string>();
  bool expect_asm = false;
  vector<InstMatcher> asm_pats;
  size_t asm_bytes = 0;
  if (!expect.empty()) {
    bool printable = true;
    for (unsigned char c : expect)
      if (c < 0x20 || c > 0x7e)
        printable = false;
    if (printable) {
      expect_asm = true;
      size_t st = 0;
      for (size_t i = 0; i <= expect.size(); ++i) {
        if (i == expect.size() || expect[i] == ';') {
          string seg = trim_copy(expect.substr(st, i - st));
          if (!seg.empty())
            asm_pats.push_back(parse_inst_text(seg));
          st = i + 1;
        }
      }
      if (asm_pats.empty())
        throw sol::error("mixin: expect asm pattern empty");
      string look =
          chained ? chain_owner_ptr->stolen_bytes : read_bytes_at(site, 64);
      size_t pos = 0;
      for (const InstMatcher &m : asm_pats) {
        size_t il = 0;
        if (pos >= look.size() ||
            !x86_len_one(reinterpret_cast<const uint8_t *>(look.data()) + pos,
                         look.size() - pos, il) ||
            il == 0)
          throw sol::error(fmt::format(
              "mixin: expect asm decode failed at site 0x{:X} "
              "(expect='{}', bytes=[{}], look_len={})",
              site + pos, expect,
              hex_bytes(look.size() > pos ? look.substr(pos, 8) : string()),
              look.size()));
        InsnRec rec{site + pos, il, look.substr(pos, il)};
        if (!inst_matches(m, rec))
          throw sol::error(
              fmt::format("mixin: expect asm mismatch at site 0x{:X} "
                          "(expect='{}', got=[{}])",
                          site + pos, expect, hex_bytes(rec.bytes)));
        pos += il;
      }
      asm_bytes = pos;
    }
  }
  int64_t len64 = spec_num(spec, "expect_len", 0);
  size_t site_len = len64 > 0
                        ? static_cast<size_t>(len64)
                        : (!expect.empty() && !expect_asm ? expect.size() : 5);
  if (!expect_asm)
    site_len = std::max(site_len, expect.size());
  else if (inj.mode != Mode::Call)
    site_len = std::max(site_len, asm_bytes);
  if (inj.mode == Mode::Call) {
    if (len64 > 0 && len64 != 5)
      throw sol::error("mixin: at=call expect_len fixed at 5 (E8 rel32)");
    if (expect_asm && asm_bytes > 5)
      throw sol::error("mixin: at=call expect asm must fit 5 bytes");
    site_len = 5;
  } else {
    if (site_len < 5)
      throw sol::error("mixin: site expect_len/expect must cover >= 5 bytes");
    // Never resume mid-instruction when len/expect stop inside an instruction
    string look = chained ? string() : read_bytes_at(site, site_len + 15);
    if (look.size() == site_len + 15) {
      const size_t full =
          x86_site_boundary(reinterpret_cast<const uint8_t *>(look.data()),
                            look.size(), site_len);
      if (full > site_len) {
        SPDLOG_WARN("wmtk.mixin: site 0x{:X} len {} splits instruction; "
                    "extending to {}",
                    site, site_len, full);
        site_len = full;
      } else if (full == 0) {
        SPDLOG_WARN("wmtk.mixin: site 0x{:X} length decode failed; keeping "
                    "len {}",
                    site, site_len);
      }
    }
  }

  if (chained)
    site_len = chain_owner_ptr->cont - chain_owner_ptr->site;
  string stolen = chained ? chain_owner_ptr->stolen_bytes.substr(0, site_len)
                          : read_bytes_at(site, site_len);
  if (stolen.size() != site_len)
    throw sol::error(
        fmt::format("mixin: cannot read site bytes at 0x{:X} len={} (got {})",
                    site, site_len, stolen.size()));
  if (!expect.empty() && !expect_asm) {
    size_t cmp_len = inj.mode == Mode::Call ? std::min(expect.size(), size_t{5})
                                            : expect.size();
    if (stolen.compare(0, cmp_len, expect, 0, cmp_len) != 0)
      throw sol::error(
          fmt::format("mixin: expect bytes mismatch at site 0x{:X} "
                      "(expect=[{}], got=[{}])",
                      site, hex_bytes(expect.substr(0, cmp_len)),
                      hex_bytes(stolen.substr(0, cmp_len))));
  }
  if ((inj.mode == Mode::Addr && !inj.redirect) || inj.mode == Mode::Inst) {
    const uint8_t *sp = reinterpret_cast<const uint8_t *>(stolen.data());
    for (size_t off = 0; off < stolen.size();) {
      size_t one = 0;
      if (!x86_len_one(sp + off, stolen.size() - off, one) || one == 0)
        break;
      size_t pf = off;
      while (pf < off + one &&
             (sp[pf] == 0x66 || sp[pf] == 0x67 || sp[pf] == 0xF0 ||
              sp[pf] == 0xF2 || sp[pf] == 0xF3 || sp[pf] == 0x2E ||
              sp[pf] == 0x36 || sp[pf] == 0x3E || sp[pf] == 0x26 ||
              sp[pf] == 0x64 || sp[pf] == 0x65))
        ++pf;
      uint8_t op = pf < off + one ? sp[pf] : 0;
      uint8_t op2 = (op == 0x0F && pf + 1 < off + one) ? sp[pf + 1] : 0;
      if (op == 0xE8 || op == 0xE9 || op == 0xEB || op == 0xEA ||
          (op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3) ||
          op == 0xC2 || op == 0xC3 || op == 0xCA || op == 0xCB ||
          (op == 0x0F && op2 >= 0x80 && op2 <= 0x8F)) {
        SPDLOG_WARN("wmtk.mixin: verbatim cave replay/execute at 0x{:X} "
                    "contains position-dependent insn at +{}; use "
                    "redirect=true if callback replicates it",
                    site, pf);
        break;
      }
      off += one;
    }
  }
  if (inj.mode == Mode::Inst) {
    const uint8_t *sp = reinterpret_cast<const uint8_t *>(stolen.data());
    size_t pf = insn_prefix_len(sp, stolen.size());
    if (pf < stolen.size() && sp[pf] == 0xE8 && pf + 5 <= stolen.size()) {
      int32_t rel = 0;
      std::memcpy(&rel, sp + pf + 1, 4);
      uintptr_t tgt = static_cast<uintptr_t>(
          static_cast<int64_t>(site + pf + 5) + static_cast<int64_t>(rel));
      std::optional<int> cdet = detect_ret_cleanup(tgt);
      if (cdet) {
        inj.call_cleanup = *cdet;
        inj.call_cleanup_known = true;
      }
    }
  }

  // args first (byte offsets feed FieldArg bases)
  std::map<string, int> arg_off;
  int arg_seq = 0;
  int total_arg_bytes = 0;
  sol::object args_o = spec["args"];
  if (args_o.is<sol::table>()) {
    for (auto &kv : args_o.as<sol::table>()) {
      if (!kv.first.is<string>())
        continue;
      CellSpec c;
      c.name = kv.first.as<string>();
      c.kind = CellSpec::Arg;
      int idx = arg_seq;
      if (kv.second.is<string>()) {
        c.type = parse_type(kv.second.as<string>());
      } else if (kv.second.is<sol::table>()) {
        auto t = kv.second.as<sol::table>();
        c.type = parse_type(type_str_of(t));
        sol::object io = t["idx"];
        if (io.is<double>())
          idx = static_cast<int>(io.as<double>());
      } else {
        continue;
      }
      c.off = static_cast<int64_t>(idx) * 4;
      // widen offset for 8-byte args before this index is caller-declared;
      // spec authors use idx with 4-byte slots in practice (x86 pushes)
      arg_off[c.name] = static_cast<int>(c.off);
      inj.cells.push_back(c);
      total_arg_bytes = std::max(total_arg_bytes,
                                 static_cast<int>(c.off) + type_size(c.type));
      ++arg_seq;
    }
  }
  inj.priority =
      spec_has(spec, "priority")
          ? static_cast<int>(spec_num(spec, "priority", default_priority))
          : default_priority;

  // conv/stack_bytes: explicit spec > detected ret cleanup > name inference
  {
    int64_t sb_spec = spec_num(spec, "stack_bytes", 0);
    std::optional<int> detected;
    if (inj.mode == Mode::Head || inj.mode == Mode::Return ||
        inj.mode == Mode::Call || inj.mode == Mode::Inst)
      detected = detect_ret_cleanup(inj.func);
    if (conv_explicit) {
      inj.callee_cleans = conv_val == Conv::Thiscall ||
                          conv_val == Conv::Stdcall ||
                          conv_val == Conv::Fastcall;
      inj.stack_bytes = stack_bytes_explicit
                            ? static_cast<int>(sb_spec)
                            : (detected ? *detected : total_arg_bytes);
    } else if (detected) {
      inj.stack_bytes =
          stack_bytes_explicit ? static_cast<int>(sb_spec) : *detected;
      inj.callee_cleans = inj.stack_bytes > 0;
    } else {
      inj.callee_cleans = target_name.find("::") != string::npos;
      inj.stack_bytes =
          stack_bytes_explicit ? static_cast<int>(sb_spec) : total_arg_bytes;
    }
    if (inj.mode == Mode::Call) {
      std::optional<int> cdet = detect_ret_cleanup(inj.call_target);
      if (cdet) {
        inj.call_cleanup = *cdet;
        inj.call_cleanup_known = true;
      } else {
        SPDLOG_WARN("wmtk.mixin: call cleanup undetected at 0x{:X}; "
                    "ctx:cancel assumes cdecl (no arg cleanup)",
                    inj.call_target);
      }
    }
  }

  // call_args (at=call only): stack args at callsite, arg0 at esp
  {
    sol::object ca_o = spec["call_args"];
    if (ca_o.is<sol::table>()) {
      if (args_o.is<sol::table>())
        throw sol::error("mixin: args and call_args are mutually exclusive");
      int ca_seq = 0;
      for (auto &kv : ca_o.as<sol::table>()) {
        if (!kv.first.is<string>())
          continue;
        CellSpec c;
        c.name = kv.first.as<string>();
        c.kind = CellSpec::CallArg;
        int idx = ca_seq;
        if (kv.second.is<string>()) {
          c.type = parse_type(kv.second.as<string>());
        } else if (kv.second.is<sol::table>()) {
          auto t = kv.second.as<sol::table>();
          c.type = parse_type(type_str_of(t));
          sol::object io = t["idx"];
          if (io.is<double>())
            idx = static_cast<int>(io.as<double>());
        } else {
          continue;
        }
        c.off = static_cast<int64_t>(idx) * 4;
        inj.cells.push_back(c);
        ++ca_seq;
      }
    }
  }

  // locals (tier 2/4 cells)
  sol::object locals_o = spec["locals"];
  if (locals_o.is<sol::table>()) {
    for (auto &kv : locals_o.as<sol::table>()) {
      if (!kv.first.is<string>())
        continue;
      CellSpec c;
      c.name = kv.first.as<string>();
      if (kv.second.is<string>()) {
        c.kind = CellSpec::Reg;
        c.reg_snap = snap_index_of(kv.second.as<string>());
        c.type = Type::I32;
      } else if (kv.second.is<sol::table>()) {
        auto t = kv.second.as<sol::table>();
        c.type = parse_type(type_str_of(t));
        sol::object reg_o = t["reg"];
        sol::object stack_o = t["stack"];
        sol::object glob_o = t["global"];
        if (reg_o.is<string>()) {
          c.kind = CellSpec::Reg;
          c.reg_snap = snap_index_of(reg_o.as<string>());
        } else if (stack_o.is<string>()) {
          bool ebp = false;
          int64_t so = 0;
          if (!parse_stack_ref(stack_o.as<string>(), ebp, so))
            throw sol::error("mixin: bad stack ref for local '" + c.name + "'");
          c.kind = ebp ? CellSpec::StackEbp : CellSpec::StackEsp;
          c.off = so;
        } else if (glob_o.is<string>()) {
          c.kind = CellSpec::Global;
          c.global_name = glob_o.as<string>();
          c.off = spec_num(t, "off", 0);
        } else {
          continue;
        }
      } else {
        continue;
      }
      if (c.kind == CellSpec::Reg && c.reg_snap < 0)
        throw sol::error("mixin: unknown register for local '" + c.name + "'");
      inj.cells.push_back(c);
    }
  }

  // fields (this-relative or arg-relative)
  sol::object fields_o = spec["fields"];
  if (fields_o.is<sol::table>()) {
    for (auto &kv : fields_o.as<sol::table>()) {
      if (!kv.first.is<string>() || !kv.second.is<sol::table>())
        continue;
      auto t = kv.second.as<sol::table>();
      CellSpec c;
      c.name = kv.first.as<string>();
      c.type = parse_type(type_str_of(t));
      c.off = spec_num(t, "off", 0);
      string base = spec_str(t, "base", "this");
      auto ait = arg_off.find(base);
      if (base == "this") {
        c.kind = CellSpec::FieldThis;
      } else if (ait != arg_off.end()) {
        c.kind = CellSpec::FieldArg;
        c.base_arg_off = ait->second;
      } else {
        throw sol::error("mixin: field base '" + base + "' not this/arg");
      }
      inj.cells.push_back(c);
    }
  }

  // guard checks: name -> {t/type, idx|reg|stack, cmp, value, exit?, addr?}
  // cmp: "gt"/"ge"/"eq"/"lt"/"le"/"ne" (mixin.cmp.gt etc.) or 0..5. Fail
  // action: addr -> jump, exit -> fake-return (head), neither -> skip inject.
  {
    sol::object guard_o = spec["guard"];
    if (guard_o.is<sol::table>()) {
      for (auto &kv : guard_o.as<sol::table>()) {
        if (!kv.first.is<string>() || !kv.second.is<sol::table>())
          continue;
        auto t = kv.second.as<sol::table>();
        Inject::GuardCheck gc;
        gc.cell.name = kv.first.as<string>();
        gc.cell.type = parse_type(type_str_of(t));
        const string cname = gc.cell.name;
        sol::object reg_o = t["reg"];
        sol::object stack_o = t["stack"];
        sol::object idx_o = t["idx"];
        if (cname == "this" && !reg_o.is<string>() && !stack_o.is<string>() &&
            !idx_o.is<double>()) {
          gc.cell.kind = CellSpec::Reg;
          gc.cell.reg_snap = kSnapEcx;
        } else if (reg_o.is<string>()) {
          gc.cell.kind = CellSpec::Reg;
          gc.cell.reg_snap = snap_index_of(reg_o.as<string>());
          if (gc.cell.reg_snap < 0)
            throw sol::error("mixin: guard unknown register '" + cname + "'");
        } else if (stack_o.is<string>()) {
          bool ebp = false;
          int64_t so = 0;
          if (!parse_stack_ref(stack_o.as<string>(), ebp, so))
            throw sol::error("mixin: guard bad stack ref '" + cname + "'");
          gc.cell.kind = ebp ? CellSpec::StackEbp : CellSpec::StackEsp;
          gc.cell.off = so;
        } else if (idx_o.is<double>()) {
          gc.cell.kind = CellSpec::Arg;
          gc.cell.off = static_cast<int64_t>(idx_o.as<double>()) * 4;
        } else {
          const CellSpec *existing = find_cell(inj, cname);
          if (existing == nullptr)
            throw sol::error("mixin: guard unknown cell '" + cname + "'");
          gc.cell = *existing;
        }
        sol::object cmp_o = t["cmp"];
        if (cmp_o.is<string>()) {
          const string cs = cmp_o.as<string>();
          if (cs == "gt")
            gc.cmp = Inject::GuardGt;
          else if (cs == "ge")
            gc.cmp = Inject::GuardGe;
          else if (cs == "eq")
            gc.cmp = Inject::GuardEq;
          else if (cs == "lt")
            gc.cmp = Inject::GuardLt;
          else if (cs == "le")
            gc.cmp = Inject::GuardLe;
          else if (cs == "ne")
            gc.cmp = Inject::GuardNe;
          else
            throw sol::error("mixin: guard bad cmp '" + cs + "'");
        } else if (cmp_o.is<double>()) {
          const int ci = static_cast<int>(cmp_o.as<double>());
          if (ci < Inject::GuardGt || ci > Inject::GuardNe)
            throw sol::error("mixin: guard cmp out of range");
          gc.cmp = static_cast<uint8_t>(ci);
        }
        sol::object val_o = t["value"];
        gc.value = val_o.is<double>() ? val_o.as<double>() : 0.0;
        sol::object exit_o = t["exit"];
        gc.has_exit = exit_o.is<bool>() && exit_o.as<bool>();
        if (gc.has_exit && inj.mode != Mode::Head)
          throw sol::error(
              "mixin: guard exit=true only valid at head (fake-return)");
        sol::object addr_o = t["addr"];
        if (addr_o.valid()) {
          gc.jump_runtime = resolve_target(addr_o, "guard addr");
          gc.has_jump = true;
        }
        inj.guards.push_back(gc);
      }
    }
  }

  if (!handler.empty()) {
    const auto hit = g_handlers.find(handler);
    if (hit == g_handlers.end())
      throw sol::error("mixin: unknown C handler '" + handler + "'");
    inj.handler_fn = hit->second;
  }

  if (inj.unwind) {
    void *buf = alloc_mem(32);
    inj.unwind_pending = buf != nullptr ? addr_of(buf) : 0;
    if (inj.unwind_pending == 0)
      throw sol::error("mixin: unwind buffer alloc failed");
    int cleanup = 0;
    if (std::optional<int> cdet = detect_ret_cleanup(inj.func))
      cleanup = *cdet;
    else
      SPDLOG_WARN("wmtk.mixin: unwind host cleanup undetected at 0x{:X}; "
                  "assuming cdecl",
                  inj.func);
    ensure_unwind_head_capture(inj.func, cleanup);
  }

  inj.cont = site + site_len;
  if (inj.mode == Mode::Head || inj.mode == Mode::Return) {
    // verbatim replay breaks on position-dependent relative branches;
    // heuristic byte scan (false positives possible, warning only)
    for (size_t i = 0; i + 1 < stolen.size(); ++i) {
      uint8_t op = static_cast<uint8_t>(stolen[i]);
      if (op == 0xE8 || op == 0xE9 || op == 0xEB ||
          (op >= 0x70 && op <= 0x7F)) {
        SPDLOG_WARN("wmtk.mixin: stolen bytes at 0x{:X} may contain a "
                    "relative branch/call at +{} (replay unsafe)",
                    site, i);
        break;
      }
    }
  }
  uintptr_t cave = 0;
  if (!chained) {
    string code = inj.mode == Mode::Call
                      ? build_call_cave(inj, 0, addr_of(&mixin_bridge))
                      : build_cave(inj, stolen, 0, addr_of(&mixin_bridge));
    cave = patch_asm::find_code_cave(code.size() + 16);
    if (cave == 0)
      throw sol::error(
          fmt::format("mixin: no code cave found (need {} bytes, site 0x{:X})",
                      code.size() + 16, site));
    code = inj.mode == Mode::Call
               ? build_call_cave(inj, cave, addr_of(&mixin_bridge))
               : build_cave(inj, stolen, cave, addr_of(&mixin_bridge));
    if (!patch_asm::protect_write(cave, code.data(), code.size()))
      throw sol::error(fmt::format(
          "mixin: cave write failed (cave 0x{:X}, size {}, site 0x{:X})", cave,
          code.size(), site));
  }

  if (inj.fn_valid) {
    lua_State *L = theLua().lua_state();
    inj.fn.push();
    inj.fn_ref = luaL_ref(L, LUA_REGISTRYINDEX);
  }

  Inject *stored_ptr = nullptr;
  {
    std::unique_lock lock(g_injects_mutex);
    g_injects.push_back(std::make_unique<Inject>(std::move(inj)));
    stored_ptr = g_injects.back().get();
    publish_inject_locked(stored_ptr);
    if (chained) {
      Inject *own = chain_owner_ptr;
      if (own->chain_head == nullptr)
        own->chain_head = own;
      bool dup_pri = false;
      for (Inject *c = own->chain_head; c != nullptr; c = c->chain_next)
        if (c->priority == stored_ptr->priority)
          dup_pri = true;
      if (dup_pri)
        SPDLOG_WARN("wmtk.mixin: chained inject id={} at site 0x{:X} shares "
                    "priority {} with existing chain member (set distinct "
                    "spec.priority to silence)",
                    stored_ptr->id, site, stored_ptr->priority);
      if (own->chain_head->priority < stored_ptr->priority) {
        stored_ptr->chain_next = own->chain_head;
        own->chain_head = stored_ptr;
      } else {
        Inject *cur = own->chain_head;
        while (cur->chain_next != nullptr &&
               cur->chain_next->priority >= stored_ptr->priority)
          cur = cur->chain_next;
        stored_ptr->chain_next = cur->chain_next;
        cur->chain_next = stored_ptr;
      }
    } else {
      stored_ptr->chain_owner = true;
      stored_ptr->chain_head = stored_ptr;
      stored_ptr->stolen_bytes = stolen;
    }
  }
  Inject &stored = *stored_ptr;
  bool ok = true;
  if (!chained) {
    string patch =
        patch_asm::encode_jmp(site, cave) + string(site_len - 5, '\x90');
    ok = patch_asm::protect_write(site, patch.data(), patch.size());
  }
  if (!ok)
    throw sol::error(fmt::format(
        "mixin: site write failed (site 0x{:X}, len {}, cave 0x{:X})", site,
        site_len, cave));
  ++g_next_id;
  SPDLOG_DEBUG("wmtk.mixin: inject id={} site=0x{:X} cave=0x{:X} mode={} "
               "handler={}",
               stored.id, site, cave, static_cast<int>(stored.mode),
               stored.handler);
  return stored.id;
}

// Boundary wrapper: never throw across the Lua C boundary (throwing
// through LuaJIT frames hangs instead of raising a catchable error)
int install_inject(const sol::object &target, const sol::table &spec,
                   const sol::function &fn, const string &handler,
                   const sol::table &params, int default_priority = 0,
                   bool is_guard = false) {
  try {
    return install_inject_inner(target, spec, fn, handler, params,
                                default_priority, is_guard);
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: inject failed: {}\n  {}\n  lua traceback:\n{}",
                 e.what(),
                 describe_spec_for_log(spec, target, fn, handler, is_guard),
                 lua_traceback_str(theLua().lua_state(), 1));
  } catch (...) {
    SPDLOG_ERROR("wmtk.mixin: inject failed (unknown exception)\n  {}\n  lua "
                 "traceback:\n{}",
                 describe_spec_for_log(spec, target, fn, handler, is_guard),
                 lua_traceback_str(theLua().lua_state(), 1));
  }
  return -1;
}

// --- wmtk.call dispatch ---------------------------------------------------

template <typename Ptr> Ptr ptr_cast(uintptr_t a) {
  // NOLINTNEXTLINE(performance-no-int-to-ptr)
  return reinterpret_cast<Ptr>(a);
}
template <typename R> R ct0(uintptr_t a, void *t) {
  typedef R(WMTK_THISCALL * Fn)(void *);
  return (ptr_cast<Fn>(a))(t);
}
template <typename R> R ct1(uintptr_t a, void *t, uintptr_t x) {
  typedef R(WMTK_THISCALL * Fn)(void *, uintptr_t);
  return (ptr_cast<Fn>(a))(t, x);
}
template <typename R> R ct2(uintptr_t a, void *t, uintptr_t x, uintptr_t y) {
  typedef R(WMTK_THISCALL * Fn)(void *, uintptr_t, uintptr_t);
  return (ptr_cast<Fn>(a))(t, x, y);
}
template <typename R>
R ct3(uintptr_t a, void *t, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R(WMTK_THISCALL * Fn)(void *, uintptr_t, uintptr_t, uintptr_t);
  return (ptr_cast<Fn>(a))(t, x, y, z);
}
template <typename R>
R ct4(uintptr_t a, void *t, uintptr_t x, uintptr_t y, uintptr_t z,
      uintptr_t w) {
  typedef R(WMTK_THISCALL * Fn)(void *, uintptr_t, uintptr_t, uintptr_t,
                                uintptr_t);
  return (ptr_cast<Fn>(a))(t, x, y, z, w);
}
template <typename R> R cc0(uintptr_t a) {
  typedef R(__cdecl * Fn)();
  return (ptr_cast<Fn>(a))();
}
template <typename R> R cc1(uintptr_t a, uintptr_t x) {
  typedef R(__cdecl * Fn)(uintptr_t);
  return (ptr_cast<Fn>(a))(x);
}
template <typename R> R cc2(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R(__cdecl * Fn)(uintptr_t, uintptr_t);
  return (ptr_cast<Fn>(a))(x, y);
}
template <typename R>
R cc3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R(__cdecl * Fn)(uintptr_t, uintptr_t, uintptr_t);
  return (ptr_cast<Fn>(a))(x, y, z);
}
template <typename R>
R cc4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R(__cdecl * Fn)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
  return (ptr_cast<Fn>(a))(x, y, z, w);
}
template <typename R> R cs1(uintptr_t a, uintptr_t x) {
  typedef R Fn(uintptr_t) __attribute__((stdcall));
  return (ptr_cast<Fn *>(a))(x);
}
template <typename R> R cs2(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R Fn(uintptr_t, uintptr_t) __attribute__((stdcall));
  return (ptr_cast<Fn *>(a))(x, y);
}
template <typename R>
R cs3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t) __attribute__((stdcall));
  return (ptr_cast<Fn *>(a))(x, y, z);
}
template <typename R>
R cs4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((stdcall));
  return (ptr_cast<Fn *>(a))(x, y, z, w);
}
template <typename R> R cf1(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R Fn(uintptr_t, uintptr_t) __attribute__((fastcall));
  return (ptr_cast<Fn *>(a))(x, y);
}
template <typename R>
R cf2(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t) __attribute__((fastcall));
  return (ptr_cast<Fn *>(a))(x, y, z);
}
template <typename R>
R cf3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((fastcall));
  return (ptr_cast<Fn *>(a))(x, y, z, w);
}
template <typename R>
R cf4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w,
      uintptr_t v) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((fastcall));
  return (ptr_cast<Fn *>(a))(x, y, z, w, v);
}

template <typename R>
R call_as(Conv conv, uintptr_t addr, uintptr_t th, const vector<uintptr_t> &a) {
  auto A = [&](size_t i) -> uintptr_t { return i < a.size() ? a[i] : 0; };
  void *tp = ptr_at<void>(th);
  switch (conv) {
  case Conv::Thiscall:
    switch (a.size()) {
    case 0:
      return ct0<R>(addr, tp);
    case 1:
      return ct1<R>(addr, tp, A(0));
    case 2:
      return ct2<R>(addr, tp, A(0), A(1));
    case 3:
      return ct3<R>(addr, tp, A(0), A(1), A(2));
    case 4:
      return ct4<R>(addr, tp, A(0), A(1), A(2), A(3));
    default:
      break;
    }
    break;
  case Conv::Stdcall:
    switch (a.size()) {
    case 1:
      return cs1<R>(addr, A(0));
    case 2:
      return cs2<R>(addr, A(0), A(1));
    case 3:
      return cs3<R>(addr, A(0), A(1), A(2));
    case 4:
      return cs4<R>(addr, A(0), A(1), A(2), A(3));
    default:
      break;
    }
    break;
  case Conv::Fastcall:
    switch (a.size()) {
    case 0:
      return cf1<R>(addr, th, 0);
    case 1:
      return cf1<R>(addr, th, A(0));
    case 2:
      return cf2<R>(addr, th, A(0), A(1));
    case 3:
      return cf3<R>(addr, th, A(0), A(1), A(2));
    case 4:
      return cf4<R>(addr, th, A(0), A(1), A(2), A(3));
    default:
      break;
    }
    break;
  default:
    switch (a.size()) {
    case 0:
      return cc0<R>(addr);
    case 1:
      return cc1<R>(addr, A(0));
    case 2:
      return cc2<R>(addr, A(0), A(1));
    case 3:
      return cc3<R>(addr, A(0), A(1), A(2));
    case 4:
      return cc4<R>(addr, A(0), A(1), A(2), A(3));
    default:
      break;
    }
    break;
  }
  throw sol::error("mixin: wmtk.call arg count > 4 unsupported");
}

string class_of(const string &name) {
  size_t p = name.rfind("::");
  return p == string::npos ? string() : name.substr(0, p);
}

uintptr_t global_object_of(const string &global_name) {
  // Prefer Global entries: a same-named local (e.g. local "gData") must
  // not shadow the global singleton this resolution
  const we::NamedAddress *hits[64];
  int n = we::find_named_all(global_name.c_str(), hits, 64);
  uintptr_t pref = 0;
  for (int i = 0; i < n && i < 64; ++i) {
    if (hits[i]->type == we::NamedAddressType::Global) {
      pref = hits[i]->va;
      break;
    }
  }
  if (pref == 0)
    pref = we::resolve_named_va(global_name.c_str());
  if (pref == 0)
    return 0;
  uintptr_t obj = 0;
  mem_read(runtime_of_pref(pref), obj);
  return obj;
}

const char *global_for_class(const string &cls) {
  if (cls == "ScriptManager_G")
    return "g_scriptManager";
  if (cls == "HandleManager_Z")
    return "gData";
  if (cls == "Console_Z")
    return "g_tscState";
  return "";
}

uintptr_t lua_arg_value(const sol::object &o) {
  if (o.is<bool>())
    return o.as<bool>() ? 1 : 0;
  if (o.is<string>()) {
    // Lua string storage stays alive on the VM stack during the call
    return addr_of(o.as<const char *>());
  }
  return as_addr(o);
}

sol::object call_impl_inner(sol::this_state ts, sol::variadic_args args,
                            const char *forced_conv) {
  sol::state_view lua = ts;
  // Snapshot caller stack: native SEH faults inside the calleee bypass
  // the catch below, crash handler falls back to this snapshot.
  lua_state::note_context(forced_conv != nullptr && forced_conv[0] != '\0'
                              ? "wmtk.call_thiscall/cdecl"
                              : "wmtk.call");
  if (args.size() < 1)
    throw sol::error("wmtk.call: missing target");
  const sol::object &target = args[0];
  size_t i = 1;
  string target_name = target.is<string>() ? target.as<string>() : string();
  Conv conv = forced_conv != nullptr && forced_conv[0] != '\0'
                  ? parse_conv(forced_conv)
                  : (target_name.find("::") != string::npos ? Conv::Thiscall
                                                            : Conv::Cdecl);
  Type ret = Type::I32;
  string this_kind; // "", "arg0", "global:<name>", "value:<n>"
  sol::object second =
      args.size() > 1 ? args[1] : sol::make_object(lua, sol::nil);
  const bool unforced = forced_conv == nullptr || forced_conv[0] == '\0';
  if (second.is<sol::table>()) {
    auto t = second.as<sol::table>();
    sol::object co = t["conv"];
    sol::object to = t["this"];
    sol::object ro = t["ret"];
    if (co.is<string>() || to.is<double>() || to.is<string>() ||
        ro.is<string>()) {
      if (unforced && co.is<string>())
        conv = parse_conv(co.as<string>());
      if (ro.is<string>())
        ret = parse_type(ro.as<string>());
      if (to.is<double>())
        this_kind = "value";
      else if (to.is<string>())
        this_kind = "global:" + to.as<string>();
      i = 2;
    }
  }
  uintptr_t addr = 0;
  if (!target_name.empty()) {
    addr = resolve_target(target, "call target");
  } else {
    if (forced_conv == nullptr && this_kind.empty() &&
        second.is<sol::table>() && !second.as<sol::table>()["conv"].valid())
      throw sol::error("wmtk.call: numeric target needs opts {conv=...}");
    addr = resolve_target(target, "call target");
  }

  vector<uintptr_t> av;
  for (; i < args.size(); ++i)
    av.push_back(lua_arg_value(args[static_cast<int>(i)]));

  uintptr_t th = 0;
  if (conv == Conv::Thiscall || conv == Conv::Fastcall) {
    if (this_kind == "value") {
      sol::object thiso = second.as<sol::table>()["this"];
      th = static_cast<uintptr_t>(thiso.as<double>());
    } else if (this_kind.rfind("global:", 0) == 0) {
      th = global_object_of(this_kind.substr(7));
    } else if (!target_name.empty()) {
      const char *g = global_for_class(class_of(target_name));
      if (g[0] != '\0')
        th = global_object_of(g);
      else if (!av.empty()) {
        th = av[0];
        av.erase(av.begin());
      }
    } else if (!av.empty()) {
      th = av[0];
      av.erase(av.begin());
    }
  }

  uint32_t raw = 0;
  switch (ret) {
  case Type::Void:
    (void)call_as<uint32_t>(conv, addr, th, av);
    return sol::make_object(lua, sol::nil);
  case Type::I64: {
    int64_t v = call_as<int64_t>(conv, addr, th, av);
    return sol::make_object(lua, static_cast<double>(v));
  }
  case Type::F64: {
    double v = call_as<double>(conv, addr, th, av);
    return sol::make_object(lua, v);
  }
  default:
    raw = call_as<uint32_t>(conv, addr, th, av);
    if (ret == Type::I32)
      return sol::make_object(lua,
                              static_cast<double>(static_cast<int32_t>(raw)));
    if (ret == Type::F32) {
      float f = 0;
      std::memcpy(&f, &raw, 4);
      return sol::make_object(lua, static_cast<double>(f));
    }
    return sol::make_object(lua, static_cast<double>(raw));
  }
}

string call_log_desc(const char *forced_conv, sol::variadic_args args) {
  try {
    string impl = "wmtk.call";
    if (forced_conv != nullptr && forced_conv[0] != '\0')
      impl = string("wmtk.call_") + forced_conv;
    string out = fmt::format("impl={} argc={}", impl, args.size());
    sol::object target = args.size() > 0 ? args[0] : sol::object();
    out += " target=" + describe_lua_obj(target);
    size_t start = 1;
    if (args.size() > 1) {
      sol::object second = args[1];
      if (second.is<sol::table>()) {
        sol::table t = second.as<sol::table>();
        sol::object co = t["conv"];
        sol::object to = t["this"];
        sol::object ro = t["ret"];
        out += " opts=" + describe_lua_obj(second);
        if (co.is<string>() || to.is<double>() || to.is<string>() ||
            ro.is<string>())
          start = 2;
      }
    }
    out += " args=[";
    for (size_t i = start; i < args.size(); ++i) {
      if (i != start)
        out += ", ";
      out += describe_lua_obj(sol::object(args[static_cast<int>(i)]));
    }
    out += ']';
    return out;
  } catch (...) {
    return "call=<unprintable>";
  }
}

sol::object call_impl(sol::this_state ts, sol::variadic_args args,
                      const char *forced_conv) {
  try {
    return call_impl_inner(ts, args, forced_conv);
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.call failed: {}\n  {}\n  lua traceback:\n{}", e.what(),
                 call_log_desc(forced_conv, args),
                 lua_traceback_str(theLua().lua_state(), 1));
  } catch (...) {
    SPDLOG_ERROR("wmtk.call failed (unknown exception)\n  {}\n  lua "
                 "traceback:\n{}",
                 call_log_desc(forced_conv, args),
                 lua_traceback_str(theLua().lua_state(), 1));
  }
  return sol::make_object(sol::state_view(ts), sol::nil);
}

void *state_block_impl(const char *name, size_t size) {
  // Per-thread last-hit memo: blocks are process-lifetime, callers
  // re-resolve the same block constantly (keyed std::map walk otherwise)
  static thread_local string last_name;
  static thread_local void *last_ptr = nullptr;
  if (last_ptr != nullptr && last_name == name)
    return last_ptr;
  auto it = g_blocks.find(name);
  if (it == g_blocks.end()) {
    auto blk = std::make_unique<uint8_t[]>(size);
    std::memset(blk.get(), 0, size);
    it = g_blocks.emplace(name, std::move(blk)).first;
  }
  last_name = name;
  last_ptr = it->second.get();
  return last_ptr;
}

} // namespace

bool register_c(const char *name, WmtkHookHandler fn) {
  if (name == nullptr || name[0] == '\0' || fn == nullptr)
    return false;
  if (g_handlers.count(name) != 0)
    return false;
  g_handlers[name] = fn;
  return true;
}

void *state_block(const char *name, size_t size) {
  return state_block_impl(name, size);
}

void *alloc_mem(size_t size) {
  void *p =
      VirtualAlloc(nullptr, size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
  if (p != nullptr)
    g_allocs.push_back(p);
  return p;
}

void register_all(sol::state &lua) {
  lua.new_usertype<MixinCtx>(
      "wmtk.mixin.ctx", sol::meta_function::index, &ctx_index,
      sol::meta_function::new_index, &ctx_new_index, "cancel", &ctx_cancel,
      "exit", &ctx_exit, "jump", &ctx_jump, "set", &ctx_set, "flow", &ctx_flow);

  // Swap in raw ctx index/new_index (hot field path); save original sol
  // __index for method/unknown delegation
  {
    lua_State *L = lua.lua_state();
    const int top = lua_gettop(L);
    sol::make_object(lua, MixinCtx{nullptr}).push();
    if (lua_getmetatable(L, -1) != 0) {
      lua_pushstring(L, "__index");
      lua_rawget(L, -2);
      g_ctx_orig_index_ref = luaL_ref(L, LUA_REGISTRYINDEX);
      lua_pushcfunction(L, &ctx_index_raw);
      lua_setfield(L, -2, "__index");
      lua_pushcfunction(L, &ctx_new_index_raw);
      lua_setfield(L, -2, "__new_index");
      lua_pop(L, 1); // metatable
    }
    lua_settop(L, top);
  }

  sol::table mx = lua.create_table();
  // Install a hook. spec.at: head(default)|return|addr|call|inst
  // head/return: args (stack idx from 0), ret=host function ret, addr=offset,
  //   expect_len/expect stolen prologue/epilogue replayed; ctx:cancel fake-ret
  // addr: addr offset ("+0x90" local, "0x..." global VA, number=offset),
  //   expect_len/expect, locals/fields; stolen replayed unless redirect=true
  // call: target=callee, shift=before|after, nth (0-based, -1 last),
  //   call_args (arg0 at esp), call_ret=callee ret; redirect (before) skips
  //   call
  // inst: target="mov"|"mov eax, 0x5a"|byte-string|opcode byte, shift, nth,
  //   locals/fields, call_ret; redirect (before) skips insn (needs len>=5)
  // common: conv/stack_bytes optional (auto-detected when nil), nth where
  //   applicable, redirect, priority (default 0; guard installs 100);
  //   guard= is mixin.guard-only (inject rejects it): install guards
  //   separately at same site - they chain by priority ahead of mixins.
  //   guard={name={type,idx|reg|stack,cmp=mixin.cmp.gt/ge/eq/lt/le/ne,value,
  //   exit=true|addr=target}} bridge checks (fail+exit/addr stops chain,
  //   fail alone skips guard); multiple injects at one
  //   site chain by descending priority (equal priorities warn);
  //   expect is raw bytes or asm
  //   text ("mov eax,ecx",
  //   ';'-separated sequence matched at site); ctx:exit(addr[, value]) jumps to
  //   addr at any mode (wmtk.addr(...) + off for interior labels); bare
  //   ctx:exit() at head/return cancels (ctx:cancel for fake return with value)
  mx.set_function("inject",
                  [](sol::this_state ts, const sol::object &target,
                     const sol::table &spec, const sol::function &fn) {
                    (void)ts;
                    return install_inject(target, spec, fn, "", sol::nil);
                  });
  // Guard-only install (default priority 100): guard table checks run in
  // the bridge before any Lua/C callback; optional fn runs after all
  // checks pass. Canonical use: null/range pre-checks on hot paths
  mx.set_function("guard", [](sol::this_state ts, const sol::object &target,
                              const sol::table &spec, const sol::table &guard,
                              const sol::optional<sol::function> &fn) {
    (void)ts;
    sol::table merged = theLua().create_table();
    for (auto &kv : spec)
      merged[kv.first] = kv.second;
    merged["guard"] = guard;
    return install_inject(target, merged,
                          fn.has_value() ? *fn : sol::function(sol::nil), "",
                          sol::nil, 100, true);
  });
  mx.set_function("inject_c", [](sol::this_state ts, const sol::object &target,
                                 const sol::table &spec, const string &handler,
                                 const sol::optional<sol::table> &params) {
    (void)ts;
    sol::table empty = sol::nil;
    return install_inject(target, spec, sol::nil, handler,
                          params.value_or(empty));
  });
  // Permanent byte patch. addr: number (preferred VA/runtime) or name; string
  // "0x..." = global preferred VA. expect: raw bytes or asm text (same rules
  // as mixin.inject expect). repl: raw bytes to write.
  mx.set_function("bytes", [](const sol::object &addr, const string &expect,
                              const string &repl) {
    try {
      uintptr_t site = 0;
      if (addr.is<string>()) {
        string s = trim_copy(addr.as<string>());
        if (!s.empty() && (s[0] == '+' || s[0] == '-'))
          throw sol::error("mixin.bytes: local addr not supported, use "
                           "absolute/global address");
        uint64_t v = 0;
        if (parse_u64_full(s, v))
          site = resolve_numeric_va(v);
        else
          site = resolve_target(addr, "bytes addr");
      } else {
        site = resolve_target(addr, "bytes addr");
      }
      bool expect_asm = !expect.empty();
      for (unsigned char c : expect)
        if (c < 0x20 || c > 0x7e)
          expect_asm = false;
      if (expect_asm) {
        vector<InstMatcher> pats;
        size_t st = 0;
        for (size_t i = 0; i <= expect.size(); ++i) {
          if (i == expect.size() || expect[i] == ';') {
            string seg = trim_copy(expect.substr(st, i - st));
            if (!seg.empty())
              pats.push_back(parse_inst_text(seg));
            st = i + 1;
          }
        }
        string look = read_bytes_at(site, 64);
        size_t pos = 0;
        for (const InstMatcher &m : pats) {
          size_t il = 0;
          if (pos >= look.size() ||
              !x86_len_one(reinterpret_cast<const uint8_t *>(look.data()) + pos,
                           look.size() - pos, il) ||
              il == 0) {
            SPDLOG_WARN("wmtk.mixin.bytes: expect asm decode failed at 0x{:X} "
                        "(expect='{}', look_len={})",
                        site + pos, expect, look.size());
            return false;
          }
          InsnRec rec{site + pos, il, look.substr(pos, il)};
          if (!inst_matches(m, rec)) {
            SPDLOG_WARN("wmtk.mixin.bytes: expect asm mismatch at 0x{:X} "
                        "(expect='{}', got=[{}])",
                        site + pos, expect, hex_bytes(rec.bytes));
            return false;
          }
          pos += il;
        }
      } else if (!expect.empty()) {
        string cur = read_bytes_at(site, expect.size());
        if (cur != expect) {
          SPDLOG_WARN("wmtk.mixin.bytes: expect mismatch at 0x{:X} "
                      "(expect=[{}], got=[{}])",
                      site, hex_bytes(expect), hex_bytes(cur));
          return false;
        }
      }
      bool ok = patch_asm::protect_write(site, repl.data(), repl.size());
      if (!ok)
        SPDLOG_WARN("wmtk.mixin.bytes: write failed at 0x{:X} (len {})", site,
                    repl.size());
      return ok;
    } catch (const std::exception &e) {
      SPDLOG_WARN("wmtk.mixin.bytes failed: {}\n  addr={} expect='{}' "
                  "repl=[{}]\n  lua traceback:\n{}",
                  e.what(), describe_lua_obj(addr), expect, hex_bytes(repl),
                  lua_traceback_str(theLua().lua_state(), 1));
      return false;
    }
  });
  mx.set_function("alloc", [](size_t size) {
    void *p = alloc_mem(size);
    return p != nullptr ? static_cast<double>(addr_of(p)) : 0.0;
  });
  mx.set_function("resolve", [](const string &name) {
    uintptr_t pref = we::resolve_named_va(name.c_str());
    return pref != 0 ? static_cast<double>(runtime_of_pref(pref)) : 0.0;
  });
  mx.set_function("set_params", [](int id, const sol::table &params) {
    for (auto &inj : g_injects)
      if (inj->id == id)
        inj->params = params;
    return true;
  });
  // Perf profiling: per-inject bridge callback time (QPC). Off by default;
  // enable here or via the Mixin Profiler ImGui window (console Options)
  mx.set_function("profile_set_enabled", [](bool on) {
    set_profile_enabled(on);
    return on;
  });
  mx.set_function("profile_enabled", []() { return profile_enabled(); });
  mx.set_function("profile_reset", []() {
    profile_reset();
    return true;
  });
  mx.set_function("profile_stats", [](sol::this_state ts) {
    sol::state_view lua = ts;
    sol::table out = lua.create_table();
    int i = 1;
    for (const auto &p : profile_snapshot()) {
      sol::table row = lua.create_table();
      row["id"] = p.id;
      row["label"] = p.label;
      row["handler"] = p.handler;
      row["mode"] = profile_mode_name(p.mode);
      row["func"] = static_cast<double>(p.func);
      row["site"] = static_cast<double>(p.site);
      row["calls"] = static_cast<double>(p.calls);
      row["passthrough"] = static_cast<double>(p.passthrough);
      row["total_ns"] = static_cast<double>(p.total_ns);
      row["max_ns"] = static_cast<double>(p.max_ns);
      row["last_ns"] = static_cast<double>(p.last_ns);
      out[i++] = row;
    }
    return out;
  });
  lua["mixin"] = mx;

  // Guard comparison operators (spec.guard cmp): numbers 0..5
  sol::table cmp = lua.create_table();
  cmp["gt"] = static_cast<int>(Inject::GuardGt);
  cmp["ge"] = static_cast<int>(Inject::GuardGe);
  cmp["eq"] = static_cast<int>(Inject::GuardEq);
  cmp["lt"] = static_cast<int>(Inject::GuardLt);
  cmp["le"] = static_cast<int>(Inject::GuardLe);
  cmp["ne"] = static_cast<int>(Inject::GuardNe);
  mx["cmp"] = cmp;

  sol::table wmtk = lua["wmtk"];
  wmtk.set_function("call", [](sol::this_state ts, sol::variadic_args args) {
    return call_impl(ts, args, "");
  });
  wmtk.set_function("call_thiscall",
                    [](sol::this_state ts, sol::variadic_args args) {
                      return call_impl(ts, args, "thiscall");
                    });
  wmtk.set_function("call_cdecl",
                    [](sol::this_state ts, sol::variadic_args args) {
                      return call_impl(ts, args, "cdecl");
                    });
  wmtk.set_function("state_block", [](const char *name, size_t size) {
    void *p = state_block_impl(name, size);
    return static_cast<double>(addr_of(p));
  });
  std::thread([]() {
    using namespace std::chrono_literals;
    auto last = g_bridge_activity_ms.load();
    for (;;) {
      std::this_thread::sleep_for(1s);
      const uint64_t now = GetTickCount64();
      const uint64_t act = g_bridge_activity_ms.load();
      if (act == last) {
        if (act != 0 && now - act > 4000 && g_lua_thread != 0) {
          HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                     THREAD_QUERY_INFORMATION,
                                 FALSE, g_lua_thread);
          if (th != nullptr) {
            SuspendThread(th);
            CONTEXT ctx{};
            ctx.ContextFlags = CONTEXT_CONTROL;
            if (GetThreadContext(th, &ctx)) {
              SPDLOG_ERROR("wmtk.watchdog: main tid={} stale {}ms eip=0x{:08X} "
                           "esp=0x{:08X} ebp=0x{:08X}",
                           g_lua_thread, now - act, ctx.Eip, ctx.Esp, ctx.Ebp);
              unsigned char stack_buf[4096];
              SIZE_T got = 0;
              if (ReadProcessMemory(GetCurrentProcess(),
                                    ptr_at<const void>(ctx.Esp), stack_buf,
                                    sizeof(stack_buf), &got)) {
                std::string hits;
                for (SIZE_T i = 0; i + 4 <= got; i += 4) {
                  uint32_t v = 0;
                  std::memcpy(&v, stack_buf + i, 4);
                  if (v >= 0x401000 && v < 0xa01000)
                    hits += std::string(" 0x") + std::to_string(v);
                }
                SPDLOG_ERROR("wmtk.watchdog: stack code ptrs:{}", hits);
              }
            }
            ResumeThread(th);
            CloseHandle(th);
          }
        }
      } else {
        last = act;
      }
    }
  }).detach();
}

} // namespace mixin

extern "C" int wmtk_mixin_register_c(const char *name, WmtkHookHandler fn) {
  return mixin::register_c(name, fn) ? 1 : 0;
}

extern "C" uintptr_t wmtk_resolve_va(const char *name) {
  if (name == nullptr || !we::resolve_exe_module())
    return 0;
  uintptr_t pref = we::resolve_named_va(name);
  if (pref == 0)
    return 0;
  return reinterpret_cast<uintptr_t>(we::at(pref));
}

extern "C" uintptr_t wmtk_resolve_global(const char *name) {
  return wmtk_resolve_va(name);
}

namespace mixin {
namespace {

int api_register_c(const char *name, WmtkHookHandler fn) {
  return register_c(name, fn) ? 1 : 0;
}

uintptr_t api_resolve_va(const char *name) { return wmtk_resolve_va(name); }

uintptr_t api_resolve_global(const char *name) {
  return wmtk_resolve_global(name);
}

void *api_state_block(const char *name, size_t size) {
  return state_block(name, size);
}

void *api_alloc(size_t size) { return alloc_mem(size); }

bool api_copy_mem(uintptr_t addr, void *buf, size_t size, bool write) {
  if (size == 0)
    return true;
  if (addr == 0 || buf == nullptr)
    return false;
  auto *bytes = static_cast<uint8_t *>(buf);
  size_t done = 0;
  while (done < size) {
    const uintptr_t cur = addr + done;
    const size_t avail = detail::region_avail(cur, write);
    if (avail == 0)
      return false;
    size_t chunk = size - done;
    if (chunk > avail)
      chunk = avail;
    if (write)
      std::memcpy(ptr_at<void>(cur), bytes + done, chunk);
    else
      std::memcpy(bytes + done, ptr_at<const void>(cur), chunk);
    done += chunk;
  }
  return true;
}

int api_mem_read(uintptr_t addr, void *out, size_t size) {
  return api_copy_mem(addr, out, size, false) ? 1 : 0;
}

int api_mem_write(uintptr_t addr, const void *data, size_t size) {
  return api_copy_mem(addr, const_cast<void *>(data), size, true) ? 1 : 0;
}

void api_log_msg(int level, const char *msg) {
  if (msg == nullptr)
    return;
  int lvl = level;
  if (lvl < static_cast<int>(spdlog::level::trace))
    lvl = static_cast<int>(spdlog::level::trace);
  if (lvl > static_cast<int>(spdlog::level::off))
    lvl = static_cast<int>(spdlog::level::off);
  spdlog::default_logger_raw()->log(static_cast<spdlog::level::level_enum>(lvl),
                                    "{}", msg);
}

} // namespace

const char *profile_mode_name(int mode) {
  switch (mode) {
  case static_cast<int>(Mode::Head):
    return "head";
  case static_cast<int>(Mode::Return):
    return "return";
  case static_cast<int>(Mode::Addr):
    return "addr";
  case static_cast<int>(Mode::Call):
    return "call";
  case static_cast<int>(Mode::Inst):
    return "inst";
  default:
    return "?";
  }
}

namespace {

int64_t prof_read(const int64_t *p) {
  return InterlockedCompareExchange64(
      reinterpret_cast<LONG64 *>(const_cast<int64_t *>(p)), 0, 0);
}

void prof_store(int64_t *p, int64_t v) {
  InterlockedExchange64(reinterpret_cast<LONG64 *>(p), v);
}

} // namespace

std::vector<InjectProfile> profile_snapshot() {
  std::vector<InjectProfile> out;
  std::shared_lock lock(g_injects_mutex);
  out.reserve(g_injects.size());
  for (const auto &inj : g_injects) {
    InjectProfile p;
    p.id = inj->id;
    p.mode = static_cast<int>(inj->mode);
    p.label = inj->label;
    p.handler = inj->handler;
    p.func = inj->func;
    p.site = inj->site;
    p.calls = static_cast<uint64_t>(prof_read(&inj->prof_calls));
    p.passthrough = static_cast<uint64_t>(prof_read(&inj->prof_passthrough));
    p.total_ns = static_cast<uint64_t>(prof_read(&inj->prof_total_ns));
    p.max_ns = static_cast<uint64_t>(prof_read(&inj->prof_max_ns));
    p.last_ns = static_cast<uint64_t>(prof_read(&inj->prof_last_ns));
    out.push_back(std::move(p));
  }
  return out;
}

void profile_reset() {
  std::shared_lock lock(g_injects_mutex);
  for (const auto &inj : g_injects) {
    prof_store(&inj->prof_calls, 0);
    prof_store(&inj->prof_passthrough, 0);
    prof_store(&inj->prof_total_ns, 0);
    prof_store(&inj->prof_max_ns, 0);
    prof_store(&inj->prof_last_ns, 0);
  }
}

bool profile_enabled() {
  return g_profile_enabled.load(std::memory_order_relaxed);
}

void set_profile_enabled(bool on) {
  g_profile_enabled.store(on, std::memory_order_relaxed);
}

void fill_mod_api(WmtkApi *api) {
  if (api == nullptr)
    return;
  std::memset(api, 0, sizeof(*api));
  api->version = WMTK_MOD_ABI_VERSION;
  api->size = sizeof(WmtkApi);
  api->register_c = &api_register_c;
  api->resolve_va = &api_resolve_va;
  api->resolve_global = &api_resolve_global;
  api->state_block = &api_state_block;
  api->alloc = &api_alloc;
  api->mem_read = &api_mem_read;
  api->mem_write = &api_mem_write;
  api->log_msg = &api_log_msg;
}

} // namespace mixin
