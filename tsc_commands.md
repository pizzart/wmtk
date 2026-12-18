# WALL-E TSC command reference

Complete command list extracted from every `Console_Z::AddCommand` registration call site in `WALL-E.exe` (377 registrations across 14 registrar functions; raw dump in `.decomp/tsc_registrations.json`). Handler addresses are from static analysis of `WALL-E.exe`; usage comes from the shipped `.tsc` scripts (`GameTsc/Story/*.tsc`, `ResGame.tsc`, `ResBGIGD.tsc`, `Input/input.PC`) and from the registered usage string passed as the first `Console_Z::AddCommand` argument. Names in `kTscCommands[]` (`src/core/tsc_commands.h`).

Notes:
- All commands register into one dispatch table on the tsc_state object (`Console_Z::AddCommand`, ecx=`[0x92e738]`); handlers read argc/argv at `tsc_state+0x67c4`/`+0x67c8..` and numeric argv at `+0x6818+i*4`.
- `wmtk.exec_tsc` runs the gameplay TSC interpreter (`Console_Z::InterpCommand`); it fills argc/string argv.
- `wmtk.exec_console` runs the console interpreter (`Console_Z::PushCommand`); it additionally fills the numeric argv slots, so commands whose handlers read numerics (the `SetGame`/`AddGamePlayer`/`SwitchGameToMUlti` family and the exec_console rows below) only work through it.
- Table source of truth is `data/tsc_commands.csv`; `tools/gen_tsc_commands.py` regenerates this table and `src/core/tsc_commands.h` (also wired into the build) - edit the CSV, not the table or header.
- `wmtk.exec` routes by command name (registrar): console-family commands (`kTscConsoleCommands` in `src/core/tsc_commands.h`) go to `wmtk.exec_console`, everything else to `wmtk.exec_tsc`.
- "Not registered" means the name is in `kTscCommands` but no registration exists in the binary (stale, typo, or external).
- Handler column appends the Mac-binary function name (good-tier BSim/SQLite match, see AGENTS.md) where known and distinct from the command name.
- Usage placeholders: `\<name\>`; `:number` = numeric argv slot (`tsc_state+0x6818+i*4`, exec_console only). Counts/kinds come from handler argc/argv reads (`+0x67c4`/`+0x67c8..`) in `.decomp/decompiles_tsc_handlers.c` (all 377 handlers decompiled with the Mac name map) and shipped-script examples; registered usage strings are used where present.

