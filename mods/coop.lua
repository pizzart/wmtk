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
	char_ids = { 1, 2 },
	player_count_setup = 2,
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

-- PlayLevelMulti does not start loading until dialog menus are
-- closed: close visible menu windows through the engine's normal
-- state transition and wait for the close animation/state to finish
-- (engine queues the load itself while an RTC plays, so no kill/wait
-- is needed - and a KillRTC'd RTC leaves the load crashing in template
-- teardown)
local function prepare_level_load()
	for _ = 1, 40 do
		if wmtk.menu_dialog_count() == 0 then
			break
		end
		wmtk.close_menu_dialogs()
		wmtk.thread.wait(0.05)
	end
	wmtk.thread.wait(0.1)
end

function coop.start()
	local w = current_world()
	local chars = {}
	for i, idx in ipairs(S.char_ids) do
		chars[i] = PERSONAS[idx]
	end

	local parts = { "PlayLevelMulti", w }
	for _, c in ipairs(chars) do
		parts[#parts + 1] = c
	end
	local cmd = table.concat(parts, " ")

	wmtk.thread.defer(function()
		prepare_level_load()
		-- load "chapter" instead of just "level"
		local flag = wmtk.exe_base() + 0x4c05ff -- VA 0x8c05ff - 0x400000
		wmtk.mem.write_u8(flag, 1)

		exec(cmd)
		wmtk.thread.wait(1)
		exec("SetSPLIT")
		local x, y, z = wmtk.get_position(0)
		if x ~= nil then
			for i, _ in ipairs(S.char_ids) do
				coop.teleport(x + 1, y, z, i - 1, true)
			end
		end
		local gd = wmtk.g.game_data()
		local sp = wmtk.mem.read_bytes(gd + 0x4e0, 0x1c)
		for slot = 0, S.player_count_setup - 1 do
			wmtk.mem.write_bytes(gd + 0x4fc + slot * 0x1c, sp)
		end
	end)
end

function coop.stop()
	local w = current_world()
	if w then
		wmtk.thread.defer(function()
			prepare_level_load()
			wmtk.exec_console(string.format("SwitchGameToMono %s", w))
			log("wmtk: co-op disabled")
		end)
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

function coop.teleport_from_to(p_to_tp, p_to_get)
	local x, y, z = wmtk.get_position(p_to_get)
	if x == nil or y == nil or z == nil then
		return
	end

	local done = wmtk.teleport(x, y, z, p_to_tp, false)
	return done
end

-- Debug/inspection helpers (tp_status, players, debug_player, scans, dumps
-- hexdump, poke_*) live in mods/dbg.lua as dbg.*

function coop.status()
	local w = current_world() or "?"
	return string.format("wmtk: players=%d world=%s", S.player_count_setup, w)
end

-- ---------------------------------------------------------------------------
-- ImGui panel - drawn through the wmtk.ui bindings every frame
-- ---------------------------------------------------------------------------

function wmtk.hooks.on_imgui()
	if not wmtk.overlay_open() then
		return
	end

	ui.begin("multiplayer mod")
	local changed, players = ui.slider_int("Players", S.player_count_setup, 2, 4, nil, ui.slider_flags.always_clamp)
	if changed then
		S.player_count_setup = players
		for i = #S.char_ids, 1, -1 do
			if i > S.player_count_setup then
				S.char_ids[i] = nil
			end
		end
	end
	if wmtk.player_count() == 1 then
		if ui.button("Enable") then
			coop.start()
		end
	else
		if ui.button("Disable") then
			coop.stop()
		end
	end

	local x_avail, _ = ui.get_content_region_avail()
	for i = 1, S.player_count_setup do
		local _, s = ui.calc_text_size(tostring(i))
		ui.set_next_item_width(x_avail / S.player_count_setup - s * 2)
		S.char_ids[i] = ui.combo(string.format("%d", i), S.char_ids[i] or 1, PERSONAS)
		ui.same_line()
	end
	ui.new_line()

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
	log("coop.lua loaded - use the mod panel")
end
