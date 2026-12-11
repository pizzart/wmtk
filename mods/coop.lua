-- coop.lua — WALL-E local split-screen co-op.
--
-- Loaded from mods/ by the toolkit. Everything here runs on the thin wmtk.*
-- primitives exposed by the DLL:
--   wmtk.exec(cmd) / wmtk.exec_console(cmd)   run a TSC command
--   wmtk.current_world() / wmtk.set_world(n)  active level name
--   wmtk.mem.read_*/write_*                   raw memory access
--   wmtk.g.*()                                current global object pointers
--   wmtk.on_init() / wmtk.on_frame(dt)        callbacks
--
-- Engine crash patches live in mods/patches.lua (wmtk.patches).
-- Toggle the overlay with ~ (tilde). The "wmtk Co-op" panel buttons call
-- wmtk.enable_coop(n) / wmtk.disable_coop().

local log  = wmtk.log.info
local warn = wmtk.log.warn

local S = {
    state    = "idle",     -- idle | spawn | settle | splitting | verify | active
    players  = 1,
    chars    = { "P_WALLE", "P_EVE", "P_WCLEAN", "P_W_BUTT" },
    frames   = 0,          -- frame counter for staged commands
    spawned  = {},
    world    = nil,
}

local PERSONAS = {
    "P_WALLE", "P_WCLEAN", "P_W_BUTT", "P_EVE",
    "P_EVEW", "P_WOFI", "P_WA_EXT", "P_WLIGHT", "P_W_BLUE",
}

local function current_world() return wmtk.current_world() end
local function exec(cmd) return wmtk.exec(cmd) end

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
        if tick_world == nil then return end
    else
        tick_world = current_world()
    end
    local w = tick_world
    if not w then return end
    local fix = level_fixes[w]
    if fix and fix.tick then fix.tick(w) end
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

local VERIFY_FRAMES = 120  -- ~2s grace before declaring success
local STAGE_DELAY   = 30   -- frames between staged commands

-- Read argv[1] of the last ConsoleInterp command (the world-name arg of
-- "SwitchGameToMUlti <world> N" emitted by SetSPLIT). Returns nil unless it
-- looks like a world name.
local function world_from_tokens()
    local ts = wmtk.g.tsc_state()
    if ts == 0 then return nil end
    if wmtk.mem.read_u32(ts + 0x67c4) < 3 then return nil end  -- need >=3 tokens
    local cmd = wmtk.mem.read_str(wmtk.mem.read_u32(ts + 0x67c8), 32)
    if cmd:upper() ~= "SWITCHGAMETOMULTI" then return nil end
    local p = wmtk.mem.read_u32(ts + 0x67cc)
    if p == 0 then return nil end
    local s = wmtk.mem.read_str(p, 48)
    if s:match("^[A-Z][A-Z0-9_]*$") then return s end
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

function wmtk.enable_coop(n, chars)
    n = tonumber(n) or 2
    if n < 2 or n > 4 then
        warn("wmtk: player count must be 2..4")
        return
    end
    -- world must be known BEFORE relaunch (PlayLevelMulti needs the name)
    local w = current_world()
    if not w or w == "MENU" or w == "GLOBAL" then
        warn("wmtk: world unknown — get into a level first " ..
             "(or wmtk.set_world('NAME'))")
        return
    end
    S.players = n
    S.world = w
    for i = 1, n do
        S.chars[i] = (type(chars) == "table" and chars[i]) or S.chars[i] or PERSONAS[i]
    end
    begin_coop()
end

function wmtk.disable_coop()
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
-- Usage from the Lua console: wmtk.play_level_multi("TU_EARTH", "P_WALLE", "P_EVE")
function wmtk.play_level_multi(world, ...)
    local chars = { ... }
    if #chars == 0 then chars = { "P_WALLE", "P_EVE" } end
    local parts = { "PlayLevelMulti", world }
    for _, c in ipairs(chars) do parts[#parts + 1] = c end
    exec(table.concat(parts, " "))
end

function wmtk.status()
    local w = wmtk.current_world() or "?"
    return string.format("wmtk: state=%s players=%d world=%s", S.state, S.players, w)
end

-- ---------------------------------------------------------------------------
-- frame tick
-- ---------------------------------------------------------------------------

function wmtk.on_frame(dt)
    S.frames = S.frames + 1

    if S.state == "spawn" then
        if S.frames < STAGE_DELAY then return end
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
        if S.frames < VERIFY_FRAMES then return end
        S.state = "splitting"
        S.frames = 0

    elseif S.state == "splitting" then
        if S.frames < STAGE_DELAY then return end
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
            log(string.format("wmtk: %dP co-op active on %s", S.players, wmtk.current_world() or "?"))
            S.state = "active"
        end

    elseif S.state == "active" then
        per_level_tick()
    end
end

function wmtk.on_init()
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
        warn("wmtk: mods/patches.lua not loaded; engine crash fixes missing")
    end
    log("wmtk.lua loaded — press ~ for the console, use the Co-op panel or wmtk.enable_coop(2)")
end
