// patch_asm.cpp - x86 patch encoders + asm bindings (from bind.cpp)
// Also used by bind.cpp for the TSC hook cave and mem.write_bytes.
// NOTE: the asm.build builder (label/offset resolution) lives in the
// wmtk-coop repo mods/asm.lua

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <spdlog/spdlog.h>

#include <stdexcept>
#include <utility>

#include "core/addr.h"
#include "core/mem.h"
#include "api/common/patch_asm.h"

using std::string;

namespace patch_asm {

string pack_u32(int64_t n) {
  const uint32_t v = static_cast<uint32_t>(n);
  char b[4] = {static_cast<char>(v & 0xFF), static_cast<char>((v >> 8) & 0xFF),
               static_cast<char>((v >> 16) & 0xFF),
               static_cast<char>((v >> 24) & 0xFF)};
  return string(b, 4);
}

string encode_jmp(uintptr_t site, uintptr_t target) {
  return string(1, '\xE9') + pack_u32(static_cast<int64_t>(target) -
                                      static_cast<int64_t>(site + 5));
}

string encode_jz(uintptr_t site, uintptr_t target) {
  return string("\x0F\x84", 2) + pack_u32(static_cast<int64_t>(target) -
                                          static_cast<int64_t>(site + 6));
}

string encode_jb(uintptr_t site, uintptr_t target) {
  return string("\x0F\x82", 2) + pack_u32(static_cast<int64_t>(target) -
                                          static_cast<int64_t>(site + 6));
}

// jcc rel32: second opcode byte cc2 (0x80..0x8F family, e.g. 0x84 = jz)
string encode_jcc(uint8_t cc2, uintptr_t site, uintptr_t target) {
  auto out = string(1, '\x0F');
  out.push_back(static_cast<char>(cc2));
  return out + pack_u32(static_cast<int64_t>(target) -
                        static_cast<int64_t>(site + 6));
}

string encode_call(uintptr_t site, uintptr_t target) {
  return string(1, '\xE8') + pack_u32(static_cast<int64_t>(target) -
                                      static_cast<int64_t>(site + 5));
}

// Register name -> encoding (eax=0, ecx=1, edx=2, ebx=3, esp=4, ebp=5
// esi=6, edi=7). Throws on an unknown name (surfaces as a Lua error)
int reg_code(const string &name) {
  static const char *kRegs[] = {"eax", "ecx", "edx", "ebx",
                                "esp", "ebp", "esi", "edi"};
  for (int i = 0; i < 8; ++i)
    if (name == kRegs[i])
      return i;
  throw std::invalid_argument("asm: unknown register '" + name + "'");
}

// ModRM (+ SIB/displacement) for [base+index*scale+disp] with `reg` in
// the reg field; base/index = -1 for none. esp base or any index needs a
// SIB byte; ebp with disp 0 needs a disp8 of 0; no base is the disp32
// absolute form (mod=0, r/m=5, or SIB base=5 when indexed)
string encode_modrm_mem2(int reg, int base, int index, int scale_bits,
                         int64_t disp) {
  const bool needs_sib = (index >= 0 || base == 4); // esp
  const int rm = needs_sib ? 4 : (base >= 0 ? base : 5);
  int mod = 0;
  string disp_bytes;
  if (base < 0) {
    disp_bytes = pack_u32(disp);
  } else if (disp != 0 || base == 5) { // ebp cannot use mod=0
    if (disp >= -128 && disp <= 127) {
      mod = 1;
      disp_bytes = string(1, static_cast<char>(disp));
    } else {
      mod = 2;
      disp_bytes = pack_u32(disp);
    }
  }
  auto out = string(1, static_cast<char>((mod << 6) | (reg << 3) | rm));
  if (needs_sib) {
    const int idx = index >= 0 ? index : 4; // 4 = no index
    const int bs = base >= 0 ? base : 5;
    out.push_back(static_cast<char>((scale_bits << 6) | (idx << 3) | bs));
  }
  out += disp_bytes;
  return out;
}

string encode_modrm_mem(int reg, int base, int64_t disp) {
  return encode_modrm_mem2(reg, base, -1, 0, disp);
}

// ModRM for [abs32] with `reg` in the reg field
string encode_modrm_abs(int reg, int64_t addr) {
  return encode_modrm_mem2(reg, -1, -1, 0, addr);
}

// TEST r/m32, r32: reg field holds the source, r/m the destination
string encode_test_rr(int dst, int src) {
  return string(1, '\x85') +
         string(1, static_cast<char>(0xC0 | (src << 3) | dst));
}

// MOV r32, r/m32: reg field holds the destination, r/m the source
string encode_mov_rr(int dst, int src) {
  return string(1, '\x8B') +
         string(1, static_cast<char>(0xC0 | (dst << 3) | src));
}

string encode_mov_rm(int dst, int base, int64_t disp) {
  return string(1, '\x8B') + encode_modrm_mem(dst, base, disp);
}

string encode_mov_mi(int base, int64_t disp, uint32_t imm) {
  return string(1, '\xC7') + encode_modrm_mem(0, base, disp) +
         pack_u32(static_cast<int64_t>(imm));
}

string encode_mov_imm(int reg, uint32_t imm) {
  return string(1, static_cast<char>(0xB8 + reg)) +
         pack_u32(static_cast<int64_t>(imm));
}

string encode_lea(int dst, int base, int64_t disp) {
  return string(1, '\x8D') + encode_modrm_mem(dst, base, disp);
}

string encode_push(int reg) { return string(1, static_cast<char>(0x50 + reg)); }

// add reg,imm - imm8 (83 /0) when it fits, imm32 (81 /0) otherwise
string encode_add_imm(int reg, int64_t imm) {
  const string modrm(1, static_cast<char>(0xC0 | reg)); // /0: reg field stays 0
  if (imm >= -128 && imm <= 127)
    return string(1, '\x83') + modrm + string(1, static_cast<char>(imm));
  return string(1, '\x81') + modrm + pack_u32(imm);
}

// cmp reg,imm32 - eax has a dedicated opcode (3D), others use 81 /7
string encode_cmp_imm(int reg, int64_t imm) {
  if (reg == 0) // eax
    return string(1, '=') + pack_u32(imm);
  return string(1, '\x81') +
         string(1, static_cast<char>(0xC0 | (7 << 3) | reg)) + pack_u32(imm);
}

string encode_ret(sol::optional<int> imm16) {
  if (!imm16.has_value())
    return string(1, '\xC3');
  const uint16_t v = static_cast<uint16_t>(imm16.value());
  auto out = string(1, '\xC2');
  out.push_back(static_cast<char>(v & 0xFF));
  out.push_back(static_cast<char>((v >> 8) & 0xFF));
  return out;
}

// push imm - imm8 (6A) when it fits, imm32 (68) otherwise
string encode_push_imm(int64_t imm) {
  if (imm >= -128 && imm <= 127)
    return string(1, '\x6A') + string(1, static_cast<char>(imm));
  return string(1, '\x68') + pack_u32(imm);
}

// push dword [base+disp]
string encode_push_mem(int base, int64_t disp) {
  return string(1, '\xFF') + encode_modrm_mem(6, base, disp);
}

string encode_pop(int reg) { return string(1, static_cast<char>(0x58 + reg)); }

// mov [abs32],al
string encode_mov_abs_al(int64_t addr) {
  return string(1, '\xA2') + pack_u32(addr);
}

// mov reg,[abs32]
string encode_mov_load_abs(int dst, int64_t addr) {
  return string(1, '\x8B') + encode_modrm_abs(dst, addr);
}

// mov [base+disp],src
string encode_mov_store(int base, int64_t disp, int src) {
  return string(1, '\x89') + encode_modrm_mem(src, base, disp);
}

// mov [abs32],src
string encode_mov_store_abs(int64_t addr, int src) {
  return string(1, '\x89') + encode_modrm_abs(src, addr);
}

// mov byte [base+disp],imm8
string encode_mov_store_imm8(int base, int64_t disp, int64_t imm) {
  return string(1, '\xC6') + encode_modrm_mem(0, base, disp) +
         string(1, static_cast<char>(imm));
}

// mov byte [abs32],imm8
string encode_mov_store_abs_imm8(int64_t addr, int64_t imm) {
  return string(1, '\xC6') + encode_modrm_abs(0, addr) +
         string(1, static_cast<char>(imm));
}

// movzx reg,byte [base+disp]
string encode_movzx_load(int dst, int base, int64_t disp) {
  return string("\x0F\xB6", 2) + encode_modrm_mem(dst, base, disp);
}

// movzx reg,byte [abs32]
string encode_movzx_abs(int dst, int64_t addr) {
  return string("\x0F\xB6", 2) + encode_modrm_abs(dst, addr);
}

// lea dst,[base+index*scale] (scale = 1/2/4/8, disp fixed 0)
string encode_lea_scaled(int dst, int base, int index, int scale) {
  int scale_bits = 0;
  switch (scale) {
  case 1:
    scale_bits = 0;
    break;
  case 2:
    scale_bits = 1;
    break;
  case 4:
    scale_bits = 2;
    break;
  case 8:
    scale_bits = 3;
    break;
  default:
    throw std::invalid_argument("asm: lea scale must be 1/2/4/8");
  }
  return string(1, '\x8D') + encode_modrm_mem2(dst, base, index, scale_bits, 0);
}

// cmp reg,imm - imm8 (83 /7) when it fits, imm32 form otherwise
string encode_cmpi(int reg, int64_t imm) {
  if (imm >= -128 && imm <= 127)
    return string(1, '\x83') +
           string(1, static_cast<char>(0xC0 | (7 << 3) | reg)) +
           string(1, static_cast<char>(imm));
  return encode_cmp_imm(reg, imm);
}

// cmp dword [base+disp],imm8
string encode_cmp_mem(int base, int64_t disp, int64_t imm) {
  return string(1, '\x83') + encode_modrm_mem(7, base, disp) +
         string(1, static_cast<char>(imm));
}

// cmp byte [base+disp],imm8
string encode_cmp_mem8(int base, int64_t disp, int64_t imm) {
  return string(1, '\x80') + encode_modrm_mem(7, base, disp) +
         string(1, static_cast<char>(imm));
}

// test byte [base+disp],imm8
string encode_test_mem(int base, int64_t disp, int64_t imm) {
  return string(1, '\xF6') + encode_modrm_mem(0, base, disp) +
         string(1, static_cast<char>(imm));
}

// cmp dst,src (register-register)
string encode_cmp_rr(int dst, int src) {
  return string(1, '\x3B') +
         string(1, static_cast<char>(0xC0 | (dst << 3) | src));
}

// xor dst,src (register-register)
string encode_xor_rr(int dst, int src) {
  return string(1, '\x31') +
         string(1, static_cast<char>(0xC0 | (src << 3) | dst));
}

// sub dst,src (register-register, 29 /r)
string encode_sub_rr(int dst, int src) {
  return string(1, '\x29') +
         string(1, static_cast<char>(0xC0 | (src << 3) | dst));
}

// sub reg,imm - imm8 (83 /5) when it fits, imm32 (81 /5) otherwise
string encode_sub_imm(int reg, int64_t imm) {
  const string modrm(1, static_cast<char>(0xC0 | (5 << 3) | reg));
  if (imm >= -128 && imm <= 127)
    return string(1, '\x83') + modrm + string(1, static_cast<char>(imm));
  return string(1, '\x81') + modrm + pack_u32(imm);
}

string encode_inc(int reg) {
  return string(1, '\xFF') + string(1, static_cast<char>(0xC0 | reg));
}

string encode_dec(int reg) {
  return string(1, '\xFF') + string(1, static_cast<char>(0xC8 | reg));
}

string hex_bytes(const string &s) {
  static const char *digits = "0123456789ABCDEF";
  string out;
  out.reserve(s.size() * 3);
  for (size_t i = 0; i < s.size(); ++i) {
    const unsigned char c = static_cast<unsigned char>(s[i]);
    if (i != 0)
      out.push_back(' ');
    out.push_back(digits[c >> 4]);
    out.push_back(digits[c & 0xF]);
  }
  return out;
}

// Allocate one executable page within rel32 reach of the exe image
static uintptr_t alloc_code_page(size_t size) {
  // The patch sites JMP here with a rel32, so the page must be within
  // +-2GB of the exe.  Ask for low, definitely-free hints first so we
  // never end up above 0x80000000
  const uintptr_t image = addr_of(we::g_exe_module);
  const uintptr_t hints[] = {0x10000000, 0x20000000, 0x30000000, 0x0};
  for (uintptr_t hint : hints) {
    uintptr_t page =
        addr_of(VirtualAlloc(ptr_at<void>(hint), size, MEM_COMMIT | MEM_RESERVE,
                             PAGE_EXECUTE_READWRITE));
    if (page == 0)
      continue;
    const int64_t delta =
        static_cast<int64_t>(page) - static_cast<int64_t>(image);
    if (delta > -0x7FFF0000LL && delta < 0x7FFF0000LL)
      return page;
    VirtualFree(ptr_at<void>(page), 0, MEM_RELEASE);
  }
  return 0;
}

uintptr_t find_code_cave(size_t need) {
  if (!we::resolve_exe_module() || we::g_exe_module == nullptr)
    return 0;
  auto *dos = reinterpret_cast<IMAGE_DOS_HEADER *>(we::g_exe_module);
  auto *nt = reinterpret_cast<IMAGE_NT_HEADERS *>(
      reinterpret_cast<uint8_t *>(we::g_exe_module) + dos->e_lfanew);
  auto *sec = IMAGE_FIRST_SECTION(nt);
  for (int i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
    if (!(sec->Characteristics & IMAGE_SCN_CNT_CODE))
      continue;
    const uint8_t *p = reinterpret_cast<const uint8_t *>(we::g_exe_module) +
                       sec->VirtualAddress;
    size_t run = 0;
    for (DWORD j = 0; j < sec->Misc.VirtualSize; ++j) {
      if (p[j] == 0xCC) {
        if (++run >= need)
          return addr_of(const_cast<uint8_t *>(p + j - run + 1));
      } else {
        run = 0;
      }
    }
  }

  // No 0xCC padding to reuse: the Steam .text has no long int3 runs (the
  // old SecuROM build did, which is where the 0x4034xx caves came from)
  // Fall back to private executable pages bump-allocated so the patches
  // still apply; when the current page fills, later allocs move to a
  // fresh page and existing caves stay put
  static uintptr_t page = 0;
  static size_t used = 0;
  static size_t size = 0;
  need = (need + 0xF) & ~static_cast<size_t>(0xF); // 16-byte align helpers
  if (page == 0 || used + need > size) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    size = si.dwPageSize ? si.dwPageSize : 0x1000;
    if (size < need)
      size = (need + 0xFFF) & ~static_cast<size_t>(0xFFF);
    page = alloc_code_page(size);
    if (page == 0)
      return 0;
    used = 0;
    SPDLOG_DEBUG("wmtk: allocated 0x{:X} bytes at 0x{:08X}", size, page);
  }
  const uintptr_t p = page + used;
  used += need;
  return p;
}

