#pragma once

#include <sol/sol.hpp>

#include <cstddef>
#include <cstdint>
#include <string>

// x86 patch encoders + the wmtk.patch Lua table (moved out of bind.cpp)
// Used by mods/patches.lua to build code-cave fixes; encode_jmp /
// encode_mov_imm / find_code_cave / protect_write are also called from
// bind.cpp (TSC command hook cave, mem.write_bytes)
namespace patch_asm {

std::string pack_u32(int64_t n);
std::string encode_jmp(uintptr_t site, uintptr_t target);
std::string encode_jz(uintptr_t site, uintptr_t target);
std::string encode_jb(uintptr_t site, uintptr_t target);
std::string encode_jcc(uint8_t cc2, uintptr_t site, uintptr_t target);
std::string encode_call(uintptr_t site, uintptr_t target);
int reg_code(const std::string &name);
std::string encode_modrm_mem(int reg, int base, int64_t disp);
std::string encode_test_rr(int dst, int src);
std::string encode_mov_rr(int dst, int src);
std::string encode_mov_rm(int dst, int base, int64_t disp);
std::string encode_mov_mi(int base, int64_t disp, uint32_t imm);
std::string encode_mov_imm(int reg, uint32_t imm);
std::string encode_lea(int dst, int base, int64_t disp);
std::string encode_push(int reg);
std::string encode_add_imm(int reg, int64_t imm);
std::string encode_cmp_imm(int reg, int64_t imm);
std::string encode_ret(sol::optional<int> imm16);
std::string hex_bytes(const std::string &s);

// Find `need` bytes of executable scratch space (0xCC padding in the exe's
// code sections, else a private low executable page). 0 on failure
uintptr_t find_code_cave(size_t need);
// Write bytes to possibly read-only/executable memory (protect, copy
// restore, flush i-cache)
bool protect_write(uintptr_t addr, const void *data, size_t size);

// Registers wmtk.patch.* (jmp/jz/jb/test/mov/.../nop/u32/hex/code_cave)
void register_all(sol::state &lua);

} // namespace patch_asm
