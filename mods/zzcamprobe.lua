-- Temporary camera probe v3 (delete after diagnosis): gwant, markers,
-- per-slot camobj fix/transition/follow fields + player auth positions.
local S = { n = 0, last = "" }

local function u32(a)
	local b = wmtk.mem.read_bytes(a, 4)
	if not b or #b < 4 then
		return 0
	end
	return b:byte(1) + b:byte(2) * 256 + b:byte(3) * 65536 + b:byte(4) * 16777216
end

local function u8(a)
	local b = wmtk.mem.read_bytes(a, 1)
	if not b or #b < 1 then
		return 0
	end
	return b:byte(1)
end

local function resolve(tb, h)
	if h == 0 then
		return 0
	end
	local o = tb + math.floor(h / 256) * 16
	if u8(o) ~= (h % 256) then
		return 0
	end
	return u32(o + 4)
end

local function camfields(tb, c)
	if c == 0 then
		return "null"
	end
	-- mode/fix, struct copy handles+pos, follow word +0x24 resolved,
	-- current pos +0x580, transition struct+frac/timer
	return string.format(
		"@%X m%d f%d s[%X %X %X %X %X] w24=%X(+%X) ofs[%X %X %X] cur[%X %X %X] out[%X %X %X] mir[%X %X %X] pos[%X %X %X] t[%X %X %X] d[%X %X %X %X] b138=%d",
		c,
		u32(c + 216),
		u8(c + 220),
		u32(c + 224),
		u32(c + 228),
		u32(c + 236),
		u32(c + 240),
		u32(c + 244),
		u32(c + 212),
		resolve(tb, u32(c + 36)),
		u32(c + 364),
		u32(c + 368),
		u32(c + 372),
		u32(c + 1364),
		u32(c + 1368),
		u32(c + 1372),
		u32(c + 328),
		u32(c + 332),
		u32(c + 336),
		u32(c + 1568),
		u32(c + 1572),
		u32(c + 1576),
		u32(c + 1408),
		u32(c + 1412),
		u32(c + 1416),
		u32(c + 1212),
		u32(c + 1216),
		u32(c + 1220),
		u32(c + 1248),
		u32(c + 1252),
		u32(c + 1256),
		u32(c + 1260),
		u8(c + 312)
	)
end

local function markers(gw)
	if gw == 0 then
		return "nogw"
	end
	local parts = {}
	for i = 32, 59 do
		parts[#parts + 1] = string.format("%02X", u8(gw + i))
	end
	return table.concat(parts, " ")
end

local function playerpos(slot)
	local ok, x, y, z = pcall(wmtk.get_position, slot)
	if ok and x then
		return string.format("%.0f,%.0f,%.0f", x, y, z)
	end
	return "?"
end

local function snapshot()
	local gw = wmtk.patches and wmtk.patches.gwant_addr or 0
	local head = string.format("gw=%d mk=%s P0=%s P1=%s", gw ~= 0 and u8(gw) or -1, markers(gw), playerpos(0), playerpos(1))
	local hm = u32(9627456)
	if hm == 0 then
		return head .. " FAIL hm0"
	end
	local tb = u32(hm + 8)
	if tb == 0 then
		return head .. " FAIL tb0"
	end
	for _, slot in ipairs({ 0, 1 }) do
		local ok, d = pcall(wmtk.debug_player, slot)
		if ok and d and d.ok and d.world ~= 0 then
			local arr = u32(d.world + 0x118)
			if arr == 0 then
				return head .. string.format(" FAIL arr0 slot%d", slot)
			end
			local a0 = resolve(tb, u32(arr))
			local a1 = resolve(tb, u32(arr + 4))
			local c0 = a0 ~= 0 and resolve(tb, u32(a0 + 96)) or 0
			local c1 = a1 ~= 0 and resolve(tb, u32(a1 + 96)) or 0
			return string.format("%s | A0 %s | A1 %s", head, camfields(tb, c0), camfields(tb, c1))
		end
	end
	return head .. " FAIL debug_player"
end

function wmtk.hooks.on_frame()
	S.n = S.n + 1
	if S.n % 10 ~= 0 then
		return
	end
	local s = snapshot()
	if s ~= S.last then
		S.last = s
		wmtk.log.debug("camprobe: %s", s)
	elseif S.n % 900 == 0 then
		wmtk.log.debug("camprobe-alive: %s", s)
	end
end

return {}
