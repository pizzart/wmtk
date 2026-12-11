-- coop.lua — WALL-E local split-screen co-op.
--
-- Loaded from mods/ by the toolkit. Everything here runs on the thin wmtk.*
-- primitives exposed by the DLL:
--   wmtk.exec(cmd) / wmtk.exec_console(cmd)   run a TSC command
--   wmtk.world.get_current() / wmtk.set_world(n)  active level name
--   wmtk.mem.read_*/write_*                   raw memory access
--   wmtk.g.*()                                current global object pointers
--   wmtk.hooks.on_init/on_frame(dt)/on_imgui  lifecycle callbacks
--
-- Engine crash patches live in mods/patches.lua (wmtk.patches).
-- Toggle the overlay with ~ (tilde). The "wmtk Co-op" panel (drawn via
-- wmtk.ui in wmtk.hooks.on_imgui) calls coop.enable(n)/coop.disable().
-- Co-op API lives in the global `coop` table: coop.enable/disable/status/
-- play_level_multi.

local log = wmtk.log.info
local warn = wmtk.log.warn

coop = coop or {}

local S = {
	state = "idle", -- idle | spawn | settle | splitting | verify | active
	players = 1,
	chars = { "P_WALLE", "P_EVE", "P_WCLEAN", "P_W_BUTT" },
	frames = 0, -- frame counter for staged commands
	spawned = {},
	world = nil,
}

local PERSONAS = {
	"P_WALLE",
	"P_WCLEAN",
	"P_W_BUTT",
	"P_EVE",
	"P_EVEW",
	"P_WOFI",
	"P_WA_EXT",
	"P_WLIGHT",
	"P_W_BLUE",
}

local current_world = wmtk.world.get_current
local exec = wmtk.exec

-- ---------------------------------------------------------------------------
-- per-level fix table
--
-- Story missions are not IsMultiPlayerMission(), so RTC/cutscene/checkpoint
-- logic assumes a single player. Fill these in per level as issues are found.
-- Each hook receives (world_name) and runs every frame while state=="active".
-- ---------------------------------------------------------------------------

local level_fixes = {
	-- TU_EARTH = {
	--     on_enter = function(world) ... end,
	--     on_mission_end = function(world) ... end,  -- RTC/mission-end assumes P1 only
	-- },
}

local tick_world = nil
local function per_level_tick()
	-- current_world() can trigger a memory scan; don't call it every frame.
	if S.frames % 120 ~= 0 then
		if tick_world == nil then
			return
		end
	else
		tick_world = current_world()
	end
	local w = tick_world
	if not w then
		return
	end
	local fix = level_fixes[w]
	if fix and fix.tick then
		fix.tick(w)
	end
end

-- ---------------------------------------------------------------------------
-- co-op state machine
--
-- Command paths (verified against the binary):
--   SetSPLIT / PlayLevel / LAUNCHMission  -> game-side TSC commands, wmtk.exec
--     (sub_6ac8f0 registrations). SetSPLIT resolves the world itself and
--     emits "SwitchGameToMUlti <world> 2" through exec_tsc internally.
--   SwitchGameToMUlti / SwitchGameToMono / AddGamePlayer / ActivateGamePlayer
--   / RemoveGamePlayer                     -> engine ConsoleInterp commands,
--     wmtk.exec_console (sub_4546b0). They read the ConsoleInterp parser
--     state at tsc_state+0x67c4 (argc) / +0x67c8.. (argv) / +0x6820 (numeric
--     args) — exec_script never fills that, so they MUST go through
--     exec_console or they silently no-op.
--   Player ids are 1-based (fn_AddGamePlayer validates id in [1,4] and uses
--   it as the split_mgr viewport index): P1=1, P2=2.
--
-- Flow (verified in-game):
--   spawn:      exec_console AddGamePlayer/ActivateGamePlayer for slots
--               2..N — the same commands mission scripts issue through
--               sub_4546b0 (see sub_6b4a40). Spawns characters into the
--               LIVE level; no reload (PlayLevelMulti reload crashes when
--               the level is already loaded).
--   settle:     grace period for entities/cameras to come up.
--   splitting:  exec_console SwitchGameToMUlti <world> N — splits viewports
--               and binds cameras to the spawned players.
--   verify -> active
-- ---------------------------------------------------------------------------

local VERIFY_FRAMES = 120 -- ~2s grace before declaring success
local STAGE_DELAY = 30 -- frames between staged commands

