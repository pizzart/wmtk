// patch_asm.cpp — x86 patch encoders + wmtk.patch Lua bindings.
//
// Moved out of bind.cpp. mods/patches.lua builds its engine crash fixes from
// these encoders; bind.cpp calls encode_jmp / encode_mov_imm / find_code_cave
// / protect_write for the TSC command hook cave and mem.write_bytes.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>

#include <spdlog/spdlog.h>

#include <stdexcept>

#include "addr.h"
#include "mem.h"
#include "patch_asm.h"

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

// Register name -> encoding (eax=0, ecx=1, edx=2, ebx=3, esp=4, ebp=5,
// esi=6, edi=7). Throws on an unknown name (surfaces as a Lua error).
int reg_code(const string &name) {
  static const char *kRegs[] = {"eax", "ecx", "edx", "ebx",
                                "esp", "ebp", "esi", "edi"};
  for (int i = 0; i < 8; ++i)
    if (name == kRegs[i])
      return i;
  throw std::invalid_argument("wmtk.patch: unknown register '" + name + "'");
}

// ModRM (+ SIB/displacement) for [base+disp] with `reg` in the reg field.
// esp base needs a SIB byte; ebp with disp 0 needs a disp8 of 0.
string encode_modrm_mem(int reg, int base, int64_t disp) {
  const bool needs_sib = (base == 4); // esp
  int mod = 0;
  string disp_bytes;
  if (disp != 0 || base == 5) { // ebp cannot use mod=0
    if (disp >= -128 && disp <= 127) {
      mod = 1;
      disp_bytes = string(1, static_cast<char>(disp));
    } else {
      mod = 2;
      disp_bytes = pack_u32(disp);
    }
  }
  auto out = string(
      1, static_cast<char>((mod << 6) | (reg << 3) | (needs_sib ? 4 : base)));
  if (needs_sib)
    out.push_back(char(0x24)); // scale=0, index=none, base=esp
  out += disp_bytes;
  return out;
}

// TEST r/m32, r32: reg field holds the source, r/m the destination.
string encode_test_rr(int dst, int src) {
  return string(1, '\x85') +
         string(1, static_cast<char>(0xC0 | (src << 3) | dst));
}

// MOV r32, r/m32: reg field holds the destination, r/m the source.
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

string encode_push(int reg) {
  return string(1, static_cast<char>(0x50 + reg));
}

// add reg,imm — imm8 (83 /0) when it fits, imm32 (81 /0) otherwise.
string encode_add_imm(int reg, int64_t imm) {
  const string modrm(
      1, static_cast<char>(0xC0 | reg)); // /0: reg field stays 0
  if (imm >= -128 && imm <= 127)
    return string(1, '\x83') + modrm +
           string(1, static_cast<char>(imm));
  return string(1, '\x81') + modrm + pack_u32(imm);
}

// cmp reg,imm32 — eax has a dedicated opcode (3D), others use 81 /7.
string encode_cmp_imm(int reg, int64_t imm) {
  if (reg == 0) // eax
    return string(1, '=') + pack_u32(imm);
  return string(1, '\x81') +
         string(1, static_cast<char>(0xC0 | (7 << 3) | reg)) +
         pack_u32(imm);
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
          return reinterpret_cast<uintptr_t>(
              const_cast<uint8_t *>(p + j - run + 1));
      } else {
        run = 0;
      }
    }
  }

  // No 0xCC padding to reuse: the Steam .text has no long int3 runs (the
  // old SecuROM build did, which is where the 0x4034xx caves came from).
  // Fall back to a private executable page so the patches still apply.
  static uintptr_t page = 0;
  static size_t used = 0;
  static size_t size = 0;
  if (page == 0) {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    size = si.dwPageSize ? si.dwPageSize : 0x1000;
    if (size < need)
      size = (need + 0xFFF) & ~static_cast<size_t>(0xFFF);
    // The patch sites JMP here with a rel32, so the page must be within
    // +-2GB of the exe.  Ask for low, definitely-free hints first so we
    // never end up above 0x80000000..
    const uintptr_t image = reinterpret_cast<uintptr_t>(we::g_exe_module);
    const uintptr_t hints[] = {0x10000000, 0x20000000, 0x30000000, 0x0};
    for (uintptr_t hint : hints) {
      page = reinterpret_cast<uintptr_t>(
          VirtualAlloc(reinterpret_cast<LPVOID>(hint), size,
                       MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
      if (page == 0)
        continue;
      const int64_t delta =
          static_cast<int64_t>(page) - static_cast<int64_t>(image);
      if (delta > -0x7FFF0000LL && delta < 0x7FFF0000LL)
        break;
      VirtualFree(reinterpret_cast<LPVOID>(page), 0, MEM_RELEASE);
      page = 0;
    }
    if (page == 0)
      return 0;
    SPDLOG_INFO("wmtk: allocated 0x{:X} bytes at 0x{:08X}", size, page);
  }
  need = (need + 0xF) & ~static_cast<size_t>(0xF); // 16-byte align helpers
  if (used + need > size)
    return 0;
  const uintptr_t p = page + used;
  used += need;
  return p;
}

// Write arbitrary bytes to (possibly read-only/executable) memory:
// temporarily makes the pages RWX, copies, restores protection, flushes
// i-cache.
bool protect_write(uintptr_t addr, const void *data, size_t size) {
  const uintptr_t base = addr & ~static_cast<uintptr_t>(0xfff);
  const uintptr_t end = (addr + size + 0xfff) & ~static_cast<uintptr_t>(0xfff);
  DWORD old = 0;
  if (!VirtualProtect(reinterpret_cast<LPVOID>(base), end - base,
                      PAGE_EXECUTE_READWRITE, &old))
    return false;
  memcpy(reinterpret_cast<void *>(addr), data, size);
  VirtualProtect(reinterpret_cast<LPVOID>(base), end - base, old, &old);
  FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<LPCVOID>(addr),
                        size);
  return true;
}


