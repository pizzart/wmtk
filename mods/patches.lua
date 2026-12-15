-- patches.lua - in-memory engine crash patches
--
-- Each fix redirects a faulting instruction sequence through a code cave
-- Encoders and cave allocation live in C++ (asm.*); cave code is assembled
-- with the asm.build builder (mods/asm.lua); this file only describes
-- sites, expected bytes and the replacement logic
--
-- All addresses below are RVAs from the exe image base (preferred 0x400000)
-- they are resolved against wmtk.exe_base() at apply time
--
_META = {
	deps = { "asm" },
}

wmtk.patches = {}
local M = wmtk.patches

local log = wmtk.log.info
local warn = wmtk.log.warn

local P = asm

local applied = {}

local function va(rva)
	local base = wmtk.exe_base()
	if base == 0 then
		return 0
	end
	return base + rva
end

local function already(name)
	if applied[name] then
		return true
	end
	return false
end

local function mark(name)
	applied[name] = true
end

-- Read `n` site bytes and compare them with `expect`; logs the mismatch
local function site_matches(site, expect)
	local actual = wmtk.mem.read_bytes(site, #expect)
	if actual ~= expect then
		warn("site bytes mismatch at 0x%X: got [%s] want [%s]", site, P.hex(actual), P.hex(expect))
		return false
	end
	return true
end

-- Validate a site list ({site, ..., expect@index, ..., name@nameidx, ...})
local function sites_ok(list, expectidx, nameidx, tag)
	for _, s in ipairs(list) do
		if s[1] == 0 or not site_matches(s[1], s[expectidx]) then
			warn("wmtk.%sfix: bad site %s", tag, s[nameidx])
			return false
		end
	end
	return true
end

-- Byte patch(es): sites = {{va, expect, replacement}, ...}
local function byte_patch(name, sites)
	if already(name) then
		return true
	end
	for _, s in ipairs(sites) do
		local site = s[1]
		if site == 0 then
			warn("wmtk.%sfix: exe base unresolved", name)
			return false
		end
		if not site_matches(site, s[2]) then
			warn("wmtk.%sfix: bad site", name)
			return false
		end
		if not wmtk.mem.write_bytes(site, s[3]) then
			warn("wmtk.%sfix: site write failed", name)
			return false
		end
		wmtk.log.debug("wmtk.%sfix: patched site=0x%X", name, site)
	end
	mark(name)
	return true
end

-- Cave patch: JMP from site (patchlen bytes incl. NOP pad) to a cave whose
-- code buildfn(cave) returns. Cave is written before the site jump.
local function cave_patch(name, site, expect, patchlen, cavesize, buildfn)
	if already(name) then
		return true
	end
	if site == 0 then
		warn("wmtk.%sfix: exe base unresolved", name)
		return false
	end
	if not site_matches(site, expect) then
		warn("wmtk.%sfix: bad site", name)
		return false
	end
	local cave = P.code_cave(cavesize)
	if cave == 0 then
		warn("wmtk.%sfix: no code cave found", name)
		return false
	end
	local code = buildfn(cave)
	if #code > cavesize then
		warn("wmtk.%sfix: cave overflow %d > %d bytes (%s)", name, #code, cavesize, name)
		return false
	end
	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.%sfix: cave write failed", name)
		return false
	end
	local patch = P.jmp(site, cave)
	if patchlen > 5 then
		patch = patch .. P.nop(patchlen - 5)
	end
	if not wmtk.mem.write_bytes(site, patch) then
		warn("wmtk.%sfix: site write failed", name)
		return false
	end
	mark(name)
	wmtk.log.debug("wmtk.%sfix: patched site=0x%X cave=0x%X", name, site, cave)
	return true
end

-- ---------------------------------------------------------------------------
-- sound: SoundManager_Z::vfunc_6 (0x4798b0) resolves voice handles through
-- the level handle table and dereferences the result unconditionally
--   0x4799e5  mov ecx,[esp+0xC]     ; 4 bytes
--   0x4799e9  mov edx,[esi+0x130]   ; 6 bytes  <- faults when ESI==0
-- On world/split switches stale voice handles make the lookup fail (ESI=0)
-- Fix: JMP to a cave that treats ESI==0 like the engine's own "not found"
-- path at 0x479a03 (writes -1, continues the loop)
-- ---------------------------------------------------------------------------

function M.sound()
	local site = va(0x799e5) -- VA 0x4799e5
	local back = va(0x799ef) -- VA 0x4799ef
	local notfound = va(0x79a03) -- VA 0x479a03
	return cave_patch("sound", site, "\x8B\x4C\x24\x0C\x8B\x96\x30\x01\x00\x00", 10, 24, function(cave)
		local b = asm.build(cave)
		b:test_jz("esi", notfound)
		b:mov("ecx", "esp", 0xC)
		b:mov("edx", "esi", 0x130)
		b:jmp(back)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- camera: CameraStream_Z::vfunc_13 (0x4f6b90) resolves the camera
-- follow-target handle and dereferences it unconditionally
--   0x4f6c81  mov eax,[eax+0x78]    <- faults when EAX==0 (handle lookup
--   0x4f6c84  mov ecx,[eax+0x30]       miss at 0x4f6c7f sets EAX=0)
--   0x4f6c87  mov edx,[eax+0x34]
--   0x4f6c8a  mov eax,[eax+0x38]
-- Seen when unpausing after SetSPLIT (player-2 camera target missing)
-- Fix: JMP to a cave that treats EAX==0 like the function's own early
-- return at 0x4f6cbc (same epilogue as the v6<0 bail-out at 0x4f6bba)
-- ---------------------------------------------------------------------------

function M.camera()
	local site = va(0xf6c81) -- VA 0x4f6c81
	local back = va(0xf6c8d) -- VA 0x4f6c8d
	local bailout = va(0xf6cbc) -- VA 0x4f6cbc
	return cave_patch("camera", site, "\x8B\x40\x78\x8B\x48\x30\x8B\x50\x34\x8B\x40\x38", 12, 32, function(cave)
		local b = asm.build(cave)
		b:test_jz("eax", bailout)
		b:mov("eax", "eax", 0x78)
		b:mov("ecx", "eax", 0x30)
		b:mov("edx", "eax", 0x34)
		b:mov("eax", "eax", 0x38)
		b:jmp(back)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- gameclip: sub_4f32b0 (called from ObjectsGameClip_Z::vfunc_13) iterates
-- camera users and resolves each one's +0x1c follow-target handle
--   0x4f332d  mov eax,[esi+0x130]    <- faults when ESI==0 (handle lookup
--                                      miss at 0x4f332b sets ESI=0)
-- Seen on unpause after SetSPLIT (player-2 camera has no target yet)
--
-- The consumer at 0x4f38d0 reads the record's pointer fields and FLDs
-- [ptr+0x20..0x34] - a NULL record crashes there (0x4f38d3). So the null
-- path writes a record whose two pointer fields point at a zeroed 64-byte
-- block inside the cave: readable, semantically empty, no downstream AV
-- Loop advance mirrors the normal path (EBX++, EDX+=0xC) then resumes at
-- the loop condition 0x4f3388
-- ---------------------------------------------------------------------------

function M.gameclip()
	local site = va(0xf332d) -- VA 0x4f332d
	local back = va(0xf3333) -- VA 0x4f3333
	local skip = va(0xf3388) -- VA 0x4f3388 (loop condition)
	return cave_patch("gameclip", site, "\x8B\x86\x30\x01\x00\x00", 6, 128, function(cave)
		local zeros = cave + 64 -- zeroed record-target block
		local b = asm.build(cave)
		b:test_jz("esi", "null")
		b:mov("eax", "esi", 0x130)
		b:jmp(back)
		b:label("null")
		b:mov_mem("edx", -4, zeros)
		b:mov_mem("edx", 0, zeros)
		b:mov_mem("edx", 4, 0)
		b:add("ebx", 1)
		b:add("edx", 0xC)
		b:jmp(skip)
		local code = b:build()
		return code .. P.nop(64 - #code) .. string.rep("\0", 64)
	end)
end

-- ---------------------------------------------------------------------------
-- mission: Dialog_LaserGauge::SetValue (mission target tick) dereferences its `this` without a
-- null check
--   0x63b8a0  push esi
--   0x63b8a1  mov  esi,ecx
--   0x63b8a3  mov  ecx,[esi+0xAC]   <- faults when ECX==0 (fault addr 0xAC)
-- Reached from Mission_MultiResistance::vfunc_32 (0x6e116d: ECX = result of
-- sub_60ef70, which returns a null list entry while a level is being torn
-- down / reloaded) and from Mission_Global::vfunc_73 and friends
-- Fix: JMP to a cave that returns immediately when this==NULL
-- ---------------------------------------------------------------------------

function M.mission()
	local site = va(0x23b8a0) -- Dialog_LaserGauge::SetValue
	local back = va(0x23b8a9) -- VA 0x63b8a9
	return cave_patch("mission", site, "\x56\x8B\xF1\x8B\x8E\xAC\x00\x00\x00", 9, 32, function(cave)
		local b = asm.build(cave)
		b:test_jz("ecx", "null")
		b:push("esi")
		b:mov("esi", "ecx")
		b:mov("ecx", "esi", 0xAC)
		b:jmp(back)
		b:label("null")
		b:ret(8)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- copyblock: sub_704e30 is a shared "copy 10 dwords from this+4 to dst" helper
-- used by ~20 GUI/mission widget functions (Dialog_G, CMovie_G, CBox_G
-- CGauge_G, CCounter_G, mission targets). During level teardown a stale widget
-- calls it with this==NULL (handle lookup miss), so the SOURCE becomes 4
--   0x704e30  mov eax,[esp+4]
--   0x704e34  push esi
--   0x704e35  push edi
--   0x704e36  lea esi,[ecx+4]      <- ESI==4 when ECX==0
--   0x704e39  mov ecx,0xa
--   0x704e3e  mov edi,eax
--   0x704e40  movsd.rep            <- faults reading ES:[ESI]==4
-- Fix: JMP to a cave that skips the copy when this(ECX) or dst < 0x10000 (no
-- real pointer is ever that low); the skipped copy only loses GUI state for a
-- dead widget
-- ---------------------------------------------------------------------------

function M.copyblock()
	local site = va(0x304e30) -- VA 0x704e30
	local back = va(0x304e39) -- VA 0x704e39 (mov ecx,0xa)
	return cave_patch("copyblock", site, "\x8B\x44\x24\x04\x56\x57\x8D\x71\x04", 9, 48, function(cave)
		local b = asm.build(cave)
		b:mov("eax", "esp", 4)
		b:cmp_jcc("ecx", 0x10000, "jb", "ret")
		b:cmp_jcc("eax", 0x10000, "jb", "ret")
		b:push("esi")
		b:push("edi")
		b:lea("esi", "ecx", 4)
		b:jmp(back)
		b:label("ret")
		b:ret(4)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- handle130: sub_6cbed0 resolves a handle stored at this+0x54 through the
-- level handle table, then dereferences the result unconditionally
--   0x6cbeda  call 0x586a70           ; resolve_handle -> EAX (0 on miss)
--   0x6cbedf  mov eax,[eax+0x130]     <- faults when EAX==0
--   0x6cbee5  test [eax+0xf0],0xffffc000
--   0x6cbeef  jz  0x6cbf02            ; "not found" -> *out=0, ret 4
-- Seen when reloading an already-loaded level (stale handle in the object
-- being torn down). Fix: JMP to a cave that sends EAX==0 to the function's
-- own not-found path at 0x6cbf02
-- ---------------------------------------------------------------------------

function M.handle130()
	local site = va(0x2cbedf) -- VA 0x6cbedf
	local back = va(0x2cbee5) -- VA 0x6cbee5
	local notfound = va(0x2cbf02) -- VA 0x6cbf02 (*out=0, ret 4)
	return cave_patch("handle130", site, "\x8B\x80\x30\x01\x00\x00", 6, 32, function(cave)
		local b = asm.build(cave)
		b:test_jz("eax", notfound)
		b:mov("eax", "eax", 0x130)
		b:jmp(back)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- fpv: CS_Class_DYNRUN::Update (0x5fe010) and CS_Class_DYNWAIT::Update
-- (0x6085f0) enter dyn state 0xc (CS_Class_DYN1STVIEW, the binoculars/FPV
-- state bound to V / FIRST_VIEW) only when ScriptManager_G::GetNbPlayer
-- (0x6b2240) returns 1, so FPV never opens in multiplayer. The exit path
-- in DYN1STVIEW::Update has no such gate. Fix: NOP the two jne
-- instructions after the cmp eax,1 following each GetNbPlayer call
--   0x5fe699  call GetNbPlayer ; 83 F8 01 cmp eax,1 ; 75 2C jne skip
--   0x608818  call GetNbPlayer ; 83 F8 01 cmp eax,1 ; 75 2B jne skip
-- ---------------------------------------------------------------------------

function M.fpv()
	return byte_patch("fpv", {
		{ va(0x1fe6a1), "\x75\x2C", P.nop(2) }, -- VA 0x5fe6a1 (DYNRUN)
		{ va(0x208820), "\x75\x2B", P.nop(2) }, -- VA 0x608820 (DYNWAIT)
	})
end

-- ---------------------------------------------------------------------------
-- missiontemplates: MissionManager_G::sub_6d3ea0 (tail of the regbatch
-- register-volume pass, sub_6c8660) loop1 resets every non-global mission
-- template to state 0 when GetNbPlayer>=2 and template slot88 (+0x1c0,
-- bare RET stub, AL=0) returns 0; its final loop then deletes all state-0
-- templates from the manager array. Result: in multiplayer every level
-- mission template (e.g. MISSION_SIMON1 panel) is unregistered right after
-- loading, so MissionVolume slot40 finds no template and panel minigames
-- never trigger. SP is unaffected (nb<=1 skips the reset for AL=0).
-- Fix: make the AL=0 branch unconditional-skip (JLE -> JMP, same target)
--   0x6d3eeb  7E 0D  jle skip_change_state   ->   EB 0D  jmp skip_change_state
-- ---------------------------------------------------------------------------

function M.missiontemplates()
	return byte_patch("missiontemplates", {
		{ va(0x2d3eeb), "\x7E\x0D", "\xEB\x0D" }, -- VA 0x6d3eeb (sub_6d3ea0 loop1)
	})
end

-- ---------------------------------------------------------------------------
-- health: dyn-state damage entry sub_60d2a0 only calls
-- ScriptManager_G::DecreaseHealth (0x6b9740) when GetNbPlayer()==1 or its
-- char arg a1 is nonzero. Every gameplay caller (DYNIMPACT, DYNFALL,
-- DYNEVEFLY, ...) passes a1=0, so in multiplayer damage is never applied:
-- players take hit reactions but health never drops and they cannot die.
-- Fix: NOP the a1==0 skip (JZ after cmp byte [esp+0x14],0)
--   0x60d2ee  74 1A  jz skip_decrease_health   ->   90 90  nop nop
-- ---------------------------------------------------------------------------

function M.health()
	return byte_patch("health", {
		{ va(0x20d2ee), "\x74\x1A", P.nop(2) }, -- VA 0x60d2ee (sub_60d2a0 MP damage gate)
	})
end

-- ---------------------------------------------------------------------------
-- nrjshared: NRJ (energy) inventory is per-player in MP: the wrappers
-- IncreaseNRJCharge (0x6b9470), GetNRJChargeCount (0x6b9640) and
-- DecreaseNRJChargeCount (0x6b9670) index the save struct at
-- gd+0x4fc+idx*0x1c+0x10 (SP: gd+0x4e0+0x10, idx ignored). Collection is
-- Mission_Global::CollectedObject on IT_CHARGE with idx=pawn+0x128, and
-- buy/charge spends use the same idx, so P2 energy lands in a pool P1 can
-- never spend and P2 can never buy with P1 energy
-- Fix: zero the idx in the MP branch of all three wrappers, making slot 0
-- the shared pool for every player (SP branch untouched, idx ignored there)
--   0x6b949c  mov eax,[esp+0xc]  adder idx load      -> xor eax,eax; nop nop
--   0x6b9657  mov eax,[esp+0x8]  getter idx load     -> xor eax,eax; nop nop
--   0x6b968b  mov eax,[esp+0x8]  subtractor idx load -> xor eax,eax; nop nop
-- ---------------------------------------------------------------------------

function M.nrjshared()
	return byte_patch("nrjshared", {
		{ va(0x2b949c), "\x8B\x44\x24\x0C", "\x31\xC0" .. P.nop(2) }, -- VA 0x6b949c (IncreaseNRJCharge MP idx)
		{ va(0x2b9657), "\x8B\x44\x24\x08", "\x31\xC0" .. P.nop(2) }, -- VA 0x6b9657 (GetNRJChargeCount MP idx)
		{ va(0x2b968b), "\x8B\x44\x24\x08", "\x31\xC0" .. P.nop(2) }, -- VA 0x6b968b (DecreaseNRJChargeCount MP idx)
	})
end

-- ---------------------------------------------------------------------------
-- nrjhud: the NRJ counter HUD is dialog index 2 on each player's igp
-- (PlayerSaveStruct_G::UpdatePlayerStructHUD 0x6c1ab0 writes it from the
-- save struct; event sites write it on collect/buy/charge-spend via
-- Dialog_Collect::SetValCollected 0x63f7d0 with that player's dialog2).
-- With the nrjshared pool the value is shared, but only the acting
-- player's dialog2 gets the SetValCollected call, so the partner HUD
-- stays stale until their own next collect/spend
-- Fix: cave at SetValCollected entry. When `this` is some player's
-- dialog2 (resolved via GetMainPlayer(i) -> mid+0xf8 igp handle ->
-- [[igp+0x9c]+8], the UpdatePlayerStructHUD chain), also call
-- SetValCollected on every other player's dialog2 with the shared
-- count (GetNRJChargeCount(0), not the caller arg: UpdatePlayerStructHUD
-- passes its struct field, which is the stale SP struct in MP) and the
-- caller's a2/a3. Identity gate keeps the ~17 mission-counter callers
-- (dialog indices 10/20/26/27 or template-held dialogs, never igp
-- dialog2) on the original path. Guard byte blocks reentry from the
-- broadcast calls. Cave also needs the allocator multi-page fallback:
-- the first bump page is full (4032/4096)
--   0x63f7d0  mov eax,[esp+4]; push esi   ->   JMP cave (epilogue
--   replicates both, jumps to 0x63f7d5)
-- ---------------------------------------------------------------------------

function M.nrjhud()
	local gd = va(0x52e74c) -- VA 0x92e74c (ScriptManager_G::dat_92e74c)
	local hm = va(0x52e740) -- VA 0x92e740 (HandleManager_Z::dat_92e740)
	local gmp = va(0x2b3740) -- VA 0x6b3740 (ScriptManager_G::GetMainPlayer)
	local gnp = va(0x2b2240) -- VA 0x6b2240 (ScriptManager_G::GetNbPlayer)
	local getptr = va(0x186a70) -- VA 0x586a70 (HandleManager_Z::GetPtr)
	local getnrj = va(0x2b9640) -- VA 0x6b9640 (GetNRJChargeCount)
	local setval = va(0x23f7d0) -- VA 0x63f7d0 (Dialog_Collect::SetValCollected)
	if gd == 0 or hm == 0 or gmp == 0 or gnp == 0 or getptr == 0 or getnrj == 0 or setval == 0 then
		warn("wmtk.nrjhudfix: exe base unresolved")
		return false
	end
	local site = va(0x23f7d0) -- VA 0x63f7d0 (SetValCollected entry)
	local back = va(0x23f7d5) -- VA 0x63f7d5 (mov esi,ecx; mov eax,[esp+4]+push esi replicated in epilogue; 0x63f7d6 is mid-insn int1)
	local guard_addr = 0

	-- resolve(i in edi) -> eax = players[i] dialog2 or 0 (preserves
	-- ebx/esi/edi, clobbers eax/ecx/edx); locals frame at [esp+0..0xc]
	-- = this/a1/a2/a3 after the 6 pushes + sub esp,16 (args at +44/48/52)
	local function build_code(at, guard)
		local b = asm.build(at)
		b:push("eax") -- guard check: reentry -> back with regs intact
		b:movzx_abs("eax", guard)
		b:test("eax", "eax")
		b:pop("eax")
		b:jnz("guardback")
		b:push("eax")
		b:push("ecx")
		b:push("edx")
		b:push("esi")
		b:push("edi")
		b:push("ebx")
		b:sub("esp", 16)
		b:mov_store("esp", 0, "ecx") -- this
		b:mov("eax", "esp", 44)
		b:mov_store("esp", 4, "eax") -- a1 count
		b:mov("eax", "esp", 48)
		b:mov_store("esp", 8, "eax") -- a2
		b:mov("eax", "esp", 52)
		b:mov_store("esp", 12, "eax") -- a3
		b:call(gnp)
		b:mov("ebx", "eax") -- nb players
		b:cmpi_jcc("ebx", 4, "jbe", "nbok")
		b:mov_imm("ebx", 4)
		b:label("nbok")
		b:xor("esi", "esi") -- found = 0
		b:xor("edi", "edi") -- i = 0
		b:label("scanloop")
		b:cmp_rr("edi", "ebx")
		b:jae("scandone")
		b:mov("eax", "edi")
		b:call("resolve")
		b:mov("edx", "esp", 0)
		b:cmp_rr("eax", "edx")
		b:jne("scannext")
		b:mov_imm("esi", 1)
		b:label("scannext")
		b:add("edi", 1)
		b:jmp("scanloop")
		b:label("scandone")
		b:test_jz("esi", "done") -- not a dialog2: original path only
		b:mov_abs("ecx", gd)
		b:push_imm(0)
		b:call(getnrj)
		b:mov_store("esp", 4, "eax") -- shared count for the other players
		b:mov_store_abs_imm8(guard, 1)
		b:xor("edi", "edi")
		b:label("castloop")
		b:cmp_rr("edi", "ebx")
		b:jae("castend")
		b:mov("eax", "edi")
		b:call("resolve")
		b:test_jz("eax", "castnext")
		b:mov("edx", "esp", 0)
		b:cmp_rr("eax", "edx")
		b:jz("castnext") -- self: original body handles it
		b:mov("ecx", "eax")
		b:mov("edx", "esp", 12)
		b:push("edx") -- a3
		b:mov("edx", "esp", 12)
		b:push("edx") -- a2 (shifted by the push above)
		b:mov("edx", "esp", 12)
		b:push("edx") -- a1 shared count (shifted twice)
		b:call(setval)
		b:label("castnext")
		b:add("edi", 1)
		b:jmp("castloop")
		b:label("castend")
		b:mov_store_abs_imm8(guard, 0)
		b:label("done")
		b:add("esp", 16)
		b:pop("ebx")
		b:pop("edi")
		b:pop("esi")
		b:pop("edx")
		b:pop("ecx")
		b:pop("eax")
		b:mov("eax", "esp", 4) -- replicate overwritten first insn
		b:push("esi") -- replicate overwritten push esi
		b:jmp(back)
		b:label("guardback")
		b:mov("eax", "esp", 4)
		b:push("esi")
		b:jmp(back)
		b:label("resolve")
		b:push("edi") -- GetMainPlayer(i)
		b:mov_abs("ecx", gd)
		b:call(gmp)
		b:test_jz("eax", "resfail")
		b:lea("eax", "eax", 0xf8) -- &mid+0xf8 igp handle storage
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax = igp
		b:test_jz("eax", "resfail")
		b:mov("eax", "eax", 0x9c) -- igp dialog array ptr
		b:test_jz("eax", "resfail")
		b:mov("eax", "eax", 8) -- dialog2
		b:ret()
		b:label("resfail")
		b:xor("eax", "eax")
		b:ret()
		return b:build()
	end

	local mlen = #build_code(0, 0) -- all encodings fixed-size, at/guard independent
	local ok = cave_patch("nrjhud", site, "\x8B\x44\x24\x04\x56", 5, mlen + 16, function(cave)
		guard_addr = cave + mlen
		local code = build_code(cave, guard_addr)
		if #code ~= mlen then
			error("nrjhud cave length changed")
		end
		return code
	end)
	if ok and guard_addr ~= 0 then
		wmtk.mem.write_bytes(guard_addr, "\x00") -- guard byte (fresh page is zero-init; be explicit)
	end
	return ok
end

-- ---------------------------------------------------------------------------
-- allbreak: Mission_AllBreak::vfunc_84 (0x702160) is a 5-byte stub
-- `call 0x701f10; ret 4`; 0x701f10 has no other caller. On death-respawn
-- Teleport_G::StartTeleport broadcasts slot84 to every mission template,
-- and 0x701f10 un-breaks every recorded broken crate (reset 0x679150 per
-- object, clear list + broken count). SP design (checkpoint reload), but
-- in coop any player's death resurrects crates in the shared world.
-- Fix: cave gates the stub's call on GetNbPlayer (0x6b2240, global-based,
-- plain ret): nb<2 calls 0x701f10 as before, nb>=2 skips to the ret 4.
--   0x702160  E8 AB FD FF FF  call 0x701f10   ->   JMP cave
-- Cave (40 bytes): push eax/ecx/edx; call GetNbPlayer; cmp eax,2; jb do_call;
-- pop edx/ecx/eax; jmp back; do_call: pop edx/ecx/eax; call 0x701f10; jmp back
-- ---------------------------------------------------------------------------

function M.allbreak()
	local site = va(0x302160) -- VA 0x702160 (Mission_AllBreak::vfunc_84 stub)
	local back = va(0x302165) -- VA 0x702165 (stub ret 4)
	local getnb = va(0x2b2240) -- VA 0x6b2240 (ScriptManager_G::GetNbPlayer)
	local unbreak = va(0x301f10) -- VA 0x701f10 (un-break all recorded crates)
	if getnb == 0 then
		warn("wmtk.allbreakfix: exe base unresolved")
		return false
	end
	return cave_patch("allbreak", site, "\xE8\xAB\xFD\xFF\xFF", 5, 48, function(cave)
		local b = asm.build(cave)
		b:push("eax")
		b:push("ecx")
		b:push("edx")
		b:call(getnb)
		b:cmp_jcc("eax", 2, "jb", "docall") -- nb<2 -> do_call
		b:pop("edx")
		b:pop("ecx")
		b:pop("eax")
		b:jmp(back)
		b:label("docall")
		b:pop("edx")
		b:pop("ecx")
		b:pop("eax")
		b:call(unbreak)
		b:jmp(back)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- p2panels: panel minigame activation is already per-player (volume flag
-- slot41 uses pawn+0x128; action-key check reads input record
-- [(mid+0xf4)][gd+0x120] and +0xf4 equals the player index), and slot42
-- passes the activating pawn handle. But mission START/PLAY binds
-- player 0 everywhere: MissionTemplate_G::vfunc_30 (0x6d6a70) and
-- Mission_MiniGame::SetUpMission (0x6e38c0) fetch GetMainPlayer(0) to
-- place the pawn (sub_6d68a0) + SetFixCamera (0x6d9880, two internal
-- GetMainPlayer(0) fetches); Machine vfunc_30 passes GetMainPlayer(0)
-- to slot28 and sub_6e7da0 snapshots GetMainPlayer(0)'s handle into
-- tmpl+0x3dc; Simon play logic (sub_6ed980), Buyable update
-- (Mission_Buyable::vfunc_4) and Mission_Global::vfunc_2 fetch
-- GetMainPlayer(0) per frame; Switch/Frog updates do the same.
-- A P2 trigger therefore places/plays P1.
-- Fix: (a) cave at MissionVolume slot42 entry (0x6c84e0, stack0 =
-- &entering handle, fires before every panel wave) resolves the pawn
-- and stores its +0x128 index to g_want (guards: pawn+0x5c&8, idx<=3);
-- (b) the GetMainPlayer(0) sites above become caves calling
-- GetMainPlayer(g_want) (idx re-guarded <=3 else 0);
-- (c) g_want is cleared at MiniGame vfunc31 exit (after cleanup), NOT
-- at ChangeState: CS0 fires mid-wave, clearing there breaks
-- play/camera/cleanup binds
-- (d) exit input: sub_6e3bc0 reads the action key via the tmpl+0x1c
-- holder chain (player 0 snapshot) -> idxbind at 0x6e3c2b
-- (e) exit cleanup: sub_6e3a50 fetches GetMainPlayer(0) to restore pawn
-- state/HUD and calls sub_6d9090(0) -> bindclean + pushwant caves
-- (h) panel-exit HUD restore: Mission_MiniGame::UnSetUpHUD (0x6e3ad0)
-- fetches GetMainPlayer(0) x3 to restore HUD dialog states on the
-- activator's InGamePlayer; partner SetUpHUD (0x6e3610, "frog" bind
-- above) already hides the activator's dialogs at panel start, so an
-- unpatched UnSetUpHUD restores P1 and leaves P2 dialogs in state 7
-- (never drawn) until level restart. Binds push the saved activator
-- (slot42 store also writes lsave) so call order vs the vfunc31
-- gwant clear does not matter
-- (f) exit camera restore: sub_6d9760 resolves cameras[0] via the
-- shared entity+0x118 cell x4 -> camrestore caves (like camfix)
-- (g) entry camera mirror fallback: with CAMERA_POS lookup null the
-- fix struct keeps mirror globals (player 0 pos) -> campos cave fills
-- them from the activator pawn node. SP: always 0.
-- ---------------------------------------------------------------------------

function M.p2panels()
	if already("p2panels") then
		return true
	end

	local gd = va(0x52e74c) -- VA 0x92e74c (ScriptManager_G::dat_92e74c)
	local hm = va(0x52e740) -- VA 0x92e740 (HandleManager_Z::dat_92e740)
	local gmp = va(0x2b3740) -- VA 0x6b3740 (ScriptManager_G::GetMainPlayer)
	local getptr = va(0x186a70) -- VA 0x586a70 (HandleManager_Z::GetPtr)
	local gnp = va(0x2b2240) -- VA 0x6b2240 (ScriptManager_G::GetNbPlayer)
	local mirror = va(0x4f4968) -- VA 0x8f4968 (player-pos mirror globals)
	if gd == 0 or hm == 0 or gmp == 0 or getptr == 0 or gnp == 0 or mirror == 0 then
		warn("wmtk.p2panelsfix: exe base unresolved")
		return false
	end

	local bind_expect = "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00" -- mov ecx,[gd]; push 0
	-- sites: {site, back, expect, overwrite_len, name, kind}
	local sites = {
		{ va(0x2c84e0), va(0x2c84e6), "\x56\x57\x8B\x7C\x24\x0C", 6, "slot42store", "store" },
		{ va(0x2d6a94), va(0x2d6aa1), bind_expect, 8, "vfunc30", "bind" },
		{ va(0x2e38c3), va(0x2e38d0), bind_expect, 8, "setup", "bind" },
		{ va(0x2d9a09), va(0x2d9a16), bind_expect, 8, "fixcam1", "bind" },
		{ va(0x2d9a7e), va(0x2d9a8b), bind_expect, 8, "fixcam2", "bind" },
		{ va(0x2ed988), va(0x2ed996), "\x8B\x0D\x4C\xE7\x92\x00\x33\xDB\x53", 9, "simon980", "bindx" },
		{ va(0x300397), va(0x3003a4), bind_expect, 8, "buyable", "bind" },
		{ va(0x2dd0d6), va(0x2dd0e3), bind_expect, 8, "global2", "bind" },
		{ va(0x2eb4cd), va(0x2eb4e1), "\x8B\x0D\x4C\xE7\x92\x00\x8B\x3E\x68\x87\x00\x00\x00\x6A\x00", 20, "machine30", "machine" },
		{ va(0x2fee16), va(0x2fee23), bind_expect, 8, "switch", "bind" },
		{ va(0x2e361b), va(0x2e3628), bind_expect, 8, "frog", "bind" },
		{ va(0x2e7da3), va(0x2e7db0), bind_expect, 8, "store6e7da0", "bind" },
		{ va(0x2d9aa5), va(0x2d9aae), "\x8B\x40\x04\x50\xE8\xC2\xCF\xEA\xFF", 9, "fixcamcam", "camfix" },
		{ va(0x2ec014), va(0x2ec021), bind_expect, 8, "simoninput", "bind" },
		{ va(0x2ebf5b), va(0x2ebf62), "\x6A\x00\xE8", 7, "simonpos", "bindpre" },
		{ va(0x2ec8ad), va(0x2ec8c1), "\x8B\x0D\x4C\xE7\x92\x00\x68\xFF\x00\x00\x00\x6A\x01\x6A\x00", 20, "simonv136a", "bind3" },
		{ va(0x2ed33a), va(0x2ed347), bind_expect, 8, "memv117", "bind" },
		{ va(0x2f08ba), va(0x2f08c7), bind_expect, 8, "simonv136b", "bind" },
		{ va(0x2f19fa), va(0x2f1a07), bind_expect, 8, "v117copy", "bind" },
		{ va(0x2f1a6a), va(0x2f1a7e), "\x8B\x0D\x4C\xE7\x92\x00\x68\xFF\x00\x00\x00\x6A\x01\x6A\x00", 20, "v136copy", "bind3" },
		{ va(0x300bfa), va(0x300c07), bind_expect, 8, "buyable2", "bind" },
		{ va(0x2ed0a1), va(0x2ed0a7), "\x8B\x80\xF4\x00\x00\x00", 6, "simonidx1", "idxeax" },
		{ va(0x2ed0da), va(0x2ed0e0), "\x8B\x8E\xF4\x00\x00\x00", 6, "simonidx2", "idxecx" },
		{ va(0x2ed151), va(0x2ed157), "\x8B\x80\xF4\x00\x00\x00", 6, "simonidx3", "idxeax" },
		{ va(0x2ed18b), va(0x2ed191), "\x8B\x8E\xF4\x00\x00\x00", 6, "simonidx4", "idxecx" },
		{ va(0x2ed214), va(0x2ed21a), "\x8B\x8F\xF4\x00\x00\x00", 6, "simonidx5", "idxecx" },
	}
	if not sites_ok(sites, 3, 5, "p2panels") then
		return false
	end

	-- second-block sites: exit input/cleanup/camera (verified here,
	-- cave code below; cave2 allocated after the main cave block)
	local sites2 = {
		{ va(0x2e3c2b), va(0x2e3c31), "\x8B\x86\xF4\x00\x00\x00", 6, "exitidx" },
		{ va(0x2e3a53), va(0x2e3a65), "\x8B\x0D\x4C\xE7\x92\x00\x85\xC9\x74\x71\x56\x6A\x00\xE8\xDB\xFC\xFC\xFF", 18, "cleanbind" },
		{ va(0x2e3aa4), va(0x2e3aad), "\x6A\x00\x8B\xCB\xE8\xE3\x55\xFF\xFF", 9, "cleanpush" },
		{ va(0x2e3cdc), va(0x2e3ce1), "\x5E\x5B\xC2\x08\x00", 5, "clearend" },
		{ va(0x2d9ace), va(0x2d9ad3), "\xE8\x4D\x0A\xF3\xFF", 5, "campos" },
		{ va(0x2d979a), va(0x2d97a3), "\x8B\x40\x04\x50\xE8\xCD\xD2\xEA\xFF", 9, "camrst1" },
		{ va(0x2d97c8), va(0x2d97d1), "\x8B\x40\x04\x50\xE8\x9F\xD2\xEA\xFF", 9, "camrst2" },
		{ va(0x2d9806), va(0x2d980f), "\x8B\x40\x04\x50\xE8\x61\xD2\xEA\xFF", 9, "camrst3" },
		{ va(0x2d983d), va(0x2d9846), "\x8B\x40\x04\x50\xE8\x2A\xD2\xEA\xFF", 9, "camrst4" },
		{ va(0x2d96a2), va(0x2d96ab), "\x8B\x40\x04\x50\xE8\xC5\xD3\xEA\xFF", 9, "drv9680" },
		{ va(0x1e0e20), va(0x1e0e26), "\x8B\x44\x24\x04\xD9\xE8", 6, "exitfix" },
		{ va(0x2d6b50), va(0x2d6b56), "\x83\xEC\x08\x53\x33\xDB", 6, "basev31fix" },
		{ va(0x2e3ada), va(0x2e3aef), "\x8B\x0D\x4C\xE7\x92\x00\x85\xC9\x0F\x84\xD1\x00\x00\x00\x6A\x00\xE8\x51\xFC\xFC\xFF", 21, "unsetchk" },
		{ va(0x2e3af7), va(0x2e3b05), "\x8B\x0D\x4C\xE7\x92\x00\x56\x6A\x00", 9, "unsetigp" },
		{ va(0x2e3b32), va(0x2e3b3f), bind_expect, 8, "unsetpred" },
	}
	if not sites_ok(sites2, 3, 5, "p2panels") then
		return false
	end

	local cave = P.code_cave(1504) -- gwant=cave+1440; saved triple/flag gwant+48..60 and lsave byte gwant+62 must stay inside alloc (cave2 bump-allocates right after it)
	if cave == 0 then
		warn("wmtk.p2panelsfix: no code cave found")
		return false
	end
	local store = cave
	local bind_at = {}
	local nbind = 0
	for _, s in ipairs(sites) do
		if s[6] == "bind" or s[6] == "bindx" or s[6] == "machine" or s[6] == "bindpre" or s[6] == "bind3" then
			nbind = nbind + 1
			bind_at[nbind] = cave + 128 + (nbind - 1) * 48
		end
	end
	local idxbase = cave + 128 + nbind * 48
	local markbase = idxbase + 80
	local camcave = markbase + 128
	local gwant = camcave + 192 -- camfix cave + MP flip logic = 184B, must fit before gwant
	local lsave = gwant + 62 -- last slot42 activator byte; survives the vfunc31-ret gwant clear (UnSetUpHUD binds read this)

	-- clamp g_want to 0..3 and push it (label "ok" is per-builder)
	local function emit_push_gwant(b, xorbx, addr)
		b:movzx_abs("eax", addr or gwant)
		b:cmpi_jcc("eax", 3, "jbe", "ok")
		b:xor("eax", "eax")
		b:label("ok")
		if xorbx then
			b:xor("ebx", "ebx")
		end
		b:push("eax")
	end

	-- mov ecx,[hm]; push reg; call GetPtr
	local function emit_call_getptr(b, reg)
		b:mov_abs("ecx", hm)
		b:push(reg)
		b:call(getptr)
	end

	-- camera cell prefix: save ecx/edx, push cell ptr, gwant->ecx, fall back
	-- via fb_gw0/fb_cell, ends with eax=&cameras[g_want] (slot unchecked).
	-- Frida (2026-12-15) proved slot=g_want is correct: post-flip fix
	-- landed on cameras[0] and moved P1/left (cameras[0]=P1 camobj).
	-- Pre-flip P1-camera symptoms came from the template transition
	-- driver FUN_6d9680 + exit restore using cameras[0] via the shared
	-- entity cell (drv9680 cave routes that by g_want too; exitfix cave
	-- clears the stuck transition state on exit in MP).
	local function emit_cam_slot(b, fb_gw0, fb_cell)
		b:push("ecx")
		b:push("edx")
		b:push_mem("eax", 4)
		b:movzx_abs("ecx", gwant)
		b:test_jz("ecx", fb_gw0)
		b:mov("eax", "esp", 0)
		b:test_jz("eax", fb_cell)
		b:lea_scaled("eax", "eax", "ecx", 4)
	end

	-- store cave (63 bytes) at slot42 entry: emulate push esi/push edi/
	-- mov edi,[esp+0xc], resolve pawn, g_want = pawn+0x128 (guarded).
	-- entry: esp->ret, [esp+4]=&handle; ecx=vol. Net esp at jmp = E-8.
	local sb = asm.build(store)
	sb:push("esi")
	sb:push("edi")
	sb:mov("edi", "esp", 0xC) -- edi=&handle
	sb:push("ecx") -- save vol
	emit_call_getptr(sb, "edi")
	sb:test_jz("eax", "done")
	sb:test_mem_jz("eax", 0x5C, 8, "done")
	sb:mov("eax", "eax", 0x128)
	sb:cmpi_jcc("eax", 3, "ja", "done")
	sb:mov_abs_al(gwant)
	sb:mov_abs_al(lsave) -- saved activator byte for UnSetUpHUD binds (survives gwant clear)
	sb:mov_store_abs_imm8(gwant + 61, 1) -- slot42-fired flag: camgates MP bypass gate (cleared at clearend)
	sb:label("done")
	sb:pop("ecx") -- vol restored
	sb:jmp(sites[1][2])
	local store_code = sb:build() -- 63 bytes

	-- bind cave (35 bytes): GetMainPlayer(g_want<=3 ? g_want : 0)
	local function bind_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		emit_push_gwant(b)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 35 bytes
	end

	-- bindsave cave (35 bytes): GetMainPlayer(saved activator<=3 ? it : 0);
	-- UnSetUpHUD sites use this: gwant may already be cleared by the
	-- vfunc31-ret clearend when UnSetUpHUD runs (slot33/105 order)
	local function bindsave_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		emit_push_gwant(b, nil, lsave)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 35 bytes
	end

	-- bindpush cave (36 bytes): bindsave + replicate site's push esi
	-- (UnSetUpHUD igp fetch saves esi across the call)
	local function bindpush_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		b:push("esi")
		emit_push_gwant(b, nil, lsave)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 36 bytes
	end

	-- bindx cave (37 bytes): bind + xor ebx,ebx (site's skipped xor)
	local function bindx_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		emit_push_gwant(b, true)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 37 bytes
	end

	-- machine cave (42 bytes): replicates mov edi,[esi]; push 0x87 too
	local function machine_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		b:mov("edi", "esi", 0)
		b:push_imm(0x87)
		emit_push_gwant(b)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 42 bytes
	end

	-- bind3 cave (42 bytes): 3-arg sites push -1; push 1; push 0; call --
	-- replicate the extra pushes, gwant replaces only the last arg
	local function bind3_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		b:push_imm(255) -- engine pushes imm32 255 (bytes FF 00 00 00), keep exact
		b:push_imm(1)
		emit_push_gwant(b)
		b:call(gmp)
		b:jmp(back)
		return b:build() -- 39 bytes
	end

	-- idxbind caves (12 bytes): mov reg,[pawn+0xf4] -> movzx reg,[g_want]
	-- (Simon input readers derive the input-record index from the
	-- tmpl+0x1c holder chain snapshot = player 0; g_want is the activator)
	local function idx_code(at, back, reg)
		local b = asm.build(at)
		b:movzx_abs(reg, gwant)
		b:jmp(back)
		return b:build() -- 12 bytes
	end

	-- camfix cave at SetFixCamera 0x6d9aa5 (mov eax,[eax+4];
	-- push eax; call GetPtr): eax currently &entity+0x114; original loads
	-- *(entity+0x118) then push/GetPtr resolves the camera user. Probed:
	-- the entity cell value IS &world.cameras[0] (arr base), shared by
	-- both coop pawns. When g_want>0 index that cell instead
	-- (cell+g_want*4 = &cameras[g_want]); fall back to the original
	-- cell when g_want/slot handle is null. No world-handle resolve:
	-- gd+0x4d4 went stale during dialog transitions and returned a
	-- wrong object whose +0x118 field was string garbage (crash x2).
	-- Site overwrite includes the call (9 bytes), so the cave performs
	-- the GetPtr call itself and jumps past it (jumping back to the
	-- call would land on the site jmp rel32 byte)
	local function camfix_code(at, back)
		local b = asm.build(at)
		b:cmpi_jcc("eax", 0x10000, "jae", "normal") -- bogus &entity+0x114 guard
		b:jmp(va(0x2d9b5c)) -- SetFixCamera exit
		b:label("normal")
		emit_cam_slot(b, "fb_gw0", "fb_cell")
		b:cmp_mem_jcc("eax", 0, 0, "jz", "fb_slot") -- slot handle
		b:jmp("done")
		b:label("fb_gw0")
		b:jmp("fb")
		b:label("fb_cell")
		b:jmp("fb")
		b:label("fb_slot")
		b:jmp("fb")
		b:label("fb")
		b:mov("eax", "esp", 0) -- orig cell ptr
		b:label("done")
		b:lea("esp", "esp", 12)
		emit_call_getptr(b, "eax") -- site call consumed by cave
		b:jmp(back)
		return b:build() -- 138 bytes
	end

	-- bindclean cave (49 bytes) at sub_6e3a50 0x6e3a53: exit cleanup
	-- GetMainPlayer fetch. Replicates mov ecx,[gd]; test; jz done;
	-- push esi, then pushes g_want instead of 0
	local function bindclean_code(at, back)
		local b = asm.build(at)
		b:mov_abs("ecx", gd)
		b:test_jz("ecx", "exit")
		b:push("esi")
		emit_push_gwant(b)
		b:call(gmp)
		b:jmp(back)
		b:label("exit")
		b:jmp(va(0x2e3ace)) -- sub_6e3a50 done
		return b:build() -- 49 bytes
	end

	-- pushwant cave (31 bytes) at sub_6e3a50 0x6e3aa4: sub_6d9090(g_want)
	-- instead of sub_6d9090(0); replicates mov ecx,ebx
	local function pushwant_code(at, back)
		local b = asm.build(at)
		emit_push_gwant(b)
		b:mov("ecx", "ebx")
		b:call(va(0x2d9090)) -- sub_6d9090
		b:jmp(back)
		return b:build() -- 31 bytes
	end

	-- campos cave (153 bytes) at SetFixCamera 0x6d9ace (call sub_60a520):
	-- replicates the call, then when g_want>0 and the CAMERA_POS handle
	-- in the fix struct is null, fills the mirror-pos fields from the
	-- activator pawn node (mirror globals hold player 0 pos in MP)
	local function campos_code(at, back)
		local b = asm.build(at)
		b:push("ecx") -- &struct
		b:call(va(0x20a520)) -- sub_60a520
		b:movzx_abs("eax", gwant)
		b:cmpi_jcc("eax", 3, "ja", "gwstub") -- gwant==0 also fills (mirror may be 0,0,0)
		b:mov("ecx", "esp", 0) -- &struct
		b:cmp_mem_jcc("ecx", -0xC, 0, "jne", "posstub") -- POS handle local (struct-0xc)
		-- Fill from activator camobj's current pos trio (+0x554, smoothed
		-- camera pos): fixed framing starts exactly where the camera
		-- already is (no jump on enter), driver then ramps to template
		-- framing. esi=camobj here (set before sub_60a520 call site).
		b:mov("ecx", "esp", 0) -- &struct
		for i = 0, 2 do
			b:mov("edx", "esi", 0x554 + i * 4)
			b:mov_store("ecx", 0xC + i * 4, "edx")
		end
		-- Refresh transition blend-start offset cam+0x16c..74 so the
		-- driver ramp starts at the panel framing instead of stale
		-- follow offset + mirror (player 0 pos). Original triple saved
		-- once (flag gwant+76), restored by exitfix on exit. esi=camobj,
		-- ecx=&struct here. Runs only on the MP fill path (SP struct
		-- handles are valid, fill skipped).
		b:movzx_abs("eax", gwant + 60)
		b:test_jnz("eax", "refresh")
		for i = 0, 2 do
			b:mov("eax", "esi", 0x16c + i * 4)
			b:mov_store_abs(gwant + 48 + i * 4, "eax")
		end
		b:label("refresh")
		b:mov_store_abs_imm8(gwant + 60, 1)
		for i = 0, 2 do
			b:mov("edx", "ecx", 0xc + i * 4) -- struct pos field
			b:mov_abs("eax", mirror + i * 4)
			b:sub_rr("edx", "eax")
			b:mov_store("esi", 0x16c + i * 4, "edx")
		end
		b:label("done")
		b:pop("ecx")
		b:jmp(back)
		b:label("posstub")
		b:jmp("done")
		b:label("gwstub")
		b:jmp("done")
		return b:build() -- 184 bytes
	end

	-- camrestore cave (86 bytes) at sub_6d9760 cell loads (mov eax,[eax+4];
	-- push eax; call GetPtr): like camfix but the site includes the call,
	-- so the cave performs the GetPtr call itself and jumps past it.
	-- Cell indexing only, no world resolve (see camfix note)
	local function camrestore_code(at, back)
		local b = asm.build(at)
		emit_cam_slot(b, "fb", "fb")
		b:cmp_mem_jcc("eax", 0, 0, "jz", "fb")
		b:jmp("done")
		b:label("fb")
		b:mov("eax", "esp", 0)
		b:label("done")
		b:lea("esp", "esp", 12)
		emit_call_getptr(b, "eax")
		b:jmp(back)
		return b:build() -- 86 bytes
	end

	-- drv9680 cave at FUN_6d9680 camera resolve (site 0x6d96a2):
	-- camrestore-style slot redirect by g_want, plus copy the
	-- template framing struct (tmpl+0x7c, esi=tmpl in driver) pos
	-- into the camobj fix struct and refresh the blend offset so
	-- the enter framing is already the proper panel position
	-- (no jump from follow pos). Original code continues after.
	local function drv9680_code(at, back)
		local b = asm.build(at)
		emit_cam_slot(b, "fb", "fb")
		b:cmp_mem_jcc("eax", 0, 0, "jz", "fb") -- slot handle
		b:lea("esp", "esp", 12)
		emit_call_getptr(b, "eax") -- eax=cameras[g_want] user
		b:test_jz("eax", "back")
		b:push("eax") -- save user (orig code at back expects eax=user)
		b:mov("edx", "eax", 0)
		b:cmpi_jcc("edx", 0x10000, "jb", "popback") -- bogus vtable guard
		b:mov("ecx", "eax") -- user this for slot34
		b:mov("eax", "edx", 0x88) -- slot34 fn
		b:cmpi_jcc("eax", 0x10000, "jb", "popback") -- bogus fn guard
		b:push_imm(-1)
		b:call_reg("eax") -- eax=&camobj field
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax=camobj
		b:test_jz("eax", "popback")
		b:mov("ecx", "eax") -- camobj->ecx (esi=tmpl preserved)
		for i = 0, 2 do
			b:mov("edx", "esi", 0x7c + i * 4) -- template framing pos
			b:mov_store("ecx", 0xec + i * 4, "edx") -- fix struct pos
			b:mov_abs("eax", mirror + i * 4)
			b:sub_rr("edx", "eax")
			b:mov_store("ecx", 0x16c + i * 4, "edx") -- blend offset: start at sd
		end
		for i = 0, 2 do
			b:mov("edx", "esi", 0x88 + i * 4) -- template framing trioB
			b:mov_store("ecx", 0x190 + i * 4, "edx") -- blend trioB: start at sd (was 0 -> origin sweep)
		end
		b:jmp("popback")
		b:label("fb")
		b:mov("eax", "esp", 0) -- orig cell ptr
		b:lea("esp", "esp", 12)
		emit_call_getptr(b, "eax") -- orig resolve (fallback cell)
		b:jmp("back")
		b:label("popback")
		b:pop("eax") -- user restored for orig vcall at back
		b:label("back")
		b:jmp(back)
		return b:build()
	end

	-- exitfix cave at FUN_5e0e20 entry (0x5e0e20, ecx=camobj, arg=saved):
	-- frida-proven exit-restore failure in MP: SetCameraTransition(1.0)
	-- -> CAM_GetLodMoveNode returns all-zero (fix struct[0] target handle
	-- is 0 in MP) so no snap happens, frac +0x4e0 stays 1.0 and the fixed
	-- update path (+0xd4=4) blends the panel transition struct forever.
	-- MP: skip the body, clear mode/transition state so normal follow
	-- resumes. SP: replicate skipped first insn, jump back (original).
	local function exitfix_code(at, back)
		local b = asm.build(at)
		b:push("ecx") -- save camobj (GNP clobbers ecx/eax/edx)
		b:call(gnp)
		b:cmpi_jcc("eax", 2, "jb", "sp")
		b:pop("ecx")
		b:movzx_abs("eax", gwant + 60) -- saved follow-offset triple?
		b:test_jz("eax", "norestore")
		for i = 0, 2 do
			b:mov_abs("eax", gwant + 48 + i * 4)
			b:mov_store("ecx", 0x16c + i * 4, "eax")
		end
		b:mov_store_abs_imm8(gwant + 60, 0)
		b:label("norestore")
		b:mov_mem("ecx", 0xd4, 0xd) -- follow-mode word back
		b:mov_mem("ecx", 0xd8, 0)
		b:mov_store_imm8("ecx", 0xdc, 0)
		b:mov_mem("ecx", 0x4e0, 0) -- transition frac
		b:mov_mem("ecx", 0x4e4, 0)
		b:mov_mem("ecx", 0x4ec, 0) -- transition guard timer
		b:ret(4)
		b:label("sp")
		b:pop("ecx")
		b:mov("eax", "esp", 4) -- replicate skipped first insn (saved arg)
		b:jmp(back)
		return b:build()
	end

	-- slot38fix cave: full replication of SaveVolumeAgent slot38
	-- (0x6cacd0, volume-exit flag clear + NEEDDIALOG dialog close).
	-- MP addition on the NEEDDIALOG branch: after walking out of a
	-- dialog volume the dialog template never ends (frida: no
	-- restore/driver events, fixed struct persists), leaving the
	-- activator camobj in fixed-camera mode forever (death/teleport
	-- respawn was the only recovery). Clear its fixed/transition
	-- state when the exiting pawn is g_want; panel volumes
	-- (NEEDACTIONKEY, +0x69==0) skip this entirely.
	-- basev31fix cave at MissionTemplate base vfunc31 entry (0x6d6b50):
	-- dialog/generic templates end here without any camera restore
	-- (frida: BaseV31 fires at dialog close, no restore/driver
	-- events follow, fixed struct persists until death/teleport).
	-- MP + end-of-template (param byte [esp+0x10]==0 after replicated
	-- prologue): resolve g_want camobj (GMP->agent->pawn->entity->
	-- cameras[g_want]->slot34) and clear its fixed/transition state,
	-- then jump back into the original body. Panel exit already
	-- cleared via exitfix; re-clearing is idempotent. SP: prologue
	-- replicated, clear skipped (param/nb gates), original body.
	-- g_want==0 (P1): emit_cam_slot bails to fbcell, which loads the
	-- original cell (&cameras[0]) and rejoins the same clear path.
	-- Previously fbpop skipped the clear entirely, so P1 dialog
	-- close froze the P1 camera exactly like the old P2 bug.
	-- Door freeze (2026-12-15 probe): slot42 flag+61 is also cleared
	-- here, not only at MiniGame clearend. A dialog volume's slot42
	-- sets the flag; the dialog template ends here (BaseV31 param0)
	-- without clearing it, so a later template (Mission_Switch at
	-- energy-door open, ~2 min later) still got the camgates MP
	-- bypass, applied mode4 to cameras[g_want], and its end never
	-- cleared (param!=0 / no BaseV31 clear) -> stuck static camera.
	-- Param!=0 now also clears when flag+61 is set (teardown of a
	-- slot42-activated template); flag clear happens before camobj
	-- resolve so a failed resolve cannot leave the stale flag.
	local function basev31_code(at, back)
		local b = asm.build(at)
		b:sub("esp", 8) -- replicated prologue (3 stolen instrs)
		b:push("ebx")
		b:xor("ebx", "ebx")
		b:push("ecx") -- save tmpl this (GNP/GetPtr clobber ecx; orig body needs it)
		b:cmp_mem8("esp", 0x14, 0)
		b:jz("mpchk") -- param0: normal end-of-template clear
		b:movzx_abs("eax", gwant + 61) -- param!=0: only when slot42 flag set
		b:test_jz("eax", "back")
		b:label("mpchk")
		b:call(gnp)
		b:cmpi_jcc("eax", 2, "jb", "back")
		b:mov_store_abs_imm8(gwant + 61, 0) -- slot42 flag off (template ended)
		b:movzx_abs("eax", gwant)
		b:cmpi_jcc("eax", 3, "ja", "back")
		b:push("eax") -- idx for GMP (ret4 cleans)
		b:mov_abs("ecx", gd)
		b:call(gmp) -- eax=mid obj
		b:test_jz("eax", "back")
		b:lea("eax", "eax", 0x70)
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax=agent
		b:test_jz("eax", "back")
		b:mov("eax", "eax", 0x4a4) -- pawn ptr
		b:test_jz("eax", "back")
		b:lea("eax", "eax", 0x58) -- &pawn+0x58 handle storage
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax=entity (shared)
		b:test_jz("eax", "back")
		b:lea("eax", "eax", 0x114) -- &entity+0x114
		emit_cam_slot(b, "fbcell", "fbpop")
		b:cmp_mem_jcc("eax", 0, 0, "jz", "fbpop") -- slot handle
		b:label("resolve")
		b:lea("esp", "esp", 12)
		emit_call_getptr(b, "eax") -- eax=cameras[g_want] user
		b:test_jz("eax", "back")
		b:mov("edx", "eax", 0)
		b:cmpi_jcc("edx", 0x10000, "jb", "back") -- bogus vtable guard
		b:mov("ecx", "eax") -- user this for slot34 (SetFixCamera does same)
		b:mov("eax", "edx", 0x88) -- slot34 fn
		b:cmpi_jcc("eax", 0x10000, "jb", "back") -- bogus fn guard
		b:push_imm(-1)
		b:call_reg("eax") -- eax=&camobj field
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax=camobj
		b:test_jz("eax", "back")
		b:mov("ecx", "eax") -- camobj->ecx
		b:mov_mem("ecx", 0xd4, 0xd)
		b:xor("eax", "eax")
		b:mov_store("ecx", 0xd8, "eax")
		b:mov_store_imm8("ecx", 0xdc, 0)
		b:mov_store("ecx", 0x4e0, "eax")
		b:mov_store("ecx", 0x4e4, "eax")
		b:mov_store("ecx", 0x4ec, "eax")
		b:push("edi")
		b:lea("edi", "ecx", 0xe0)
		b:xor("eax", "eax")
		b:mov_imm("ecx", 25)
		b:raw("\xF3\xAB") -- rep stosd: zero fix struct at cam+0xe0
		b:pop("edi")
		b:jmp("back")
		b:label("fbcell")
		b:mov("eax", "esp", 0) -- orig cell (&cameras[0]) for g_want==0
		b:test_jz("eax", "fbpop")
		b:cmp_mem_jcc("eax", 0, 0, "jz", "fbpop") -- cameras[0] handle
		b:jmp("resolve")
		b:label("fbpop")
		b:lea("esp", "esp", 12)
		b:label("back")
		b:pop("ecx") -- restore tmpl this
		b:jmp(back)
		return b:build()
	end

	if not wmtk.mem.write_bytes(store, store_code) then
		warn("wmtk.p2panelsfix: cave write failed (store)")
		return false
	end
	local bind_i = 0
	local idx_i = 1
	for _, s in ipairs(sites) do
		if s[6] == "bind" or s[6] == "bindx" or s[6] == "machine" or s[6] == "bindpre" then
			bind_i = bind_i + 1
			local at = bind_at[bind_i]
			local code
			if s[6] == "bindx" then
				code = bindx_code(at, s[2])
			elseif s[6] == "machine" then
				code = machine_code(at, s[2])
			else
				code = bind_code(at, s[2])
			end
			if not wmtk.mem.write_bytes(at, code) then
				warn("wmtk.p2panelsfix: cave write failed (%s)", s[5])
				return false
			end
			s.cave_at = at
		elseif s[6] == "bind3" then
			bind_i = bind_i + 1
			local at = bind_at[bind_i]
			if not wmtk.mem.write_bytes(at, bind3_code(at, s[2])) then
				warn("wmtk.p2panelsfix: cave write failed (%s)", s[5])
				return false
			end
			s.cave_at = at
		elseif s[6] == "idxeax" or s[6] == "idxecx" then
			local at = idxbase + (idx_i - 1) * 16
			idx_i = idx_i + 1
			local rb = (s[6] == "idxeax") and "eax" or "ecx"
			if not wmtk.mem.write_bytes(at, idx_code(at, s[2], rb)) then
				warn("wmtk.p2panelsfix: cave write failed (%s)", s[5])
				return false
			end
			s.cave_at = at
		elseif s[6] == "camfix" then
			if not wmtk.mem.write_bytes(camcave, camfix_code(camcave, s[2])) then
				warn("wmtk.p2panelsfix: cave write failed (%s)", s[5])
				return false
			end
			s.cave_at = camcave
		end
	end
	if not wmtk.mem.write_bytes(gwant, "\x00") then -- 1 byte only: page is zero-init (triple/flag/lsave rely on it); longer writes would spill into cave2
		warn("wmtk.p2panelsfix: g_want init failed")
		return false
	end

	local cave2 = P.code_cave(1920)
	if cave2 == 0 then
		warn("wmtk.p2panelsfix: no second code cave found")
		return false
	end
	local clean_at = cave2
	local push_at = cave2 + 64
	local clearend_at = cave2 + 128
	local campos_at = cave2 + 192
	local rst_at = { cave2 + 512, cave2 + 608, cave2 + 704, cave2 + 800 } -- 86B each, stride 96 (compacted: frees +896..1024 for UnSetUpHUD binds)
	local idxexit_at = cave2 + 1024
	local drv9680_at = cave2 + 1040
	local exitfix_at = cave2 + 1328
	local slot38_at = cave2 + 1488
	-- UnSetUpHUD binds in the compacted camrst tail gap (+896..1024):
	-- page budget is exact (other patches use 352B of the same page), so the
	-- main cave cannot grow; 35+36+35B ends at +1004, clear of idxexit +1024.
	-- (Not the campos..camrst gap: real campos length runs past the harness
	-- estimate there, tail overlap risk)
	local unsetchk_at = cave2 + 896
	local unsetigp_at = cave2 + 932
	local unsetpred_at = cave2 + 969
	if not wmtk.mem.write_bytes(clean_at, bindclean_code(clean_at, sites2[2][2])) then
		warn("wmtk.p2panelsfix: cave write failed (cleanbind)")
		return false
	end
	if not wmtk.mem.write_bytes(push_at, pushwant_code(push_at, sites2[3][2])) then
		warn("wmtk.p2panelsfix: cave write failed (cleanpush)")
		return false
	end
	do
		local cb = asm.build(clearend_at)
		cb:mov_store_abs_imm8(gwant, 0)
		cb:mov_store_abs_imm8(gwant + 61, 0) -- slot42-fired flag off (panel ended)
		cb:pop("esi")
		cb:pop("ebx")
		cb:ret(8)
		if not wmtk.mem.write_bytes(clearend_at, cb:build()) then
			warn("wmtk.p2panelsfix: cave write failed (clearend)")
			return false
		end
	end
	if not wmtk.mem.write_bytes(campos_at, campos_code(campos_at, sites2[5][2])) then
		warn("wmtk.p2panelsfix: cave write failed (campos)")
		return false
	end
	for i = 1, 4 do
		if not wmtk.mem.write_bytes(rst_at[i], camrestore_code(rst_at[i], sites2[5 + i][2])) then
			warn("wmtk.p2panelsfix: cave write failed (camrst%d)", i)
			return false
		end
	end
	if not wmtk.mem.write_bytes(idxexit_at, idx_code(idxexit_at, sites2[1][2], "eax")) then
		warn("wmtk.p2panelsfix: cave write failed (exitidx)")
		return false
	end
	if not wmtk.mem.write_bytes(drv9680_at, drv9680_code(drv9680_at, sites2[10][2])) then
		warn("wmtk.p2panelsfix: cave write failed (drv9680)")
		return false
	end
	if not wmtk.mem.write_bytes(exitfix_at, exitfix_code(exitfix_at, sites2[11][2])) then
		warn("wmtk.p2panelsfix: cave write failed (exitfix)")
		return false
	end
	if not wmtk.mem.write_bytes(slot38_at, basev31_code(slot38_at, sites2[12][2])) then
		warn("wmtk.p2panelsfix: cave write failed (basev31fix)")
		return false
	end
	if not wmtk.mem.write_bytes(unsetchk_at, bindsave_code(unsetchk_at, sites2[13][2])) then
		warn("wmtk.p2panelsfix: cave write failed (unsetchk)")
		return false
	end
	if not wmtk.mem.write_bytes(unsetigp_at, bindpush_code(unsetigp_at, sites2[14][2])) then
		warn("wmtk.p2panelsfix: cave write failed (unsetigp)")
		return false
	end
	if not wmtk.mem.write_bytes(unsetpred_at, bindsave_code(unsetpred_at, sites2[15][2])) then
		warn("wmtk.p2panelsfix: cave write failed (unsetpred)")
		return false
	end
	sites2[1].at = idxexit_at
	sites2[2].at = clean_at
	sites2[3].at = push_at
	sites2[4].at = clearend_at
	sites2[5].at = campos_at
	for i = 1, 4 do
		sites2[5 + i].at = rst_at[i]
	end
	sites2[10].at = drv9680_at
	sites2[11].at = exitfix_at
	sites2[12].at = slot38_at
	sites2[13].at = unsetchk_at
	sites2[14].at = unsetigp_at
	sites2[15].at = unsetpred_at

	for _, list in ipairs({ sites, sites2 }) do
		for _, s in ipairs(list) do
			local at = s.at or s.cave_at
			if s[6] == "store" then
				at = store
			end
			local patch = P.jmp(s[1], at)
			if s[4] > 5 then
				patch = patch .. P.nop(s[4] - 5)
			end
			if not wmtk.mem.write_bytes(s[1], patch) then
				warn("wmtk.p2panelsfix: site write failed (%s)", s[5])
				return false
			end
		end
	end
	wmtk.log.debug("wmtk.p2panelsfix: patched cave=0x%X cave2=0x%X gwant=0x%X", cave, cave2, gwant)
	wmtk.patches.gwant_addr = gwant -- camgates flag gate reads gwant+61 from here

	mark("p2panels")
	return true
end

-- camgates: SetFixCamera null checks (0x6d99eb / 0x6d9a03 / 0x6d9a18) and
-- equality gates (0x6d9a48 / 0x6d9a78) fail in MP coop (CAMERA_POS named
-- lookups on the holder return null for the surviving global template),
-- so no camera fix is ever applied there. Bypass the exits only in MP
-- (GetNbPlayer>=2 caves); SP keeps original gate behavior exactly
-- (unconditional NOPs broke SP camera: gate derefs forced edi=0 so the
-- equality gates always exited, and forced fixes stuck). The two
-- [obj+0x138] derefs get null guards (eax==0 -> edi=0) for the MP path
-- where the null checks above are bypassed. Startup/registration calls
-- stay safe via the camfix entry guard (bogus entity -> function exit).
-- The camfix cave in p2panels then routes the fix to the activator camera.

function M.camgates()
	if already("camgates") then
		return true
	end

	local gnp = va(0x2b2240) -- VA 0x6b2240 (ScriptManager_G::GetNbPlayer, plain ret)
	if gnp == 0 then
		warn("wmtk.camgatesfix: exe base unresolved")
		return false
	end
	local exitva = va(0x2d9b5c) -- SetFixCamera early-exit (xor al,al)
	local cave = P.code_cave(256) -- tight-packed by measured length + helper; page is exactly full (prior allocs 416B real)
	if cave == 0 then
		warn("wmtk.camgatesfix: no code cave found")
		return false
	end
	local helper_at = 0 -- assigned after measuring cave lengths below

	-- MP gate bypass only after a slot42 activation (panel/dialog
	-- volumes): the store cave sets flag gwant+61, clearend (MiniGame
	-- exit) and basev31fix (generic template end) clear it.
	-- Auto-started mission templates (e.g. Mission_Break at
	-- level load) never set it, so their SetFixCamera keeps the
	-- original SP gates and does not force-apply fixed camera in
	-- MP (SP trace: apply never fires there; forced apply froze
	-- P1 camera in CO_PLANT with no restore path).
	local gwant_addr = wmtk.patches.gwant_addr
	if not gwant_addr then
		warn("wmtk.camgatesfix: gwant_addr missing (p2panels failed?)")
		return false
	end
	local flagaddr = gwant_addr + 61

	local function null_code(at, cont)
		local b = asm.build(at)
		b:call(gnp)
		b:cmpi_jcc("eax", 2, "jb", "sp")
		b:call(helper_at) -- ZF = flag==0 (ret preserves flags)
		b:jnz(cont)
		b:label("sp")
		b:jmp(exitva) -- SP / no slot42: original exit
		return b:build()
	end

	local function gate_code(at, cont)
		local b = asm.build(at)
		b:push("eax") -- save gate operand
		b:call(gnp)
		b:cmpi_jcc("eax", 2, "jb", "sppop")
		b:pop("ecx") -- operand -> ecx (stack balanced)
		b:call(helper_at) -- ZF = flag==0
		b:jnz(cont) -- MP + slot42: bypass gate
		b:jmp("spcmp") -- MP no slot42: original compare
		b:label("sppop")
		b:pop("ecx")
		b:label("spcmp")
		b:cmp_rr("edi", "ecx")
		b:jne(exitva)
		b:jmp(cont)
		return b:build()
	end

	local function deref_code(at, cont)
		local b = asm.build(at)
		b:test_jz("eax", "zero")
		b:mov("edi", "eax", 0x138)
		b:jmp(cont)
		b:label("zero")
		b:xor("edi", "edi")
		b:jmp(cont)
		return b:build() -- 26 bytes
	end

	-- sites: {site, cont, expect, name, kind}
	local sites = {
		{ va(0x2d99eb), va(0x2d99f1), "\x0F\x84\x6B\x01\x00\x00", "null1", "null" },
		{ va(0x2d9a03), va(0x2d9a09), "\x0F\x84\x53\x01\x00\x00", "null2", "null" },
		{ va(0x2d9a18), va(0x2d9a1e), "\x0F\x84\x3E\x01\x00\x00", "null3", "null" },
		{ va(0x2d9a48), va(0x2d9a4e), "\x0F\x85\x0E\x01\x00\x00", "gate1", "gate" },
		{ va(0x2d9a78), va(0x2d9a7e), "\x0F\x85\xDE\x00\x00\x00", "gate2", "gate" },
		{ va(0x2d9a2e), va(0x2d9a34), "\x8B\xB8\x38\x01\x00\x00", "deref1", "deref" },
		{ va(0x2d9a67), va(0x2d9a6d), "\x8B\xB8\x38\x01\x00\x00", "deref2", "deref" },
	}
	if not sites_ok(sites, 3, 4, "camgates") then
		return false
	end

	local function build_code(s, at)
		if s[5] == "null" then
			return null_code(at, s[2])
		elseif s[5] == "gate" then
			return gate_code(at, s[2])
		else
			return deref_code(at, s[2])
		end
	end
	-- measure lengths first (all forms fixed-size, at-independent), then
	-- tight-pack; helper goes right after the last site cave
	local total = 0
	for _, s in ipairs(sites) do
		s.len = #build_code(s, 0)
		total = total + s.len
	end
	if total + 16 > 256 then
		warn("wmtk.camgatesfix: caves exceed 256B alloc (%d)", total)
		return false
	end
	helper_at = cave + total
	local off = 0
	for _, s in ipairs(sites) do
		local at = cave + off
		off = off + s.len
		local code = build_code(s, at)
		if #code ~= s.len then
			warn("wmtk.camgatesfix: cave length changed (%s)", s[4])
			return false
		end
		if not wmtk.mem.write_bytes(at, code) then
			warn("wmtk.camgatesfix: cave write failed (%s)", s[4])
			return false
		end
		s.at = at
	end
	do -- helper: movzx eax,byte [flagaddr]; test eax,eax; ret (ZF=flag==0)
		local hb = asm.build(helper_at)
		hb:movzx_abs("eax", flagaddr)
		hb:test("eax", "eax")
		hb:ret()
		if not wmtk.mem.write_bytes(helper_at, hb:build()) then
			warn("wmtk.camgatesfix: cave write failed (helper)")
			return false
		end
	end
	for _, s in ipairs(sites) do
		if not wmtk.mem.write_bytes(s[1], P.jmp(s[1], s.at) .. P.nop(1)) then
			warn("wmtk.camgatesfix: site write failed (%s)", s[4])
			return false
		end
	end
	wmtk.log.debug("wmtk.camgatesfix: patched gates cave=0x%X", cave)

	mark("camgates")
	return true
end

-- ---------------------------------------------------------------------------
-- leveltransition: ChangeLevelVolumeAgent_G::Entering (0x6c5100) WITHMENU
-- branch fetches GetMainPlayer(0) (ebx=0 pushed at 0x6c51bb) and calls
-- Player_G::CallMenuPause on player 0's mid, so when P2 enters a level
-- transition volume the pause/change-level sequence (mid+0x154=5 state,
-- dialog on that player's viewport) runs on P1 instead of the entering
-- player. The entering pawn handle is a1 (&handle in edi, loaded at
-- 0x6c511e; pawn+0x5c&8 was already verified at 0x6c5149).
-- Fix: cave at the GetMainPlayer site resolves the entering pawn and
-- pushes its +0x128 index (guarded <=3, else 0) instead of ebx. The
-- other two site pushes (0xf, &var_124h) stay untouched: GetMainPlayer
-- ret 4 cleans only the slot push, they are CallMenuPause's ret 8 args.
-- SP identity: entering pawn idx is 0 there, same call as before.
--   0x6c51ae  mov ecx,[gd]; lea edx,[esp+0x10]; push edx; push 0xf;
--   push ebx; call GetMainPlayer  ->  JMP cave (back = 0x6c51c1)
-- ---------------------------------------------------------------------------

function M.leveltransition()
	local gd = va(0x52e74c) -- VA 0x92e74c (ScriptManager_G::dat_92e74c)
	local hm = va(0x52e740) -- VA 0x92e740 (HandleManager_Z::dat_92e740)
	local gmp = va(0x2b3740) -- VA 0x6b3740 (ScriptManager_G::GetMainPlayer)
	local getptr = va(0x186a70) -- VA 0x586a70 (HandleManager_Z::GetPtr)
	if gd == 0 or hm == 0 or gmp == 0 or getptr == 0 then
		warn("wmtk.leveltransitionfix: exe base unresolved")
		return false
	end
	local site = va(0x2c51ae) -- VA 0x6c51ae (Entering WITHMENU GetMainPlayer site)
	local back = va(0x2c51c1) -- VA 0x6c51c1 (mov ecx,eax after the call)
	return cave_patch("leveltransition", site, "\x8B\x0D\x4C\xE7\x92\x00\x8D\x54\x24\x10\x52\x6A\x0F\x53\xE8\x7F\xE5\xFE\xFF", 19, 128, function(cave)
		local b = asm.build(cave)
		b:push("eax")
		b:push("ecx")
		b:push("edx")
		b:push("edi") -- saved slots: [esp]=edi,[esp+4]=edx,[esp+8]=ecx,[esp+0xC]=eax
		b:mov_abs("ecx", hm)
		b:push("edi") -- &entering handle (edi = arg_4h, callee-saved across the site path)
		b:call(getptr) -- eax = entering pawn
		b:test_jz("eax", "def0")
		b:test_mem_jz("eax", 0x5C, 8, "def0") -- player-pawn flag, same gate as slot42 store
		b:mov("eax", "eax", 0x128) -- pawn index
		b:cmpi_jcc("eax", 3, "ja", "def0")
		b:jmp("have")
		b:label("def0")
		b:xor("eax", "eax")
		b:label("have")
		b:mov_store("esp", 0xC, "eax") -- idx into saved-eax slot; pops restore eax=idx (eax dead at site, back insn overwrites ecx from GMP result)
		b:pop("edi")
		b:pop("edx")
		b:pop("ecx")
		b:pop("eax") -- eax = entering player index, esp back to site esp
		b:mov_abs("ecx", gd) -- replicate site
		b:lea("edx", "esp", 0x10)
		b:push("edx") -- CallMenuPause arg2 (&var_124h)
		b:push_imm(0xF) -- CallMenuPause arg1
		b:push("eax") -- GetMainPlayer slot (was push ebx; ebx is xor-zeroed at Entering entry)
		b:call(gmp) -- ret 4: cleans only the slot push
		b:jmp(back)
		return b:build()
	end)
end

-- ---------------------------------------------------------------------------
-- rtctransition: VolumeRTC_G volumes preload an RTC on player enter
-- (slot36 0x6cb2a0, gated vol+0x70) and start a 1s move timer on player
-- exit (slot38 0x6cb3a0 -> VolumeRTCMove_G::Update -> sub_6cb400 starts
-- the pushed RTCs). The RTC then binds the protagonist hard to player 0
-- (GetFirstCreature P0/P1-name tail calls, PauseProtagonist slotArr[0],
-- RtcScripted Update and friends all fetch GetMainPlayer(0)), so a P2
-- trigger plays the whole transition animation/movement on P1.
-- Fix: store caves at slot36/slot38 entry, at EvenementVolAgent Inside
-- entry (slot37, pawn just entered), and at the sub_6c6380 fire choke
-- point capture the triggering pawn index (pawn+0x5c&8, +0x128 guarded
-- <=3) to actidx/actvalid/armed. Captures latch at RtcScriptAgent::Start
-- entry (locked=1, armed consumed; last capture before Start wins —
-- poll fires per inside pawn in array order, so P1-then-P2 in one poll
-- attributes the RTC to P2, and mid-RTC recaptures are blocked).
-- EndRTC entry clears valid/locked/armed. Bind caves at every
-- GetMainPlayer(0) site in the RTC agent path push actidx while
-- actvalid is set (else the original immediate, incl. P1-name tail
-- def=1).
-- PauseProtagonist (0x69718a) indexes world slotArr by the same byte.
-- Camera cell sites (driver sub_696730, Start save, EndRTC restore x2)
-- index the cameras[] cell by actidx while valid (camcell caves).
-- Lifetime: clearend entry sets ending=1 (captures blocked) but keeps
-- valid through the EndRTC body (EndSetup unpause, camera restore,
-- EndOfDeathRtc bind all stay on the activator); the endclear cave at
-- the EndRTC epilogue (single ret site) clears valid/locked/ending.
-- GOTO handler cave rewrites record+4 to the activator mid handle at
-- dispatch (goto list append + case15 compare then see the activator).
-- ---------------------------------------------------------------------------

function M.rtctransition()
	if already("rtctransition") then
		return true
	end

	local gd = va(0x52e74c) -- VA 0x92e74c (ScriptManager_G::dat_92e74c)
	local hm = va(0x52e740) -- VA 0x92e740 (HandleManager_Z::dat_92e740)
	local gmp = va(0x2b3740) -- VA 0x6b3740 (ScriptManager_G::GetMainPlayer)
	local getptr = va(0x186a70) -- VA 0x586a70 (HandleManager_Z::GetPtr)
	if gd == 0 or hm == 0 or gmp == 0 or getptr == 0 then
		warn("wmtk.rtctransitionfix: exe base unresolved")
		return false
	end

	local state = P.code_cave(256) -- actidx=state+0, actvalid=state+1 (zero-init page; re-zeroed below)
	if state == 0 then
		warn("wmtk.rtctransitionfix: no code cave found")
		return false
	end
	local actidx = state
	local actvalid = state + 1
	local actlocked = state + 3 -- temp diagnostic (zzrtcprobe reads it too)
	local actarmed = state + 4
	local probe2 = P.code_cave(1024) -- temp diagnostic dump: +0 agent, +4 reccount, +8 opcodes, +256 subobjects (16B each)
	if probe2 == 0 then
		warn("wmtk.rtctransitionfix: no probe cave found")
		return false
	end

	-- sites: {site, back, expect, overwrite_len, name, kind, defimm}
	local sites = {
		{ va(0x2cb2a0), va(0x2cb2b4), "\x81\xEC\x84\x00\x00\x00\xA1\x40\x6D\x8C\x00\x33\xC4\x89\x84\x24\x80\x00\x00\x00", 20, "vol36", "store36" },
		{ va(0x2cb3a0), va(0x2cb3a9), "\x56\x8B\xF1\x8B\x0D\x40\xE7\x92\x00", 9, "vol38", "store38" },
		{ va(0x2c6380), va(0x2c6386), "\x56\x57\x8B\x7C\x24\x0C", 6, "ev6380", "store6380" }, -- EvenementVol fire choke point sub_6c6380(vol,&entering): PLAYRTC volumes (PLAN_T1R) trigger here, not via VolumeRTC slots
		{ va(0x296c7d), va(0x296c8a), "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00\xE8\xB6\xCA\x01\x00", 13, "gfc_ref1", "classic" },
		{ va(0x296e84), va(0x296e91), "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00\xE8\xAF\xC8\x01\x00", 13, "gfc_ref2", "classic" },
		{ va(0x296ae0), va(0x296aee), "\xC7\x44\x24\x04\x00\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x4D\xCC\x01\x00", 19, "gfc_p0", "tail", 0 },
		{ va(0x296b0a), va(0x296b18), "\xC7\x44\x24\x04\x01\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x23\xCC\x01\x00", 19, "gfc_p1", "tail", 1 },
		{ va(0x296f21), va(0x296f2f), "\xC7\x44\x24\x04\x00\x00\x00\x00\x8B\x0D\x4C\xE7\x92\x00\xE9\x0C\xC8\x01\x00", 19, "gfc_def", "tail", 0 },
		{ va(0x294c9d), va(0x294ca7), "\x56\x8B\xE8\x33\xDB\xE8\x99\xEA\x01\x00", 10, "gflod", "gflod" },
		{ va(0x299878), va(0x299885), "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00\xE8\xBB\x9E\x01\x00", 13, "endrtc", "classicclear" },
		{ va(0x2999e4), va(0x2999f0), "\x8B\x0D\x4C\xE7\x92\x00\x53\xE8\x50\x9D\x01\x00", 12, "gtm153", "classic" },
		{ va(0x299a20), va(0x299a2c), "\x8B\x0D\x4C\xE7\x92\x00\x53\xE8\x14\x9D\x01\x00", 12, "gtm154", "classic" },
		{ va(0x299b85), va(0x299b91), "\x8B\x0D\x4C\xE7\x92\x00\x53\xE8\xAF\x9B\x01\x00", 12, "gtm162", "classic" },
		{ va(0x295ac7), va(0x295ad6), "\x8B\x0D\x4C\xE7\x92\x00\x6A\x00\x8B\xF8\xE8\x6A\xDC\x01\x00", 15, "hmc15", "hmc" },
		{ va(0x29b5d7), va(0x29b5e7), "\x8B\x0D\x4C\xE7\x92\x00\x33\xED\x55\x8B\xF0\xE8\x59\x81\x01\x00", 16, "endsetup1", "endsetup1" },
		{ va(0x29b63d), va(0x29b649), "\x8B\x0D\x4C\xE7\x92\x00\x55\xE8\xF7\x80\x01\x00", 12, "endsetup2", "classic" },
		{ va(0x29b69b), va(0x29b6a7), "\x8B\x0D\x4C\xE7\x92\x00\x55\xE8\x99\x80\x01\x00", 12, "endsetup3", "classic" },
		{ va(0x29c973), va(0x29c981), "\x8B\x0D\x4C\xE7\x92\x00\x33\xED\x55\xE8\xBF\x6D\x01\x00", 14, "v9a", "v9a" },
		{ va(0x29c992), va(0x29c9a4), "\x8B\x0D\x4C\xE7\x92\x00\x8B\xF8\x55\x89\x7C\x24\x1C\xE8\x9C\x6D\x01\x00", 18, "v9b", "v9b" },
		{ va(0x29d493), va(0x29d4a2), "\x8B\x0D\x4C\xE7\x92\x00\x53\x57\x6A\x00\xE8\x9E\x62\x01\x00", 15, "upd1", "upd1" },
		{ va(0x29ec72), va(0x29ec86), "\x8B\x0D\x4C\xE7\x92\x00\x68\xFF\x00\x00\x00\x6A\x01\x6A\x00\xE8\xBA\x4A\x01\x00", 20, "upd2", "upd2" },
		{ va(0x29718a), va(0x297190), "\x8B\x80\x28\x01\x00\x00", 6, "pauseprot", "pp" },
		{ va(0x2c6ad0), va(0x2c6ae4), "\x81\xEC\x20\x01\x00\x00\xA1\x40\x6D\x8C\x00\x33\xC4\x89\x84\x24\x1C\x01\x00\x00", 20, "evinside", "storeinside" },
		{ va(0x298fb0), va(0x298fba), "\x8B\x44\x24\x04\x85\xC0\x56\x57\x8B\xF1", 10, "rtcstart", "lockstart" },
		{ va(0x299170), va(0x29917c), "\x83\xEC\x08\xA1\x3C\xE7\x92\x00\x53\x55\x56\x57", 12, "rtcend", "clearend" },
		{ va(0x296aa0), va(0x296aaa), "\x83\xEC\x18\x53\x55\x56\x8B\x74\x24\x28", 10, "gfc_entry", "countergfc" },
		{ va(0x1eb330), va(0x1eb33a), "\x51\x53\x8B\xD9\x8B\x0D\x40\xE7\x92\x00", 10, "dotele", "countertele" },
		{ va(0x29be71), va(0x29be7d), "\x8B\x0D\x40\xE7\x92\x00\x57\xE8\xF3\xAB\xEE\xFF", 12, "trackmove1", "tracksub" },
		{ va(0x29be97), va(0x29bea3), "\x8B\x0D\x40\xE7\x92\x00\x57\xE8\xCD\xAB\xEE\xFF", 12, "trackmove2", "tracksub" },
		{ va(0x29bb00), va(0x29bb09), "\x81\xEC\xB8\x00\x00\x00\x56\x8B\xF1", 9, "bbentry", "counterbb" },
		{ va(0x29be66), va(0x29be6d), "\x8B\xCE\xE8\xB3\xF9\xFF\xFF", 7, "br30", "counterbr30" },
		{ va(0x29be31), va(0x29be3b), "\x8B\x0D\x40\xE7\x92\x00\x8D\x44\x24\x34", 9, "br2c", "counterbr2c" },
		{ va(0x29baf0), va(0x29baf8), "\x56\x8B\xF1\xE8\x88\xFD\xFF\xFF", 8, "baf0", "counterbaf0" },
		{ va(0x29b880), va(0x29b889), "\x81\xEC\x94\x00\x00\x00\x56\x8B\xF1", 9, "b880", "counterb880" },
		{ va(0x1edd20), va(0x1edd2a), "\x83\xEC\x10\x8B\x44\x24\x18\x56\x8B\xF1", 10, "smpr", "countersmpr" },
		{ va(0x29d460), va(0x29d46f), "\xD9\x44\x24\x04\x83\xEC\x08\x55\x56\x51\xD9\x1C\x24\x8B\xF1", 14, "updrewrite", "rewriteupd" },
		{ va(0x29581b), va(0x295823), "\x8B\x55\x04\x3B\x50\x54\x75\x50", 8, "gotocheck", "gotocheck" },
		{ va(0x29e1b0), va(0x29e1ba), "\x80\x7C\x24\x04\x00\x56\x8B\xF2\x75\x4E", 10, "gotostart", "gotohandler2" },
		{ va(0x1ede80), va(0x1ede88), "\x56\x8B\xF1\xE8\x28\xF4\xFF\xFF", 8, "noninter", "counternoninter" },
		{ va(0x29d514), va(0x29d51a), "\x83\x3C\x11\x03\x75\x1E", 6, "send77", "countersend" },
		{ va(0x2957a2), va(0x2957ab), "\x6A\x77\x8B\xCE\xE8\xE5\x38\xD9\xFF", 9, "gotohandler", "counterhandler" },
		{ va(0x294a50), va(0x294a56), "\x53\x56\x8B\xF1\x32\xDB", 6, "interp", "interp" },
		{ va(0x29674a), va(0x296758), "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x18\x03\xEF\xFF", 14, "camdrv", "camcell" }, -- sub_696730 camera transition driver cell resolve
		{ va(0x29907f), va(0x299091), "\x8B\x80\x18\x01\x00\x00\x8B\x0D\x40\xE7\x92\x00\x50\xE8\xDF\xD9\xEE\xFF", 18, "startcam", "camcell" }, -- Start camera save cell resolve
		{ va(0x2993e1), va(0x2993ef), "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x81\xD6\xEE\xFF", 14, "endcam1", "camcell" }, -- EndRTC camera restore cell resolve
		{ va(0x299653), va(0x299661), "\x05\x14\x01\x00\x00\x8B\x40\x04\x50\xE8\x0F\xD4\xEE\xFF", 14, "endcam2", "camcell" }, -- EndRTC second cell resolve
		{ va(0x2998bc), 0, "\x5F\x5E\x5D\x5B\x83\xC4\x08\xC2\x08\x00", 10, "endclear", "endclear" }, -- EndRTC epilogue: clear attribution at the single ret site
		{ va(0x2970a0), va(0x2970aa), "\x83\xEC\x08\x55\x56\x57\x89\x4C\x24\x10", 10, "ppentry", "counterpp" }, -- temp diagnostic: PauseProtagonist entry (agent + pause arg)
		{ va(0x1ef020), va(0x1ef028), "\x56\x8B\xF1\xE8\x88\xE2\xFF\xFF", 8, "interact", "counterinter" }, -- temp diagnostic: StartMissionInteractiveState entry
		{ va(0x29dd60), va(0x29dd6a), "\x55\x57\x8B\xF9\x8B\x0D\x40\xE7\x92\x00", 10, "handler0f", "handler0f" }, -- opcode 0xf GOTO-to-node handler: record+4 creature rewrite (PLAN_T1R leg2)
	}
	if not sites_ok(sites, 3, 5, "rtctransition") then
		return false
	end

	-- push the GetMainPlayer slot: actidx when actvalid (guarded <=3), else defimm
	local function emit_idx_push(b, defimm)
		b:movzx_abs("eax", actvalid)
		b:test_jz("eax", "def")
		b:movzx_abs("eax", actidx)
		b:cmpi_jcc("eax", 3, "ja", "def")
		b:push("eax")
		b:jmp("callg")
		b:label("def")
		b:push_imm(defimm or 0)
		b:label("callg")
	end

	local function store_code(at, back, kind)
		local b = asm.build(at)
		b:push("eax")
		b:push("ecx")
		b:push("edx")
		if kind == "store36" then
			b:cmp_mem8("ecx", 0x70, 0) -- byte flag (dword cmp would read +0x71..73 too)
			b:jne("skipstore") -- already fired: first entrant keeps the trigger
		end
		b:movzx_abs("eax", actlocked) -- RTC already started: attribution froze at Start
		b:test_jz("eax", "lkfree")
		b:jmp("skipstore")
		b:label("lkfree")
		b:movzx_abs("eax", state + 76) -- EndRTC body running (ending): keep body attribution stable
		b:test_jz("eax", "dostore")
		b:jmp("skipstore")
		b:label("dostore")
		b:mov("eax", "esp", 0x10) -- &entering handle (entry [esp+4], +3 pushes)
		b:mov_abs("ecx", hm)
		b:push("eax")
		b:call(getptr) -- eax = entering pawn
		b:test_jz("eax", "skipstore")
		b:test_mem_jz("eax", 0x5C, 8, "skipstore")
		b:mov("eax", "eax", 0x128)
		b:cmpi_jcc("eax", 3, "ja", "skipstore")
		b:mov_abs_al(actidx)
		b:mov_store_abs_imm8(actvalid, 1)
		b:mov_store_abs_imm8(actarmed, 1)
		b:mov_store_abs_imm8(state + 5, ({ store36 = 1, store38 = 2, store6380 = 3, storeinside = 4 })[kind] or 0) -- temp diagnostic: last capture site id
		b:movzx_abs("eax", state + 2) -- capture counter (zzrtcprobe; remove after diagnosis)
		b:inc("eax")
		b:mov_abs_al(state + 2)
		b:label("skipstore")
		b:pop("edx")
		b:pop("ecx")
		b:pop("eax")
		if kind == "store36" then
			b:sub("esp", 0x84) -- replicate overwritten prologue incl. stack cookie
			b:mov_abs("eax", va(0x4c6d40)) -- VA 0x8c6d40 cookie global (mov eax,[addr] form)
			b:xor("eax", "esp")
			b:mov_store("esp", 0x80, "eax")
		elseif kind == "store6380" then
			b:push("esi") -- replicate overwritten push esi / push edi / mov edi,[esp+0xc]
			b:push("edi")
			b:mov("edi", "esp", 0xC)
		elseif kind == "storeinside" then
			b:sub("esp", 0x120) -- replicate overwritten prologue incl. stack cookie
			b:mov_abs("eax", va(0x4c6d40))
			b:xor("eax", "esp")
			b:mov_store("esp", 0x11C, "eax")
		else
			b:push("esi") -- replicate overwritten push esi / mov esi,ecx / mov ecx,[hm]
			b:mov("esi", "ecx")
			b:mov_abs("ecx", hm)
		end
		b:jmp(back)
		return b:build()
	end

	local function build_code(s, at)
		local b = asm.build(at)
		local kind = s[6]
		local defimm = s[7] or 0
		if kind == "store36" or kind == "store38" or kind == "store6380" or kind == "storeinside" then
			return store_code(at, s[2], kind)
		elseif kind == "lockstart" then
			-- RtcScriptAgent::Start entry: freeze attribution (logic first, flags end with replicated test)
			b:mov_store_abs_imm8(actlocked, 1)
			b:mov_store_abs_imm8(state + 76, 0) -- ending flag reset (clearend cave)
			b:mov_store_abs_imm8(state + 7, 0) -- rewritten flag reset (updrewrite cave)
			b:mov_store_abs_imm8(state + 75, 0) -- recdone flag reset (interp cave)
			b:movzx_abs("eax", actarmed)
			b:test_jz("eax", "locknostale")
			b:mov_store_abs_imm8(actarmed, 0) -- consumed: captured idx stands for this RTC
			b:jmp("lockdone")
			b:label("locknostale")
			b:mov_store_abs_imm8(actvalid, 0) -- no capture since last end: drop stale idx
			b:label("lockdone")
			b:mov("eax", "esp", 4) -- replicate overwritten mov eax,[esp+4] / test / push esi / push edi / mov esi,ecx
			b:test("eax", "eax")
			b:push("esi")
			b:push("edi")
			b:mov("esi", "ecx")
			b:jmp(s[2])
			return b:build()
		elseif kind == "clearend" then
			-- RtcScriptAgent::EndRTC entry: block new captures (ending=1) but keep
			-- valid through the body so EndSetup unpause / camera restore /
			-- EndOfDeathRtc stay on the activator; endclear cave clears at ret
			b:mov_store_abs_imm8(actlocked, 0)
			b:mov_store_abs_imm8(state + 76, 1)
			b:mov_store_abs_imm8(actarmed, 0)
			b:mov_store_abs_imm8(state + 7, 0)
			b:mov_store_abs_imm8(state + 75, 0)
			b:sub("esp", 8) -- replicate overwritten prologue (mov eax,[0x92e73c] is renderer; back insn does add eax,0x20)
			b:mov_abs("eax", va(0x52e73c))
			b:push("ebx")
			b:push("ebp")
			b:push("esi")
			b:push("edi")
			b:jmp(s[2])
			return b:build()
		elseif kind == "countergfc" then
			b:push("eax") -- temp diagnostic: GetFirstCreature entry counter
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			b:sub("esp", 0x18) -- replicate overwritten prologue
			b:push("ebx")
			b:push("ebp")
			b:push("esi")
			b:mov("esi", "esp", 0x28)
			b:jmp(s[2])
			return b:build()
		elseif kind == "countertele" then
			b:push("eax") -- temp diagnostic: DoTeleportTo entity + counter (zzrtcprobe reads state+8/+12)
			b:mov_store_abs(state + 8, "ecx")
			b:movzx_abs("eax", state + 12)
			b:inc("eax")
			b:mov_abs_al(state + 12)
			b:pop("eax")
			b:push("ecx") -- replicate overwritten push ecx / push ebx / mov ebx,ecx / mov ecx,[hm]
			b:push("ebx")
			b:mov("ebx", "ecx")
			b:mov_abs("ecx", hm)
			b:jmp(s[2])
			return b:build()
		elseif kind == "tail" then
			b:push("eax") -- temp diagnostic: per-site hit counter (zzrtcprobe)
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			b:mov_abs("ecx", gd)
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "def")
			b:movzx_abs("eax", actidx)
			b:cmpi_jcc("eax", 3, "ja", "def")
			b:jmp("store")
			b:label("def")
			b:mov_imm("eax", defimm)
			b:label("store")
			b:mov_store("esp", 4, "eax") -- tail-call arg slot ([esp]=retaddr, [esp+4]=arg)
			b:jmp(gmp)
			return b:build()
		elseif kind == "pp" then
			b:mov("eax", "eax", 0x128) -- world slotArr ptr (replicate)
			b:push("eax") -- temp diagnostic: per-site hit counter (zzrtcprobe)
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			b:movzx_abs("ecx", actvalid)
			b:test_jz("ecx", "back")
			b:movzx_abs("ecx", actidx)
			b:cmpi_jcc("ecx", 3, "ja", "back")
			b:lea_scaled("eax", "eax", "ecx", 4) -- &slotArr[actidx]
			b:label("back")
			b:jmp(s[2])
			return b:build()
		elseif kind == "counterbb" or kind == "counterbr30" or kind == "counterbr2c" or kind == "counterbaf0" or kind == "counterb880" or kind == "countersmpr" then
			-- temp diagnostic counters (zzrtcprobe; remove after diagnosis)
			b:push("eax")
			if kind == "countersmpr" then
				b:mov_store_abs(state + 52, "ecx") -- last SetMyPosAndRot agent
			end
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			if kind == "counterbb" then
				b:sub("esp", 0xB8)
				b:push("esi")
				b:mov("esi", "ecx")
			elseif kind == "counterbr30" then
				b:mov("ecx", "esi")
				b:call(va(0x29b820))
			elseif kind == "counterbr2c" then
				b:mov_abs("ecx", hm)
				b:lea("eax", "esp", 0x34)
			elseif kind == "counterbaf0" then
				b:push("esi")
				b:mov("esi", "ecx")
				b:call(va(0x29b880))
			elseif kind == "counterb880" then
				b:sub("esp", 0x94)
				b:push("esi")
				b:mov("esi", "ecx")
			else -- countersmpr
				b:sub("esp", 0x10)
				b:mov("eax", "esp", 0x18)
				b:push("esi")
				b:mov("esi", "ecx")
			end
			b:jmp(s[2])
			return b:build()
		elseif kind == "gotocheck" then
			-- CheckEndOfGoto compare (record+4 vs resolved+0x54): pass/fail counters
			-- at state+96/+97; operands dumped to state+88 (record handle) / +92 ([eax+0x54])
			b:mov("edx", "ebp", 4)
			b:mov_store_abs(state + 88, "edx")
			b:mov("ecx", "eax", 0x54)
			b:mov_store_abs(state + 92, "ecx")
			b:raw("\x3B\x50\x54") -- cmp edx,[eax+0x54]
			b:jz("gpass")
			b:push("eax") -- fail counter (eax dead on both paths: back reloads)
			b:movzx_abs("eax", state + 97)
			b:inc("eax")
			b:mov_abs_al(state + 97)
			b:pop("eax")
			b:jmp(va(0x295873)) -- original jne target
			b:label("gpass")
			b:push("eax")
			b:movzx_abs("eax", state + 96)
			b:inc("eax")
			b:mov_abs_al(state + 96)
			b:pop("eax")
			b:jmp(s[2])
			return b:build()
		elseif kind == "gotohandler2" then
			-- GOTO command handler (0x69e1b0): ecx=record, edx=agent, [esp+4]=skip flag.
			-- When locked to an activator, rewrite record+4 (creature handle) to the
			-- activator mid handle before the handler resolves it: the goto-list
			-- append and the CheckEndOfGoto case15 compare then see the activator.
			-- Saves: push eax/ecx/edx -> [esp]=edx [esp+4]=ecx(record) [esp+8]=eax, flag at [esp+0x10]
			local gethandle = va(0x5a30) -- VA 0x405a30 (BaseObject_Z::GetHandle)
			b:push("eax")
			b:push("ecx")
			b:push("edx")
			b:movzx_abs("eax", state + 80) -- temp diagnostic: GOTO handler hits (flag==0 path counted below via hit-all)
			b:inc("eax")
			b:mov_abs_al(state + 80)
			b:cmp_mem8("esp", 0x10, 0) -- skip flag: handler bails to cleanup when set
			b:jne("gdone")
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "gdone")
			b:movzx_abs("eax", actlocked)
			b:test_jz("eax", "gdone")
			b:mov("eax", "esp", 4) -- record
			b:lea("eax", "eax", 4)
			b:push("eax")
			b:mov_abs("ecx", hm)
			b:call(getptr) -- eax = record creature
			b:test_jz("eax", "gdone")
			b:test_mem_jz("eax", 0x5C, 8, "gdone") -- player creature?
			b:mov("edx", "eax", 0x128) -- stored player idx
			b:movzx_abs("eax", actidx)
			b:cmp_rr("eax", "edx")
			b:jz("gdone") -- already the activator
			b:cmpi_jcc("eax", 3, "ja", "gdone")
			b:push("eax")
			b:mov_abs("ecx", gd)
			b:call(gmp) -- eax = activator mid
			b:test_jz("eax", "gdone")
			b:mov("ecx", "eax")
			b:call(gethandle) -- eax = &handle storage
			b:test_jz("eax", "gdone")
			b:mov("eax", "eax", 0) -- activator mid handle value
			b:mov("ecx", "esp", 4) -- record
			b:mov_store("ecx", 4, "eax")
			b:movzx_abs("eax", state + 81) -- temp diagnostic: record rewrites
			b:inc("eax")
			b:mov_abs_al(state + 81)
			b:label("gdone")
			b:pop("edx")
			b:pop("ecx")
			b:pop("eax")
			b:cmp_mem8("esp", 4, 0) -- replicate cmp byte [esp+4],0 (flags for jne below)
			b:push("esi")
			b:mov("esi", "edx")
			b:jne(va(0x29e208)) -- original jne target (phase!=0 cleanup)
			b:jmp(s[2])
			return b:build()
		elseif kind == "handler0f" then
			-- opcode 0xf handler (0x69dd60): ecx=record, edx=agent. Resolves
			-- record+4 creature, appends its agent handle to the goto list and
			-- issues the walk-to-node PCom command (flag=0) or the snap teleport
			-- (flag=1). Rewrite record+4 to the activator mid when locked, same
			-- as gotohandler2. Saves: [esp]=edx [esp+4]=ecx(record) [esp+8]=eax
			local gethandle = va(0x5a30) -- VA 0x405a30 (BaseObject_Z::GetHandle)
			b:push("eax")
			b:push("ecx")
			b:push("edx")
			b:movzx_abs("eax", state + 113) -- temp diagnostic: handler0f hits
			b:inc("eax")
			b:mov_abs_al(state + 113)
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "hdone")
			b:movzx_abs("eax", actlocked)
			b:test_jz("eax", "hdone")
			b:mov("eax", "esp", 4) -- record
			b:lea("eax", "eax", 4)
			b:push("eax")
			b:mov_abs("ecx", hm)
			b:call(getptr) -- eax = record creature
			b:test_jz("eax", "hdone")
			b:test_mem_jz("eax", 0x5C, 8, "hdone") -- player creature?
			b:mov("edx", "eax", 0x128) -- stored player idx
			b:movzx_abs("eax", actidx)
			b:cmp_rr("eax", "edx")
			b:jz("hdone") -- already the activator
			b:cmpi_jcc("eax", 3, "ja", "hdone")
			b:push("eax")
			b:mov_abs("ecx", gd)
			b:call(gmp) -- eax = activator mid
			b:test_jz("eax", "hdone")
			b:mov("ecx", "eax")
			b:call(gethandle) -- eax = &handle storage
			b:test_jz("eax", "hdone")
			b:mov("eax", "eax", 0) -- activator mid handle value
			b:mov("ecx", "esp", 4) -- record
			b:mov_store("ecx", 4, "eax")
			b:movzx_abs("eax", state + 114) -- temp diagnostic: handler0f rewrites
			b:inc("eax")
			b:mov_abs_al(state + 114)
			b:label("hdone")
			b:pop("edx")
			b:pop("ecx")
			b:pop("eax")
			b:push("ebp") -- replicate overwritten prologue
			b:push("edi")
			b:mov("edi", "ecx")
			b:mov_abs("ecx", hm)
			b:jmp(s[2])
			return b:build()
		elseif kind == "counternoninter" then
			b:push("eax")
			b:mov_store_abs(state + 104, "ecx") -- temp diagnostic: last NonInteractive agent
			b:mov("eax", "esp", 8)
			b:mov_abs_al(state + 108) -- temp diagnostic: args a1..a4 (entry [esp+4..0x10], +4 for the push)
			b:mov("eax", "esp", 0xC)
			b:mov_abs_al(state + 109)
			b:mov("eax", "esp", 0x10)
			b:mov_abs_al(state + 110)
			b:mov("eax", "esp", 0x14)
			b:mov_abs_al(state + 111)
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:movzx_abs("eax", state + 112)
			b:inc("eax")
			b:mov_abs_al(state + 112)
			b:pop("eax")
			b:push("esi") -- replicate overwritten push esi / mov esi,ecx / call UpdateFastPtrs
			b:mov("esi", "ecx")
			b:call(va(0x1ed2b0))
			b:jmp(s[2])
			return b:build()
		elseif kind == "countersend" then
			b:push("eax")
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			b:raw("\x83\x3C\x11\x03") -- cmp dword [ecx+edx],3 (replicate; SIB form has no builder encoder)
			b:raw("\x75\x1C") -- jne +0x1c -> 0x69d538 (original rel8 target)
			b:jmp(s[2])
			return b:build()
		elseif kind == "counterhandler" then
			b:push("eax")
			b:mov_store_abs(state + 84, "esi") -- temp diagnostic: case15-block agent (this)
			b:movzx_abs("eax", state + 82) -- temp diagnostic: case15-block entries
			b:inc("eax")
			b:mov_abs_al(state + 82)
			b:pop("eax")
			b:push_imm(0x77) -- replicate push 0x77 / mov ecx,esi / call FlushMessage
			b:mov("ecx", "esi")
			b:call(va(0x29090)) -- VA 0x429090 ABC_Agent::FlushMessage
			b:mov("eax", "esi", 0x118) -- current record idx
			b:mov("ecx", "eax")
			b:raw("\xC1\xE1\x03") -- shl ecx,3
			b:sub_rr("ecx", "eax") -- idx*7
			b:mov("edx", "esi", 0x84) -- records base
			b:lea_scaled("eax", "edx", "ecx", 4) -- &record
			b:mov("eax", "eax", 0)
			b:mov_store_abs(state + 124, "eax") -- temp diagnostic: last handler record type
			b:jmp(s[2])
			return b:build()
		elseif kind == "interp" then
			-- InterpNextCommand entry: retry record-handle rewrite until first hit
			-- (record +4 handles are zero at Start, filled by setup during Start).
			b:push("ebx") -- replicate overwritten push ebx / push esi / mov esi,ecx / xor bl,bl
			b:push("esi")
			b:mov("esi", "ecx")
			b:xor("ebx", "ebx")
			b:push("eax") -- temp diagnostic: InterpNextCommand entries
			b:movzx_abs("eax", state + 115)
			b:inc("eax")
			b:mov_abs_al(state + 115)
			b:pop("eax")
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "skipall")
			b:movzx_abs("eax", actlocked)
			b:test_jz("eax", "skipall")
			-- temp diagnostic dump: agent records opcodes + scripted subobject
			-- handles (probe2: +0 agent, +4 count, +8 opcodes, +256 subs 16B each:
			-- +0x30,+0x2c,+0x34 handles, +0x38 byte. Frame: push edi/edx/ecx/eax,
			-- sub esp,20 -> scratch [esp]=i [esp+4]=count [esp+8]=rdst
			-- [esp+12]=sdst [esp+16]=scripted; saved regs at esp+20..35)
			b:push("eax") -- temp diagnostic: dump block entries (state+128)
			b:movzx_abs("eax", state + 128)
			b:inc("eax")
			b:mov_abs_al(state + 128)
			b:pop("eax")
			b:mov_store_abs(probe2, "esi")
			b:push("edi")
			b:push("edx")
			b:push("ecx")
			b:push("eax")
			b:sub("esp", 20)
			b:mov("eax", "esi", 0x80)
			b:raw("\xC1\xE8\x0E") -- shr eax,14 (record count)
			b:mov_store_abs(probe2 + 4, "eax")
			b:mov_store("esp", 4, "eax") -- count
			b:xor("eax", "eax")
			b:mov_store("esp", 0, "eax") -- i=0
			b:mov_imm("eax", probe2 + 8)
			b:mov_store("esp", 8, "eax") -- rdst
			b:mov("edi", "esi", 0x84) -- records base
			b:label("rdloop")
			b:mov("eax", "esp", 0)
			b:cmpi_jcc("eax", 240, "jae", "rddone")
			b:mov("eax", "esp", 0)
			b:mov("edx", "esp", 4)
			b:cmp_rr("eax", "edx")
			b:jae("rddone")
			b:mov("eax", "edi", 0) -- opcode dword (low byte valid)
			b:mov("ecx", "esp", 8)
			b:mov_store("ecx", 0, "eax")
			b:mov("eax", "esp", 8)
			b:inc("eax")
			b:mov_store("esp", 8, "eax")
			b:add("edi", 0x1C)
			b:mov("eax", "esp", 0)
			b:inc("eax")
			b:mov_store("esp", 0, "eax")
			b:jmp("rdloop")
			b:label("rddone")
			b:lea("eax", "esi", 0x68)
			b:push("eax")
			b:mov_abs("ecx", hm)
			b:call(getptr) -- eax = scripted object
			b:test_jz("eax", "dskip")
			b:mov_store("esp", 16, "eax") -- scripted
			b:add("eax", 0x118)
			b:mov("edi", "eax") -- &subobject[0]
			b:mov_imm("eax", probe2 + 256)
			b:mov_store("esp", 12, "eax") -- sdst
			b:xor("eax", "eax") -- i=0
			b:mov_store("esp", 0, "eax")
			b:label("sdloop")
			b:mov("eax", "esp", 0)
			b:cmpi_jcc("eax", 16, "jae", "sddone")
			b:mov("ecx", "esp", 12)
			b:mov("eax", "edi", 0x30)
			b:mov_store("ecx", 0, "eax")
			b:mov("eax", "edi", 0x2C)
			b:mov_store("ecx", 4, "eax")
			b:mov("eax", "edi", 0x34)
			b:mov_store("ecx", 8, "eax")
			b:movzx("eax", "edi", 0x38)
			b:mov_store("ecx", 12, "eax")
			b:mov("eax", "esp", 12)
			b:add("eax", 16)
			b:mov_store("esp", 12, "eax")
			b:add("edi", 0x3C)
			b:mov("eax", "esp", 0)
			b:inc("eax")
			b:mov_store("esp", 0, "eax")
			b:jmp("sdloop")
			b:label("sddone")
			b:label("dskip")
			b:add("esp", 20)
			b:pop("eax")
			b:pop("ecx")
			b:pop("edx")
			b:pop("edi")
			b:movzx_abs("eax", state + 75)
			b:test_jnz("eax", "skipall")
			b:push("eax")
			b:push("ecx")
			b:push("edx")
			b:push("edi")
			b:sub("esp", 44)
			b:mov_store("esp", 32, "esi") -- agent
			b:mov_abs("ecx", gd)
			b:push_imm(0)
			b:call(gmp)
			b:mov_store("esp", 0, "eax") -- mid0
			b:mov_abs("ecx", gd)
			b:push_imm(1)
			b:call(gmp)
			b:mov_store("esp", 4, "eax") -- mid1
			b:movzx_abs("eax", actidx)
			b:test_jz("eax", "sel0")
			b:mov("eax", "esp", 4)
			b:mov_store("esp", 16, "eax")
			b:jmp("seldone")
			b:label("sel0")
			b:mov("eax", "esp", 0)
			b:mov_store("esp", 16, "eax")
			b:label("seldone")
			b:mov("ecx", "esp", 16)
			b:test_jz("ecx", "h24z")
			b:call(va(0x5a30)) -- GetHandle
			b:test_jz("eax", "h24z")
			b:mov("eax", "eax", 0)
			b:mov_store("esp", 24, "eax") -- h_mid
			b:jmp("h24d")
			b:label("h24z")
			b:xor("eax", "eax")
			b:mov_store("esp", 24, "eax")
			b:label("h24d")
			b:mov("edi", "esp", 32)
			b:mov("edi", "edi", 0x84) -- records base
			b:mov("eax", "esp", 32)
			b:mov("eax", "eax", 0x80)
			b:raw("\xC1\xE8\x0E") -- shr eax,14
			b:mov_store("esp", 40, "eax") -- count
			b:xor("eax", "eax")
			b:mov_store("esp", 36, "eax") -- i=0
			b:label("rwloop")
			b:mov("eax", "esp", 36)
			b:mov("edx", "esp", 40)
			b:cmp_rr("eax", "edx")
			b:jae("rwdone")
			b:cmp_mem_jcc("edi", 4, 0, "jz", "rwnext")
			b:mov_abs("ecx", hm)
			b:lea("eax", "edi", 4)
			b:push("eax")
			b:call(getptr)
			b:test_jz("eax", "rwnext")
			b:movzx_abs("edx", state + 74) -- temp diagnostic: dump first record creature
			b:cmpi_jcc("edx", 1, "jz", "rwdumpdone")
			b:mov_store_abs(state + 68, "eax")
			b:mov("edx", "eax")
			b:movzx("eax", "edx", 0x5C)
			b:mov_abs_al(state + 72)
			b:mov_abs("edx", state + 68)
			b:mov("eax", "edx", 0x128)
			b:mov_abs_al(state + 73)
			b:mov_abs("eax", state + 68)
			b:mov_store_abs_imm8(state + 74, 1)
			b:label("rwdumpdone")
			b:test_mem("eax", 0x5C, 8)
			b:jz("rwnext")
			b:mov("edx", "eax", 0x128)
			b:movzx_abs("eax", actidx)
			b:cmp_rr("eax", "edx")
			b:jz("rwnext")
			b:mov("eax", "esp", 24) -- h_mid
			b:mov_store("edi", 4, "eax")
			b:mov_store_abs_imm8(state + 75, 1) -- recdone latch
			b:push("eax") -- temp diagnostic: record rewrite hit (state+58)
			b:movzx_abs("eax", state + 58)
			b:inc("eax")
			b:mov_abs_al(state + 58)
			b:pop("eax")
			b:label("rwnext")
			b:add("edi", 0x1C)
			b:mov("eax", "esp", 36)
			b:inc("eax")
			b:mov_store("esp", 36, "eax")
			b:jmp("rwloop")
			b:label("rwdone")
			b:add("esp", 44)
			b:pop("edi")
			b:pop("edx")
			b:pop("ecx")
			b:pop("eax")
			b:label("skipall")
			b:jmp(s[2])
			return b:build()
		elseif kind == "rewriteupd" then
			-- RtcScripted_G::Update entry: once per locked RTC, rewrite stored track
			-- creature handles (16 subobjects at this+0x118 stride 0x3c, +0x30 storage)
			-- from player0 to the activator (mid or pawn type preserved). Scratch
			-- frame after 4 pushes + sub 44: [esp]=mid0 [4]=mid1 [8]=pawn0 [12]=pawn1
			-- [16]=actmid [20]=actpawn [24]=h_mid [28]=h_pawn [32]=base [36]=i [40]=creature
			local gethandle = va(0x5a30) -- VA 0x405a30 (BaseObject_Z::GetHandle)
			b:raw("\xD9\x44\x24\x04") -- fld [esp+4] (replicate, before any push)
			b:sub("esp", 8)
			b:push("ebp")
			b:push("esi")
			b:push("ecx")
			b:raw("\xD9\x1C\x24") -- fstp [esp]
			b:mov("esi", "ecx") -- esi = scripted this (replicate)
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "skipall")
			b:movzx_abs("eax", actlocked)
			b:test_jz("eax", "skipall")
			b:movzx_abs("eax", state + 7)
			b:test_jnz("eax", "skipall")
			b:push("eax")
			b:push("ecx")
			b:push("edx")
			b:push("edi")
			b:sub("esp", 44)
			b:mov_store("esp", 32, "esi") -- base = scripted this
			b:mov_abs("ecx", gd)
			b:push_imm(0)
			b:call(gmp)
			b:mov_store("esp", 0, "eax") -- mid0
			b:mov_abs("ecx", gd)
			b:push_imm(1)
			b:call(gmp)
			b:mov_store("esp", 4, "eax") -- mid1
			for slot = 0, 1 do
				local ms, ps = slot * 4, 8 + slot * 4
				b:mov("eax", "esp", ms)
				b:test_jz("eax", "p" .. slot .. "z")
				b:mov("eax", "eax", 0x84) -- agent ptr
				b:test_jz("eax", "p" .. slot .. "z")
				b:mov("eax", "eax", 0x4A4) -- pawn ptr
				b:mov_store("esp", ps, "eax")
				b:jmp("p" .. slot .. "d")
				b:label("p" .. slot .. "z")
				b:mov_store("esp", ps, "eax") -- eax==0 here on zero paths (mid/agent null); pawn may be partial, zero it below
				b:xor("eax", "eax")
				b:mov_store("esp", ps, "eax")
				b:label("p" .. slot .. "d")
			end
			b:movzx_abs("eax", actidx)
			b:test_jz("eax", "sel0")
			b:mov("eax", "esp", 4)
			b:mov_store("esp", 16, "eax")
			b:mov("eax", "esp", 12)
			b:mov_store("esp", 20, "eax")
			b:jmp("seldone")
			b:label("sel0")
			b:mov("eax", "esp", 0)
			b:mov_store("esp", 16, "eax")
			b:mov("eax", "esp", 8)
			b:mov_store("esp", 20, "eax")
			b:label("seldone")
			for _, hp in ipairs({ { 24, 16 }, { 28, 20 } }) do
				local hs, ps = hp[1], hp[2]
				b:mov("ecx", "esp", ps)
				b:test_jz("ecx", "h" .. hs .. "z")
				b:call(gethandle) -- eax = &handle storage
				b:test_jz("eax", "h" .. hs .. "z")
				b:mov("eax", "eax", 0)
				b:mov_store("esp", hs, "eax")
				b:jmp("h" .. hs .. "d")
				b:label("h" .. hs .. "z")
				b:xor("eax", "eax")
				b:mov_store("esp", hs, "eax")
				b:label("h" .. hs .. "d")
			end
			b:xor("eax", "eax")
			b:mov_store("esp", 36, "eax") -- i = 0
			b:mov("edi", "esp", 32)
			b:add("edi", 0x118) -- &subobject[0]
			b:label("loop")
			b:mov("eax", "esp", 36)
			b:cmpi_jcc("eax", 16, "jae", "loopdone")
			b:cmp_mem_jcc("edi", 0x30, 0, "jz", "next") -- stored handle null?
			b:mov_abs("ecx", hm)
			b:lea("eax", "edi", 0x30)
			b:push("eax")
			b:call(getptr) -- eax = stored creature
			b:test_jz("eax", "next")
			b:mov_store("esp", 40, "eax") -- creature temp
			b:movzx_abs("eax", state + 6) -- temp diagnostic: dump first stored creature once (state+6 done, +8 ptr, +12 flags5c, +13 idx128, +14 matchmid0, +15 matchpawn0)
			b:cmpi_jcc("eax", 1, "jz", "dumpdone")
			b:mov("eax", "esp", 40)
			b:mov_store_abs(state + 8, "eax")
			b:mov("edx", "esp", 40)
			b:movzx("eax", "edx", 0x5C)
			b:mov_abs_al(state + 12)
			b:mov("edx", "esp", 40)
			b:mov("eax", "edx", 0x128)
			b:mov_abs_al(state + 13)
			b:mov("edx", "esp", 0)
			b:mov("eax", "esp", 40)
			b:cmp_rr("eax", "edx")
			b:jnz("nomid")
			b:mov_store_abs_imm8(state + 14, 1)
			b:label("nomid")
			b:mov("edx", "esp", 8)
			b:mov("eax", "esp", 40)
			b:cmp_rr("eax", "edx")
			b:jnz("nopawn")
			b:mov_store_abs_imm8(state + 15, 1)
			b:label("nopawn")
			b:mov_store_abs_imm8(state + 6, 1)
			b:label("dumpdone")
			b:mov("edx", "esp", 40)
			b:test_mem("edx", 0x5C, 8) -- player creature? (stored type is enumeration creature, not mid/pawn ptr)
			b:jz("next")
			b:mov("eax", "esp", 40)
			b:mov("edx", "eax", 0x128) -- stored player idx
			b:movzx_abs("eax", actidx)
			b:cmp_rr("eax", "edx")
			b:jz("next") -- already activator
			b:mov("eax", "esp", 24) -- h_mid (activator mid handle; SP goto/track paths accept mid type)
			b:mov_store("edi", 0x30, "eax")
			b:mov_store_abs_imm8(state + 7, 1) -- rewritten latch: only on actual rewrite (handles may fill mid-RTC)
			b:push("eax") -- temp diagnostic: track rewrite hit (state+59)
			b:movzx_abs("eax", state + 59)
			b:inc("eax")
			b:mov_abs_al(state + 59)
			b:pop("eax")
			b:label("next")
			b:add("edi", 0x3C)
			b:mov("eax", "esp", 36)
			b:inc("eax")
			b:mov_store("esp", 36, "eax")
			b:jmp("loop")
			b:label("loopdone")
			b:add("esp", 44)
			b:pop("edi")
			b:pop("edx")
			b:pop("ecx")
			b:pop("eax")
			b:label("skipall")
			b:jmp(s[2])
			return b:build()
		elseif kind == "tracksub" then
			-- sub_69bb00 track mover: stored creature (subobj+0x30) resolved at RTC load.
			-- When locked to an activator, substitute the activator mid for player
			-- tracks (mid+0x84 == agent ptr, verified by probe dump; pawn+0x84 is
			-- agent by construction of the original code). Non-player tracks untouched.
			b:push("eax")
			b:push("ecx")
			b:push("edx")
			b:push("edi") -- [esp]=edi,[esp+4]=edx,[esp+8]=ecx,[esp+0xC]=eax
			b:mov_abs("ecx", hm)
			b:push("edi")
			b:call(getptr) -- eax = stored creature
			b:mov_store("esp", 0xC, "eax") -- orig creature into saved-eax slot (null stays null)
			b:test_jz("eax", "done")
			b:test_mem_jz("eax", 0x5C, 8, "done") -- player flag
			b:mov("edx", "eax", 0x128) -- stored creature player idx
			b:movzx_abs("eax", actvalid)
			b:test_jz("eax", "done")
			b:movzx_abs("eax", actlocked)
			b:test_jz("eax", "done")
			b:movzx_abs("eax", actidx)
			b:cmp_rr("eax", "edx")
			b:jz("done") -- already the activator
			b:movzx_abs("eax", actidx)
			b:push("eax")
			b:mov_abs("ecx", gd)
			b:call(gmp) -- eax = activator mid
			b:test_jz("eax", "done") -- null: keep orig (saved slot still holds stored creature... eax overwritten by call; restore below)
			b:mov_store("esp", 0xC, "eax") -- substitute mid into saved-eax slot
			b:label("done")
			b:pop("edi")
			b:pop("edx")
			b:pop("ecx")
			b:pop("eax") -- eax = desired creature
			b:push("eax") -- temp diagnostic hit counter (zzrtcprobe)
			b:movzx_abs("eax", s.ctr)
			b:inc("eax")
			b:mov_abs_al(s.ctr)
			b:pop("eax")
			b:mov_abs("ecx", hm) -- replicate site head only: site call already performed above (ret4-balanced); back expects post-call stack
			b:jmp(s[2])
			return b:build()
		elseif kind == "camcell" then
			-- camera cell resolve: entry eax=entity, cell=[entity+0x118] (&cameras[0]).
			-- Push &cameras[actidx] while valid (covers running + EndRTC body; valid
			-- clears at the epilogue cave), else the original cell. Site call replicated.
			-- temp diagnostic counters: per-site byte at state+122/123/77/78, slot>0 at +79
			local camctr = ({ camdrv = 122, startcam = 123, endcam1 = 77, endcam2 = 78 })[s[5]]
			b:push("eax")
			b:movzx_abs("eax", state + camctr)
			b:inc("eax")
			b:mov_abs_al(state + camctr)
			b:pop("eax")
			b:mov("edx", "eax", 0x118) -- cellptr
			b:test_jz("edx", "pushorig")
			b:movzx_abs("ecx", actvalid)
			b:test_jz("ecx", "slot0")
			b:movzx_abs("ecx", actidx)
			b:cmpi_jcc("ecx", 3, "ja", "slot0")
			b:jmp("slotok")
			b:label("slot0")
			b:xor("ecx", "ecx")
			b:label("slotok")
			b:test_jz("ecx", "lea1") -- temp diagnostic: slot>0 path taken
			b:push("eax")
			b:movzx_abs("eax", state + 79)
			b:inc("eax")
			b:mov_abs_al(state + 79)
			b:pop("eax")
			b:label("lea1")
			b:lea_scaled("eax", "edx", "ecx", 4) -- &cameras[slot]
			b:jmp("docall")
			b:label("pushorig")
			b:mov("eax", "edx") -- null cell: original semantics (push 0)
			b:label("docall")
			b:push("eax")
			b:mov_abs("ecx", hm)
			b:call(getptr)
			b:jmp(s[2])
			return b:build()
		elseif kind == "endclear" then
			-- EndRTC epilogue (pop edi/esi/ebp/ebx; add esp,8; ret 8): clear attribution
			-- then replicate the epilogue itself (no jmp back; all EndRTC exits funnel here)
			b:mov_store_abs_imm8(actvalid, 0)
			b:mov_store_abs_imm8(actlocked, 0)
			b:mov_store_abs_imm8(actarmed, 0)
			b:mov_store_abs_imm8(state + 76, 0)
			b:mov_store_abs_imm8(state + 7, 0)
			b:mov_store_abs_imm8(state + 75, 0)
			b:pop("edi")
			b:pop("esi")
			b:pop("ebp")
			b:pop("ebx")
			b:add("esp", 8)
			b:ret(8)
			return b:build()
		elseif kind == "counterpp" then
			-- temp diagnostic: PauseProtagonist entry (ecx=agent, [esp+4]=pause arg)
			b:push("eax")
			b:mov_store_abs(state + 100, "ecx")
			b:mov("eax", "esp", 8)
			b:mov_abs_al(state + 98) -- last pause arg (entry [esp+4], +4 for the push)
			b:movzx_abs("eax", state + 99)
			b:inc("eax")
			b:mov_abs_al(state + 99)
			b:pop("eax")
			b:sub("esp", 8) -- replicate overwritten prologue
			b:push("ebp")
			b:push("esi")
			b:push("edi")
			b:mov_store("esp", 0x10, "ecx")
			b:jmp(s[2])
			return b:build()
		elseif kind == "counterinter" then
			-- temp diagnostic: StartMissionInteractiveState entry (ecx=agent, [esp+4]=arg)
			b:push("eax")
			b:mov_store_abs(state + 116, "ecx")
			b:mov("eax", "esp", 8)
			b:mov_abs_al(state + 120) -- last arg (entry [esp+4], +4 for the push)
			b:movzx_abs("eax", state + 121)
			b:inc("eax")
			b:mov_abs_al(state + 121)
			b:pop("eax")
			b:push("esi") -- replicate overwritten push esi / mov esi,ecx / call UpdateFastPtrs
			b:mov("esi", "ecx")
			b:call(va(0x1ed2b0))
			b:jmp(s[2])
			return b:build()
		end
		-- push-form binds: replicate site prefix (eax consumers first), then idx push + call
		b:mov_abs("ecx", gd)
		if kind == "gflod" then
			b:mov("ebp", "eax")
			b:xor("ebx", "ebx")
		elseif kind == "hmc" then
			b:mov("edi", "eax")
		elseif kind == "endsetup1" then
			b:xor("ebp", "ebp")
			b:mov("esi", "eax")
		elseif kind == "v9a" then
			b:xor("ebp", "ebp")
		elseif kind == "v9b" then
			b:mov("edi", "eax")
			b:mov_store("esp", 0x18, "edi") -- orig stores at [esp+0x1c] after its push ebp (site esp-4); same absolute slot here
		elseif kind == "upd1" then
			b:push("ebx")
			b:push("edi")
		elseif kind == "upd2" then
			b:push_imm(255)
			b:push_imm(1)
		end
		emit_idx_push(b, defimm)
		b:call(gmp)
		b:push("eax") -- temp diagnostic: per-site hit counter (zzrtcprobe)
		b:movzx_abs("eax", s.ctr)
		b:inc("eax")
		b:mov_abs_al(s.ctr)
		b:pop("eax")
		if kind == "classicclear" then
			b:mov_store_abs_imm8(actvalid, 0) -- RTC ending: next RTC starts clean
		end
		b:jmp(s[2])
		return b:build()
	end

	if not wmtk.mem.write_bytes(state, string.rep("\x00", 256)) then
		warn("wmtk.rtctransitionfix: state init failed")
		return false
	end
	wmtk.mem.write_bytes(probe2, string.rep("\x00", 1024)) -- temp diagnostic dump block (zero-init page anyway)
	for i, s in ipairs(sites) do
		s.ctr = state + 16 + (i - 1) -- temp diagnostic hit counters (zzrtcprobe)
		local cavesz = (s[6] == "rewriteupd" or s[6] == "lockstart" or s[6] == "interp") and 768 or ((string.sub(s[6], 1, 5) == "store" or s[6] == "tracksub" or s[6] == "gotohandler2" or s[6] == "handler0f") and 256 or 192)
		if not cave_patch("rtctransition_" .. s[5], s[1], s[3], s[4], cavesz, function(cave)
			return build_code(s, cave)
		end) then
			warn("wmtk.rtctransitionfix: cave failed (%s)", s[5])
			return false
		end
	end
	wmtk.log.debug("wmtk.rtctransitionfix: patched state=0x%X", state)
	wmtk.patches.rtc_state = state -- actidx/actvalid bytes, console-readable for capture checks
	wmtk.patches.rtc_probe2 = probe2 -- temp diagnostic dump block (zzrtcprobe)
	mark("rtctransition")
	return true
end

function wmtk.hooks.on_init()
	-- Engine crash patches are defined by mods/patches.lua and applied here
	-- once the engine globals exist. Each patch verifies the site bytes first
	for _, name in ipairs({ "sound", "camera", "gameclip", "mission", "copyblock", "handle130", "fpv", "missiontemplates", "health", "nrjshared", "nrjhud", "allbreak", "p2panels", "camgates", "leveltransition", "rtctransition" }) do
		local fn = M[name]
		if type(fn) == "function" then
			local ok, res = pcall(fn)
			if ok and res then
				log("wmtk: %s crash-fix applied", name)
			else
				warn("wmtk: %sfix failed: %s", name, tostring(res))
			end
		end
	end
end

return M