| Command | Handler | Exec | Usage | Description |
|---|---|---|---|---|
| `ActivateGame` | 0x4c6620 | `wmtk.exec_console` | \<world\> | Console command: activates a game/world by name (cf. ActivateGamePlayer). |
| `ACtivateGamePlayer` | 0x4c6370 | `wmtk.exec_console` | \<world\> \<player:number\> | Console command: validates the world and a player slot (float arg, 1-4) and marks that game player active. Pairs with AddGamePlayer/ReMoveGamePlayer. |
| `ActivateCHEAT` | 0x737e90 | `wmtk.exec_tsc` | \<name\> | Looks up a cheat/purchase entry by name and activates it (extras/cheat system). |
| `ActiveTeleport` | 0x6a6640 | `wmtk.exec_tsc` | — | Stub/fall-through handler; no explanation recovered. |
| `AddArtefact` | 0x6aa6a0 | `wmtk.exec_tsc` | \<item\> \<flag\> \<text-id\> | Registers a collectible artefact: item id, an unlock/collect flag, and a text/info id. |
| `AddCHAPter` | 0x6a9b10 | `wmtk.exec_tsc` | \<chapter\> \<number\> \<world\> \<character\> | Defines a chapter/menu entry: chapter id, sort number, world and default character. |
| `AddChampionShip` | 0x6ac120 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Registers a championship-ship extra; same slot layout as the other AddExtra* commands. |
| `AddCharacter` | 0x6aba50 | `wmtk.exec_tsc` | \<character\> | Registers a playable character (e.g. P_WALLE) with the character data manager. |
| `AddChapterArtefactToFind` | 0x6aa160 | `wmtk.exec_tsc` | \<chapter\> \<artefact\> | Marks an artefact as collectible in a chapter. |
| `AddChapterImprovableMission` | 0x6a9be0 | `wmtk.exec_tsc` | \<chapter\> \<world\> \<mission\> | Marks a mission as improvable/replayable for chapter progression. |
| `AddChapterMissionAdvancement` | 0x6aa020 | `wmtk.exec_tsc` | \<chapter\> \<world\> \<mission\> | Sets the mission that advances the chapter. |
| `AddChapterMissionOpen` | 0x6aa3e0 | `wmtk.exec_tsc` | \<chapter\> \<world\> \<mission\> \<state\> | Sets a chapter mission availability state (e.g. OPEN/WON). |
| `AddChapterMissionWon` | 0x6a9ea0 | `wmtk.exec_tsc` | \<chapter\> \<world\> \<mission\> \<state\> | Marks a chapter mission as won/completed. |
| `AddChapterMovieIntro` | 0x6aa380 | `wmtk.exec_tsc` | \<chapter\> \<movie\> | Assigns an intro movie to a chapter. |
| `AddCharInPlayer` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddComboChampionship` | 0x6ac210 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Registers a combo championship extra; same slot layout as the other AddExtra* commands. |
| `AddExtraCHAMPIONSHIP` | 0x737830 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a championship extra (e.g. `AddExtraChampionship ChampCombo 565 7538 NONE MenuChampCombo`). |
| `AddExtraCHEAT` | 0x737920 | `wmtk.exec_tsc` | \<name\> \<tt\> \<ttdesc\> \<price\> [unlock-code] | Adds a purchasable/unlockable cheat extra; price -1 means unlock-by-code (see Extras.tsc). |
| `AddExtraConceptArt` | 0x737cb0 | `wmtk.exec_tsc` | \<name\> \<tt:number\> \<desc:number\> \<price:number\> \<flag\> | Registers a concept-art extra; same slot layout as the other AddExtra* commands (Extras.tsc). |
| `AddExtraMulti` | 0x737650 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a multiplayer/extra mode entry (e.g. `AddExtraMulti MultiRace 558 7593 NONE MenuMultiRaces`). |
| `AddExtraMovieClip` | 0x737ab0 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<price\> \<flag\> | Adds a movie clip extra; argument layout inferred from commented Extras.tsc entries. |
| `AddExtraMovieStill` | 0x737bb0 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<price\> \<flag\> | Adds a movie still extra (e.g. `AddExtraMovieStill Still01 5740 7553 200 HIREZ1`). |
| `AddExtraSolo` | 0x737740 | `wmtk.exec_tsc` | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a solo extra mode entry (commented examples in Extras.tsc). |
| `AddGamePlayer` | 0x4c6140 | `wmtk.exec_console` | \<world\> \<player:number\> \<character\> [\<team:number\>] | Console command: registers a player slot (1-4) and character on a world; optional float param. Must go through exec_console. |
| `AddGameMovie` | 0x737db0 | `wmtk.exec_tsc` | \<name\> \<tt\> \<chapter\> | Registers a game movie/cutscene extra with a text id and chapter number (Extras.tsc). |
| `AddInGameTextInfos` | 0x6a7180 | `wmtk.exec_tsc` | \<args\> | Adds in-game text/info entries; exact argument layout not fully recovered. |
| `AddIngameDiaLoG` | 0x6aa560 | `wmtk.exec_tsc` | \<args\> | Adds an in-game dialogue sequence; variable argument layout not fully recovered. |
| `AddJoyStick` | 0x46abc0 | `wmtk.exec_console` | \<joystick\> | Console command: adds a joystick device (handler usage comment is French: ajoute un joystick). |
| `AddLangDefine` | 0x6a7710 | `wmtk.exec_tsc` | \<tt\> \<tsc-id\> \<wav-id\> \<mpeg-id\> \<lang\> | Defines a language/localization entry; lang names map to internal ids (see LangDef.tsc comment). |
| `AddLevel` | 0x6a92c0 | `wmtk.exec_tsc` | \<world\> \<short-name\> \<in-master 0/1\> \<desc-id\> [flag] | Registers a level/world with a short name, master-level flag, description text id and optional flag (see commented example in Levels.tsc). |
| `AddLevelDemoMenu` | 0x6abd70 | `wmtk.exec_tsc` | \<args\> | Registers demo-menu level entries; argument layout not fully recovered. |
| `AddLevelMenu` | 0x6abf00 | `wmtk.exec_tsc` | \<menu-world\> \<level-world\> \<text-id\> \<flag\> [characters...] | Adds a level entry to the mission-select menu with a text id, flag and optional player characters (menu.tsc). |
| `AddLevelMPEG` | 0x6a9450 | `wmtk.exec_tsc` | \<world\> \<mpeg\> | Associates an MPEG/movie with a level; argument order inferred from handler args. |
| `AddLevelRTC` | 0x6a94c0 | `wmtk.exec_tsc` | \<world\> \<rtc\> [flag] | Registers an RTC/cutscene for a specific level; exact flag semantics not recovered. |
| `AddLevelMenuRTC` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddMaterialLib` | 0x6abc80 | `wmtk.exec_tsc` | \<arg1\> | Registers a material library (Levels.tsc) (e.g. `AddMaterialLib Menu LEGAL_01 LEVELS\LEGAL\ LEGAL_01` in GameTsc/Story/Levels.tsc) |
| `AddMenuPlayer` | 0x4c6150 | `wmtk.exec_console` | \<world\> \<player:number\> \<player-name\> [\<team:number\>] | Console command: adds a menu player entry (world, player id, player name, optional team id). |
| `AddMUSIC` | 0x6ac3e0 | `wmtk.exec_tsc` | \<world-or-ALL\> \<music\> | Associates a music track with a world or ALL worlds. |
| `AddMISSION` | 0x6a9070 | `wmtk.exec_tsc` | \<world\> \<mission\> [platform] [text-id] [points] ... | Registers a mission in a world; optional platform filter (ALL/WII/PS2/XBOX/MAC/PC) and reward/text ids (Levels/Chapters/Events/Extras .tsc). |
| `AddMpegMenu` | 0x6abd20 | `wmtk.exec_tsc` | \<name\> | Adds an MPEG/movie menu entry; single name argument observed in handler. |
| `AddMISSIONPlayer` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddMultiGame` | 0x6ac8f0 (RegisterUserCommand) | `wmtk.exec_tsc` | — | Stub: the registered handler is RegisterUserCommand itself (RegisterUserCommand, verified at the call site); invoking it re-runs command registration. |
| `AddRTC` | 0x6ab940 | `wmtk.exec_tsc` | \<scope\> \<rtc-path\> [flags...] | Registers an RTC (real-time cutscene/sequence). Scope is ALL or a world name; flags include PLAYER_MOVE, CAMERA_CAME, DONTSHUT, DEATHRTC, NOSKIP, NO_VIGNETTAGE, NO_MUSIC, NOFOG, NOASYNC, STRIPSTART, FORCE_VIBRATION, FREEZE_CAM_AT_END (Rtc.tsc). |
| `AddTextInfos` | 0x6a8dd0 | `wmtk.exec_tsc` | \<args\> | Adds text/info entries (engine emits `AddTextInfos -1 %d`); exact layout not fully recovered. |
| `ALLOCGlobalMission` | 0x6a7270 | `wmtk.exec_tsc` | — | Resolves the global mission object and initializes it; used during mission setup. |
| `AskFailureMenu` | 0x6a86b0 | `wmtk.exec_tsc` | \<arg\> | Requests the mission-failure menu; exact argument not recovered. |
| `AskMenuSave` | 0x6a8650 | `wmtk.exec_tsc` | \<arg\> | Requests the save menu; exact argument not recovered. |
| `AskMenuType` | 0x6a8610 | `wmtk.exec_tsc` | \<arg1\> \<arg2\> | Requests a menu of a given type; argument meaning not fully recovered. |
| `AsynchCheckHandles` | 0x403d00 | `wmtk.exec_console` | — | Console command: asynchronous handle check. |
| `BackToMenu` | 0x6a6680 | `wmtk.exec_tsc` | — | Returns to the main menu via the game-logic agent. |
| `Be10000PtsRicher` | 0x737630 | `wmtk.exec_tsc` | — | Cheat: adds 10,000 points. |
| `Be5000PtsRicher` | 0x737620 | `wmtk.exec_tsc` | — | Cheat: adds 5,000 points. |
| `Be50000PtsRicher` | 0x737640 | `wmtk.exec_tsc` | — | Cheat: adds 50,000 points. |
| `BeRich` | 0x6a76d0 | `wmtk.exec_tsc` | — | Cheat: grants a large amount of points/money and related unlocks. |
| `BlindageFadeAfterRTC` | 0x6a7420 | `wmtk.exec_tsc` | — | Enables the post-RTC invulnerability/blindage fade flag. |
| `BlocFader` | 0x6a8360 | `wmtk.exec_tsc` | [world] | Controls the screen bloc/fader effect; optional world argument. |
| `BoxPatchClip` | 0x4c4fc0 | `wmtk.exec_console` | — | Debug: box-patch clipping toggle. |
| `BSouRCe` | 0x454b20 | `wmtk.exec_console` | \<bigfile\> | Console command: sources/executes a bigfile (cf. SouRCe). |
| `BuyAll` | 0x6a6a90 | `wmtk.exec_tsc` | — | Buys all shop items (calls the shop/purchase manager). |
| `CAMDebug` | 0x6a6600 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `CameraINFO` | 0x6a74f0 | `wmtk.exec_tsc` | — | Debug/diagnostic stub; no explanation recovered. |
| `CameraMouseControl` | 0x6a6620 | `wmtk.exec_tsc` | — | Toggles/controls camera mouse input; handler is a minimal stub in this build. |
| `CHANGEChapter` | 0x6a9ac0 | `wmtk.exec_tsc` | \<chapter\> | Changes the current chapter. |
| `ChangeCurrentPerso` | 0x6a7440 | `wmtk.exec_tsc` | \<perso\> [arg] | Switches the active persona/character, optionally with a second parameter. |
| `ChangeStartBase` | 0x6ac530 | `wmtk.exec_tsc` | \<base\> | Changes the mission start base (used after player spawn setup). |
| `CheckAutoStart` | 0x6a6d60 | `wmtk.exec_tsc` | — | Checks whether a mission should auto-start. |
| `CheckHandles` | 0x403cf0 | `wmtk.exec_console` | — | Console command: checks resource handles. |
| `CheckMemoryEveryFrame` | 0x4c54e0 | `wmtk.exec_console` | — | Debug: checks memory every frame. |
| `CheckUnlock` | 0x6a7260 | `wmtk.exec_tsc` | — | Checks the current unlock state. |
| `CheatNoRtc` | 0x6a6e40 | `wmtk.exec_tsc` | [ON\|OFF] | Toggles the CHEAT_NO_RTC flag (skips RTCs). |
| `ChoosePlayMovie` | 0x6ab250 | `wmtk.exec_tsc` | \<movie\> [\<arg2\>] | Selects the movie to play (init.tsc: ChoosePlayMovie Strap). |
| `CleanTempPic` | 0x4c51d0 | `wmtk.exec_console` | — | Debug: cleans temporary pictures. |
| `CloneClass` | 0x403d40 | `wmtk.exec_console` | \<cloned-class\> \<class\> | Console command: clones a class definition. |
| `CLONEClassDone` | 0x6a7200 | `wmtk.exec_tsc` | — | Marks clone/class loading as done. |
| `CloseAVI` | 0x425740 | `wmtk.exec_console` | — | Console command: closes AVI capture. |
| `CloseBF` | 0x4b2620 | `wmtk.exec_console` | — | Console command: closes the current bigfile (initlib.tsc). |
| `CloseSBF` | 0x47a100 | `wmtk.exec_console` | — | Console command: closes a small bigfile (SBF). |
| `CompleteObjectif` | 0x6a6e30 | `wmtk.exec_tsc` | — | Returns success stub; no explanation recovered. |
| `ContinueAfterMission` | 0x6a6b40 | `wmtk.exec_tsc` | \<arg\> | Continues the post-mission flow; the argument is passed to the mission continuation helper. |
| `ConvertToQuat` | 0x6a6810 | `wmtk.exec_tsc` | \<x\> \<y\> \<z\> [w?] | Converts rotation arguments into a quaternion (debug/math helper). |
| `CreatGlobalInGameDatas` | 0x6b9df0 | `wmtk.exec_console` | — | Creates the global in-game data object (initlib.tsc). |
| `DeactivateGame` | 0x4c66c0 | `wmtk.exec_console` | \<world\> | Console command: deactivates a game/world by name. |
| `DeactivateGamePlayer` | 0x4c6420 | `wmtk.exec_console` | \<world\> \<player:number\> | Console command: deactivates a player slot (world + player id 1..MAX) on a world. |
| `DeBugActionSphere` | 0x6b9ba0 | `wmtk.exec_console` | — | Debug: action-sphere display/state helper. |
| `DebugAllWeapons` | 0x6b9c20 | `wmtk.exec_console` | — | Debug: shows/uses all weapons. |
| `DebugContextualMusic` | 0x6b9c40 | `wmtk.exec_console` | — | Debug: contextual music helper. |
| `DeBugCreatureGotoPos` | 0x6b9b80 | `wmtk.exec_console` | — | Debug: creature goto-position helper. |
| `DeBugCreatureState` | 0x6b9af0 | `wmtk.exec_console` | — | Debug: creature state display. |
| `DeBugCreatureUD` | 0x6b9b20 | `wmtk.exec_console` | — | Debug: creature UD helper; exact meaning not recovered. |
| `DeBugCreatureUDLod` | 0x6b9b50 | `wmtk.exec_console` | — | Debug: creature UD LOD helper; exact meaning not recovered. |
| `DebugDynamicInfo` | 0x48e1d0 | `wmtk.exec_console` | — | Debug: dynamic info display. |
| `DeBugEnemyState` | 0x6b9cd0 | `wmtk.exec_console` | — | Debug: enemy state display. |
| `DeBugFIRE` | 0x6b9ad0 | `wmtk.exec_console` | — | Debug: fire effect/state helper. |
| `DebugFollowPath` | 0x6b9be0 | `wmtk.exec_console` | — | Debug: follow-path display. |
| `DebugItemMgr` | 0x6a6ee0 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DebugLevelMusic` | 0x6b9d10 | `wmtk.exec_console` | \<arg1\> | Debug: level music helper. |
| `DebugMC` | 0x6a6660 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DebugMenuBox` | 0x6a6a40 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DebugNmyMgr` | 0x6a6f30 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DeBugPlayerHead` | 0x6b9ab0 | `wmtk.exec_console` | — | Debug: player head display/state helper. |
| `DeBugPlayerLight` | 0x6b9a90 | `wmtk.exec_console` | — | Debug: player light helper. |
| `DebugPlayerPos` | 0x6b9bc0 | `wmtk.exec_console` | — | Debug: prints/displays the player position. |
| `DebugTheEnnemies` | 0x6b9a50 | `wmtk.exec_console` | — | Debug: enemy highlighting/display. |
| `DebugWaitAnim` | 0x6b9a70 | `wmtk.exec_console` | — | Debug: wait-animation helper. |
| `DebugWeaponCamera` | 0x6a6780 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DebugWhiteFade` | 0x6a6f40 | `wmtk.exec_tsc` | — | Debug stub; no explanation recovered. |
| `DeltaTime` | 0x4c4c80 | `wmtk.exec_console` | — | Debug: shows/sets the frame delta time. |
| `DisableABILITIESForChapter` | 0x6a9e00 | `wmtk.exec_tsc` | \<chapter\> | Disables chapter abilities (e.g. ABILITY_LASER). |
| `DisableAssert` | 0x4c5490 | `wmtk.exec_console` | — | Debug: disables asserts. |
| `DisableConsole` | 0x4c5430 | `wmtk.exec_console` | \<arg1\> | Disables the on-screen console (e.g. DisableConsole OFF in ResBGIGD.tsc). |
| `DisableDebugTools` | 0x6a7920 | `wmtk.exec_tsc` | — | Disables debug tools flag. |
| `DisableFileMirroring` | 0x4c5080 | `wmtk.exec_console` | — | Debug: disables file mirroring. |
| `DisableIngameConsole` | 0x4c5480 | `wmtk.exec_console` | — | Debug: disables the in-game console. |
| `DisableMouseForCamera` | 0x4c51c0 | `wmtk.exec_console` | — | Debug: disables mouse control of the camera. |
| `DisableMOvie` | 0x4c54b0 | `wmtk.exec_console` | — | Debug: disables movie playback. |
| `DisableMUsic` | 0x4c54a0 | `wmtk.exec_console` | — | Disables music. |
| `DisplayFollowSplines` | 0x6a67a0 | `wmtk.exec_tsc` | — | Debug: displays follow splines. |
| `DisplayFPS` | 0x4c5290 | `wmtk.exec_console` | \<arg1:number\> | Debug: displays the FPS counter. |
| `DisplayFrameBar` | 0x4c5420 | `wmtk.exec_console` | — | Debug: displays the frame bar/graph. |
| `DisplayImage` | 0x4c54f0 | `wmtk.exec_console` | [\<image\>] | Console command: displays a DB image. |
| `DisplayLegalText` | 0x6a6f80 | `wmtk.exec_tsc` | — | Displays the legal text screen. |
| `DisplayMemStatus` | 0x4c4c10 | `wmtk.exec_console` | — | Debug: displays memory status. |
| `DisplaySTream` | 0x4c5380 | `wmtk.exec_console` | \<arg1:number\> | Debug: displays stream info. |
| `DisplaySurfaceBox` | 0x48e1f0 | `wmtk.exec_console` | — | Debug: displays surface bounding boxes. |
| `DoSkelDynamic` | 0x4c53d0 | `wmtk.exec_console` | \<arg1\> | Debug: dynamic skeleton helper. |
| `DPlayRtc` | 0x6a8b30 | `wmtk.exec_tsc` | \<arg\> | Direct-play RTC control; argument layout not fully recovered. |
| `DrawMemGraph` | 0x4c4c70 | `wmtk.exec_console` | — | Debug: draws the memory graph. |
| `DrawMEMInfos` | 0x4c5630 | `wmtk.exec_console` | \<arg1:number\> | Debug: draws memory infos. |
| `DumpMemoryFile` | 0x6a6ca0 | `wmtk.exec_tsc` | — | Memory dump helper; handler is a minimal stub in this build. |
| `EnableBF` | 0x496ce0 | `wmtk.exec_console` | [\<mode\>] | Console command: enables bigfile mode (Read/Write; user.tsc: EnableBF Read). |
| `EnableBloomEffect` | 0x4c55a0 | `wmtk.exec_console` | \<arg1:number\> | Enables the bloom post effect (e.g. `EnableBloomEffect on` in user.tsc). |
| `EnableDebugMOuse` | 0x4c5130 | `wmtk.exec_console` | \<arg1\> | Debug: enables mouse debug input. |
| `EnableDebugTools` | 0x6a7910 | `wmtk.exec_tsc` | — | Enables debug tools flag. |
| `EnableDmaProfiler` | 0x4c50e0 | `wmtk.exec_console` | \<arg1:number\> | Debug: enables the DMA profiler. |
| `EnableL2R2` | 0x4c54d0 | `wmtk.exec_console` | — | Debug: enables L2/R2 pad buttons. |
| `EnableNightmareDifficulty` | 0x6a99a0 | `wmtk.exec_tsc` | — | Enables nightmare difficulty. |
| `EnablePopupMenu` | 0x4c5020 | `wmtk.exec_console` | \<arg1:number\> | Debug: enables the popup menu. |
| `EnableTSProfiler` | 0x4c5090 | `wmtk.exec_console` | \<arg1:number\> | Debug: enables the TS profiler. |
| `EnableVSYnc` | 0x4c52e0 | `wmtk.exec_console` | \<arg1:number\> | Debug: enables VSync. |
| `EndMENURessourceParsing` | 0x70ab00 | `wmtk.exec_tsc` | — | Ends the menu resource parsing block. |
| `EndOfMission` | 0x6a6a80 | `wmtk.exec_tsc` | — | Ends the current mission. |
| `EndSTRIP` | 0x6a7530 | `wmtk.exec_tsc` | — | Ends the screen strip effect. |
| `eXit` | 0x46abd0 | `wmtk.exec_console` | — | ConsoleInterp builtin: exits the game/console. |
| `FitOnObject` | 0x425660 | `wmtk.exec_console` | [\<object\>] [\<viewport:number\>] | Console command: fits the camera on an object (optional viewport id). |
| `ForceBF` | 0x4b25a0 | `wmtk.exec_console` | [\<arg1\>] | Console command: forces bigfile mode. |
| `ForceUnLock` | 0x6a7210 | `wmtk.exec_tsc` | \<type\> \<name\> | Force-unlocks a mission/level/purchase by name; exact argument order not fully recovered. |
| `FreeLanguage` | 0x4536a0 | `wmtk.exec_console` | — | Console/script command: frees the current language resources (trtext/*.pc). |
| `FreezeTheCons` | 0x6b99d0 | `wmtk.exec_console` | — | Debug: freezes the console/update loop. |
| `GetMatrixUsage` | 0x4be260 | `wmtk.exec_console` | — | Console command: prints matrix usage stats (registered by Mat4x4Buffer_Z::Mat4x4Buffer_Z). |
| `GetMemoryStats` | 0x6a6cb0 | `wmtk.exec_tsc` | — | Debug: prints memory statistics. |
| `GotoDummyName` | 0x6ac680 | `wmtk.exec_tsc` | \<dummy\> | Selects/uses a named dummy object for navigation/debug. |
| `GotoDummyTeleport` | 0x6a69e0 | `wmtk.exec_tsc` | \<arg1\> | Teleport-to-dummy helper; handler is a minimal stub in this build. |
| `Help` | 0x454ae0 | `wmtk.exec_console` | — | Console command: lists console commands (registered usage help strings). |
| `HideInGameGUI` | 0x6aa9a0 | `wmtk.exec_tsc` | — | Hides the in-game GUI. |
| `I@SwitchGameToMUlti` | — | — | — | Not registered; this is the script-side prefix used when a mission emits `SwitchGameToMUlti \<world\> 2`. |
| `IncreaseNRJCharge` | 0x6a79a0 | `wmtk.exec_tsc` | — | Increases the NRJ (energy) charge. |
| `InfiniteVision` | 0x6b99f0 | `wmtk.exec_console` | — | Debug/cheat: infinite vision. |
| `InfoMissions` | 0x6ab1b0 | `wmtk.exec_tsc` | — | Prints mission volume info (`Volume Mission %s_%d open:%d won:%d`). |
| `InitGameMgr` | 0x6a76b0 | `wmtk.exec_tsc` | — | Initializes the game manager (called from menu.tsc). |
| `InitLanguageMC` | 0x6a7080 | `wmtk.exec_tsc` | — | Initializes language for the menu/console. |
| `InitRandomSeed` | 0x46ad00 | `wmtk.exec_console` | \<arg1:number\> | Console command: initializes the random seed (e.g. `InitRandomSeed 666` in init.tsc). |
| `InputDefAdd` | 0x641dd0 | `wmtk.exec_tsc` | \<action\> \<device\> \<control\> [alt] | Adds an input binding definition (see Input/input.PC). |
| `KillFade` | 0x6a6720 | `wmtk.exec_tsc` | — | Kills/clears the current fade effect. |
| `KillHelicopter` | 0x6a6760 | `wmtk.exec_tsc` | — | Stub, leftover from CT Special Forces. |
| `KillPlayer` | 0x6a6cc0 | `wmtk.exec_tsc` | — | Kills the player. |
| `KillRTC` | 0x6a8710 | `wmtk.exec_tsc` | \<rtc\> | Kills/stops an RTC by name. |
| `LaserInfinite` | 0x6b9960 | `wmtk.exec_console` | — | Debug/cheat: infinite laser ammo. |
| `LAUNCHMission` | 0x6a73d0 | `wmtk.exec_tsc` | \<mission\> | Launches a mission by name. |
| `LEVELLoaded` | 0x6a9830 | `wmtk.exec_tsc` | — | Level-loaded notification hook. |
| `Load` | 0x6a8ac0 | `wmtk.exec_tsc` | \<arg\> | Load command; argument/exact behavior not fully recovered. |
| `LoadFOnt` | 0x4744a0 | `wmtk.exec_console` | \<font\> | Console command: loads a font. |
| `LoadINPUT` | 0x641ce0 | `wmtk.exec_tsc` | \<args\> | Loads input definitions; used with the InputDefAdd block. |
| `LoadMaterialLib` | 0x45d690 | `wmtk.exec_console` | \<path\> | Console command: loads a material library (initlib.tsc). |
| `LoadMissionData` | 0x6a8490 | `wmtk.exec_tsc` | \<args\> | Loads mission data; argument layout not fully recovered. |
| `LoadObjectLib` | 0x45d9c0 | `wmtk.exec_console` | \<path\> | Console command: loads an object library (initlib.tsc). |
| `LoadRTC` | 0x4c6f70 | `wmtk.exec_console` | \<world\> \<rtc\> [\<agent-class\>] | Loads an RTC resource. |
| `LoadSubData` | 0x57c260 | `wmtk.exec_console` | \<world\> \<subworld\> \<sub-data\> | Console command: loads sub-data of a world. |
| `LoadSubLevel` | 0x529050 | `wmtk.exec_console` | \<world\> \<subworld\> \<sub-level\> | Console command: loads a sub-level of a world. |
| `LoadSysRtc` | 0x45dcd0 | `wmtk.exec_console` | \<path\> | Console command: loads a system RTC (initlib.tsc). |
| `LoadSysWorld` | 0x45dfe0 | `wmtk.exec_console` | \<path\> | Console command: loads a system world. |
| `LoseCurrentMission` | 0x6a6ab0 | `wmtk.exec_tsc` | — | Marks the current mission as lost/failed. |
| `MakeAllBF` | 0x6a98c0 | `wmtk.exec_tsc` | \<arg1\> \<arg2\> | Builds/creates all bigfiles. |
| `MakeAVI` | 0x4256e0 | `wmtk.exec_console` | \<framebuffer\> \<fps:number\> | Console command: starts AVI capture from the framebuffer at a given fps. |
| `MakeRTCBF` | 0x6a74b0 | `wmtk.exec_tsc` | \<arg1\> | Builds an RTC bigfile. |
| `MarkMEMory` | 0x4c7820 | `wmtk.exec_console` | — | Debug: marks a memory checkpoint. |
| `MemoryGraphColor` | 0x402bc0 | `wmtk.exec_console` | [\<arg1\>] | Debug: sets the memory graph color. |
| `MENUDEBug` | 0x70b6b0 | `wmtk.exec_tsc` | — | Stub; no explanation recovered. |
| `MENUDialog` | 0x70c610 | `wmtk.exec_tsc` | \<name\> \<x\> \<y\> \<w\> \<h\> | Opens a menu dialog at a normalized rect (ResGame.tsc/ResBGIGD.tsc). |
| `MENUEndDialog` | 0x70b640 | `wmtk.exec_tsc` | — | Closes the current menu dialog. |
| `MENUEndWindow` | 0x70aaa0 | `wmtk.exec_tsc` | — | Closes the current menu window. |
| `MENUParseTSC` | 0x70b200 | `wmtk.exec_tsc` | \<arg1\> \<arg2\> | Parses a menu TSC resource. |
| `MENUPlatform` | 0x70ab10 | `wmtk.exec_tsc` | \<platforms\> | Restricts a menu definition to platforms (ALL/PS2/WII/XBOX/PC/MAC). |
| `MENUPropertyBackgroundImage` | 0x70b7a0 | `wmtk.exec_tsc` | \<backgroundimage\> | Sets the background image. |
| `MENUPropertyBITMAP` | — | — | — | Not registered; likely a typo/legacy name (see MENUPropertyBitmap* commands). |
| `MENUPropertyBitmapColorAndStyle` | 0x70bfd0 | `wmtk.exec_tsc` | \<bitmapcolorandstyle\> | Sets bitmap color+style (`\<style\> \<texture\>`). |
| `MENUPropertyBitmapDim` | — | — | — | Listed in `kTscCommands` but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `MENUPropertyBitmapStyle` | 0x70c0b0 | `wmtk.exec_tsc` | \<bitmapstyle\> | Sets the bitmap style name. |
| `MENUPropertyBOXStyle` | 0x70bf40 | `wmtk.exec_tsc` | \<style\> | Sets the box style of the current menu element. |
| `MENUPropertyCOLOR` | 0x70ba50 | `wmtk.exec_tsc` | \<color\> | Sets the color. |
| `MENUPropertyChecked` | 0x70bd20 | `wmtk.exec_tsc` | \<checked\> | Sets checked state (TRUE/FALSE). |
| `MENUPropertyConstantYSize` | 0x70ac70 | `wmtk.exec_tsc` | \<constantysize\> | Keeps a constant Y size (TRUE/FALSE). |
| `MENUPropertyDisplayedItemCount` | 0x70ae40 | `wmtk.exec_tsc` | \<displayeditemcount\> | Displayed item count. |
| `MENUPropertyEnabled` | 0x70ae90 | `wmtk.exec_tsc` | \<enabled:number\> | Sets the enabled state (TRUE/FALSE). |
| `MENUPropertyForceDisplayScrollBar` | 0x70b910 | `wmtk.exec_tsc` | \<forcedisplayscrollbar\> | Force scroll bar display (TRUE/FALSE). |
| `MENUPropertyForegroundImage` | 0x70b750 | `wmtk.exec_tsc` | \<image\> | Sets the foreground image (e.g. MENUPropertyForegroundImage INT_WHITE). |
| `MENUPropertyFrameAlignment` | 0x70be60 | `wmtk.exec_tsc` | \<framealignment\> | Frame alignment. |
| `MENUPropertyGoToCriticalColor` | 0x70ae30 | `wmtk.exec_tsc` | \<gotocriticalcolor\> | Go-to critical color. |
| `MENUPropertyHorizontalScroll` | 0x70af00 | `wmtk.exec_tsc` | \<horizontalscroll\> | Horizontal scroll value. |
| `MENUPropertyHorizontalScrollTime` | 0x70af40 | `wmtk.exec_tsc` | \<horizontalscrolltime\> | Horizontal scroll time. |
| `MENUPropertyIgnoreScreenRatio` | 0x70acb0 | `wmtk.exec_tsc` | \<ignorescreenratio\> | Ignores screen ratio (TRUE/FALSE). |
| `MENUPropertyImage` | 0x70b980 | `wmtk.exec_tsc` | \<image\> | Sets the image/bitmap name. |
| `MENUPropertyListItem` | 0x70aa20 | `wmtk.exec_tsc` | \<arg1:number\> ... | List item value. |
| `MENUPropertyLowerCaseForced` | 0x70b6e0 | `wmtk.exec_tsc` | \<lowercaseforced\> | Force lowercase (TRUE/FALSE). |
| `MENUPropertyMAXValue` | 0x70b850 | `wmtk.exec_tsc` | \<maxvalue\> | Max value. |
| `MENUPropertyMINValue` | 0x70b7f0 | `wmtk.exec_tsc` | \<minvalue\> | Min value. |
| `MENUPropertyMoviePath` | 0x70b9f0 | `wmtk.exec_tsc` | \<moviepath\> | Sets the movie path. |
| `MENUPropertyOutlined` | 0x70bbd0 | `wmtk.exec_tsc` | \<outlined:number\> | Sets the outlined-text flag (TRUE/FALSE). |
| `MENUPropertyOverPossibleWithMouse` | 0x70acf0 | `wmtk.exec_tsc` | \<overpossiblewithmouse\> | Allows mouse-over (TRUE/FALSE). |
| `MENUPropertyOverPossibleWithPAD` | 0x70ad30 | `wmtk.exec_tsc` | \<overpossiblewithpad\> | Allows pad-over (TRUE/FALSE). |
| `MENUPropertySHADOW` | 0x70bb60 | `wmtk.exec_tsc` | \<shadow\> | Text shadow (TRUE/FALSE). |
| `MENUPropertySrollable` | 0x70bcb0 | `wmtk.exec_tsc` | \<srollable\> | Scrollable flag (TRUE/FALSE). |
| `MENUPropertyStateVisibility` | 0x70b0d0 | `wmtk.exec_tsc` | [\<state\>] | Sets per-state visibility. |
| `MENUPropertySTEPValue` | 0x70b8b0 | `wmtk.exec_tsc` | \<stepvalue\> | Step value. |
| `MENUPropertySmallFont` | 0x70bc40 | `wmtk.exec_tsc` | \<smallfont\> | Use small font (TRUE/FALSE). |
| `MENUPropertyText` | 0x70bd90 | `wmtk.exec_tsc` | \<text\> | Sets the text/text-id of the current menu window. |
| `MENUPropertyTextAlign` | 0x70af70 | `wmtk.exec_tsc` | \<textalign\> | Sets text alignment (LeftAligned/CenterAligned/RightAligned). |
| `MENUPropertyTextSCALE` | 0x70aed0 | `wmtk.exec_tsc` | \<textscale\> | Sets text scale (float). |
| `MENUPropertyTextSTYLE` | 0x70be00 | `wmtk.exec_tsc` | \<textstyle\> | Sets the text style name. |
| `MENUPropertyUpperCaseForced` | 0x70baf0 | `wmtk.exec_tsc` | \<uppercaseforced\> | Force uppercase (TRUE/FALSE). |
| `MENUPropertyUFlipped` | 0x70adb0 | `wmtk.exec_tsc` | \<uflipped\> | U-flip (TRUE/FALSE). |
| `MENUPropertyVFlipped` | 0x70ad70 | `wmtk.exec_tsc` | \<vflipped\> | V-flip (TRUE/FALSE). |
| `MENUPropertyVerticalAligned` | 0x70ac30 | `wmtk.exec_tsc` | \<verticalaligned\> | Vertical alignment. |
| `MENUPropertyVisible` | 0x70adf0 | `wmtk.exec_tsc` | \<visible\> | Sets visibility (TRUE/FALSE). |
| `MENUPropertyWaitingStyle` | 0x70c1d0 | `wmtk.exec_tsc` | \<waitingstyle\> | Waiting style name. |
| `MENUPropertyWindowed` | — | — | — | Listed in `kTscCommands` but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `MENUStyleBitmapDim` | 0x70c530 | `wmtk.exec_tsc` | \<arg1\> \<arg2\> \<arg3\> \<arg4\> \<arg5\> | Defines a bitmap dimension style; parameter layout not fully recovered. |
| `MENUSTyleTextStruct` | 0x70c390 | `wmtk.exec_tsc` | \<name\> \<params\> | Defines a text style structure; parameter layout not fully recovered. |
| `MENUStyleBITMAP` | 0x70c930 | `wmtk.exec_tsc` | \<name\> \<params\> | Defines a bitmap style; parameter layout not fully recovered. |
| `MENUStyleBITmapColor` | 0x70c880 | `wmtk.exec_tsc` | \<name\> \<params\> | Defines a bitmap color style; parameter layout not fully recovered. |
| `MENUStyleBox` | 0x70c2c0 | `wmtk.exec_tsc` | \<name\> \<params\> | Defines a box style (e.g. `MENUStyleBox box_background_ig INT_BOXBASE r255g255b255a255`). |
| `MENUStyleTextScroll` | 0x70c170 | `wmtk.exec_tsc` | \<name\> \<params\> | Defines a text-scroll style; parameter layout not fully recovered. |
| `MENUUpdate` | 0x70c7f0 | `wmtk.exec_tsc` | — | Updates menu state. |
| `MENUWindow` | 0x70b3f0 | `wmtk.exec_tsc` | \<type\> \<name\> \<x\> \<y\> \<w\> \<h\> | Opens a menu window of the given type/name at a normalized rect. |
| `MissionExtrasInfo` | 0x6a8e30 | `wmtk.exec_tsc` | MULTI \<world\> \<mission\> \<id\> \<char1\> [char2] \|\| CHAMP \<world\> \<mission\> \<id\> \<char\> | Declares extra-mode mission metadata (MULTI co-op or CHAMP championship) linking world/mission/text id and characters. |
| `MissionManagerEnemyAttackPlayer` | 0x6aa950 | `wmtk.exec_tsc` | \<args\> | Mission-manager enemy-attack-player control; argument layout not fully recovered. |
| `MovePlayerTo` | 0x6b9eb0 | `wmtk.exec_console` | \<x:number\> \<y:number\> \<z:number\> | Queues the engine teleport request (agent+0xd70=1, dest at +0xd74..0xd7c) for every player in every world; numeric x/y/z args from the console numeric argv slots. |
| `MuteSounds` | 0x6a66e0 | `wmtk.exec_tsc` | — | Mutes sounds. |
| `NbHandle` | 0x4c5590 | `wmtk.exec_console` | — | Debug: prints the number of handles. |
| `NoBackOmniInRtc` | 0x6a6d00 | `wmtk.exec_tsc` | — | RTC flag: disables the omnidirectional background sound. |
| `NoFadeAndStrip` | 0x6a6f60 | `wmtk.exec_tsc` | — | Disables fade/strip behavior for the current sequence. |
| `OpenBF` | 0x4b24a0 | `wmtk.exec_console` | \<bigfile\> [\<stream-agent-class\>] | Console command: opens a bigfile with an optional stream-agent class override (initlib.tsc). |
| `OpenBFS` | 0x4b2520 | `wmtk.exec_console` | \<bigfile\> | Console command: opens a bigfile (streaming variant). |
| `OpenSBF` | 0x47a050 | `wmtk.exec_console` | \<bigfile\> | Console command: opens a small bigfile (SBF). |
| `PackUnPackSaveBuffer` | 0x6aa800 | `wmtk.exec_tsc` | — | Packs/unpacks the save buffer (test/utility command). |
| `Pause` | 0x454af0 | `wmtk.exec_console` | — | Console command: pauses the game/console. |
| `PauseConsole` | 0x6a67c0 | `wmtk.exec_tsc` | — | Pauses the console. |
| `PauseTheDynamics` | 0x48e210 | `wmtk.exec_console` | — | Debug: pauses the dynamics/physics update. |
| `PersoSPEED` | 0x6a7510 | `wmtk.exec_tsc` | \<speed\> | Sets persona/movement speed parameter. |
| `PlayDIalog` | 0x47a110 (Cmd_PlayDialog) | `wmtk.exec_console` | \<id\> | Console command: plays a dialog by id. |
| `PlayerGotoCoord` | 0x4c6b10 | `wmtk.exec_console` | \<x:number\> \<y:number\> \<z:number\> \<viewport:number\> | Warps the player to (x, y, z) in a viewport for one frame; rubber-bands on the next move update. NOT the engine teleport path (see AGENTS.md teleport notes). |
| `PlayerInvincible` | 0x6b9940 | `wmtk.exec_console` | — | Debug/cheat: player invincibility toggle. |
| `PlayerUnlimWeapons` | 0x6b9c00 | `wmtk.exec_console` | — | Debug/cheat: unlimited weapons. |
| `PlayLevel` | 0x6a9590 | `wmtk.exec_tsc` | \<world\> [arg2] [arg3] [arg4] | Loads/plays a level; emitted forms include `PlayLevel %s %s` and `PlayLevel %s %s NONE %s`. |
| `PlayLevelMulti` | 0x6a7290 | `wmtk.exec_tsc` | \<world\> \<char1\> [char2] ... | Loads a level with multiple player characters (native co-op spawn path; always reloads the level). |
| `PLAYChapter` | 0x6a96e0 | `wmtk.exec_tsc` | \<chapter\> | Plays a chapter. |
| `PlayLevelMUSIC` | 0x6a8d50 | `wmtk.exec_tsc` | \<args\> | Plays level music; argument layout not fully recovered. |
| `PlayerPP` | 0x6a99c0 | `wmtk.exec_tsc` | \<args\> | Player post-process/parameter command; argument layout not fully recovered. |
| `PlayMOVie` | 0x473bb0 | `wmtk.exec_console` | \<movie\> [\<flag:number\>] | Console command: plays a movie by name, optional numeric flag (registered lazily by Movie_Z::vfunc_1). |
| `PlayMUsic` | 0x479f50 (Cmd_PlayMusic) | `wmtk.exec_console` | \<music\> [\<flag\>] | Console command: plays music by name, optional NO_LOOP flag. |
| `PlayRTC` | 0x4c6d90 | `wmtk.exec_console` | \<world\> \<rtc\> [\<viewport:number\>] | Console command: plays an RTC in a world/viewport. |
| `PosPersoDebug` | 0x4c4fe0 | `wmtk.exec_console` | \<arg1:number\> | Debug: shows the perso (character) position. |
| `PrintFreeMem` | 0x46ac80 | `wmtk.exec_console` | — | Debug: prints free memory. |
| `PrintSeadsUsage` | 0x414590 | `wmtk.exec_console` | — | Debug: prints SEADS (streaming?) usage; exact meaning not recovered. |
| `PutParameter` | 0x4c7610 | `wmtk.exec_console` | \<arg1:number\> \<arg2\> | Console command: writes a parameter (see ReadParameters). |
| `ReadParameters` | 0x4c77f0 | `wmtk.exec_console` | [\<arg1:number\>] | Console command: reads parameters from a parameter file (user.tsc). |
| `RemoveFOnt` | 0x474610 | `wmtk.exec_console` | \<font\> | Console command: unloads a font. |
| `RemoveGame` | 0x4c6cf0 | `wmtk.exec_console` | \<world\> | Console command: removes a game/world instance. |
| `RemoveMaterialLib` | 0x45d810 | `wmtk.exec_console` | \<arg1\> | Console command: unloads a material library. |
| `RemoveObjectLib` | 0x45db30 | `wmtk.exec_console` | \<arg1\> | Console command: unloads an object library. |
| `REMOVEOldLevel` | 0x6a7330 | `wmtk.exec_tsc` | — | Removes the old level. |
| `RemoveSubData` | 0x57c380 | `wmtk.exec_console` | \<world\> \<sub-data\> [\<check-handles\>] | Console command: removes sub-data, with optional handle checking. |
| `RemoveSubLevel` | 0x529170 | `wmtk.exec_console` | \<world\> \<sub-level\> | Console command: removes a sub-level. |
| `RemoveSysRtc` | 0x45de40 | `wmtk.exec_console` | \<arg1\> | Console command: unloads a system RTC. |
| `RemoveSysWorld` | 0x45e290 | `wmtk.exec_console` | \<arg1\> | Console command: unloads a system world. |
| `RemoveWorld` | 0x4c6c90 | `wmtk.exec_console` | \<world\> | Console command: removes a loaded world by name. |
| `REsetGame` | 0x4c6a10 | `wmtk.exec_console` | \<viewport:number\> | Resets the game state. |
| `RESETTextAdd` | 0x642920 | `wmtk.exec_tsc` | \<args\> | Adds reset text; argument layout not fully recovered. |
| `RemapTextAdd` | 0x642860 | `wmtk.exec_tsc` | \<args\> | Adds a text remap entry; argument layout not fully recovered. |
| `ReMoveGamePlayer` | 0x4c62c0 | `wmtk.exec_console` | \<world\> \<player:number\> | Console command: removes a player slot (float arg, 1-4) from a world. |
| `RemoveAllDialogs` | 0x70b600 | `wmtk.exec_tsc` | \<arg1\> | Removes all dialogs. |
| `Save` | 0x6a6e00 | `wmtk.exec_tsc` | — | Saves the game (game-side Save; cf. the unregistered SAVEGame name). |
| `SAVEGame` | — | — | — | Not registered; a `Save` command exists separately in the game-side table. |
| `SayStartingDiaLoG` | 0x6a8c20 | `wmtk.exec_tsc` | \<args\> | Says/starts a dialog line; argument layout not fully recovered. |
| `ScreenShot` | 0x4c4ca0 | `wmtk.exec_console` | [\<file\>] | Saves a screenshot (TGA to C:\TEMP\ by default, or a named file given as argv[1]). |
| `SEEStartedMission` | 0x6a6b10 | `wmtk.exec_tsc` | — | Debug/see-started-mission helper. |
| `SEERunningMission` | 0x6ab090 | `wmtk.exec_tsc` | — | Debug/see-running-mission helper. |
| `SeeEnemies` | 0x6a89d0 | `wmtk.exec_tsc` | — | Debug: shows enemies. |
| `SeeRTC` | 0x6a6b30 | `wmtk.exec_tsc` | — | Debug: shows RTC state. |
| `SetAIDifficulty` | — | — | — | Not registered; no matching command found in the analyzed tables. |
| `SetAutoCompletion` | 0x6a6b90 | `wmtk.exec_tsc` | \<args\> | Sets auto-completion behavior; argument layout not fully recovered. |
| `SetBFPath` | 0x496c10 | `wmtk.exec_console` | [\<target\>] [\<source\>] | Console command: sets the bigfile search path. |
| `SetBlockFrame` | 0x46ac30 | `wmtk.exec_console` | [\<arg1:number\>] | Console command: sets a block frame (debug). |
| `SetBOrderMargin` | 0x6a6a60 | `wmtk.exec_tsc` | \<margin\> | Sets the border margin. |
| `SetBlackScreen` | 0x6a66a0 | `wmtk.exec_tsc` | \<flag\> | Sets the black-screen flag. |
| `SetBrightness` | 0x4c4e30 | `wmtk.exec_console` | [\<value:number\>] | Sets brightness; no parameter restores the default. |
| `SetChapterAsBonus` | 0x6aa2b0 | `wmtk.exec_tsc` | \<chapter\> | Marks a chapter as bonus. |
| `SetContrast` | 0x4c4e90 | `wmtk.exec_console` | [\<value:number\>] | Sets contrast; no parameter restores the default. |
| `SetDBPath` | 0x4969b0 | `wmtk.exec_console` | \<path\> | Console command: sets the DB path (user.tsc: SetDBPath .). |
| `SetDefaultMissionValues` | 0x6ab5e0 | `wmtk.exec_tsc` | \<args\> | Sets default mission values; argument layout not fully recovered. |
| `SetDefaultRatio` | 0x6a7930 | `wmtk.exec_tsc` | \<ratio\> | Sets the default aspect ratio (`16/9` or `4/3`). |
| `SetDFPath` | 0x496b90 | `wmtk.exec_console` | \<path\> | Console command: sets the DF path. |
| `SetFrame` | 0x46abf0 | `wmtk.exec_console` | [\<arg1:number\>] | Console command: sets the frame (debug). |
| `SetGame` | 0x4c6010 | `wmtk.exec_console` | \<world\> \<players:number\> [\<camera-agent\>] | Console command: sets the game world, player count (1-4) and camera/logic agent name (default CameraAgent_Z). |
| `SetGameLogicAgent` | 0x6a8240 | `wmtk.exec_tsc` | \<agent\> \<type\> | Sets the game logic agent (e.g. `SetGameLogicAgent %s GameLogicAgent_G` / `MenuLogicAgent_G`). |
| `SetGameTSCFolder` | 0x6a65b0 | `wmtk.exec_tsc` | \<folder\> | Sets the TSC folder path. |
| `SetGAmma` | 0x4c4ef0 | `wmtk.exec_console` | [\<value:number\>] | Sets gamma; no parameter restores the default. |
| `SetGammaRamp` | 0x4c4da0 | `wmtk.exec_console` | [\<value:number\>] | Sets the gamma ramp; no parameter restores the default. |
| `SetInitLASERForChapter` | 0x6a9d20 | `wmtk.exec_tsc` | \<chapter\> \<value\> | Sets initial LASER value for a chapter. |
| `SetInitLIFEForChapter` | 0x6a9d90 | `wmtk.exec_tsc` | \<chapter\> \<value\> | Sets initial LIFE value for a chapter. |
| `SetLanguage` | 0x4c75e0 | `wmtk.exec_console` | [\<arg1:number\>] | Console command: sets the current language. |
| `SetLanguageAuto` | 0x6a8cd0 | `wmtk.exec_tsc` | — | Sets language automatically. |
| `SetLIghtingType` | 0x4254a0 | `wmtk.exec_console` | \<arg1:number\> | Console command: sets the lighting type. |
| `SetLightLevel` | 0x6a6ef0 | `wmtk.exec_tsc` | \<level\> | Sets the light level. |
| `SetLoadingDraw` | 0x6a70a0 | `wmtk.exec_tsc` | \<args\> | Controls loading-screen drawing; argument layout not fully recovered. |
| `SetLodRender` | 0x425440 | `wmtk.exec_console` | \<arg1:number\> | Console command: sets LOD rendering mode. |
| `SetLodTexture` | 0x425520 | `wmtk.exec_console` | [\<max:number\> \<min:number\>] | Console command: sets texture LOD bias range. |
| `SetMaxAnisotropy` | 0x425600 | `wmtk.exec_console` | [\<min:number\> \<max:number\>] | Console command: sets max texture anisotropy. |
| `SetMonoGame` | 0x4c6020 | `wmtk.exec_console` | \<world\> \<players:number\> [\<camera-agent\>] | Console command: sets up a single-player (mono) game; same argument layout as SetGame. |
| `SetPersoCamera` | 0x4c6960 | `wmtk.exec_console` | \<viewport:number\> | Console command: binds the personal camera to a viewport. |
| `SetRtcFatherDummy` | 0x6a7660 | `wmtk.exec_tsc` | \<dummy\> | Sets the RTC father/dummy object. |
| `SetRtcMusic` | 0x644580 | `wmtk.exec_console` | \<music\> | Console command: sets the RTC music file (registered lazily by MusicManager_G::vfunc_0). |
| `SetRtcSBF` | 0x644620 | `wmtk.exec_console` | \<bigfile\> | Console command: sets the RTC bigfile (registered lazily by MusicManager_G::vfunc_0). |
| `SetSPLIT` | 0x6a9520 | `wmtk.exec_tsc` | \<world\> | Emits `SwitchGameToMUlti \<world\> 2` through the console interpreter (split-screen helper). |
| `SetSplitType` | 0x425330 | `wmtk.exec_console` | \<type:number\> | Console command: sets the split-screen type for a viewport (numeric arg). |
| `SetTExtureFiltering` | 0x425580 | `wmtk.exec_console` | [\<filtering:number\>] | Console command: sets texture filtering (Bilinear/Trilinear/Anisotropic). |
| `SetTimeFactor` | 0x46acb0 | `wmtk.exec_console` | [\<arg1:number\>] | Console command: sets the time factor/scale. |
| `SetWorldToSplit` | 0x425390 | `wmtk.exec_console` | \<world\> \<split:number\> | Console command: assigns a world to a split viewport. |
| `Show3DArrow` | 0x6ac5a0 | `wmtk.exec_tsc` | \<args\> | Shows a 3D arrow; argument layout not fully recovered. |
| `ShowMostNbMalloc` | 0x4c7840 | `wmtk.exec_console` | — | Debug: shows the largest malloc counts. |
| `ShowUnmarkedMEMory` | 0x4c7830 | `wmtk.exec_console` | — | Debug: shows unmarked memory. |
| `SHutRTC` | 0x4c6ea0 | `wmtk.exec_console` | \<world\> \<rtc\> | Console command: shuts down a playing RTC. |
| `SkipMOvie` | 0x4c54c0 | `wmtk.exec_console` | — | Skips the current movie. |
| `SoundINFO` | 0x6a74d0 | `wmtk.exec_tsc` | — | Sound diagnostic stub; no explanation recovered. |
| `SouRCe` | 0x454b10 | `wmtk.exec_console` | \<file\> | ConsoleInterp builtin: executes/source-runs a script file through the console interpreter. |
| `StackPlayRtc` | 0x6a73f0 | `wmtk.exec_tsc` | \<args\> | Stacks/plays an RTC; argument layout not fully recovered. |
| `StartDataBase` | 0x5886a0 | `wmtk.exec_console` | — | Console command: starts the database (registered by LowLevelInitProgram). |
| `STARTMission` | 0x6a6ad0 | `wmtk.exec_tsc` | \<mission\> | Starts a mission. |
| `StartDrawLoadingBitmap` | 0x6a7060 | `wmtk.exec_tsc` | \<args\> | Starts drawing the loading bitmap; argument layout not fully recovered. |
| `StartFadeFromBlack` | 0x6a7590 | `wmtk.exec_tsc` | \<arg\> | Starts a fade-from-black effect. |
| `StartFadeToBlack` | 0x6a75e0 | `wmtk.exec_tsc` | \<arg\> | Starts a fade-to-black effect. |
| `StartMENUDefinition` | 0x70a9c0 | `wmtk.exec_tsc` | — | Begins a menu resource definition block. |
| `StartNetwork` | 0x5884c0 | `wmtk.exec_console` | — | Console command: starts the network layer (registered by LowLevelInitProgram). |
| `StartRenderBench` | 0x425760 | `wmtk.exec_console` | — | Console command: starts the render benchmark. |
| `StartSTRIP` | 0x6a7560 | `wmtk.exec_tsc` | — | Starts the screen strip effect. |
| `StopMUsic` | 0x47a030 | `wmtk.exec_console` | \<music\> | Console command: stops music by name. |
| `StopPreventMusic` | 0x6ab060 | `wmtk.exec_tsc` | — | Stops the prevent-music flag. |
| `SwapStartButton` | 0x4c4f50 | `wmtk.exec_console` | \<arg1:number\> | Debug: swaps the pad Start button mapping. |
| `SwitchCameraUser` | 0x4c6760 | `wmtk.exec_console` | \<viewport:number\> | Switches the camera user; argument layout not fully recovered. |
| `SWitchEnemies` | 0x6a6d20 | `wmtk.exec_tsc` | \<args\> | Switches enemies; argument layout not fully recovered. |
| `SwitchFUllScreen` | 0x5884b0 | `wmtk.exec_console` | — | Console command: toggles fullscreen (registered by _main). |
| `SwitchGameToMono` | 0x4c64d0 | `wmtk.exec_console` | \<world\> | Console command: switches a world back to single-player mode (used by coop.disable). |
| `SwitchGameToMUlti` | 0x4c6570 | `wmtk.exec_console` | \<world\> \<viewports:number\> | Console command: switches a world to multi-player mode with the given player count (argc==3). |
| `SwitchScreenMode` | 0x4c4d50 | `wmtk.exec_console` | \<arg1:number\> | Switches the screen mode (windowed/fullscreen). |
| `TeleportToMission` | 0x6a8830 | `wmtk.exec_tsc` | \<mission\> | Teleports to a mission. |
| `TestBackUp` | 0x6aa710 | `wmtk.exec_tsc` | — | Test/backup helper; no explanation recovered. |
| `TestDurLow` | 0x6b9920 | `wmtk.exec_console` | — | Debug/test helper; exact meaning not recovered. |
| `TestFreeCollect` | 0x6a79c0 | `wmtk.exec_tsc` | — | Test/free-collect helper; no explanation recovered. |
| `TrafficOFF` | 0x4c5cd0 | `wmtk.exec_console` | — | Debug: traffic system off. |
| `TrafficON` | 0x4c5cc0 | `wmtk.exec_console` | — | Debug: traffic system on. |
| `TransText` | 0x4c75b0 | `wmtk.exec_console` | \<arg1:number\> | Language/translation helper command. |
| `UnFragmentGame` | 0x6a8750 | `wmtk.exec_tsc` | — | Un-fragments the game state. |
| `UnlockAll` | 0x6a6db0 | `wmtk.exec_tsc` | — | Unlocks everything (cheat). |
| `UnlockAllAbilities` | 0x6a6d80 | `wmtk.exec_tsc` | — | Unlocks all abilities (cheat). |
| `UnlockAllChapters` | 0x6a6da0 | `wmtk.exec_tsc` | — | Unlocks all chapters (cheat). |
| `UnlockNeed` | 0x6a7150 | `wmtk.exec_tsc` | \<TYPE\> \<ENTITY\> ... | Declares unlock requirements as TYPE/ENTITY chains (heavily used in Events.tsc). |
| `UnlockPlayMission` | 0x6a70f0 | `wmtk.exec_tsc` | \<args\> | Unlocks/plays a mission; argument layout not fully recovered. |
| `UnlockRTC` | 0x6a7110 | `wmtk.exec_tsc` | \<args\> | Unlocks an RTC; argument layout not fully recovered. |
| `UnlockShop` | 0x6a6de0 | `wmtk.exec_tsc` | — | Unlocks the shop (cheat). |
| `UnlockTT` | 0x6a7130 | `wmtk.exec_tsc` | \<tt\> \<TYPE\> \<name\> \<flag\> \<tt2\> | Unlocks a text/thing entry by type (LEVEL/PURCHASE/...) and name (see Extras.tsc). |
| `UnMuteSounds` | 0x6a66c0 | `wmtk.exec_tsc` | — | Unmutes sounds. |
| `UnPauseFade` | 0x6a8330 | `wmtk.exec_tsc` | — | Unpauses/clears the current fade effect. |
| `UpdateINPUTS` | 0x6a6710 | `wmtk.exec_tsc` | — | Updates input state. |
| `UpdateRes` | 0x4c5690 | `wmtk.exec_console` | — | Debug: updates the display resolution. |
| `VerboseNetwork` | 0x4c5ca0 | `wmtk.exec_console` | — | Debug: network verbosity on/off. |
| `VOID` | 0x6a7170 | `wmtk.exec_tsc` | — | No-op/void command. |
| `WinCurrentMission` | 0x6a8950 | `wmtk.exec_tsc` | [\<arg1\>] | Marks the current mission as won. |