void register_all(sol::state &lua) {
  sol::table wmtk = lua["wmtk"];
  auto patch = lua.create_table();
  patch.set_function("jmp", [](sol::object site, sol::object target) {
    return encode_jmp(as_addr(site), as_addr(target));
  });
  patch.set_function("jz", [](sol::object site, sol::object target) {
    return encode_jz(as_addr(site), as_addr(target));
  });
  // jb rel32 to target (mirror of jz)
  patch.set_function("jb", [](sol::object site, sol::object target) {
    return encode_jb(as_addr(site), as_addr(target));
  });
  // test dst,src (register-register)
  patch.set_function("test",
                     [](const string &dst, const string &src) {
                       return encode_test_rr(reg_code(dst), reg_code(src));
                     });
  // mov dst,[base+disp] (disp omitted = mov dst,src register-register)
  patch.set_function("mov", [](const string &dst, const string &src,
                               sol::optional<int64_t> disp) {
    if (disp.has_value())
      return encode_mov_rm(reg_code(dst), reg_code(src), disp.value());
    return encode_mov_rr(reg_code(dst), reg_code(src));
  });
  // mov dword [base+disp],imm32
  patch.set_function(
      "mov_mem", [](const string &base, int64_t disp, sol::object imm) {
        return encode_mov_mi(reg_code(base), disp,
                             static_cast<uint32_t>(as_addr(imm)));
      });
  // mov reg,imm32
  patch.set_function("mov_imm", [](const string &dst, sol::object imm) {
    return encode_mov_imm(reg_code(dst), static_cast<uint32_t>(as_addr(imm)));
  });
  // lea dst,[base+disp]
  patch.set_function(
      "lea", [](const string &dst, const string &base, int64_t disp) {
        return encode_lea(reg_code(dst), reg_code(base), disp);
      });
  // push reg
  patch.set_function("push", [](const string &reg) {
    return encode_push(reg_code(reg));
  });
  // cmp reg,imm32
  patch.set_function("cmp", [](const string &reg, int64_t imm) {
    return encode_cmp_imm(reg_code(reg), imm);
  });
  // add reg,imm (imm8 form when it fits, imm32 otherwise)
  patch.set_function("add", [](const string &reg, int64_t imm) {
    return encode_add_imm(reg_code(reg), imm);
  });
  // ret [imm16]
  patch.set_function(
      "ret", [](sol::optional<int> imm16) { return encode_ret(imm16); });
  patch.set_function("nop", [](int n) {
    if (n <= 0)
      return string();
    return string(static_cast<size_t>(n), '\x90');
  });
  patch.set_function("u32", [](sol::object n) {
    return pack_u32(static_cast<int64_t>(as_addr(n)));
  });
  patch.set_function("hex", [](const string &s) { return hex_bytes(s); });
  patch.set_function("code_cave", [](int n) {
    if (n <= 0)
      return 0.0;
    return static_cast<double>(find_code_cave(static_cast<size_t>(n)));
  });
  wmtk["patch"] = patch;
}

} // namespace patch_asm
