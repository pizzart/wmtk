-- patches.lua - in-memory engine crash patches
--
-- Each fix redirects a faulting instruction sequence through a code cave
-- Encoders and cave allocation live in C++ (wmtk.patch.*); this file only
-- describes sites, expected bytes and the replacement logic
--
-- All addresses below are RVAs from the exe image base (preferred 0x400000)
-- they are resolved against wmtk.exe_base() at apply time
--
_META = {}

wmtk.patches = {}
local M = wmtk.patches

local log = wmtk.log.info
local warn = wmtk.log.warn

local P = wmtk.patch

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
	if already("sound") then
		return true
	end

	local site = va(0x799e5) -- VA 0x4799e5
	local back = va(0x799ef) -- VA 0x4799ef
	local notfound = va(0x79a03) -- VA 0x479a03
	if site == 0 then
		warn("wmtk.soundfix: exe base unresolved")
		return false
	end

	-- sanity: expect 8B 4C 24 0C 8B 96 30 01 00 00 at the site
	if not site_matches(site, "\x8B\x4C\x24\x0C\x8B\x96\x30\x01\x00\x00") then
		warn("wmtk.soundfix: bad site")
		return false
	end

	local cave = P.code_cave(24)
	if cave == 0 then
		warn("wmtk.soundfix: no code cave found")
		return false
	end

	-- site patch: JMP cave ; NOP x5  (10 bytes)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(5)) then
		warn("wmtk.soundfix: site write failed")
		return false
	end

	-- cave code (23 bytes)
	--   test esi,esi
	--   jz   notfound
	--   mov  ecx,[esp+0xC]
	--   mov  edx,[esi+0x130]
	--   jmp  back
	local code = P.test("esi", "esi") -- test esi,esi
		.. P.jz(cave + 2, notfound) -- ends at cave+8
		.. P.mov("ecx", "esp", 0xC) -- mov ecx,[esp+0xC]
		.. P.mov("edx", "esi", 0x130) -- mov edx,[esi+0x130]
		.. P.jmp(cave + 18, back) -- ends at cave+23

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.soundfix: cave write failed")
		return false
	end

	mark("sound")
	wmtk.log.debug("wmtk.soundfix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("camera") then
		return true
	end

	local site = va(0xf6c81) -- VA 0x4f6c81
	local back = va(0xf6c8d) -- VA 0x4f6c8d
	local bailout = va(0xf6cbc) -- VA 0x4f6cbc
	if site == 0 then
		warn("wmtk.camerafix: exe base unresolved")
		return false
	end

	-- sanity: expect 8B 40 78 8B 48 30 8B 50 34 8B 40 38 at the site
	if not site_matches(site, "\x8B\x40\x78\x8B\x48\x30\x8B\x50\x34\x8B\x40\x38") then
		warn("wmtk.camerafix: bad site")
		return false
	end

	local cave = P.code_cave(32)
	if cave == 0 then
		warn("wmtk.camerafix: no code cave found")
		return false
	end

	-- site patch: JMP cave ; NOP x7  (12 bytes)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(7)) then
		warn("wmtk.camerafix: site write failed")
		return false
	end

	-- cave code (25 bytes)
	--   test eax,eax
	--   jz   bailout           ; null target -> early return
	--   mov  eax,[eax+0x78]
	--   mov  ecx,[eax+0x30]
	--   mov  edx,[eax+0x34]
	--   mov  eax,[eax+0x38]
	--   jmp  back
	local code = P.test("eax", "eax") -- test eax,eax
		.. P.jz(cave + 2, bailout) -- ends at cave+8
		.. P.mov("eax", "eax", 0x78) -- mov eax,[eax+0x78]
		.. P.mov("ecx", "eax", 0x30) -- mov ecx,[eax+0x30]
		.. P.mov("edx", "eax", 0x34) -- mov edx,[eax+0x34]
		.. P.mov("eax", "eax", 0x38) -- mov eax,[eax+0x38]
		.. P.jmp(cave + 20, back) -- ends at cave+25

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.camerafix: cave write failed")
		return false
	end

	mark("camera")
	wmtk.log.debug("wmtk.camerafix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("gameclip") then
		return true
	end

	local site = va(0xf332d) -- VA 0x4f332d
	local back = va(0xf3333) -- VA 0x4f3333
	local skip = va(0xf3388) -- VA 0x4f3388 (loop condition)
	if site == 0 then
		warn("wmtk.gameclipfix: exe base unresolved")
		return false
	end

	-- sanity: expect 8B 86 30 01 00 00 at the site
	if not site_matches(site, "\x8B\x86\x30\x01\x00\x00") then
		warn("wmtk.gameclipfix: bad site")
		return false
	end

	local cave = P.code_cave(128)
	if cave == 0 then
		warn("wmtk.gameclipfix: no code cave found")
		return false
	end
	local zeros = cave + 64 -- zeroed record-target block

	local nullpath = cave + 19

	-- site patch: JMP cave ; NOP   (6 bytes, covers the whole MOV)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(1)) then
		warn("wmtk.gameclipfix: site write failed")
		return false
	end

	-- cave code (50 bytes)
	--   test esi,esi
	--   jz   nullpath
	--   mov  eax,[esi+0x130]
	--   jmp  back
	-- nullpath
	--   mov  dword [edx-4], zeros  ; record ptr1 -> zero block
	--   mov  dword [edx],   zeros  ; record ptr2 -> zero block
	--   mov  dword [edx+4], 0      ; float field
	--   add  ebx,1 / add edx,0xc   ; loop advance (mirrors 0x4f337f-82)
	--   jmp  skip                  ; loop condition at 0x4f3388
	local code = P.test("esi", "esi") -- test esi,esi
		.. P.jz(cave + 2, nullpath) -- ends at cave+8
		.. P.mov("eax", "esi", 0x130) -- mov eax,[esi+0x130]
		.. P.jmp(cave + 14, back) -- ends at cave+19
		.. P.mov_mem("edx", -4, zeros) -- mov dword [edx-4], zeros
		.. P.mov_mem("edx", 0, zeros) -- mov dword [edx], zeros
		.. P.mov_mem("edx", 4, 0) -- mov dword [edx+4],0
		.. P.add("ebx", 1) -- add ebx,1
		.. P.add("edx", 0xC) -- add edx,0xC
		.. P.jmp(cave + 45, skip) -- ends at cave+50

	if not wmtk.mem.write_bytes(cave, code .. P.nop(64 - #code) .. string.rep("\0", 64)) then
		warn("wmtk.gameclipfix: cave write failed")
		return false
	end

	mark("gameclip")
	wmtk.log.debug("wmtk.gameclipfix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("mission") then
		return true
	end

	local site = va(0x23b8a0) -- Dialog_LaserGauge::SetValue
	local back = va(0x23b8a9) -- VA 0x63b8a9 (test ecx,ecx of this->0xAC)
	if site == 0 then
		warn("wmtk.missionfix: exe base unresolved")
		return false
	end

	-- sanity: expect 56 8B F1 8B 8E AC 00 00 00
	if not site_matches(site, "\x56\x8B\xF1\x8B\x8E\xAC\x00\x00\x00") then
		warn("wmtk.missionfix: bad site")
		return false
	end

	local cave = P.code_cave(32)
	if cave == 0 then
		warn("wmtk.missionfix: no code cave found")
		return false
	end

	local nullpath = cave + 22

	-- site patch: JMP cave ; NOP x4  (9 bytes)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(4)) then
		warn("wmtk.missionfix: site write failed")
		return false
	end

	-- cave code (25 bytes)
	--   test ecx,ecx
	--   jz   nullpath
	--   push esi / mov esi,ecx / mov ecx,[esi+0xAC]
	--   jmp  back
	-- nullpath
	--   ret  8
	local code = P.test("ecx", "ecx") -- test ecx,ecx
		.. P.jz(cave + 2, nullpath) -- ends at cave+8
		.. P.push("esi") -- push esi
		.. P.mov("esi", "ecx") -- mov esi,ecx
		.. P.mov("ecx", "esi", 0xAC) -- mov ecx,[esi+0xAC]
		.. P.jmp(cave + 17, back) -- ends at cave+22
		.. P.ret(8) -- nullpath: ret 8

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.missionfix: cave write failed")
		return false
	end

	mark("mission")
	wmtk.log.debug("wmtk.missionfix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("copyblock") then
		return true
	end

	local site = va(0x304e30) -- VA 0x704e30
	local back = va(0x304e39) -- VA 0x704e39 (mov ecx,0xa)
	if site == 0 then
		warn("wmtk.copyblockfix: exe base unresolved")
		return false
	end

	-- sanity: expect 8B 44 24 04 56 57 8D 71 04 (9 bytes)
	if not site_matches(site, "\x8B\x44\x24\x04\x56\x57\x8D\x71\x04") then
		warn("wmtk.copyblockfix: bad site")
		return false
	end

	local cave = P.code_cave(48)
	if cave == 0 then
		warn("wmtk.copyblockfix: no code cave found")
		return false
	end

	-- site patch: JMP cave ; NOP x4  (9 bytes)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(4)) then
		warn("wmtk.copyblockfix: site write failed")
		return false
	end

	-- cave code (40 bytes)
	--   mov  eax,[esp+4]        ; dst
	--   cmp  ecx,0x10000        ; this
	--   jb   ret                ; null/stale this -> skip
	--   cmp  eax,0x10000        ; dst
	--   jb   ret                ; bad dst -> skip
	--   push esi / push edi / lea esi,[ecx+4]
	--   jmp  back               ; resume at mov ecx,0xa (edi set there)
	-- ret
	--   ret  4
	local code = P.mov("eax", "esp", 4) -- mov eax,[esp+4]
		.. P.cmp("ecx", 0x10000) -- cmp ecx,0x10000
		.. P.jb(cave + 10, cave + 37) -- jb ret
		.. P.cmp("eax", 0x10000) -- cmp eax,0x10000
		.. P.jb(cave + 21, cave + 37) -- jb ret
		.. P.push("esi") -- push esi
		.. P.push("edi") -- push edi
		.. P.lea("esi", "ecx", 4) -- lea esi,[ecx+4]
		.. P.jmp(cave + 32, back) -- ends at cave+37
		.. P.ret(4) -- ret: ret 4

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.copyblockfix: cave write failed")
		return false
	end

	mark("copyblock")
	wmtk.log.debug("wmtk.copyblockfix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("handle130") then
		return true
	end

	local site = va(0x2cbedf) -- VA 0x6cbedf
	local back = va(0x2cbee5) -- VA 0x6cbee5 (test [eax+0xf0],...)
	local notfound = va(0x2cbf02) -- VA 0x6cbf02 (*out=0, ret 4)
	if site == 0 then
		warn("wmtk.handle130fix: exe base unresolved")
		return false
	end

	-- sanity: expect 8B 80 30 01 00 00 (6 bytes)
	if not site_matches(site, "\x8B\x80\x30\x01\x00\x00") then
		warn("wmtk.handle130fix: bad site")
		return false
	end

	local cave = P.code_cave(32)
	if cave == 0 then
		warn("wmtk.handle130fix: no code cave found")
		return false
	end

	-- site patch: JMP cave ; NOP   (6 bytes, covers the whole MOV)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave) .. P.nop(1)) then
		warn("wmtk.handle130fix: site write failed")
		return false
	end

	-- cave code (19 bytes)
	--   test eax,eax
	--   jz   notfound           ; null handle -> engine's own not-found path
	--   mov  eax,[eax+0x130]
	--   jmp  back
	local code = P.test("eax", "eax") -- test eax,eax
		.. P.jz(cave + 2, notfound) -- ends at cave+8
		.. P.mov("eax", "eax", 0x130) -- mov eax,[eax+0x130]
		.. P.jmp(cave + 14, back) -- ends at cave+19

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.handle130fix: cave write failed")
		return false
	end

	mark("handle130")
	wmtk.log.debug("wmtk.handle130fix: patched site=0x%X cave=0x%X", site, cave)
	return true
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
	if already("fpv") then
		return true
	end

	local sites = {
		{ va(0x1fe6a1), "\x75\x2C" }, -- VA 0x5fe6a1 (DYNRUN)
		{ va(0x208820), "\x75\x2B" }, -- VA 0x608820 (DYNWAIT)
	}
	for _, s in ipairs(sites) do
		local site = s[1]
		if site == 0 then
			warn("wmtk.fpvfix: exe base unresolved")
			return false
		end
		if not site_matches(site, s[2]) then
			warn("wmtk.fpvfix: bad site")
			return false
		end
		if not wmtk.mem.write_bytes(site, P.nop(2)) then
			warn("wmtk.fpvfix: site write failed")
			return false
		end
		wmtk.log.debug("wmtk.fpvfix: patched site=0x%X", site)
	end

	mark("fpv")
	return true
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
	if already("missiontemplates") then
		return true
	end

	local site = va(0x2d3eeb) -- VA 0x6d3eeb (sub_6d3ea0 loop1, AL=0 branch)
	if site == 0 then
		warn("wmtk.missiontemplatesfix: exe base unresolved")
		return false
	end
	if not site_matches(site, "\x7E\x0D") then
		warn("wmtk.missiontemplatesfix: bad site")
		return false
	end
	if not wmtk.mem.write_bytes(site, "\xEB\x0D") then
		warn("wmtk.missiontemplatesfix: site write failed")
		return false
	end
	wmtk.log.debug("wmtk.missiontemplatesfix: patched site=0x%X", site)

	mark("missiontemplates")
	return true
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
	if already("health") then
		return true
	end

	local site = va(0x20d2ee) -- VA 0x60d2ee (sub_60d2a0 MP damage gate)
	if site == 0 then
		warn("wmtk.healthfix: exe base unresolved")
		return false
	end
	if not site_matches(site, "\x74\x1A") then
		warn("wmtk.healthfix: bad site")
		return false
	end
	if not wmtk.mem.write_bytes(site, P.nop(2)) then
		warn("wmtk.healthfix: site write failed")
		return false
	end
	wmtk.log.debug("wmtk.healthfix: patched site=0x%X", site)

	mark("health")
	return true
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
	if already("allbreak") then
		return true
	end

	local site = va(0x302160) -- VA 0x702160 (Mission_AllBreak::vfunc_84 stub)
	local back = va(0x302165) -- VA 0x702165 (stub ret 4)
	local getnb = va(0x2b2240) -- VA 0x6b2240 (ScriptManager_G::GetNbPlayer)
	local unbreak = va(0x301f10) -- VA 0x701f10 (un-break all recorded crates)
	if site == 0 or getnb == 0 then
		warn("wmtk.allbreakfix: exe base unresolved")
		return false
	end
	if not site_matches(site, "\xE8\xAB\xFD\xFF\xFF") then
		warn("wmtk.allbreakfix: bad site")
		return false
	end

	local cave = P.code_cave(48)
	if cave == 0 then
		warn("wmtk.allbreakfix: no code cave found")
		return false
	end

	-- site patch: JMP cave (5 bytes, covers the whole CALL)
	if not wmtk.mem.write_bytes(site, P.jmp(site, cave)) then
		warn("wmtk.allbreakfix: site write failed")
		return false
	end

	local docall = cave + 27
	local code = P.push("eax") -- push eax            cave+0
		.. P.push("ecx") -- push ecx                    cave+1
		.. P.push("edx") -- push edx                    cave+2
		.. "\xE8" .. P.u32(getnb - (cave + 3 + 5)) -- call GetNbPlayer, ends cave+8
		.. P.cmp("eax", 2) -- cmp eax,2                  ends cave+13
		.. P.jb(cave + 13, docall) -- jb do_call (nb<2)    ends cave+19
		.. "\x5A\x59\x58" -- pop edx/ecx/eax            ends cave+22
		.. P.jmp(cave + 22, back) -- jmp stub ret 4       ends cave+27
		.. "\x5A\x59\x58" -- do_call: pop edx/ecx/eax   ends cave+30
		.. "\xE8" .. P.u32(unbreak - (cave + 30 + 5)) -- call 0x701f10, ends cave+35
		.. P.jmp(cave + 35, back) -- jmp stub ret 4       ends cave+40

	if not wmtk.mem.write_bytes(cave, code) then
		warn("wmtk.allbreakfix: cave write failed")
		return false
	end
	wmtk.log.debug("wmtk.allbreakfix: patched site=0x%X cave=0x%X", site, cave)

	mark("allbreak")
	return true
end

function wmtk.hooks.on_init()
	-- Engine crash patches are defined by mods/patches.lua and applied here
	-- once the engine globals exist. Each patch verifies the site bytes first
	for _, name in ipairs({ "sound", "camera", "gameclip", "mission", "copyblock", "handle130", "fpv", "missiontemplates", "health", "allbreak" }) do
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
