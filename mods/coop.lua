-- coop.lua - WALL-E local split-screen co-op
--
-- Loaded from mods/ by the toolkit. Everything here runs on the thin wmtk.*
-- primitives exposed by the DLL
--   wmtk.exec(cmd)         run a command (routes to exec_tsc/exec_console)
--   wmtk.exec_tsc(cmd)     gameplay TSC interpreter only (InterpCommand)
--   wmtk.exec_console(cmd) console interpreter only (PushCommand)
--   wmtk.world.get_current()          active level name (MENU in the menu)
--   wmtk.mem.read_*/write_*                   raw memory access
--   wmtk.g.*()                                current global object pointers
--   wmtk.hooks.on_init/on_frame(dt)/on_imgui  lifecycle callbacks
--
-- Engine crash patches live in mods/patches.lua (wmtk.patches)
-- Toggle the overlay with ~ (tilde). The "wmtk Co-op" panel (drawn via
-- wmtk.ui in wmtk.hooks.on_imgui) calls coop.enable(n)/coop.disable()
-- Co-op API lives in the global `coop` table: coop.enable/disable/status/
-- play_level_multi

_META = {
	deps = { "patches" },
}

local log = wmtk.log.info
local warn = wmtk.log.warn
local ui = wmtk.ui

coop = coop or {}