// Write arbitrary bytes to (possibly read-only/executable) memory
// temporarily makes the pages RWX, copies, restores protection, flushes
// i-cache
bool protect_write(uintptr_t addr, const void *data, size_t size) {
  const uintptr_t base = addr & ~static_cast<uintptr_t>(0xfff);
  const uintptr_t end = (addr + size + 0xfff) & ~static_cast<uintptr_t>(0xfff);
  DWORD old = 0;
  if (!VirtualProtect(ptr_at<void>(base), end - base, PAGE_EXECUTE_READWRITE,
                      &old))
    return false;
  memcpy(ptr_at<void>(addr), data, size);
  VirtualProtect(ptr_at<void>(base), end - base, old, &old);
  FlushInstructionCache(GetCurrentProcess(), ptr_at<const void>(addr), size);
  return true;
}

void register_all(sol::state &lua) {
  auto asmt = lua.create_table();
  asmt.set_function("jmp",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jmp(as_addr(site), as_addr(target));
                    });
  asmt.set_function("jz",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jz(as_addr(site), as_addr(target));
                    });
  // jb rel32 to target (mirror of jz)
  asmt.set_function("jb",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jb(as_addr(site), as_addr(target));
                    });
  // jnz rel32 to target
  asmt.set_function("jnz",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x85, as_addr(site), as_addr(target));
                    });
  // jne rel32 to target (alias of jnz)
  asmt.set_function("jne",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x85, as_addr(site), as_addr(target));
                    });
  // jae rel32 to target
  asmt.set_function("jae",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x83, as_addr(site), as_addr(target));
                    });
  // ja rel32 to target
  asmt.set_function("ja",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x87, as_addr(site), as_addr(target));
                    });
  // jbe rel32 to target
  asmt.set_function("jbe",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x86, as_addr(site), as_addr(target));
                    });
  // jl rel32 to target
  asmt.set_function("jl",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x8C, as_addr(site), as_addr(target));
                    });
  // jge rel32 to target
  asmt.set_function("jge",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x8D, as_addr(site), as_addr(target));
                    });
  // jle rel32 to target
  asmt.set_function("jle",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x8E, as_addr(site), as_addr(target));
                    });
  // jg rel32 to target
  asmt.set_function("jg",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_jcc(0x8F, as_addr(site), as_addr(target));
                    });
  // call rel32 to target
  asmt.set_function("call",
                    [](const sol::object &site, const sol::object &target) {
                      return encode_call(as_addr(site), as_addr(target));
                    });
  // test dst,src (register-register)
  asmt.set_function("test", [](const string &dst, const string &src) {
    return encode_test_rr(reg_code(dst), reg_code(src));
  });
  // mov dst,[base+disp] (disp omitted = mov dst,src register-register)
  asmt.set_function("mov", [](const string &dst, const string &src,
                              sol::optional<int64_t> disp) {
    if (disp.has_value())
      return encode_mov_rm(reg_code(dst), reg_code(src), disp.value());
    return encode_mov_rr(reg_code(dst), reg_code(src));
  });
  // mov dword [base+disp],imm32
  asmt.set_function(
      "mov_mem", [](const string &base, int64_t disp, const sol::object &imm) {
        return encode_mov_mi(reg_code(base), disp,
                             static_cast<uint32_t>(as_addr(imm)));
      });
  // mov reg,imm32
  asmt.set_function("mov_imm", [](const string &dst, const sol::object &imm) {
    return encode_mov_imm(reg_code(dst), static_cast<uint32_t>(as_addr(imm)));
  });
  // mov reg,[abs32]
  asmt.set_function("mov_abs", [](const string &dst, const sol::object &addr) {
    return encode_mov_load_abs(reg_code(dst),
                               static_cast<int64_t>(as_addr(addr)));
  });
  // mov [abs32],al
  asmt.set_function("mov_abs_al", [](const sol::object &addr) {
    return encode_mov_abs_al(static_cast<int64_t>(as_addr(addr)));
  });
  // mov [base+disp],src
  asmt.set_function(
      "mov_store", [](const string &base, int64_t disp, const string &src) {
        return encode_mov_store(reg_code(base), disp, reg_code(src));
      });
  // mov [abs32],src
  asmt.set_function("mov_store_abs",
                    [](const sol::object &addr, const string &src) {
                      return encode_mov_store_abs(
                          static_cast<int64_t>(as_addr(addr)), reg_code(src));
                    });
  // mov byte [base+disp],imm8
  asmt.set_function("mov_store_imm8",
                    [](const string &base, int64_t disp, int64_t imm) {
                      return encode_mov_store_imm8(reg_code(base), disp, imm);
                    });
  // mov byte [abs32],imm8
  asmt.set_function("mov_store_abs_imm8", [](const sol::object &addr,
                                             int64_t imm) {
    return encode_mov_store_abs_imm8(static_cast<int64_t>(as_addr(addr)), imm);
  });
  // movzx reg,byte [base+disp]
  asmt.set_function(
      "movzx", [](const string &dst, const string &base, int64_t disp) {
        return encode_movzx_load(reg_code(dst), reg_code(base), disp);
      });
  // movzx reg,byte [abs32]
  asmt.set_function("movzx_abs", [](const string &dst,
                                    const sol::object &addr) {
    return encode_movzx_abs(reg_code(dst), static_cast<int64_t>(as_addr(addr)));
  });
  // lea dst,[base+disp]
  asmt.set_function("lea",
                    [](const string &dst, const string &base, int64_t disp) {
                      return encode_lea(reg_code(dst), reg_code(base), disp);
                    });
  // lea dst,[base+index*scale] (scale = 1/2/4/8, disp 0)
  asmt.set_function("lea_scaled", [](const string &dst, const string &base,
                                     const string &index, int scale) {
    return encode_lea_scaled(reg_code(dst), reg_code(base), reg_code(index),
                             scale);
  });
  // push reg
  asmt.set_function(
      "push", [](const string &reg) { return encode_push(reg_code(reg)); });
  // push imm (imm8 form when it fits, imm32 otherwise)
  asmt.set_function("push_imm",
                    [](int64_t imm) { return encode_push_imm(imm); });
  // push dword [base+disp]
  asmt.set_function("push_mem", [](const string &base, int64_t disp) {
    return encode_push_mem(reg_code(base), disp);
  });
  // pop reg
  asmt.set_function(
      "pop", [](const string &reg) { return encode_pop(reg_code(reg)); });
  // cmp reg,imm32
  asmt.set_function("cmp", [](const string &reg, int64_t imm) {
    return encode_cmp_imm(reg_code(reg), imm);
  });
  // cmp reg,imm (imm8 form when it fits, imm32 otherwise)
  asmt.set_function("cmpi", [](const string &reg, int64_t imm) {
    return encode_cmpi(reg_code(reg), imm);
  });
  // cmp dword [base+disp],imm8
  asmt.set_function("cmp_mem",
                    [](const string &base, int64_t disp, int64_t imm) {
                      return encode_cmp_mem(reg_code(base), disp, imm);
                    });
  // cmp byte [base+disp],imm8
  asmt.set_function("cmp_mem8",
                    [](const string &base, int64_t disp, int64_t imm) {
                      return encode_cmp_mem8(reg_code(base), disp, imm);
                    });
  // cmp dst,src (register-register)
  asmt.set_function("cmp_rr", [](const string &dst, const string &src) {
    return encode_cmp_rr(reg_code(dst), reg_code(src));
  });
  // test byte [base+disp],imm8
  asmt.set_function("test_mem",
                    [](const string &base, int64_t disp, int64_t imm) {
                      return encode_test_mem(reg_code(base), disp, imm);
                    });
  // xor dst,src (register-register)
  asmt.set_function("xor", [](const string &dst, const string &src) {
    return encode_xor_rr(reg_code(dst), reg_code(src));
  });
  // add reg,imm (imm8 form when it fits, imm32 otherwise)
  asmt.set_function("add", [](const string &reg, int64_t imm) {
    return encode_add_imm(reg_code(reg), imm);
  });
  // call reg (FF /2)
  asmt.set_function("call_reg", [](const string &reg) {
    return string(1, '\xFF') +
           string(1, static_cast<char>(0xD0 | reg_code(reg)));
  });
  // sub dst,src (register-register)
  asmt.set_function("sub_rr", [](const string &dst, const string &src) {
    return encode_sub_rr(reg_code(dst), reg_code(src));
  });
  // sub reg,imm (imm8 form when it fits, imm32 otherwise)
  asmt.set_function("sub", [](const string &reg, int64_t imm) {
    return encode_sub_imm(reg_code(reg), imm);
  });
  // inc reg
  asmt.set_function(
      "inc", [](const string &reg) { return encode_inc(reg_code(reg)); });
  // dec reg
  asmt.set_function(
      "dec", [](const string &reg) { return encode_dec(reg_code(reg)); });
  // ret [imm16]
  asmt.set_function("ret",
                    [](sol::optional<int> imm16) { return encode_ret(imm16); });
  asmt.set_function("nop", [](int n) {
    if (n <= 0)
      return string();
    return string(static_cast<size_t>(n), '\x90');
  });
  asmt.set_function("u32", [](const sol::object &n) {
    return pack_u32(static_cast<int64_t>(as_addr(n)));
  });
  asmt.set_function("hex", [](const string &s) { return hex_bytes(s); });
  asmt.set_function("code_cave", [](int n) {
    if (n <= 0)
      return 0.0;
    return to_num(find_code_cave(static_cast<size_t>(n)));
  });
  lua["asm"] = asmt;
}

} // namespace patch_asm
