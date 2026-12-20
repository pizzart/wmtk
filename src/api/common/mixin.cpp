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

// snapshot stack layout (esp=snap after pushes): ebp,edi,esi,ebx,edx,ecx,
// eax,flags - dword indices
enum SnapIdx {
  kSnapEbp = 0,
  kSnapEdi,
  kSnapEsi,
  kSnapEbx,
  kSnapEdx,
  kSnapEcx,
  kSnapEax,
  kSnapFlags
};
enum MetaIdx {
  kMetaAction = 0,
  kMetaTarget,
  kMetaRetLo,
  kMetaRetHi,
  kMetaHasRet,
  kMetaOrigEsp,
  kMetaReplay,
  kMetaPhase // 0=before/no phase, 1=call after
};
enum class Type { Void, U8, I8, U16, I16, U32, I32, Ptr, F32, F64, I64, U64 };
enum class Conv { Cdecl, Thiscall, Stdcall, Fastcall };
enum class Mode { Head, Return, Addr, Call };

struct CellSpec {
  string name;
  enum Kind {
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

struct Inject {
  int id = 0;
  uintptr_t func = 0; // runtime
  uintptr_t site = 0; // runtime
  uintptr_t cont = 0; // runtime resume after stolen bytes
  uintptr_t exit_label = 0;
  Mode mode = Mode::Head;
  bool callee_cleans = false; // fake EXIT emits ret stack_bytes
  bool redirect = false;     // consume stolen insn(s)/call instead of replaying
  bool call_after = false;   // at=call: shift after vs before
  uintptr_t call_target = 0; // runtime callee VA (at=call)
  int call_nth = 1;
  int call_cleanup = 0; // callee cleanup bytes for call_args base (after)
  bool call_cleanup_known = false;
  Type ret_type = Type::I32;
  int stack_bytes = 0; // callee-cleanup amount for EXIT at head
  vector<CellSpec> cells;
  sol::function fn;
  string handler;
  sol::table params;
};

std::vector<std::unique_ptr<Inject>> g_injects;
std::shared_mutex
    g_injects_mutex; // bridge lookup (shared) vs install push (unique)
DWORD g_lua_thread =
    0; // install thread (game main); bridges elsewhere pass through
std::atomic<uint64_t> g_bridge_activity_ms =
    0; // watchdog heartbeat (temp diag)
std::unordered_map<string, WmtkHookHandler> g_handlers;
std::map<string, std::unique_ptr<uint8_t[]>> g_blocks;
vector<void *> g_allocs;
int g_next_id = 1;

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

// Lua target arg: string name (unique registry lookup) or number (preferred VA)
uintptr_t resolve_target(const sol::object &target, const char *what) {
  if (target.is<string>()) {
    string name = target.as<string>();
    uintptr_t pref = we::resolve_named_va(name.c_str());
    if (pref == 0)
      throw sol::error(string("mixin: ") + what + " name '" + name +
                       "' not found or ambiguous");
    return runtime_of_pref(pref);
  }
  uintptr_t n = as_addr(target);
  if (n == 0)
    throw sol::error(string("mixin: ") + what + " needs name or address");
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

string type_str_of(const sol::table &t) {
  sol::object o = t["type"];
  if (o.get_type() == sol::type::lua_nil)
    o = t["t"];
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

struct BridgeCtx {
  Inject *inj;
  uint32_t *snap;
  uint32_t *meta;
};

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

const CellSpec *find_cell(const Inject &inj, const string &name) {
  for (const auto &c : inj.cells)
    if (c.name == name)
      return &c;
  return nullptr;
}

void set_ret_value(BridgeCtx &b, const sol::object &v) {
  double d = v.is<bool>()     ? (v.as<bool>() ? 1 : 0)
             : v.is<double>() ? v.as<double>()
                              : static_cast<double>(as_addr(v));
  switch (b.inj->ret_type) {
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

double get_ret_value(const BridgeCtx &b) {
  switch (b.inj->ret_type) {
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

struct MixinCtx {
  BridgeCtx b;
};

sol::object ctx_index(MixinCtx &self, const string &key) {
  BridgeCtx &b = self.b;
  sol::state_view lua = theLua();
  if (key == "this")
    return sol::make_object(lua, static_cast<double>(b.snap[kSnapEcx]));
  if (key == "return_addr") {
    if (b.inj->mode == Mode::Call)
      return sol::make_object(lua, static_cast<double>(b.inj->cont));
    uint32_t ra = 0;
    mem_read<uint32_t>(orig_esp_of(b), ra);
    return sol::make_object(lua, static_cast<double>(ra));
  }
  if (key == "phase" && b.inj->mode == Mode::Call)
    return sol::make_object(lua, b.inj->call_after ? "after" : "before");
  if (key == "shift" && b.inj->mode == Mode::Call)
    return sol::make_object(lua, b.inj->call_after ? "after" : "before");
  if (key == "call_target" && b.inj->mode == Mode::Call)
    return sol::make_object(lua, static_cast<double>(b.inj->call_target));
  if (key == "call_nth" && b.inj->mode == Mode::Call)
    return sol::make_object(lua, static_cast<double>(b.inj->call_nth));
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
  (void)write_named(self.b, key, v);
}

void ctx_cancel(MixinCtx &self, sol::optional<double> v) {
  BridgeCtx &b = self.b;
  if (b.inj->mode == Mode::Addr) {
    SPDLOG_ERROR("wmtk.mixin: cancel only valid at head/return/call hooks");
    return;
  }
  if (b.inj->mode == Mode::Call) {
    if (b.inj->call_after) {
      SPDLOG_ERROR("wmtk.mixin: cancel at call only valid shift=before");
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

void ctx_exit(MixinCtx &self, sol::optional<double> v) {
  BridgeCtx &b = self.b;
  if (b.inj->mode != Mode::Addr && b.inj->mode != Mode::Call) {
    ctx_cancel(self, v);
    return;
  }
  if (b.inj->exit_label == 0) {
    SPDLOG_ERROR("wmtk.mixin: ctx:exit at addr/call needs spec.exit label");
    return;
  }
  if (v.has_value())
    set_ret_value(b, sol::make_object(theLua(), v.value()));
  b.meta[kMetaAction] = WMTK_ACT_JUMP;
  b.meta[kMetaTarget] = static_cast<uint32_t>(b.inj->exit_label);
}

void ctx_jump(MixinCtx &self, const sol::object &target,
              sol::optional<double> off) {
  uintptr_t t = 0;
  try {
    t = resolve_target(target, "jump target");
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: ctx:jump failed: {}", e.what());
    return;
  }
  if (off.has_value())
    t += static_cast<uintptr_t>(static_cast<int64_t>(off.value()));
  self.b.meta[kMetaAction] = WMTK_ACT_JUMP;
  self.b.meta[kMetaTarget] = static_cast<uint32_t>(t);
}

void ctx_set(MixinCtx &self, const string &name, const sol::object &v) {
  (void)write_named(self.b, name, v);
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

string build_cave(const Inject &inj, const string &stolen, uintptr_t cave_at,
                  uintptr_t bridge_addr) {
  using namespace patch_asm;
  CaveBuilder cb;
  cb.at = cave_at;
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
  if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64 ||
      inj.ret_type == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44); // mov edx,[esp+44] ret_hi
  cb.label("pass_no_ret");
  emit_pop_snapshot(cb);
  if (inj.mode == Mode::Addr && inj.redirect) {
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
  } else {
    // not consumed: replay stolen bytes (addr default, head/epilogue)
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
    if (inj.call_cleanup_known && inj.call_cleanup > 0) {
      if (inj.call_cleanup < 128) {
        cb.bytes("\x83\xC4", 2); // add esp, imm8
        cb.byte(static_cast<uint8_t>(inj.call_cleanup));
      } else {
        cb.bytes("\x81\xC4", 2); // add esp, imm32
        cb.code += pack_u32(static_cast<uint32_t>(inj.call_cleanup));
      }
    }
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
    if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64 ||
        inj.ret_type == Type::F64)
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
  if (inj.ret_type == Type::I64 || inj.ret_type == Type::U64 ||
      inj.ret_type == Type::F64)
    cb.code += encode_mov_rm(2, 4, 44);
  if (inj.ret_type == Type::F32)
    cb.bytes("\xD9\x44\x24\x28", 4);
  if (inj.ret_type == Type::F64)
    cb.bytes("\xDB\x44\x24\x28", 4);
  cb.label("skip_no_ret");
  emit_pop_snapshot(cb);
  emit_call_cleanup();
  cb.jmp_abs(inj.cont);
  cb.finish();
  return cb.code;
}

extern "C" int mixin_bridge(int id, uint32_t *snap) {
  // Meta block lives on the caller's stack (snap+32): initialize it before
  // anything else, including the thread guard below - the cave reads the
  // action unconditionally after we return
  g_bridge_activity_ms = GetTickCount64();
  uint32_t *meta = snap + 8;
  meta[kMetaAction] = WMTK_ACT_PASS;
  meta[kMetaTarget] = 0;
  meta[kMetaRetLo] = 0;
  meta[kMetaRetHi] = 0;
  meta[kMetaHasRet] = 0;
  meta[kMetaReplay] = 0;
  meta[kMetaPhase] = 0;
  meta[kMetaOrigEsp] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(snap) +
                                             32 + kMetaBytes);
  Inject *inj = nullptr;
  {
    std::shared_lock lock(g_injects_mutex);
    for (auto &cand : g_injects)
      if (cand->id == id)
        inj = cand.get();
  }
  if (inj == nullptr)
    return 0;
  if (inj->mode == Mode::Call) {
    meta[kMetaPhase] = inj->call_after ? 1 : 0;
    if (inj->call_after && inj->ret_type != Type::Void &&
        inj->ret_type != Type::F32 && inj->ret_type != Type::F64) {
      meta[kMetaRetLo] = snap[kSnapEax];
      meta[kMetaRetHi] = snap[kSnapEdx];
      meta[kMetaHasRet] = 1;
    }
  }
  // Lua state is single-threaded: Lua callbacks only on the owner thread.
  // C handlers below run on any thread (they never enter the VM)
  if (inj->handler.empty() && g_lua_thread != 0 &&
      GetCurrentThreadId() != g_lua_thread) {
    // Site-mode stolen insns are normally replicated by the callback;
    // with no callback on this thread, replay them verbatim instead
    if (inj->mode == Mode::Addr)
      meta[kMetaReplay] = 1;
    return 0;
  }

  if (!inj->handler.empty()) {
    auto it = g_handlers.find(inj->handler);
    if (it == g_handlers.end())
      return 0;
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
    if (inj->mode == Mode::Call && inj->call_after &&
        inj->ret_type != Type::Void && inj->ret_type != Type::F32 &&
        inj->ret_type != Type::F64) {
      hc.ret_lo = snap[kSnapEax];
      hc.ret_hi = snap[kSnapEdx];
      hc.has_ret = 1;
    }
    if (inj->mode == Mode::Call)
      hc.return_addr = static_cast<uint32_t>(inj->cont);
    else
      mem_read<uint32_t>(hc.orig_esp, hc.return_addr);
    hc.action = WMTK_ACT_PASS;
    hc.user = inj;
    it->second(&hc);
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
    return 0;
  }

  if (!inj->fn.valid())
    return 0;
  BridgeCtx bc{inj, snap, meta};
  sol::state_view lua = theLua();
  auto result = inj->fn(sol::make_object(lua, MixinCtx{bc}));
  if (!result.valid()) {
    sol::error err = result;
    SPDLOG_ERROR("wmtk.mixin: callback failed: {}", err.what());
    meta[kMetaAction] = WMTK_ACT_PASS;
  }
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

  if (op < 0x40) {
    const int sub = op & 7;
    if (sub <= 3)
      modrm = true;
    else if (sub == 4)
      imm = 1;
    else if (sub == 5)
      imm = imm32sz;
  } else if (op >= 0x40 && op <= 0x5F) {
    // inc/dec/push/pop reg
  } else if (op == 0x60 || op == 0x61) {
    // pusha/popa
  } else if (op == 0x62 || op == 0x63) {
    modrm = true;
  } else if (op == 0x68) {
    imm = imm32sz;
  } else if (op == 0x69) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0x6A) {
    imm = 1;
  } else if (op == 0x6B) {
    modrm = true;
    imm = 1;
  } else if (op >= 0x6C && op <= 0x6F) {
    // ins/outs
  } else if (op >= 0x70 && op <= 0x7F) {
    imm = 1; // jcc rel8
  } else if (op == 0x80 || op == 0x82) {
    modrm = true;
    imm = 1;
  } else if (op == 0x81) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0x83) {
    modrm = true;
    imm = 1;
  } else if (op >= 0x84 && op <= 0x8F) {
    modrm = true;
  } else if (op == 0x9A) {
    imm = op66 ? 4 : 6; // far call ptr16:32
  } else if (op >= 0x90 && op <= 0x9F) {
    // nop/xchg/cbw/pushfd/...
  } else if (op >= 0xA0 && op <= 0xA3) {
    imm = op67 ? 2 : 4; // moffs
  } else if (op >= 0xA4 && op <= 0xA7) {
    // string ops
  } else if (op == 0xA8) {
    imm = 1;
  } else if (op == 0xA9) {
    imm = imm32sz;
  } else if (op >= 0xAA && op <= 0xAF) {
    // string ops
  } else if (op >= 0xB0 && op <= 0xB7) {
    imm = 1;
  } else if (op >= 0xB8 && op <= 0xBF) {
    imm = imm32sz;
  } else if (op == 0xC0 || op == 0xC1) {
    modrm = true;
    imm = 1;
  } else if (op == 0xC2 || op == 0xCA) {
    imm = 2; // ret/retf imm16
  } else if (op == 0xC3 || op == 0xCB || op == 0xCF) {
    // ret/retf/iret
  } else if (op == 0xC4 || op == 0xC5) {
    modrm = true;
  } else if (op == 0xC6) {
    modrm = true;
    imm = 1;
  } else if (op == 0xC7) {
    modrm = true;
    imm = imm32sz;
  } else if (op == 0xC8) {
    imm = 3; // enter imm16, imm8
  } else if (op == 0xC9) {
    // leave
  } else if (op == 0xCC || op == 0xCE || op == 0xF1) {
    // int3/into/int1
  } else if (op == 0xCD) {
    imm = 1;
  } else if (op >= 0xD0 && op <= 0xD3) {
    modrm = true;
  } else if (op == 0xD4 || op == 0xD5) {
    imm = 1;
  } else if (op == 0xD6 || op == 0xD7) {
    // salc/xlat
  } else if (op >= 0xD8 && op <= 0xDF) {
    modrm = true; // x87
  } else if (op >= 0xE0 && op <= 0xE3) {
    imm = 1; // loop/jcxz rel8
  } else if (op >= 0xE4 && op <= 0xE7) {
    imm = 1;
  } else if (op == 0xE8 || op == 0xE9) {
    imm = imm32sz; // call/jmp rel16/32
  } else if (op == 0xEA) {
    imm = op66 ? 4 : 6; // far jmp ptr16:32
  } else if (op == 0xEB) {
    imm = 1; // jmp rel8
  } else if (op >= 0xEC && op <= 0xEF) {
    // in/out dx
  } else if (op == 0xF4 || op == 0xF5) {
    // hlt/cmc
  } else if (op == 0xF6) {
    modrm = true; // imm8 when reg field is 0/1, resolved below
  } else if (op == 0xF7) {
    modrm = true; // imm32 when reg field is 0/1, resolved below
  } else if (op == 0xFE || op == 0xFF) {
    modrm = true;
  } else {
    return false;
  }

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

struct FuncScan {
  bool ok = false;       // reachable graph fully decoded
  bool tail_out = false; // path leaves function (tail jmp/indirect)
  std::set<int> rets;    // cleanup imm per reachable ret (C3=0)
  vector<std::pair<uintptr_t, uintptr_t>> calls; // (site, target)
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
    const uintptr_t next = pc + len;
    auto rel8_target = [&]() {
      return static_cast<uintptr_t>(
          static_cast<int64_t>(pc + len) +
          static_cast<int64_t>(static_cast<int8_t>(p[pf + 1])));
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

int install_inject_inner(const sol::object &target, const sol::table &spec,
                         const sol::function &fn, const string &handler,
                         const sol::table &params) {
  if (!we::resolve_exe_module())
    throw sol::error("mixin: exe base unresolved");
  if (g_lua_thread == 0)
    g_lua_thread = GetCurrentThreadId();
  Inject inj;
  inj.id = g_next_id;
  inj.fn = fn;
  inj.handler = handler;
  inj.params = params;

  if (spec_has(spec, "off"))
    throw sol::error("mixin: spec.off removed, use spec.addr");
  if (spec_has(spec, "after_call") || spec_has(spec, "before_call"))
    throw sol::error("mixin: after_call/before_call removed, use at=call "
                     "target/shift");

  string at = spec_str(spec, "at", "head");
  if (at == "head")
    inj.mode = Mode::Head;
  else if (at == "return")
    inj.mode = Mode::Return;
  else if (at == "addr")
    inj.mode = Mode::Addr;
  else if (at == "call")
    inj.mode = Mode::Call;
  else
    throw sol::error("mixin: unknown at '" + at + "' (head|return|addr|call)");
  inj.func = resolve_target(target, "target");
  string target_name = target.is<string>() ? target.as<string>() : string();
  string conv_s = spec_str(spec, "conv", "");
  bool conv_explicit = !conv_s.empty();
  Conv conv_val = conv_explicit ? parse_conv(conv_s) : Conv::Cdecl;
  bool stack_bytes_explicit =
      spec["stack_bytes"].is<double>() || spec["stack_bytes"].is<int64_t>();
  inj.ret_type = parse_type(spec_str(
      spec, "ret",
      (inj.mode == Mode::Addr || inj.mode == Mode::Call) ? "void" : "i32"));

  int64_t addr_off = spec_num(spec, "addr", 0);
  int nth = static_cast<int>(spec_num(spec, "nth", 1));
  uintptr_t site = inj.func + static_cast<uintptr_t>(addr_off);
  sol::object call_target_o = spec["target"];
  string shift_s = spec_str(spec, "shift", "");
  sol::object redirect_o = spec["redirect"];
  inj.redirect = redirect_o.is<bool>() && redirect_o.as<bool>();
  if (inj.redirect && inj.mode != Mode::Addr && inj.mode != Mode::Call)
    throw sol::error("mixin: spec.redirect only valid at=addr|call");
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
    if (inj.call_after && !spec_has(spec, "ret"))
      inj.ret_type = parse_type("i32");
    inj.call_nth = nth;
    vector<uintptr_t> sites = find_call_sites(inj.func, inj.call_target);
    int idx = nth == -1 ? static_cast<int>(sites.size()) - 1 : nth - 1;
    if (nth == 0 || nth < -1 || idx < 0 ||
        idx >= static_cast<int>(sites.size()))
      throw sol::error(
          "mixin: call target not found (nth=" + std::to_string(nth) +
          ", found=" + std::to_string(sites.size()) + ")");
    site = sites[static_cast<size_t>(idx)];
  } else {
    if (call_target_o.valid())
      throw sol::error("mixin: spec.target only valid at=call");
    if (!shift_s.empty())
      throw sol::error("mixin: spec.shift only valid at=call");
    if (spec_has(spec, "call_args"))
      throw sol::error("mixin: spec.call_args only valid at=call");
  }
  inj.site = site;

  string expect;
  sol::object exp_o = spec["expect"];
  if (exp_o.is<string>())
    expect = exp_o.as<string>();
  int64_t len64 = spec_num(spec, "len", 0);
  size_t site_len = len64 > 0 ? static_cast<size_t>(len64)
                              : (!expect.empty() ? expect.size() : 5);
  site_len = std::max(site_len, expect.size());
  if (inj.mode == Mode::Call) {
    if (len64 > 0 && len64 != 5)
      throw sol::error("mixin: at=call len fixed at 5 (E8 rel32)");
    site_len = 5;
  } else {
    if (site_len < 5)
      throw sol::error("mixin: site len/expect must cover >= 5 bytes");
    // Never resume mid-instruction when len/expect stop inside an instruction
    string look = read_bytes_at(site, site_len + 15);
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

  string stolen = read_bytes_at(site, site_len);
  if (stolen.size() != site_len)
    throw sol::error("mixin: cannot read site bytes");
  if (!expect.empty()) {
    size_t cmp_len = inj.mode == Mode::Call ? std::min(expect.size(), size_t{5})
                                            : expect.size();
    if (stolen.compare(0, cmp_len, expect, 0, cmp_len) != 0)
      throw sol::error("mixin: expect bytes mismatch at site 0x" +
                       std::to_string(site));
  }
  if (inj.mode == Mode::Addr && !inj.redirect) {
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
        SPDLOG_WARN("wmtk.mixin: addr replay at 0x{:X} contains "
                    "position-dependent insn at +{}; use redirect=true "
                    "if callback replicates it",
                    site, pf);
        break;
      }
      off += one;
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
        if (io.get_type() == sol::type::lua_nil)
          io = t["i"];
        if (io.is<double>())
          idx = static_cast<int>(io.as<double>());
      } else {
        continue;
      }
      c.off = static_cast<int64_t>(idx * 4);
      // widen offset for 8-byte args before this index is caller-declared;
      // spec authors use idx with 4-byte slots in practice (x86 pushes)
      arg_off[c.name] = static_cast<int>(c.off);
      inj.cells.push_back(c);
      total_arg_bytes = std::max(total_arg_bytes,
                                 static_cast<int>(c.off) + type_size(c.type));
      ++arg_seq;
    }
  }
  // conv/stack_bytes: explicit spec > detected ret cleanup > name inference
  {
    int64_t sb_spec = spec_num(spec, "stack_bytes", 0);
    std::optional<int> detected;
    if (inj.mode == Mode::Head || inj.mode == Mode::Return ||
        inj.mode == Mode::Call)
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
          if (io.get_type() == sol::type::lua_nil)
            io = t["i"];
          if (io.is<double>())
            idx = static_cast<int>(io.as<double>());
        } else {
          continue;
        }
        c.off = static_cast<int64_t>(idx * 4);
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

  sol::object exit_o = spec["exit"];
  if (exit_o.get_type() != sol::type::nil) {
    inj.exit_label = resolve_target(exit_o, "exit") +
                     static_cast<uintptr_t>(spec_num(spec, "exit_off", 0));
  }

  if (!handler.empty() && g_handlers.count(handler) == 0)
    throw sol::error("mixin: unknown C handler '" + handler + "'");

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
  string code = inj.mode == Mode::Call
                    ? build_call_cave(inj, 0, addr_of(&mixin_bridge))
                    : build_cave(inj, stolen, 0, addr_of(&mixin_bridge));
  uintptr_t cave = patch_asm::find_code_cave(code.size() + 16);
  if (cave == 0)
    throw sol::error("mixin: no code cave found");
  code = inj.mode == Mode::Call
             ? build_call_cave(inj, cave, addr_of(&mixin_bridge))
             : build_cave(inj, stolen, cave, addr_of(&mixin_bridge));
  if (!patch_asm::protect_write(cave, code.data(), code.size()))
    throw sol::error("mixin: cave write failed");

  Inject *stored_ptr = nullptr;
  {
    std::unique_lock lock(g_injects_mutex);
    g_injects.push_back(std::make_unique<Inject>(std::move(inj)));
    stored_ptr = g_injects.back().get();
  }
  Inject &stored = *stored_ptr;
  string patch =
      patch_asm::encode_jmp(site, cave) + string(site_len - 5, '\x90');
  bool ok = patch_asm::protect_write(site, patch.data(), patch.size());
  if (!ok)
    throw sol::error("mixin: site write failed");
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
                   const sol::table &params) {
  try {
    return install_inject_inner(target, spec, fn, handler, params);
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.mixin: inject failed: {}", e.what());
  } catch (...) {
    SPDLOG_ERROR("wmtk.mixin: inject failed (unknown exception)");
  }
  return -1;
}

// --- wmtk.call dispatch ---------------------------------------------------

template <typename R> R ct0(uintptr_t a, void *t) {
  typedef R Fn(void *) WMTK_THISCALL;
  return ((Fn *)a)(t);
}
template <typename R> R ct1(uintptr_t a, void *t, uintptr_t x) {
  typedef R Fn(void *, uintptr_t) WMTK_THISCALL;
  return ((Fn *)a)(t, x);
}
template <typename R> R ct2(uintptr_t a, void *t, uintptr_t x, uintptr_t y) {
  typedef R Fn(void *, uintptr_t, uintptr_t) WMTK_THISCALL;
  return ((Fn *)a)(t, x, y);
}
template <typename R>
R ct3(uintptr_t a, void *t, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(void *, uintptr_t, uintptr_t, uintptr_t) WMTK_THISCALL;
  return ((Fn *)a)(t, x, y, z);
}
template <typename R>
R ct4(uintptr_t a, void *t, uintptr_t x, uintptr_t y, uintptr_t z,
      uintptr_t w) {
  typedef R Fn(void *, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      WMTK_THISCALL;
  return ((Fn *)a)(t, x, y, z, w);
}
template <typename R> R cc0(uintptr_t a) {
  typedef R Fn() __cdecl;
  return ((Fn *)a)();
}
template <typename R> R cc1(uintptr_t a, uintptr_t x) {
  typedef R Fn(uintptr_t) __cdecl;
  return ((Fn *)a)(x);
}
template <typename R> R cc2(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R Fn(uintptr_t, uintptr_t) __cdecl;
  return ((Fn *)a)(x, y);
}
template <typename R>
R cc3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t) __cdecl;
  return ((Fn *)a)(x, y, z);
}
template <typename R>
R cc4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t) __cdecl;
  return ((Fn *)a)(x, y, z, w);
}
template <typename R> R cs1(uintptr_t a, uintptr_t x) {
  typedef R Fn(uintptr_t) __attribute__((stdcall));
  return ((Fn *)a)(x);
}
template <typename R> R cs2(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R Fn(uintptr_t, uintptr_t) __attribute__((stdcall));
  return ((Fn *)a)(x, y);
}
template <typename R>
R cs3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t) __attribute__((stdcall));
  return ((Fn *)a)(x, y, z);
}
template <typename R>
R cs4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((stdcall));
  return ((Fn *)a)(x, y, z, w);
}
template <typename R> R cf1(uintptr_t a, uintptr_t x, uintptr_t y) {
  typedef R Fn(uintptr_t, uintptr_t) __attribute__((fastcall));
  return ((Fn *)a)(x, y);
}
template <typename R>
R cf2(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t) __attribute__((fastcall));
  return ((Fn *)a)(x, y, z);
}
template <typename R>
R cf3(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((fastcall));
  return ((Fn *)a)(x, y, z, w);
}
template <typename R>
R cf4(uintptr_t a, uintptr_t x, uintptr_t y, uintptr_t z, uintptr_t w,
      uintptr_t v) {
  typedef R Fn(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t)
      __attribute__((fastcall));
  return ((Fn *)a)(x, y, z, w, v);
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
  uintptr_t pref = we::resolve_named_va(global_name.c_str());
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
    av.push_back(lua_arg_value(args[i]));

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

sol::object call_impl(sol::this_state ts, sol::variadic_args args,
                      const char *forced_conv) {
  try {
    return call_impl_inner(ts, args, forced_conv);
  } catch (const std::exception &e) {
    SPDLOG_ERROR("wmtk.call failed: {}", e.what());
  } catch (...) {
    SPDLOG_ERROR("wmtk.call failed (unknown exception)");
  }
  return sol::make_object(sol::state_view(ts), sol::nil);
}

void *state_block_impl(const char *name, size_t size) {
  auto it = g_blocks.find(name);
  if (it == g_blocks.end()) {
    auto blk = std::make_unique<uint8_t[]>(size);
    std::memset(blk.get(), 0, size);
    it = g_blocks.emplace(name, std::move(blk)).first;
  }
  return it->second.get();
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
  lua.new_usertype<MixinCtx>("wmtk.mixin.ctx", sol::meta_function::index,
                             &ctx_index, sol::meta_function::new_index,
                             &ctx_new_index, "cancel", &ctx_cancel, "exit",
                             &ctx_exit, "jump", &ctx_jump, "set", &ctx_set);

  sol::table mx = lua.create_table();
  mx.set_function("inject",
                  [](sol::this_state ts, const sol::object &target,
                     const sol::table &spec, const sol::function &fn) {
                    (void)ts;
                    return install_inject(target, spec, fn, "", sol::nil);
                  });
  mx.set_function("inject_c", [](sol::this_state ts, const sol::object &target,
                                 const sol::table &spec, const string &handler,
                                 const sol::optional<sol::table> &params) {
    (void)ts;
    sol::table empty = sol::nil;
    return install_inject(target, spec, sol::nil, handler,
                          params.value_or(empty));
  });
  mx.set_function("bytes", [](const sol::object &site_o, const string &expect,
                              const string &repl) {
    uintptr_t site = resolve_target(site_o, "bytes site");
    string cur = read_bytes_at(site, expect.size());
    if (cur != expect) {
      SPDLOG_WARN("wmtk.mixin.bytes: expect mismatch at 0x{:X}", site);
      return false;
    }
    return patch_asm::protect_write(site, repl.data(), repl.size());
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
  lua["mixin"] = mx;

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
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(ptr_at<const void>(cur), &mbi, sizeof(mbi)) == 0)
      return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
      return false;
    const uintptr_t region_end = addr_of(mbi.BaseAddress) + mbi.RegionSize;
    if (region_end <= cur)
      return false;
    size_t chunk = size - done;
    if (chunk > region_end - cur)
      chunk = static_cast<size_t>(region_end - cur);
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