local S = {
	state = "idle", -- idle | spawn | settle | splitting | verify | active
	players = 2,
	char_ids = { 1, 2, 4, 9 },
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
-- logic assumes a single player. Fill these in per level as issues are found
-- Each hook receives (world_name) and runs every frame while state=="active"
-- ---------------------------------------------------------------------------

local level_fixes = {
	-- TU_EARTH = {
	--     on_enter = function(world) ... end
	--     on_mission_end = function(world) ... end,  -- RTC/mission-end assumes P1 only
	-- }
}

local tick_world = nil
local function per_level_tick()
	-- current_world() can trigger a memory scan; don't call it every frame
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
-- Command paths (verified against the binary)
--   SetSPLIT / PlayLevel / LAUNCHMission  -> game-side TSC commands
--     (RegisterUserCommand registrations; wmtk.exec routes these to exec_tsc).
--     SetSPLIT resolves the world itself and emits
--     "SwitchGameToMUlti <world> 2" through the console interpreter internally
--   SwitchGameToMUlti / SwitchGameToMono / AddGamePlayer / ActivateGamePlayer
--   / RemoveGamePlayer                     -> engine ConsoleInterp commands
--     (wmtk.exec routes these to exec_console, Console_Z::PushCommand).
--     They read the ConsoleInterp parser state at tsc_state+0x67c4 (argc) /
--     +0x67c8.. (argv) / +0x6820 (numeric args) - exec_tsc (InterpCommand)
--     alone silently no-ops for them
--   Player ids are 1-based (fn_AddGamePlayer validates id in [1,4] and uses
--   it as the split_mgr viewport index): P1=1, P2=2
--
-- Flow (verified in-game)
--   spawn:      exec_console AddGamePlayer/ActivateGamePlayer for slots
--               2..N - the same commands mission scripts issue through
--               Console_Z::PushCommand (see ScriptManager_G::ChangePerso). Spawns characters into the
--               LIVE level; no reload (PlayLevelMulti reload crashes when
--               the level is already loaded)
--   settle:     grace period for entities/cameras to come up
--   splitting:  exec_console SwitchGameToMUlti <world> N - splits viewports
--               and binds cameras to the spawned players
--   verify -> active
-- ---------------------------------------------------------------------------

local VERIFY_FRAMES = 120 -- ~2s grace before declaring success
local STAGE_DELAY = 30 -- frames between staged commands

-- Read argv[1] of the last ConsoleInterp command (the world-name arg of
-- "SwitchGameToMUlti <world> N" emitted by SetSPLIT). Returns nil unless it
-- looks like a world name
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
		warn("wmtk: world unknown — get into a level first")
		return
	end
	S.players = n
	S.world = w
	-- for i = 1, n do
	-- 	S.char_ids[i] = (type(chars) == "table" and table.) or S.chars[i] or PERSONAS[i]
	-- end
	begin_coop()
end

function coop.disable()
	local w = any_world()
	if w then
		wmtk.exec_console(string.format("SwitchGameToMono %s", w))
	end
	S.state = "idle"
	S.players = 2
	S.world = nil
	log("wmtk: co-op disabled")
end

-- Cold-boot path: restart the current level as a multi session
-- PlayLevelMulti only works from the MENU world - issuing it while a
-- level is live hangs the loader or hits a stale-state crash. So when
-- we're in-level, go BackToMenu first, then fire the command
-- Usage from the Lua console: coop.play_level_multi("TU_EARTH", "P_WALLE", "P_EVE")
function coop.play_level_multi(world, ...)
	if not world then
		world = current_world()
	end
	local chars = { ... }
	if #chars == 0 then
		chars = { "P_WALLE", "P_EVE" }
	end
	local parts = { "PlayLevelMulti", world }
	for _, c in ipairs(chars) do
		parts[#parts + 1] = c
	end
	local cmd = table.concat(parts, " ")

	if world and world ~= "MENU" and world ~= "GLOBAL" then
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

-- Teleport through the game's own teleport request (does not rubber-band)
-- Enables dat_8d07ac ("ActiveTeleport"), queues agent+0xd70 = 1 and the
-- destination at agent+0xd74/d78/d7c; the engine's PlayerMove_G::vfunc_13
-- applies it on the next move update via Creatures_G::DoTeleportTo (hard SetTransform)
--   coop.teleport(x, y, z)                     -> all active players
--   coop.teleport(x, y, z, slot)               -> one player (0-based slot)
--   coop.teleport(x, y, z, slot, true)         -> ... and set the
--                                                  respawn point there
-- set_spawn defaults to false: the pawn's spawn/checkpoint transform
-- (pawn+0xfc/+0x108) is snapshotted by the C++ binding and restored once the
-- engine consumed the request, so respawning stays where it was
-- Returns the number of players queued (-1 on failure)
function coop.teleport(x, y, z, slot, set_spawn)
	local s = slot and tonumber(slot) or nil
	local done = wmtk.teleport(tonumber(x), tonumber(y), tonumber(z), s, set_spawn and true or false)
	return done
end

-- Per-player helper for the coop mod: teleport player at `slot` (0-based)
function coop.teleport_player(slot, x, y, z, set_spawn)
	return coop.teleport(x, y, z, slot, set_spawn)
end

-- Live position of the player at `slot` (0-based, default slot 0)
-- Returns x, y, z or nil when the slot has no live player
--   local x, y, z = coop.get_position(1)   -- second player
function coop.get_position(slot)
	local s = slot and tonumber(slot) or 0
	return wmtk.get_position(s)
end

-- Debug/inspection helpers (tp_status, players, debug_player, scans, dumps
-- hexdump, poke_*) live in mods/dbg.lua as dbg.*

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
		-- Native per-player spawn, same sequence missions use (ScriptManager_G::ChangePerso)
		-- remove any stale slot, add with char, activate. All ConsoleInterp
		for i = 2, S.players do
			wmtk.exec_console(string.format("ReMoveGamePlayer %s %d", S.world, i))
			wmtk.exec_console(string.format("AddGamePlayer %s %d %s", S.world, i, PERSONAS[S.char_ids[i]]))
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
		-- Split viewports now that all player characters exist
		wmtk.exec_console(string.format("SwitchGameToMUlti %s %d", w, S.players))
		log(string.format("wmtk: SwitchGameToMUlti %s %d sent", w, S.players))
		S.state = "verify"
		S.frames = 0
	elseif S.state == "verify" then
		-- TODO: poll split_mgr viewports / level player array to confirm
		-- slots 2..N are live, then S.state = "active"
		-- For now, assume success after a grace period
		if S.frames > VERIFY_FRAMES then
			log(string.format("wmtk: %dP co-op active on %s", S.players, current_world() or "?"))
			S.state = "active"
		end
	elseif S.state == "active" then
		per_level_tick()
	end
end

-- ---------------------------------------------------------------------------
-- ImGui panel - drawn through the wmtk.ui bindings every frame
-- ---------------------------------------------------------------------------

function wmtk.hooks.on_imgui()
	if not wmtk.overlay_open() then
		return
	end

	ui.begin("multiplayer mod")
	local changed, players = ui.slider_int("Players", S.players, 2, 4, nil, ui.slider_flags.always_clamp)
	if changed then
		S.players = players
	end
	if S.state == "idle" then
		if ui.button("Enable") then
			coop.enable(S.players)
		end
	else
		if ui.button("Disable") then
			coop.disable()
		end
	end

	local x_avail, _ = ui.get_content_region_avail()
	for i = 1, S.players do
		local _, s = ui.calc_text_size(tostring(i))
		ui.set_next_item_width(x_avail / S.players - s)
		S.char_ids[i] = ui.combo(string.format("%d", i), S.char_ids[i], PERSONAS)
		ui.same_line()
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
	log("coop.lua loaded - use the mod panel or coop.enable(2)")
end