-- Read argv[1] of the last ConsoleInterp command (the world-name arg of
-- "SwitchGameToMUlti <world> N" emitted by SetSPLIT). Returns nil unless it
-- looks like a world name.
local function world_from_tokens()
	local ts = wmtk.g.tsc_state()
	if ts == 0 then
		return nil
	end
	if wmtk.mem.read_u32(ts + 0x67c4) < 3 then
		return nil
	end -- need >=3 tokens
	local cmd = wmtk.mem.read_str(wmtk.mem.read_u32(ts + 0x67c8), 32)
	if cmd:upper() ~= "SWITCHGAMETOMULTI" then
		return nil
	end
	local p = wmtk.mem.read_u32(ts + 0x67cc)
	if p == 0 then
		return nil
	end
	local s = wmtk.mem.read_str(p, 48)
	if s:match("^[A-Z][A-Z0-9_]*$") then
		return s
	end
	return nil
end

local function any_world()
	-- tokens are authoritative right after SetSPLIT; the handle path can
	-- return a stale cached world from a previous level
	return world_from_tokens() or current_world()
end

local function begin_coop()
	S.state = "spawn"
	S.frames = 0
	S.spawned = {}
	log(string.format("wmtk: enabling %dP co-op on %s", S.players, S.world))
end

function coop.enable(n, chars)
	n = tonumber(n) or 2
	if n < 2 or n > 4 then
		warn("wmtk: player count must be 2..4")
		return
	end
	-- world must be known BEFORE relaunch (PlayLevelMulti needs the name)
	local w = current_world()
	if not w or w == "MENU" or w == "GLOBAL" then
		warn("wmtk: world unknown — get into a level first " .. "(or wmtk.set_world('NAME'))")
		return
	end
	S.players = n
	S.world = w
	for i = 1, n do
		S.chars[i] = (type(chars) == "table" and chars[i]) or S.chars[i] or PERSONAS[i]
	end
	begin_coop()
end

function coop.disable()
	local w = any_world()
	if w then
		wmtk.exec_console(string.format("SwitchGameToMono %s", w))
	end
	S.state = "idle"
	S.players = 1
	S.world = nil
	log("wmtk: co-op disabled")
end

