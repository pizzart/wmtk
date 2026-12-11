# WALL-E TSC command reference

Commands listed in `kTscCommands[]` (`wmtk/wmtk/wmtk.cpp`). Handler addresses are
from static analysis of `WALL-E.exe`; usage comes from the shipped `.tsc` scripts
(`GameTsc/Story/*.tsc`, `ResGame.tsc`, `ResBGIGD.tsc`, `Input/input.PC`).

Notes:
- `wmtk.exec` runs the gameplay TSC interpreter (`exec_script`, 0x476580).
- `wmtk.exec_console` runs the console interpreter (`exec_console`/`sub_4546b0`);
  the `SetGame`/`AddGamePlayer`/`SwitchGameToMUlti` family only exists there.
- "Not registered" means the name is in `kTscCommands` but no handler was found in
  the analyzed registration tables (stale, typo, or external).

| Command | Handler | Exec | Usage | Description |
|---|---|---|---|---|
| `ACtivateGamePlayer` | 0x4c6370 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<world\> \<player\> | Console command: validates the world and a player slot (float arg, 1-4) and marks that game player active. Pairs with AddGamePlayer/ReMoveGamePlayer. |
| `ActivateCHEAT` | 0x737e90 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> | Looks up a cheat/purchase entry by name and activates it (extras/cheat system). |
| `ActiveTeleport` | 0x6a6640 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Stub/fall-through handler; no explanation recovered. |
| `AddArtefact` | 0x6aa6a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<item\> \<flag\> \<text-id\> | Registers a collectible artefact: item id, an unlock/collect flag, and a text/info id. |
| `AddCHAPter` | 0x6a9b10 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<number\> \<world\> \<character\> | Defines a chapter/menu entry: chapter id, sort number, world and default character. |
| `AddChampionShip` | 0x6ac120 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Registers a championship-ship extra; same slot layout as the other AddExtra* commands. |
| `AddCharacter` | 0x6aba50 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<character\> | Registers a playable character (e.g. P_WALLE) with the character data manager. |
| `AddChapterArtefactToFind` | 0x6aa160 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<artefact\> | Marks an artefact as collectible in a chapter. |
| `AddChapterImprovableMission` | 0x6a9be0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<world\> \<mission\> | Marks a mission as improvable/replayable for chapter progression. |
| `AddChapterMissionAdvancement` | 0x6aa020 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<world\> \<mission\> | Sets the mission that advances the chapter. |
| `AddChapterMissionOpen` | 0x6aa3e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<world\> \<mission\> \<state\> | Sets a chapter mission availability state (e.g. OPEN/WON). |
| `AddChapterMissionWon` | 0x6a9ea0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<world\> \<mission\> \<state\> | Marks a chapter mission as won/completed. |
| `AddChapterMovieIntro` | 0x6aa380 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<movie\> | Assigns an intro movie to a chapter. |
| `AddCharInPlayer` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddComboChampionship` | 0x6ac210 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Registers a combo championship extra; same slot layout as the other AddExtra* commands. |
| `AddExtraCHAMPIONSHIP` | 0x737830 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a championship extra (e.g. `AddExtraChampionship ChampCombo 565 7538 NONE MenuChampCombo`). |
| `AddExtraCHEAT` | 0x737920 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<ttdesc\> \<price\> [unlock-code] | Adds a purchasable/unlockable cheat extra; price -1 means unlock-by-code (see Extras.tsc). |
| `AddExtraMulti` | 0x737650 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a multiplayer/extra mode entry (e.g. `AddExtraMulti MultiRace 558 7593 NONE MenuMultiRaces`). |
| `AddExtraMovieClip` | 0x737ab0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<price\> \<flag\> | Adds a movie clip extra; argument layout inferred from commented Extras.tsc entries. |
| `AddExtraMovieStill` | 0x737bb0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<price\> \<flag\> | Adds a movie still extra (e.g. `AddExtraMovieStill Still01 5740 7553 200 HIREZ1`). |
| `AddExtraSolo` | 0x737740 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<desc\> \<flag\> \<menu\> | Adds a solo extra mode entry (commented examples in Extras.tsc). |
| `AddGamePlayer` | 0x4c6140 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<world\> \<player\> \<character\> [param] | Console command: registers a player slot (1-4) and character on a world; optional float param. Must go through exec_console. |
| `AddGameMovie` | 0x737db0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<tt\> \<chapter\> | Registers a game movie/cutscene extra with a text id and chapter number (Extras.tsc). |
| `AddInGameTextInfos` | 0x6a7180 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Adds in-game text/info entries; exact argument layout not fully recovered. |
| `AddIngameDiaLoG` | 0x6aa560 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Adds an in-game dialogue sequence; variable argument layout not fully recovered. |
| `AddLangDefine` | 0x6a7710 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<tt\> \<tsc-id\> \<wav-id\> \<mpeg-id\> \<lang\> | Defines a language/localization entry; lang names map to internal ids (see LangDef.tsc comment). |
| `AddLevel` | 0x6a92c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> \<short-name\> \<in-master 0/1\> \<desc-id\> [flag] | Registers a level/world with a short name, master-level flag, description text id and optional flag (see commented example in Levels.tsc). |
| `AddLevelDemoMenu` | 0x6abd70 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Registers demo-menu level entries; argument layout not fully recovered. |
| `AddLevelMenu` | 0x6abf00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<menu-world\> \<level-world\> \<text-id\> \<flag\> [characters...] | Adds a level entry to the mission-select menu with a text id, flag and optional player characters (menu.tsc). |
| `AddLevelMPEG` | 0x6a9450 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> \<mpeg\> | Associates an MPEG/movie with a level; argument order inferred from handler args. |
| `AddLevelRTC` | 0x6a94c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> \<rtc\> [flag] | Registers an RTC/cutscene for a specific level; exact flag semantics not recovered. |
| `AddLevelMenuRTC` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddMUSIC` | 0x6ac3e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world-or-ALL\> \<music\> | Associates a music track with a world or ALL worlds. |
| `AddMISSION` | 0x6a9070 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> \<mission\> [platform] [text-id] [points] ... | Registers a mission in a world; optional platform filter (ALL/WII/PS2/XBOX/MAC/PC) and reward/text ids (Levels/Chapters/Events/Extras .tsc). |
| `AddMpegMenu` | 0x6abd20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> | Adds an MPEG/movie menu entry; single name argument observed in handler. |
| `AddMISSIONPlayer` | — | — | — | Listed in kTscCommands but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `AddMultiGame` | 0x6ac8f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Registration pairing for this name was not reliable in the static dump; no explanation recovered. |
| `AddRTC` | 0x6ab940 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<scope\> \<rtc-path\> [flags...] | Registers an RTC (real-time cutscene/sequence). Scope is ALL or a world name; flags include PLAYER_MOVE, CAMERA_CAME, DONTSHUT, DEATHRTC, NOSKIP, NO_VIGNETTAGE, NO_MUSIC, NOFOG, NOASYNC, STRIPSTART, FORCE_VIBRATION, FREEZE_CAM_AT_END (Rtc.tsc). |
| `AddTextInfos` | 0x6a8dd0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Adds text/info entries (engine emits `AddTextInfos -1 %d`); exact layout not fully recovered. |
| `ALLOCGlobalMission` | 0x6a7270 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Resolves the global mission object and initializes it; used during mission setup. |
| `AskFailureMenu` | 0x6a86b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Requests the mission-failure menu; exact argument not recovered. |
| `AskMenuSave` | 0x6a8650 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Requests the save menu; exact argument not recovered. |
| `AskMenuType` | 0x6a8610 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg1\> \<arg2\> | Requests a menu of a given type; argument meaning not fully recovered. |
| `BackToMenu` | 0x6a6680 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Returns to the main menu via the game-logic agent. |
| `Be10000PtsRicher` | 0x737630 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Cheat: adds 10,000 points. |
| `Be5000PtsRicher` | 0x737620 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Cheat: adds 5,000 points. |
| `Be50000PtsRicher` | 0x737640 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Cheat: adds 50,000 points. |
| `BeRich` | 0x6a76d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Cheat: grants a large amount of points/money and related unlocks. |
| `BlindageFadeAfterRTC` | 0x6a7420 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Enables the post-RTC invulnerability/blindage fade flag. |
| `BlocFader` | 0x6a8360 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | [world] | Controls the screen bloc/fader effect; optional world argument. |
| `BuyAll` | 0x6a6a90 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Buys all shop items (calls the shop/purchase manager). |
| `CAMDebug` | 0x6a6600 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `CameraINFO` | 0x6a74f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug/diagnostic stub; no explanation recovered. |
| `CameraMouseControl` | 0x6a6620 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Toggles/controls camera mouse input; handler is a minimal stub in this build. |
| `CHANGEChapter` | 0x6a9ac0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> | Changes the current chapter. |
| `ChangeCurrentPerso` | 0x6a7440 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<perso\> [arg] | Switches the active persona/character, optionally with a second parameter. |
| `ChangeStartBase` | 0x6ac530 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<base\> | Changes the mission start base (used after player spawn setup). |
| `CheckAutoStart` | 0x6a6d60 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Checks whether a mission should auto-start. |
| `CheckUnlock` | 0x6a7260 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Checks the current unlock state. |
| `CheatNoRtc` | 0x6a6e40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | [ON|OFF] | Toggles the CHEAT_NO_RTC flag (skips RTCs). |
| `CLONEClassDone` | 0x6a7200 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Marks clone/class loading as done. |
| `CompleteObjectif` | 0x6a6e30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Returns success stub; no explanation recovered. |
| `ContinueAfterMission` | 0x6a6b40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Continues the post-mission flow; the argument is passed to the mission continuation helper. |
| `ConvertToQuat` | 0x6a6810 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<x\> \<y\> \<z\> [w?] | Converts rotation arguments into a quaternion (debug/math helper). |
| `DebugItemMgr` | 0x6a6ee0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DebugMC` | 0x6a6660 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DebugMenuBox` | 0x6a6a40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DebugNmyMgr` | 0x6a6f30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DebugWeaponCamera` | 0x6a6780 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DebugWhiteFade` | 0x6a6f40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug stub; no explanation recovered. |
| `DisableABILITIESForChapter` | 0x6a9e00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> | Disables chapter abilities (e.g. ABILITY_LASER). |
| `DisableDebugTools` | 0x6a7920 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Disables debug tools flag. |
| `DisableMusic` | 0x4c54a0 | — | — | Disables music. |
| `DPlayRtc` | 0x6a8b30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Direct-play RTC control; argument layout not fully recovered. |
| `DumpMemoryFile` | 0x6a6ca0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Memory dump helper; handler is a minimal stub in this build. |
| `EnableDebugTools` | 0x6a7910 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Enables debug tools flag. |
| `EnableNightmareDifficulty` | 0x6a99a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Enables nightmare difficulty. |
| `EndMENURessourceParsing` | 0x70ab00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Ends the menu resource parsing block. |
| `EndOfMission` | 0x6a6a80 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Ends the current mission. |
| `EndSTRIP` | 0x6a7530 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Ends the screen strip effect. |
| `ForceUnLock` | 0x6a7210 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<type\> \<name\> | Force-unlocks a mission/level/purchase by name; exact argument order not fully recovered. |
| `GotoDummyName` | 0x6ac680 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<dummy\> | Selects/uses a named dummy object for navigation/debug. |
| `GotoDummyTeleport` | 0x6a69e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Teleport-to-dummy helper; handler is a minimal stub in this build. |
| `HideInGameGUI` | 0x6aa9a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Hides the in-game GUI. |
| `I@SwitchGameToMUlti` | — | — | — | Not registered; this is the script-side prefix used when a mission emits `SwitchGameToMUlti \<world\> 2`. |
| `InfoMissions` | 0x6ab1b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Prints mission volume info (`Volume Mission %s_%d open:%d won:%d`). |
| `InitGameMgr` | 0x6a76b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Initializes the game manager (called from menu.tsc). |
| `InitLanguageMC` | 0x6a7080 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Initializes language for the menu/console. |
| `InputDefAdd` | 0x641dd0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<action\> \<device\> \<control\> [alt] | Adds an input binding definition (see Input/input.PC). |
| `KillFade` | 0x6a6720 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Kills/clears the current fade effect. |
| `KillHelicopter` | 0x6a6760 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Stub, leftover from CT Special Forces. |
| `KillPlayer` | 0x6a6cc0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Kills the player. |
| `KillRTC` | 0x6a8710 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<rtc\> | Kills/stops an RTC by name. |
| `LAUNCHMission` | 0x6a73d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<mission\> | Launches a mission by name. |
| `LEVELLoaded` | 0x6a9830 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Level-loaded notification hook. |
| `Load` | 0x6a8ac0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Load command; argument/exact behavior not fully recovered. |
| `LoadINPUT` | 0x641ce0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Loads input definitions; used with the InputDefAdd block. |
| `LoadMissionData` | 0x6a8490 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Loads mission data; argument layout not fully recovered. |
| `LoadRTC` | 0x4c6f70 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<rtc\> | Loads an RTC resource. |
| `MENUDEBug` | 0x70b6b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Stub; no explanation recovered. |
| `MENUDialog` | 0x70c610 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<x\> \<y\> \<w\> \<h\> | Opens a menu dialog at a normalized rect (ResGame.tsc/ResBGIGD.tsc). |
| `MENUEndDialog` | 0x70b640 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Closes the current menu dialog. |
| `MENUEndWindow` | 0x70aaa0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Closes the current menu window. |
| `MENUParseTSC` | 0x70b200 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Parses a menu TSC resource. |
| `MENUPlatform` | 0x70ab10 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<platforms\> | Restricts a menu definition to platforms (ALL/PS2/WII/XBOX/PC/MAC). |
| `MENUPropertyBackgroundImage` | 0x70b7a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<backgroundimage\> | Sets the background image. |
| `MENUPropertyBITMAP` | — | — | — | Not registered; likely a typo/legacy name (see MENUPropertyBitmap* commands). |
| `MENUPropertyBitmapColorAndStyle` | 0x70bfd0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<bitmapcolorandstyle\> | Sets bitmap color+style (`\<style\> \<texture\>`). |
| `MENUPropertyBitmapDim` | — | — | — | Listed in `kTscCommands` but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `MENUPropertyBitmapStyle` | 0x70c0b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<bitmapstyle\> | Sets the bitmap style name. |
| `MENUPropertyCOLOR` | 0x70ba50 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<color\> | Sets the color. |
| `MENUPropertyChecked` | 0x70bd20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<checked\> | Sets checked state (TRUE/FALSE). |
| `MENUPropertyConstantYSize` | 0x70ac70 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<constantysize\> | Keeps a constant Y size (TRUE/FALSE). |
| `MENUPropertyDisplayedItemCount` | 0x70ae40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<displayeditemcount\> | Displayed item count. |
| `MENUPropertyForceDisplayScrollBar` | 0x70b910 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<forcedisplayscrollbar\> | Force scroll bar display (TRUE/FALSE). |
| `MENUPropertyFrameAlignment` | 0x70be60 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<framealignment\> | Frame alignment. |
| `MENUPropertyGoToCriticalColor` | 0x70ae30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<gotocriticalcolor\> | Go-to critical color. |
| `MENUPropertyHorizontalScroll` | 0x70af00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<horizontalscroll\> | Horizontal scroll value. |
| `MENUPropertyHorizontalScrollTime` | 0x70af40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<horizontalscrolltime\> | Horizontal scroll time. |
| `MENUPropertyIgnoreScreenRatio` | 0x70acb0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<ignorescreenratio\> | Ignores screen ratio (TRUE/FALSE). |
| `MENUPropertyImage` | 0x70b980 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<image\> | Sets the image/bitmap name. |
| `MENUPropertyListItem` | 0x70aa20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<listitem\> | List item value. |
| `MENUPropertyLowerCaseForced` | 0x70b6e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<lowercaseforced\> | Force lowercase (TRUE/FALSE). |
| `MENUPropertyMAXValue` | 0x70b850 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<maxvalue\> | Max value. |
| `MENUPropertyMINValue` | 0x70b7f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<minvalue\> | Min value. |
| `MENUPropertyMoviePath` | 0x70b9f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<moviepath\> | Sets the movie path. |
| `MENUPropertyOverPossibleWithMouse` | 0x70acf0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<overpossiblewithmouse\> | Allows mouse-over (TRUE/FALSE). |
| `MENUPropertyOverPossibleWithPAD` | 0x70ad30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<overpossiblewithpad\> | Allows pad-over (TRUE/FALSE). |
| `MENUPropertySHADOW` | 0x70bb60 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<shadow\> | Text shadow (TRUE/FALSE). |
| `MENUPropertySrollable` | 0x70bcb0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<srollable\> | Scrollable flag (TRUE/FALSE). |
| `MENUPropertyStateVisibility` | 0x70b0d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<statevisibility\> | Sets per-state visibility. |
| `MENUPropertySTEPValue` | 0x70b8b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<stepvalue\> | Step value. |
| `MENUPropertySmallFont` | 0x70bc40 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<smallfont\> | Use small font (TRUE/FALSE). |
| `MENUPropertyText` | 0x70bd90 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<text\> | Sets the text/text-id of the current menu window. |
| `MENUPropertyTextAlign` | 0x70af70 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<textalign\> | Sets text alignment (LeftAligned/CenterAligned/RightAligned). |
| `MENUPropertyTextScale` | 0x70aed0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<textscale\> | Sets text scale (float). |
| `MENUPropertyTextSTYLE` | 0x70be00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<textstyle\> | Sets the text style name. |
| `MENUPropertyUpperCaseForced` | 0x70baf0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<uppercaseforced\> | Force uppercase (TRUE/FALSE). |
| `MENUPropertyUFlipped` | 0x70adb0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<uflipped\> | U-flip (TRUE/FALSE). |
| `MENUPropertyVFlipped` | 0x70ad70 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<vflipped\> | V-flip (TRUE/FALSE). |
| `MENUPropertyVerticalAligned` | 0x70ac30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<verticalaligned\> | Vertical alignment. |
| `MENUPropertyVisible` | 0x70adf0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<visible\> | Sets visibility (TRUE/FALSE). |
| `MENUPropertyWaitingStyle` | 0x70c1d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<waitingstyle\> | Waiting style name. |
| `MENUPropertyWindowed` | — | — | — | Listed in `kTscCommands` but no matching registered command was found; likely stale, a typo, or handled outside this dispatcher. |
| `MENUSTyleTextStruct` | 0x70c390 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<params\> | Defines a text style structure; parameter layout not fully recovered. |
| `MENUStyleBITMAP` | 0x70c930 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<params\> | Defines a bitmap style; parameter layout not fully recovered. |
| `MENUStyleBitMapColor` | 0x70c880 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<params\> | Defines a bitmap color style; parameter layout not fully recovered. |
| `MENUStyleBox` | 0x70c2c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<params\> | Defines a box style (e.g. `MENUStyleBox box_background_ig INT_BOXBASE r255g255b255a255`). |
| `MENUStyleTextScroll` | 0x70c170 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<name\> \<params\> | Defines a text-scroll style; parameter layout not fully recovered. |
| `MENUUpdate` | 0x70c7f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Updates menu state. |
| `MENUWindow` | 0x70b3f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<type\> \<name\> \<x\> \<y\> \<w\> \<h\> | Opens a menu window of the given type/name at a normalized rect. |
| `MissionExtrasInfo` | 0x6a8e30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | MULTI \<world\> \<mission\> \<id\> \<char1\> [char2] \|\| CHAMP \<world\> \<mission\> \<id\> \<char\> | Declares extra-mode mission metadata (MULTI co-op or CHAMP championship) linking world/mission/text id and characters. |
| `MissionManagerEnemyAttackPlayer` | 0x6aa950 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Mission-manager enemy-attack-player control; argument layout not fully recovered. |
| `MuteSounds` | 0x6a66e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Mutes sounds. |
| `NoBackOmniInRtc` | 0x6a6d00 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | RTC flag: disables the omnidirectional background sound. |
| `NoFadeAndStrip` | 0x6a6f60 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Disables fade/strip behavior for the current sequence. |
| `PackUnPackSaveBuffer` | 0x6aa800 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Packs/unpacks the save buffer (test/utility command). |
| `PauseConsole` | 0x6a67c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Pauses the console. |
| `PersoSPEED` | 0x6a7510 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<speed\> | Sets persona/movement speed parameter. |
| `PlayLevel` | 0x6a9590 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> [arg2] [arg3] [arg4] | Loads/plays a level; emitted forms include `PlayLevel %s %s` and `PlayLevel %s %s NONE %s`. |
| `PlayLevelMulti` | 0x6a7290 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> \<char1\> [char2] ... | Loads a level with multiple player characters (native co-op spawn path; always reloads the level). |
| `PLAYChapter` | 0x6a96e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> | Plays a chapter. |
| `PlayLevelMUSIC` | 0x6a8d50 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Plays level music; argument layout not fully recovered. |
| `PlayerPP` | 0x6a99c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Player post-process/parameter command; argument layout not fully recovered. |
| `REMOVEOldLevel` | 0x6a7330 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Removes the old level. |
| `REsetGame` | 0x4c6a10 | `wmtk.exec_console` (console interpreter, sub_4546b0) | — | Resets the game state. |
| `RESETTextAdd` | 0x642920 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Adds reset text; argument layout not fully recovered. |
| `RemapTextAdd` | 0x642860 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Adds a text remap entry; argument layout not fully recovered. |
| `ReMoveGamePlayer` | 0x4c62c0 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<world\> \<player\> | Console command: removes a player slot (float arg, 1-4) from a world. |
| `RemoveAllDialogs` | 0x70b600 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Removes all dialogs. |
| `SAVEGame` | — | — | — | Not registered; a `Save` command exists separately in the game-side table. |
| `SayStartingDiaLoG` | 0x6a8c20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Says/starts a dialog line; argument layout not fully recovered. |
| `SEEStartedMission` | 0x6a6b10 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug/see-started-mission helper. |
| `SEERunningMission` | 0x6ab090 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug/see-running-mission helper. |
| `SeeEnemies` | 0x6a89d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug: shows enemies. |
| `SeeRTC` | 0x6a6b30 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Debug: shows RTC state. |
| `SetAIDifficulty` | — | — | — | Not registered; no matching command found in the analyzed tables. |
| `SetAutoCompletion` | 0x6a6b90 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Sets auto-completion behavior; argument layout not fully recovered. |
| `SetBOrderMargin` | 0x6a6a60 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<margin\> | Sets the border margin. |
| `SetBlackScreen` | 0x6a66a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<flag\> | Sets the black-screen flag. |
| `SetChapterAsBonus` | 0x6aa2b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> | Marks a chapter as bonus. |
| `SetDefaultMissionValues` | 0x6ab5e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Sets default mission values; argument layout not fully recovered. |
| `SetDefaultRatio` | 0x6a7930 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<ratio\> | Sets the default aspect ratio (`16/9` or `4/3`). |
| `SetGame` | 0x4c6010 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<world\> \<players\> \<agent\> | Console command: sets the game world, player count (1-4) and camera/logic agent name (default CameraAgent_Z). |
| `SetGameLogicAgent` | 0x6a8240 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<agent\> \<type\> | Sets the game logic agent (e.g. `SetGameLogicAgent %s GameLogicAgent_G` / `MenuLogicAgent_G`). |
| `SetGameTSCFolder` | 0x6a65b0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<folder\> | Sets the TSC folder path. |
| `SetInitLASERForChapter` | 0x6a9d20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<value\> | Sets initial LASER value for a chapter. |
| `SetInitLIFEForChapter` | 0x6a9d90 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<chapter\> \<value\> | Sets initial LIFE value for a chapter. |
| `SetLanguageAuto` | 0x6a8cd0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Sets language automatically. |
| `SetLightLevel` | 0x6a6ef0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<level\> | Sets the light level. |
| `SetLoadingDraw` | 0x6a70a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Controls loading-screen drawing; argument layout not fully recovered. |
| `SetRtcFatherDummy` | 0x6a7660 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<dummy\> | Sets the RTC father/dummy object. |
| `SetSPLIT` | 0x6a9520 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<world\> | Emits `SwitchGameToMUlti \<world\> 2` through the console interpreter (split-screen helper). |
| `Show3DArrow` | 0x6ac5a0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Shows a 3D arrow; argument layout not fully recovered. |
| `SoundINFO` | 0x6a74d0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Sound diagnostic stub; no explanation recovered. |
| `StackPlayRtc` | 0x6a73f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Stacks/plays an RTC; argument layout not fully recovered. |
| `STARTMission` | 0x6a6ad0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<mission\> | Starts a mission. |
| `StartDrawLoadingBitmap` | 0x6a7060 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Starts drawing the loading bitmap; argument layout not fully recovered. |
| `StartFadeFromBlack` | 0x6a7590 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Starts a fade-from-black effect. |
| `StartFadeToBlack` | 0x6a75e0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<arg\> | Starts a fade-to-black effect. |
| `StartMENUDefinition` | 0x70a9c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Begins a menu resource definition block. |
| `StartSTRIP` | 0x6a7560 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Starts the screen strip effect. |
| `StopPreventMusic` | 0x6ab060 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Stops the prevent-music flag. |
| `SwitchCameraUser` | 0x4c6760 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<args\> | Switches the camera user; argument layout not fully recovered. |
| `SWitchEnemies` | 0x6a6d20 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Switches enemies; argument layout not fully recovered. |
| `SwitchGameToMUlti` | 0x4c6570 | `wmtk.exec_console` (console interpreter, sub_4546b0) | \<world\> \<count\> | Console command: switches a world to multi-player mode with the given player count (argc==3). |
| `TeleportToMission` | 0x6a8830 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<mission\> | Teleports to a mission. |
| `TestBackUp` | 0x6aa710 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Test/backup helper; no explanation recovered. |
| `TestFreeCollect` | 0x6a79c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Test/free-collect helper; no explanation recovered. |
| `UnFragmentGame` | 0x6a8750 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Un-fragments the game state. |
| `UnlockAll` | 0x6a6db0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Unlocks everything (cheat). |
| `UnlockAllAbilities` | 0x6a6d80 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Unlocks all abilities (cheat). |
| `UnlockAllChapters` | 0x6a6da0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Unlocks all chapters (cheat). |
| `UnlockNeed` | 0x6a7150 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<TYPE\> \<ENTITY\> ... | Declares unlock requirements as TYPE/ENTITY chains (heavily used in Events.tsc). |
| `UnlockPlayMission` | 0x6a70f0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Unlocks/plays a mission; argument layout not fully recovered. |
| `UnlockRTC` | 0x6a7110 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<args\> | Unlocks an RTC; argument layout not fully recovered. |
| `UnlockShop` | 0x6a6de0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Unlocks the shop (cheat). |
| `UnlockTT` | 0x6a7130 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | \<tt\> \<TYPE\> \<name\> \<flag\> \<tt2\> | Unlocks a text/thing entry by type (LEVEL/PURCHASE/...) and name (see Extras.tsc). |
| `UnMuteSounds` | 0x6a66c0 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Unmutes sounds. |
| `UpdateINPUTS` | 0x6a6710 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Updates input state. |
| `VOID` | 0x6a7170 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | No-op/void command. |
| `WinCurrentMission` | 0x6a8950 | `wmtk.exec` (gameplay TSC, exec_script 0x476580) | — | Marks the current mission as won. |
