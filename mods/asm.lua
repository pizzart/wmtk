-- asm.lua - asm.build byte builder on top of the C++ asm encoders
-- (src/patch_asm.cpp registers the global asm table)
--
-- Usage:
--   local b = asm.build(cave_addr)
--   b:mov_abs("ecx", gd)      -- position-independent encoders pass through
--   b:call(getptr)            -- numeric target = absolute VA
--   b:jz("done")              -- string target = label, resolved at build
--   b:label("done")
--   b:jmp(back)
--   local code = b:build()
--
-- Relative branches and calls take either a number (absolute VA, encoded
-- immediately) or a string label (placeholder bytes, rel32 patched by
-- build()). Labels may be defined anywhere, including past the final jmp.
-- build() asserts on unknown labels.

_META = {}

local A = asm

local B = {}
B.__index = B

function A.build(at)
	return setmetatable({ at = at, parts = {}, labels = {}, fixups = {}, off = 0 }, B)
end

function B:raw(s)
	self.parts[#self.parts + 1] = s
	self.off = self.off + #s
	return self
end

function B:label(name)
	self.labels[name] = self.off
	return self
end

function B:len()
	return self.off
end

-- position-independent encoders: direct passthrough to the C++ encoders
local PASSTHROUGH = {
	"test",
	"mov",
	"mov_mem",
	"mov_imm",
	"mov_abs",
	"mov_abs_al",
	"mov_store",
	"mov_store_abs",
	"mov_store_imm8",
	"mov_store_abs_imm8",
	"movzx",
	"movzx_abs",
	"lea",
	"lea_scaled",
	"push",
	"push_imm",
	"push_mem",
	"pop",
	"cmp",
	"cmpi",
	"cmp_mem",
	"cmp_mem8",
	"cmp_rr",
	"test_mem",
	"xor",
	"sub_rr",
	"call_reg",
	"add",
	"sub",
	"inc",
	"dec",
	"ret",
	"nop",
}
for _, name in ipairs(PASSTHROUGH) do
	B[name] = function(self, ...)
		return self:raw(A[name](...))
	end
end

-- relative 5-byte forms: jmp/call (1-byte opcode + rel32)
local function branch5(self, enc, opbyte, t)
	if type(t) == "number" then
		return self:raw(enc(self.at + self.off, t))
	end
	self.fixups[#self.fixups + 1] = { pos = self.off + 1, label = t }
	return self:raw(opbyte .. "\x00\x00\x00\x00")
end

function B:jmp(t)
	return branch5(self, A.jmp, "\xE9", t)
end

function B:call(t)
	return branch5(self, A.call, "\xE8", t)
end

-- relative 6-byte forms: jcc rel32 (0F 8x + rel32)
local JCC = {
	jz = "\x84",
	jnz = "\x85",
	jne = "\x85",
	jb = "\x82",
	jae = "\x83",
	jbe = "\x86",
	ja = "\x87",
	jl = "\x8C",
	jge = "\x8D",
	jle = "\x8E",
	jg = "\x8F",
}
for name, op in pairs(JCC) do
	B[name] = function(self, t)
		if type(t) == "number" then
			return self:raw(A[name](self.at + self.off, t))
		end
		self.fixups[#self.fixups + 1] = { pos = self.off + 2, label = t }
		return self:raw("\x0F" .. op .. "\x00\x00\x00\x00")
	end
end

-- combo idioms: compare/test immediately followed by a branch
function B:test_jz(reg, t)
	self:test(reg, reg)
	return self:jz(t)
end

function B:test_jnz(reg, t)
	self:test(reg, reg)
	return self:jnz(t)
end

function B:test_mem_jz(base, disp, imm, t)
	self:test_mem(base, disp, imm)
	return self:jz(t)
end

function B:call_test_jz(fn, t)
	self:call(fn)
	return self:test_jz("eax", t)
end

function B:mov_test_jz(reg, base, disp, t)
	self:mov(reg, base, disp)
	return self:test_jz(reg, t)
end

local function jump_cc(self, cc, t)
	assert(JCC[cc], "asm.build: unknown jcc " .. tostring(cc))
	local f = self[cc]
	return f(self, t)
end

function B:cmpi_jcc(reg, imm, cc, t)
	self:cmpi(reg, imm)
	return jump_cc(self, cc, t)
end

function B:cmp_jcc(reg, imm, cc, t)
	self:cmp(reg, imm)
	return jump_cc(self, cc, t)
end

function B:cmp_mem_jcc(base, disp, imm, cc, t)
	self:cmp_mem(base, disp, imm)
	return jump_cc(self, cc, t)
end

function B:build()
	local s = table.concat(self.parts)
	for _, f in ipairs(self.fixups) do
		local target = self.labels[f.label]
		assert(target ~= nil, "asm.build: unknown label " .. tostring(f.label))
		local rel = (self.at + target) - (self.at + f.pos + 4)
		s = s:sub(1, f.pos) .. A.u32(rel) .. s:sub(f.pos + 5)
	end
	return s
end

return {}