-- Cold-boot path: restart the current level as a multi session.
-- PlayLevelMulti only works from the MENU world — issuing it while a
-- level is live hangs the loader or hits a stale-state crash. So when
-- we're in-level, go BackToMenu first, then fire the command.
-- Usage from the Lua console: coop.play_level_multi("TU_EARTH", "P_WALLE", "P_EVE")
function coop.play_level_multi(world, ...)
	local chars = { ... }
	if #chars == 0 then
		chars = { "P_WALLE", "P_EVE" }
	end
	local parts = { "PlayLevelMulti", world }
	for _, c in ipairs(chars) do
		parts[#parts + 1] = c
	end
	local cmd = table.concat(parts, " ")

	local w = current_world()
	if w and w ~= "MENU" and w ~= "GLOBAL" then
		log("wmtk: in-level PlayLevelMulti unsupported — returning to menu first")
		exec("BackToMenu")
		wmtk.thread.defer(function()
			wmtk.thread.wait(1)
			exec(cmd)
			wmtk.thread.wait(1)
			exec("SetSPLIT")
		end)
	else
		exec(cmd)
	end
end

function coop.play_test()
	coop.play_level_multi("TU_EARTH")
end

-- Teleport player(s) to a world position (x, y, z).
--   coop.teleport(x, y, z)          -> all active players
--   coop.teleport(x, y, z, slot)    -> one player (1-based; index = slot-1,
--                                    matching the AddGamePlayer id ordering)
-- Returns the number of players teleported (-1 on failure).
function coop.teleport(x, y, z, slot)
	return wmtk.teleport(tonumber(x), tonumber(y), tonumber(z), slot and tonumber(slot) - 1 or nil)
end

-- Teleport through the game's own teleport request (does not rubber-band).
-- Enables dat_8d07ac ("ActiveTeleport"), queues agent+0xd70 = 1 and the
-- destination at agent+0xd74/d78/d7c; the engine's PlayerMove_G::vfunc_13
-- applies it on the next move update via sub_5eb330 (hard SetTransform).
--   coop.teleport_engine(x, y, z)                     -> all active players
--   coop.teleport_engine(x, y, z, slot)               -> one player (1-based)
--   coop.teleport_engine(x, y, z, slot, true)         -> ... and set the
--                                                        respawn point there
-- set_spawn defaults to false: the pawn's spawn/checkpoint transform
-- (pawn+0xfc/+0x108) is snapshotted by the C++ binding and restored once the
-- engine consumed the request, so respawning stays where it was.
-- Returns the number of players queued (-1 on failure).
function coop.teleport_engine(x, y, z, slot, set_spawn)
	local s = slot and tonumber(slot) or nil
	local done = wmtk.teleport_engine(tonumber(x), tonumber(y), tonumber(z),
		s and (s - 1) or nil, set_spawn and true or false)
	return done
end

-- Per-player helper for the coop mod: teleport player number `slot` (1-based).
function coop.teleport_player(slot, x, y, z, set_spawn)
	return coop.teleport_engine(x, y, z, slot, set_spawn)
end

-- Debug/inspection helpers (tp_status, players, debug_player, scans, dumps,
-- hexdump, poke_*) live in mods/debug.lua as dbg.*.

function coop.status()
	local w = current_world() or "?"
	return string.format("wmtk: state=%s players=%d world=%s", S.state, S.players, w)
end

-- ---------------------------------------------------------------------------
-- frame tick
-- ---------------------------------------------------------------------------

function wmtk.hooks.on_frame(_)
	S.frames = S.frames + 1

	if S.state == "spawn" then
		if S.frames < STAGE_DELAY then
			return
		end
		-- Native per-player spawn, same sequence missions use (sub_6b4a40):
		-- remove any stale slot, add with char, activate. All ConsoleInterp.
		for i = 2, S.players do
			wmtk.exec_console(string.format("ReMoveGamePlayer %s %d", S.world, i))
			wmtk.exec_console(string.format("AddGamePlayer %s %d %s", S.world, i, S.chars[i] or PERSONAS[i]))
			wmtk.exec_console(string.format("ActivateGamePlayer %s %d", S.world, i))
		end
		log(string.format("wmtk: spawned players 2..%d on %s", S.players, S.world))
		S.state = "settle"
		S.frames = 0
	elseif S.state == "settle" then
		if S.frames < VERIFY_FRAMES then
			return
		end
		S.state = "splitting"
		S.frames = 0
	elseif S.state == "splitting" then
		if S.frames < STAGE_DELAY then
			return
		end
		local w = current_world() or S.world
		S.world = w
		-- Split viewports now that all player characters exist.
		wmtk.exec_console(string.format("SwitchGameToMUlti %s %d", w, S.players))
		log(string.format("wmtk: SwitchGameToMUlti %s %d sent", w, S.players))
		S.state = "verify"
		S.frames = 0
	elseif S.state == "verify" then
		-- TODO: poll split_mgr viewports / level player array to confirm
		-- slots 2..N are live, then S.state = "active".
		-- For now, assume success after a grace period.
		if S.frames > VERIFY_FRAMES then
			log(string.format("wmtk: %dP co-op active on %s", S.players, current_world() or "?"))
			S.state = "active"
		end
	elseif S.state == "active" then
		per_level_tick()
	end
end

-- ---------------------------------------------------------------------------
-- ImGui panel — drawn through the wmtk.ui bindings every frame.
-- ---------------------------------------------------------------------------

function wmtk.hooks.on_imgui()
	if not wmtk.overlay_open() then
		return
	end
	local ui = wmtk.ui
	ui.begin("multiplayer mod")
	local _, val = ui.slider_int("Players", 2, 2, 4)
	if S.state == "idle" then
		if ui.button("Enable") then
			coop.enable(val)
		end
	else
		if ui.button("Disable") then
			coop.disable()
		end
	end
	ui.text(coop.status())
	ui.text(
		string.format(
			"engine_ready=%d tsc=0x%08X level=0x%08X",
			wmtk.engine_ready() and 1 or 0,
			math.floor(wmtk.g.tsc_state() or 0),
			math.floor(wmtk.g.level() or 0)
		)
	)
	ui.end_()
end

function wmtk.hooks.on_init()
	-- Engine crash patches are defined by mods/patches.lua and applied here,
	-- once the engine globals exist. Each patch verifies the site bytes first.
	local P = wmtk.patches
	if P then
		for _, name in ipairs({ "sound", "camera", "gameclip", "mission", "copyblock", "handle130" }) do
			local fn = P[name]
			if type(fn) == "function" then
				local ok, res = pcall(fn)
				if ok and res then
					log(string.format("wmtk: %s crash-fix applied", name))
				else
					warn(string.format("wmtk: %sfix failed: %s", name, tostring(res)))
				end
			end
		end
	else
		warn("wmtk: patches.lua not loaded; engine crash fixes missing")
	end
	log("coop.lua loaded — press ~ for the console, use the Co-op panel or coop.enable(2)")
end
