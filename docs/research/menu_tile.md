# Main-menu "Multiplayer" tile: prior art, feasibility and architecture (build 40444)

Status: research and proposal (documentation only, no code). Target game: *Transport Fever 3* build **40444** (GOG, Windows x64). Decision: `D-102` (`docs/DECISIONS.md`). Task: `PROGRESS.md` §4, task 11.

Update 2026-12-06: probes M1 and M2 (§7) were done statically, from the game's own Teal sources and from Ghidra (no game run). Results: `docs/re_notes/menu_lua_load_40444.md`. They confirm the hook route (§3.2) and change four points of the design: the lobby must be drawn inside the replaced `MainPage` (§4.2, §4.6), the start barrier needs a `ProgressPage` replacement (§4.5), `app.refreshMods()` is called by the game's own page on every mount (§4.6), and the chunk reaches `lua_load` as transpiled Lua text on the first load and as cached bytecode afterwards (§3.2).

Tags used in this document:

- **[STAT]** read in files or source code. For third-party projects this proves what their code does at the pinned commit, not that it works on our GOG build 40444; every such claim that the design relies on is repeated as **[TO VERIFY]** in §7.
- **[GAME]** observed in a running game and already recorded in this repository (`docs/spike_40444.md`, `docs/re_notes/`). Nothing in this document is a new in-game observation.
- **[HYPOTHESIS]** inference or design proposal.
- **[TO VERIFY]** needs the game files or a running game; collected as a checklist for the local agent in §7.

Pinned sources (read 2026-12-06):

| Project | Licence | Commit | Use here |
| :--- | :--- | :--- | :--- |
| MPFever, `github.com/dkdknight/MPFever` | GPL-3.0-or-later (versions after 0.4.5; `NOTICE.txt`) | `a9e75db` (0.9.7, 2026-11-24) | may be adapted with attribution (D-57) |
| TPF3-MP, `github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod` | MIT | `6c63639` (2026-11-22) | may be adapted with attribution (D-53) |

FeverLink3 and SwiftFever were not consulted (D-57). No code was copied for this document; if implementation copies code, the file header and `THIRD_PARTY_LICENSES.txt` carry the attribution (`AGENTS.md` §1). Searches of the public web found no official documentation of a main-menu extension point (the Transport Fever 3 wiki start page does not mention one; the modding manual page could not be fetched), so everything below about the menu comes from the two projects and from our own records.

## 1. Summary

1. **A tile on the main menu is feasible without any launcher, but not through the normal mod mechanisms.** The main menu runs in its own Lua/React state that does not load mods and has no mod extension point. Both existing projects inject their menu code from native code: they hook the engine's `lua_load` or its Lua loader and run Lua in that state **[STAT]**.
2. **That state is the privileged one.** MPFever's menu page calls `api.modhub.*` (subscribe, install state) and `app.loadGame` directly from it **[STAT]**. This agrees with the static finding in `docs/research/mod_sync.md` (PR 67) that `CMenuUI` runs with `privileged = 1` and `CGameUI` with `privileged = 0`. So the menu page is the right place for mod checking, Mod Hub downloads and the load.
3. **MF3 already has the native half.** `version.dll` loads `mf3_bridge.dll` before the game's entry point, the Lua <-> C++ channel (`os.getenv` IPC) exists, and the resolver conventions (no byte signatures, string-anchored, fail-closed) are in place. What is missing is one new hook target (`lua_load`, §2.2), a menu-side Lua file and a lobby controller in the bridge.
4. **The lobby has to exist before the world.** Today the session starts only after a world is running (`D-85`, `WorldStartGate`) and the bridge's pump is driven by hooks that fire only in a world (`Update` is not called in the menu **[GAME]**). A lobby in the menu therefore needs `net/` changes (§5); they are written as requirements for the external agent.
5. **The load can double as the start barrier.** The game's own loading page calls `app.setWaitForStartReadyGame()` before `app.loadGame`, and the world then waits for `app.startReadyGame()` **[STAT]**. Both players can load, report ready, and be started together by the host.
6. **Nothing here changes lockstep.** Determinism, resync and the command bridge are untouched; the tile only replaces how a session is set up (`config.txt` `sync=` stays as the automation and fallback path).

## 2. Prior art

### 2.1 MPFever (a9e75db)

| Question | Finding | Source |
| :--- | :--- | :--- |
| How is the tile added? | The native module patches the **menu's Lua source while it is loaded**: its `lua_load` detour recognises the chunk name ending in `gui/menu/main_menu.tl` and feeds the engine a reader that first returns one extra statement, then the original file. The statement is `pcall(require, "mpfever_1::/mpfever_menu.lua")`, followed by restoring `_ug_filePathRequireStack` and `_currentModIdTr` if the require fails (a failed require left the mod on the stack and the game's own `::/gui/...` requires then looked in the mod's folder and crashed). Precompiled chunks (first byte `0x1B`) are left alone. | `native/mpfever_native.cpp` (section "multiplayer page in the game's main menu": `LuaLoadDetour`, `MenuReaderFn`, `MENU_PREFIX`) **[STAT]** |
| How is `lua_load` found? | A 16-byte function prologue matched uniquely in the image, with a hard-coded RVA as a hint for known builds. MF3 may not use byte signatures in code (`AGENTS.md` §2.3); the bytes are a map for Ghidra only (§7, M2). | `native/mpfever_native.cpp` (`P_LUA_LOAD`, `SelectBuild`) **[STAT]** |
| How is the module itself loaded? | A `winhttp.dll` proxy placed in the game folder (the game imports `WINHTTP.dll`). The launcher `MPFever.exe` sets `MPFEVER_DIR` and starts the game with `--script mpfever_1::/mpfever_auto.lua`; the native module is inert without that variable. | `native/winhttp_proxy.cpp`, `launcher/Core.cs` **[STAT]** |
| What does the menu file do? | It catches the id of the `MainPage` recipe by wrapping `api.gui.react.detail.makeRecipeId`, then installs a replacement in `_react.recipeReplace[id]`. The replacement draws the original page (`_react.originalRecipeFn[id]`) inside a `FloatingLayout` and floats a "Multiplayer" `CardButton` (the game's `small-rectangle-card` class, `menu_icon_react_util.makeCardLabelBottomComponent`) next to the game's cards. Clicking it swaps in `MPFeverPage` (built from the game's `makePage`, `makeMainOuterCard`, `makeTabAnalogue`, tile lists). The page has a Host tab (the player's savegames as tiles), a Join tab (address) and a session view (lobby, progress). | `mod/mpfever_1/content/mpfever_menu.lua` **[STAT]** |
| How is the card positioned? | In the game's 1920 x 1080 layout units, centred like the game's cards; constants (cards 794 x 314 and 391 x 151, rows 1205 x 324, card 316 x 181) are derived from `main_menu.css.lua` and `main_menu_sizes.lua`. Earlier versions put it in the top-left corner, where it covered the game's own lines. | same file, `cardPlace` **[STAT]** |
| How does the menu talk to the rest? | Two small text files in a session folder (`menu_req.txt` written by the menu, `menu_state.txt` written by `MPFever.exe`), because the networking lives in the external launcher process. The menu file reads `package.loaded.io` and `os.getenv`. | same file, header comment **[STAT]** |
| Mod Hub | `api.modhub.getBackendIdForSource("mod.io")`, `isInitialized`, `getCapabilities`, `getUserInfo` (signed in?), `getModInstallState`, `getModSubscriptionState`, `subscribeModAsync(backend, SubscribeModRequest.new(ModId{value}), cb)`; all called from the menu state. The Mod Hub id of a mod is asked only for mods that `ModRep:exists`, because asking for an unknown mod makes the engine assert slowly (`ModRep.cpp:338`; a player with 370 mods froze the page, issue #92). The source contains no call to `app.refreshMods` or `restartModBackendAsync`. | `mpfever_menu.lua` (`hub.*`, `modHubId`) **[STAT]** |
| Menu to world | `app.loadGame(id, false, details)`. The id is `api.type.SavegameId.new()` with `path`, `saveGameName`, `saveGameNamespace`; `details = api.type.SaveGameDetails.new(info)` from `app.getSavegameInfo(id)` (asynchronous). `details.mods` is rebuilt: MPFever's own mod is appended if the save lacks it, missing DLCs may be dropped, the host's personal mods are handled. The savegame folder comes from `app.getUserDataFolder()` + `/save` because `SaveGameInfo.path` is empty (issues #76, #80). | `mpfever_menu.lua` (`loadSave`, `noteSaveDirs`), `mpfever_auto.lua` (`loadPending`) **[STAT]**; RESEARCH.md line 315 |
| "Press a key" screen | The application script polls `app.isWaitForStartReadyGame()` and `app.getProgressMonitor():getProgress() >= 1`, then calls `app.startReadyGame()`. A language change restarts the UI and stops the `--script` state (issue #103), so the menu page runs the same loader as a fallback (`menuTick`) after 6 s. | `mpfever_auto.lua` (`startWhenReady`), `mpfever_menu.lua` (`autoWait`) **[STAT]** |
| Pitfalls recorded by the authors | The game's GUI Lua forbids new globals (a script creating one made the menu rebuild every 6 s); a release-notes window left open over the main page stays over the loaded game and must be closed before the load; the lobby must open by itself when a session starts without the page. | `mpfever_menu.lua`, `docs/RESEARCH.md` **[STAT]** |
| Supported builds | README: 40425, 40423, 40420. The code also handles "Steam's 40444 of 2026-11-19" for several readings, so 40444 is not foreign to it, but the README does not list it. Whether the tile works on **GOG 40444** was not tested by us. | `README.md`, `native/mpfever_native.cpp` **[STAT]** |

Cost of the approach for MPFever: an external `MPFever.exe` is mandatory (it owns the network, the game start and the environment variable). MF3 does not need that, because the network is already inside the DLL.

### 2.2 TPF3-MP (6c63639, MIT)

| Question | Finding | Source |
| :--- | :--- | :--- |
| Which routes were tried? | (1) A mod's own copy of `gui/menu/main_page.tl`: **not applied**, the game's `::/` files win until a game is loaded and "the menu has no mod extension point either". (2) `--script` pointing at a copy of `main_menu.tl`: it is a startup script runner (`Lua_Core`) that exists before any menu; `_react.builtin` was empty and `react.lua` failed. (3) A hook at the game's Lua loader: **works**. | `docs/LOBBY.md` "What the game allows" **[STAT]** |
| How does route 3 work? | The hook detours the body of `resolveutil.loadfile` (a C++ lambda in `framework/lua/Loader.cpp`), reads the `lua_State` from the closure, and runs a short chunk (`lua_load` + `lua_pcallk`) that wraps the Lua function so a request for the game's `gui/menu/main_page.tl` is answered with a **complete modified copy** of that file from the mod. | `docs/LOBBY.md` "How it works" **[STAT]** |
| Why this is not preferred | The mod carries a copy of a game file with marked edits that must be regenerated after every game patch (`tools/lobby/make_main_page.py`). Redistributing game source files is also undesirable for a public repository. MPFever's recipe replacement needs no copy of any game file. | same **[STAT]** |
| Arming order | The game loads its main menu within seconds of starting, so the entry must be armed first; the launcher starts the game suspended. Without that the entry was sometimes missing. MF3's proxy loads `mf3_bridge.dll` before the entry point (`game_bridge/src/dllmain.cpp`), which satisfies this. | `docs/LOBBY.md` "Before the game runs" **[STAT]** |
| Running Lua in a menu state | `RegisterAppUsertypes` is the one function that gives a Lua state its `app` table, for the menu's states and the in-game GUI's; on build 40444 it takes five arguments (`lua::State&`, `UI::CMenuUI&`, `std::function<bool()> const&`, `bool`, and a `std::weak_ptr<bool const>` by value, the last read from the RTTI names of its lambdas; TPF3-MP's `shared_ptr` does not match this build **[STAT]**, `docs/re_notes/menu_lua_load_40444.md` §3.3). The hook calls the original, then runs a chunk in that state through `lua_load`/`lua_pcallk`. Static findings: it is named by an assertion string, it is the only function referencing `getProgressMonitor`, `setWaitForStartReadyGame`, `isWaitForStartReadyGame`; its callers include `CMenuUI::SetupAppScriptInterface` and `ScriptComponentRoot::ReloadInterfaces`. Menu states are used on the main thread. | `docs/HOOKS.md` "Loading from the main menu"; `investigation/TPF3_MENU_JOIN_2026-09-30.md` §2-3 **[STAT]** (checked on build 40408, partly 40444) |
| Loading from the menu | Every menu path builds `SavegameId` and calls `app.loadGame(id, isMapEditor, info)`. The game's loading page calls `app.setWaitForStartReadyGame()` first, then `app.loadGame`; its Start button shows when loading is done and `isWaitForStartReadyGame()` is true, and its click is `app.startReadyGame()`. Without `setWaitForStartReadyGame` the world starts by itself. The menu switches to the loading page by itself when `app.getProgressMonitor():getTask() ~= ""`. | investigation §1 (`progress_page.tl` 105-117, `main_menu.tl` 566-569, `api/tealdef/app.d.tl` 177-184) **[STAT]** |
| Knowing whether a world is loaded | `CMenuUI::m_game` (set by `StartGame`, cleared by `StopGame`) and `CMenuUI::m_loadGameResult`; read through a test inside `CMenuUI::DoStep` (assertion string `UI::CMenuUI::DoStep`, `menuui.cpp`). The progress monitor is **not** queried from native code because its lock can be held by the loader. | `docs/HOOKS.md` **[STAT]** |
| React constraint | The game's react layer asserts and closes the game when a node's recipe changes between draws (`oldNode->recipeId == newNode->recipeId`); `pcall` cannot catch it. Replacements must return the same recipes with other parameters. | `docs/LOBBY.md` "The room's save and mods" **[STAT]** |
| Their menu design | Cards in a column, a top-bar button, a page with tabs (Room, mods, personal mods), ready marks, per-mod state tiles (as the game's mod selector draws them), Copy invite. Host picks the save and its mods on the game's own Load Game page (helpers swapped for the duration of the pick). The pause menu has no entry (one more game file to carry over on every patch). | `docs/LOBBY.md` **[STAT]** |

### 2.3 What the two projects agree on

| Point | Evidence |
| :--- | :--- |
| Normal mod mechanisms do not reach the main menu (no auto-loading of mods, no extension point, `--script` is the wrong state). | both **[STAT]** |
| Native Lua injection at `lua_load` / the loader is the working way in, and has to be armed before the menu loads. | both **[STAT]** |
| Mod files are nevertheless reachable from the menu state by an explicit `<modId>::/file` path (`require("mpfever_1::/mpfever_menu.lua")`, `tpf3mp_1::/gui/menu/...`), without the mod being active in a world. | both **[STAT]**, reported by the authors as working |
| The menu state is privileged: `api.modhub`, `app.loadGame`, `app.findAllSavegames`, `app.getSavegameInfo` are usable there. | MPFever **[STAT]**; `mod_sync.md` (static, PR 67) |
| The world should be started by the game's own start-ready mechanism, not skipped. | both **[STAT]** |

Reconciliation with our own record: `docs/spike_40444.md` §11 shows that the `--script` state receives `mainMenuReady`, runs `update` in the menu, and can call `app.loadGame` **[GAME]**. TPF3-MP's finding that `--script` runs "before any menu" with an empty `_react.builtin` is about the UI, not about `app`; the two statements do not conflict. The `--script` state is therefore usable for non-UI work but not for the tile, and it needs a command-line argument we cannot add without a launcher; the design does not depend on it.

## 3. What MF3 has today and what the bridge could do

### 3.1 Existing pieces (PR 37 branch)

| Piece | State | Relevance |
| :--- | :--- | :--- |
| `version.dll` proxy loads `mf3_bridge.dll` before the game's entry point | works **[GAME]** | arming order is satisfied |
| `os.getenv` IPC (`__MF3_IPC_v1__:<len>:<body>`, `lua_ipc`, `os_hooks`, `mf3_native.lua`); routes `resync.*`, `cmd.*`, `auto.log:` | works in the game's UI and `--script` states **[GAME]** | reused by the menu page. The hook sits at the call sites inside the game's `os.getenv` implementation, which is shared by all Lua states **[HYPOTHESIS]**; to confirm for the menu state (M4) |
| In-game window `mod/mf3_ui_1` (Teal, `react-plugin ::ModEntryPointExtension`) | status and manual resync only; Host/Join come from `config.txt` (`sync=host\|join`, `sync_port`, `sync_address`); opens according to stdout, appearance not inspected **[GAME]** (D-81) | stays as the in-game status window |
| `ModEntryPointExtension` runs only in a world, not in the menu | **[STAT]** (D-64, `UI_DESIGN.md` §1) | explains why D-64 could not host Host/Join; the loader hook is the way around it |
| `mod/mf3_bridge` `react-replacement-config` wrap of `api.cmd` in the game's UI state | wraps commands before `CommandList::Add` | unrelated to the menu state; shows that `res.lua` replacements are an in-game mechanism |
| Session lifetime: one loaded world = at most one session; start after `Update` calls arrive for >= 1 s (D-85, `WorldStartGate`) | works with the PR 50 fixes **[GAME]** | the lobby session must start earlier and hand over to this gate |
| `Update` is not called in the menu; the world counter stays readable in the menu | **[GAME]** (`session_lifecycle_40444.md` §2) | the bridge cannot pump a lobby from `Update` |
| Handshake hashes (`hook_set_sha256`, `mod_set_sha256`, `save_sha256`; D-83) computed by the bridge; `HELLO_REQ` rejects on mismatch | works | lobby needs the same hashes, but as lobby status instead of a connection reject (§5, R2) |
| Mod manifest (`mod_collect`, `core/modset`) | covers game, DLC and user folders only; no `mod.io` folder, no `staging_area` (`mod_sync.md` §8) | prerequisite for the lobby's mod check (task 9) |
| `mf3_auto` driver (`--script`), `app.loadGame` from the menu | works **[GAME]** | proves the load call; not the tile |

`docs/UI_DESIGN.md` line 80 ("UI in the main menu is impossible") is correct for `ModEntryPointExtension` and superseded for the loader hook.

### 3.2 New native hook: where the menu Lua can be entered

All candidates resolve at runtime, `count == 1`, fail-closed (no tile, normal menu, `config.txt` path unchanged).

| Candidate | Anchor without byte signatures | Effort | Notes |
| :--- | :--- | :--- | :--- |
| **A. `lua_load` prefix injection** (MPFever method), recommended | Lua 5.2.2 is statically linked. `luaB_load` is the only user of the reader that returns the error string `"reader function must return a string"`; the instruction that takes that reader's address is followed by a call to `lua_load`. Confirmed in Ghidra (M2): the string, the reader function and the `lea` of it each have one code reference, the next `call rel32` is `lua_load`, and `lua_load` has exactly four direct callers (`luaB_load`, `luaL_loadbufferx`, `luaL_loadstring`, `luaL_loadfilex`). The game's own loaders call `luaL_loadbufferx`, not `lua_load` directly. **[STAT]**, recipe in `docs/re_notes/menu_lua_load_40444.md` §6 | one hook, about the size of `makeseed` | smallest surface; patches only `gui/menu/main_menu.tl`; same technique in MPFever 0.9.x. On the first load the chunk is the Lua text that `base/tl.lua` produced from the Teal source (the chunk name is passed through unchanged); later loads of the same path come from an in-memory bytecode cache that already contains the prefix, so the hook must be armed before the first load **[STAT]** |
| A'. `luaL_loadbufferx` prefix injection | same chain, the call in `luaB_load` before the `=(load)` branch; five direct callers | one hook, no reader wrapping (the combined buffer only has to live until the call returns) | alternative signature `(L, buff, size, chunkname, mode)` with the same coverage of the game's loaders **[HYPOTHESIS]**; skip buffers starting with `0x1B` (cached bytecode) in either variant |
| B. `RegisterAppUsertypes` + a chunk run via `lua_load`/`lua_pcallk` (TPF3-MP method) | named by an assertion string, five arguments on 40444 (shared_ptr by value on the stack) | needs three engine entry points plus an ABI detail | gives a state with `app` for every UI state; more than the menu needs |
| C. Loader lambda (`framework/lua/Loader.cpp`) | assertion path string | medium | needs a full copy of a game file in the mod (§2.2); rejected |

Hot path: the detour runs for every chunk of every Lua state on every thread, so the fast path must be a suffix comparison on the chunk name with no allocation or lock; the chunk-name form (probably `::/gui/menu/main_menu.tl`) is **[TO VERIFY]** in M3. `gui/menu/main_menu.tl` has exactly one reference in the executable, in `UI::CMenuUI::CreateReactMenu`, which can serve as an optional anchor for menu (re)creation (M9).

Optional addition (not needed for the first milestone): a hook on `UI::CMenuUI::DoStep` (string `UI::CMenuUI::DoStep` / `menuui.cpp`, **[STAT]** per TPF3-MP) would give a main-thread tick in the menu and a "world loaded" test (`m_game`). It is the alternative to a dedicated I/O thread for pumping the lobby (§5, R4).

**Config flag:** `menu_tile=1` in `config.txt`, default off until the probes of §7 pass (`AGENTS.md` §5.9); the flag becomes default-on in the decision that follows the first successful in-game test.

## 4. Proposed architecture

### 4.1 Components

```text
 game process (one per player)
 +--------------------------------------------------------------------------------+
 | main-menu Lua/React state (privileged)                                          |
 |   gui/menu/main_menu.tl  <- prefix injected by mf3_bridge (lua_load detour)     |
 |      require("<mf3 mod>::/mf3_menu.lua")  (Teal source -> generated Lua)        |
 |        - "Multiplayer" card on MainPage (recipe replacement)                    |
 |        - pages: Host, Join, Lobby, Options                                      |
 |        - Mod Hub subscribe/poll (api.modhub), ModRep checks                      |
 |        - app.getSavegameInfo / setWaitForStartReadyGame / loadGame / startReady |
 |             |  os.getenv IPC: lobby.* routes (poll ~5 Hz, intents)              |
 | mf3_bridge.dll                                                                  |
 |   LobbyController (new): listener / connection, manifest, hashes, state         |
 |   net session objects (net/, owned by the external agent), existing sync/       |
 |             |  TCP, one connection (docs/PROTOCOL.md)                           |
 +-------------|------------------------------------------------------------------+
               v  second game process
 world (after load): mf3_ui_1 status window, mf3_bridge/mf3_resync scripts, lockstep
```

The lobby **state lives in the bridge**, not in Lua. The menu state is rebuilt on a UI restart (language change, issue #103 in MPFever) and every time the player returns to the menu; the page re-reads the state through IPC and shows the current phase.

### 4.2 Tile and pages

- **Where the lobby is drawn (M1).** Inside the replacement of the `MainPage` recipe, with its own state, not on a page name of its own: the game's `setPage` maps an unknown page name to mod-management mode `Disabled` (no Mod Hub downloads) and falls back to drawing `MainPage`, and only the logical page `Main` (of the pages with the card grid) gets `Full` (`docs/re_notes/menu_lua_load_40444.md` §2.4, §2.6). The page does not call `setPage` for its own sub-pages.
- **Card.** A `CardButton` on `MainPage`, placed with the game's own layout constants (they live in the game's Teal; we read them at run time from the same `commonParams` the page receives instead of hard-coding where possible, with MPFever's numbers as the fallback) **[TO VERIFY]**. Label "Multiplayer", live subtitle from the bridge (idle, hosting, connected, loading).
- **Host page.** The player's savegames as tiles (`app.findAllSavegames(app.SaveGameNamespace.getSavegame())`, hide `autosave_*` and `crash_*` by default), player name, port, session options (pause policy, autosave interval, auto resync). Selecting a save calls `app.getSavegameInfo` and builds the manifest from `info.mods` (load order), `info.metadata.gameModDescs` (source, name) and `info.modParams` (including the base-game key `""`). This also answers open item `N1` of `docs/MOD_SET.md` for the host without parsing `.sav` files.
- **Join page.** Address, port, player name, **Connect**.
- **Lobby page.** Players and ready marks, the selected save (picture, name, date), the mod list with a state per mod (match, missing, hash differs, local, downloading), progress, **Ready** / **Start** (host), **Leave**. Texts in English at first (font coverage is unknown, as in D-81).
- **Options page.** Everything that is now in `config.txt` for sessions (`sync_port`, `autosave`, `auto_resync`, determinism flags remain in `config.txt`).
- **Prior-art pitfalls to build in from the start:** no globals in the menu state; the prefix restores the require stack when the mod file fails; the page keeps recipe identity stable between draws; close the release-notes window before loading; no per-frame Mod Hub queries for unknown mods; every Lua call to the bridge is non-blocking and wrapped in `pcall`; draw an error line instead of failing when an expected game recipe is missing.
- **Source and language.** Teal in `mod/teal/` with generated Lua in the mod's `content/` (D-66, D-81). Which mod ships it is an implementation detail; it must be present on every PC and it belongs to the `mp_self` part of the manifest (`mod_sync.md` §2).

### 4.3 Host flow

| Step | Where | What | Status |
| :--- | :--- | :--- | :--- |
| H1 | menu Lua | choose save, read `getSavegameInfo`, build the manifest, classify sources | `app.*` calls **[STAT]** (MPFever) |
| H2 | menu Lua to bridge | `lobby.host{name, port, save id, manifest}` | new IPC route |
| H3 | bridge | reject unsupported sources (`UserMods`, `StagingArea` outside `mp_self`) with a reason shown on the page (`mod_sync.md` §6); compute `contentHash` and `save_sha256` on a worker thread; open the listener | `mod_collect` extension (task 9) |
| H4 | bridge + net | accept clients (HELLO), send manifest and lobby state, track `MOD_SYNC_STATUS`, ready marks | `net/` change (§5) |
| H5 | menu Lua | when all are ready, the host presses Start: bridge sends `LOBBY_START`; the host's own menu calls `app.setWaitForStartReadyGame()` then `app.loadGame(id, false, details)` | **[STAT]** (TPF3-MP investigation) |
| H6 | menu Lua / bridge | loaded and waiting (`isWaitForStartReadyGame()` and progress >= 1): report `LOADED`; when all peers reported (the existing `JOIN_READY` role), bridge sends `SESSION_START` | `JOIN_READY`/`SESSION_START` exist |
| H7 | menu Lua | on `SESSION_START` call `app.startReadyGame()`; the world runs; the existing world gate (D-85) starts lockstep from the in-world side | [TO VERIFY] (M8) |

### 4.4 Join flow

| Step | Where | What | Status |
| :--- | :--- | :--- | :--- |
| J1 | menu Lua | address, name, **Connect**: `lobby.join{addr, port, name}` | new IPC route |
| J2 | bridge + net | TCP connect, `HELLO_REQ` with protocol, game build, hook-set hash, MF3 version (save and mod hashes become lobby status, §5 R2); on `HELLO_ACCEPT` the lobby starts | `net/` change |
| J3 | bridge | receive manifest; diff against local state (menu Lua supplies installed mods through `ModRep:exists`, the bridge computes `contentHash`) | `mod_sync.md` §5 |
| J4 | menu Lua | missing Mod Hub mods: `getBackendIdForSource("mod.io")`, signed-in check (`getUserInfo`), `subscribeModAsync`, poll `getModInstallState`; progress to the bridge as `MOD_SYNC_STATUS`. Mods that are local or shadowed by `staging_area`: lobby error, no download in v1 | Mod Hub calls **[STAT]** (MPFever); `ModRep` refresh after install **[TO VERIFY]** (M6) |
| J5 | bridge | recompute `contentHash` of installed mods; mismatch after an update means the host runs an outdated version (`HOST_OUTDATED_MOD`) | `mod_sync.md` §6 |
| J6 | bridge + net, menu Lua | the save: v1 as specified starts from a shared save (`save_sha256` equal). Milestone 1: the joiner must already have it (lobby shows the match or mismatch by name). Milestone 2: the host streams it in the lobby (§5, R6), written under a session-specific name | R6 |
| J7 | menu Lua | **Ready**; on `LOBBY_START`: `app.setWaitForStartReadyGame()`, `app.loadGame(id, false, details)` with `details.mods` and `details.modParams` taken from the host's manifest (MF3 mods appended if absent, as MPFever and the game's load screen do) | **[STAT]** |
| J8 | menu Lua / bridge | `LOADED`, then `app.startReadyGame()` on `SESSION_START` | as H6-H7 |

### 4.5 Load and start barrier

Both loads use the wait-for-start variant, so no world runs before the host releases it. This is a natural barrier for the existing `JOIN_READY` / `SESSION_START` pair and removes the need to infer "world loaded" from `Update` timing for the first start. Resync (`RESYNC_*`, `mf3_resync`) keeps using its own in-world `app.loadGame` path and is not changed. Open details in §7 (M8): whether the menu state is alive during the load, whether `startReadyGame` works from it, and whether our in-world Lua and bridge hooks are quiet until the start.

**Correction from M1 (static).** The game itself shows a **Start Game** button on its `ProgressPage` (progress 1 and `isWaitForStartReadyGame()`), whose click calls `app.startReadyGame()`; `MainMenu` also switches to `ProgressPage` by itself whenever the progress task is non-empty. A player could therefore start the world before `SESSION_START`, and the lobby drawn in the `MainPage` replacement is unmounted as soon as the load begins, so it has no step callback while loading. `ProgressPage` is a plain `RegisterRecipe` and can be replaced like `MainPage` (`docs/re_notes/menu_lua_load_40444.md` §2.4, §2.6): the replacement would draw the original, hide or disable the Start button until the bridge reports `SESSION_START`, and poll the bridge for the barrier **[HYPOTHESIS]**, to be tested in M8 together with the alternative of calling `app.startReadyGame()` only from our own code.

### 4.6 Mods and the Mod Hub

- Downloads must happen in the menu: `UserProfile::Step` asserts that `ModManagementMode` is never `Full` while `isInGame`, and `api.modhub.*` is privileged (`mod_sync.md` §5, §7.1). The menu page is exactly that context, so no C++ `mod.io` integration is needed for v1.
- Not logged in to Mod Hub, offline, mod removed: lobby error with the codes of `mod_sync.md` §6.
- If installed mods do not appear in `ModRep` without a restart, the fallback is `RESTART_REQUIRED`: the bridge stores a `pending_join` record in the `mf3` folder (address, port, name, manifest digest), the lobby tells the player to restart once, and the tile resumes after the restart. MPFever's source never calls `app.refreshMods` or `restartModBackendAsync`; this is weaker evidence than it looked, because the game's own `MainPage` calls `app.refreshMods()` on every mount **[STAT]** (`docs/re_notes/menu_lua_load_40444.md` §2.4). Whether a fresh Mod Hub install becomes visible to `ModRep` and `app.loadGame` without another refresh or a restart stays open **[TO VERIFY]** (M6). Downloads run while the logical page is `Main` (mod-management mode `Full`); starting the load leaves that mode, and the game then shows its "Downloading Mods" dialog if mod management is busy, so the lobby should not start a load while a download is running.
- `contentHash` scope, `Ambiguous` duplicates, `staging_area` and `mod.io` folder discovery are the open items of `mod_sync.md` §3 and §8 and belong to task 9, not to this document.

### 4.7 What stays in the game

- `mod/mf3_ui_1` stays: status, manual resync, and a **Leave** action (`app.stopGame`, returning to the menu, where the tile is shown again).
- Host/Join intents in-game (D-65 plan, D-81 step 2) are dropped: they move to the tile. `config.txt` `sync=host|join|loopback` stays for automation (`mf3_auto`) and as fallback; a session started from the config behaves as today.
- Session end: world exit ends the session (D-85). Returning to the lobby for a second round is a new lobby; hot-join stays v2.

## 5. Requirements for `net/` (to be delivered as a prompt to the external agent)

Per `AGENTS.md` §5.10 these are requirements, not a design; the final layouts belong to the agent. Template for the prompt: `docs/reviews/pr16_fix_prompt.md`. Items R1-R5 are needed for the first milestone, R6 for save transfer, R7-R9 are general.

| # | Requirement | Reason |
| :--- | :--- | :--- |
| R1 | A **lobby phase** between `HELLO_ACCEPT` and `SESSION_START`, independent of any loaded world. The connection and the peer table live from `host`/`connect` until the session ends; `world_session_nonce` and `start_tick` are assigned at `SESSION_START`, not at `HELLO_ACCEPT`. | the world does not exist while peers gather |
| R2 | `HELLO_REQ`/`HELLO_ACCEPT`: keep hard rejects for protocol version, game build, hook-set hash and MF3 version; make `mod_set_sha256` and `save_sha256` mismatches **lobby status** instead of a closed connection when the peer sets a `client_caps` bit (`LOBBY`); behaviour without the bit stays as today (`MOD_MISMATCH`, `SAVE_MISMATCH`). | the client needs the manifest to learn what is missing; today it gets only a rejection (`mod_sync.md` §8) |
| R3 | New messages (a `0x03xx` group, fixed-width little-endian, no floats, every `count`/`len` checked before allocation): `LOBBY_STATE` (host to clients: selected save id, name, size, `save_sha256`, players, ready marks, settings), `MOD_MANIFEST` (host to clients, up to the 1 MiB post-accept limit; mod ids and sources as strings, `modParams` as integers, load order), `MOD_SYNC_STATUS` (client to host: state, progress, active mod id, error codes), `LOBBY_READY` (client to host), `LOBBY_START` (host to clients), lobby leave/kick. `SESSION_START` and `JOIN_READY` stay and keep their meaning (all loaded, then start). The logical schema is `mod_sync.md` §2 and §4. | the flow of §4.3-4.4 |
| R4 | A **driver that works without a world**. Today the pump is driven by game hooks that fire only in a world. The agent must choose and document one of: a dedicated I/O thread with a thread-safe snapshot and command queue API for the bridge, or a pump that the bridge calls from IPC polls and a menu-frame hook at 20 Hz or more during transfers. The bridge needs: `host_start`, `connect`, `leave`, `snapshot()`, `ready`, `start`, `report_mod_status`, `report_loaded`. | `Update` is not called in the menu **[GAME]**; heartbeats must keep flowing during downloads and long loads |
| R5 | Timeouts per phase: lobby idle (minutes, heartbeat only), mod download (progress via `MOD_SYNC_STATUS` counts as activity), loading (`loading_timeout_ms` exists, 300 s), with distinct disconnect reasons. A world load of a large save must not close the lobby session (the PR 50 `heartbeat_timeout` during load is the precedent). | large saves with 40-70 mods (PROGRESS §5) |
| R6 | **Save transfer in the lobby** (milestone 2): reuse the `RESYNC_*` chunking, zstd and `save_sha256` verification for a first load, with a purpose marker so the receiver writes a normal save under a session-specific name instead of loading it itself. The existing size limits (512 MiB uncompressed) apply. | the joiner usually does not have the host's save; v1 currently requires a manually shared file |
| R7 | Late join after `SESSION_START` stays rejected (`SESSION_IN_PROGRESS`); documented behaviour for a client that leaves the lobby, and for the host leaving (all peers return to the menu with a reason). | hot-join is v2 |
| R8 | Player limit and names: v1 targets two players; keep `max_clients` and `PeerInfo` as they are; names are display only. | scope |
| R9 | Tests on `InMemoryStream`: full lobby sequence, mismatch as status, mid-lobby disconnects, oversized manifest, truncated and fuzzed decoders, timeout per phase, host leaving. | `AGENTS.md` §5.5 |

Passwordless and unencrypted as in v1 (`PROTOCOL.md` §1); a session password is v2 and is not a requirement here. Bridge-side work that does **not** touch `net/`: the menu hook, the `lobby.*` IPC routes, the `LobbyController`, manifest and hash collection (`game_bridge/`, `core/modset`), the Lua menu page.

## 6. Risks and open questions

| # | Risk | Mitigation |
| :--- | :--- | :--- |
| 1 | **Patch fragility.** The tile depends on the chunk name `gui/menu/main_menu.tl`, the `MainPage` recipe name, `_react.recipeReplace` / `_react.originalRecipeFn`, `menu_icon_react_util` helpers and layout constants. A patch can move any of them. | every step in `pcall`; on any failure the page is not installed and the game's menu is untouched; `config.txt` sessions keep working; log what was missing |
| 2 | **Engine asserts that `pcall` cannot catch** (recipe identity between draws, node refs). | keep recipes stable, test every page state, no dynamic recipe swaps |
| 3 | **`lua_load` resolution may be ambiguous or absent in the GOG build.** | M2 before any code; if the string chain fails, candidate B |
| 4 | **Mod file reachability from the menu state** depends on how `<modId>::` is resolved (folder name vs `modId`; the installer on the PR 37 branch and D-79 use a folder without the `_1` suffix). | M4; the installer must place the mod where the menu state can resolve it |
| 5 | **Menu Lua runs on the main thread** **[HYPOTHESIS]**. IPC handlers called from it must never block (no waiting on the network or hashing). | handlers return cached snapshots; hashing on workers |
| 6 | **Coexistence with MPFever / TPF3-MP**, which patch the same `main_menu.tl` and the same process. | detect their mod ids or their hooks and refuse to install the tile and sessions with a clear message (MPFever's own lobby already warns when another multiplayer mod is active **[STAT]**) |
| 7 | **Menu state rebuilt** (language change, UI reload) loses Lua state. | state lives in the bridge; the page re-reads it; `pending_join` on disk for restarts |
| 8 | **Game store differences.** Only GOG was inspected; the Mod Hub backend and the mod folders may differ on Steam/Epic. | out of scope for v1; recorded in `mod_sync.md` |
| 9 | **Licence.** Reading MPFever (GPL) and TPF3-MP (MIT) is fine; copied code needs attribution (D-57, D-53). Copying game files is not acceptable. | write our own menu file; attribute anything copied in the file header and `THIRD_PARTY_LICENSES.txt` |

## 7. Checklist for the local agent (needs game files and a running game)

Result notes go to a new file under `docs/testing/` (one table per probe: result, evidence, effect on the design); the static probes M1 and M2 are recorded in `docs/re_notes/menu_lua_load_40444.md` (done 2026-12-06, no game run). Probes M1-M2 need only files and Ghidra; M3 onward need the game with a throwaway `mf3_bridge.dll` build that logs only (no behaviour change). Do not subscribe to Mod Hub mods on the owner's account without asking (M6).

| # | Probe | Question | Effect |
| :--- | :--- | :--- | :--- |
| M1 | `gui.zip`: `gui/menu/main_menu.tl`, `main_page.tl`, `menu_icon_react_util.tl`, `main_menu.css.lua`, `main_menu_sizes.lua` | Does `MainPage` register through `api.gui.react.detail.makeRecipeId("MainPage")`? Names and signatures of `CardButton`, `makeCardLabelBottomComponent`, `makePage`, `makeMainOuterCard`, `makeTabAnalogue`; `_react.recipeReplace` and `originalRecipeFn` exist? Any `react-plugin ::` extension point in `gui/menu` (if one exists it replaces the native hook)? Layout constants of the card grid. Is `main_menu.tl` loaded as source (not precompiled)? | decides the card code and whether hook A is needed at all. **Done (static):** `MainPage` registers through `react.RegisterRecipe("MainPage")`, so the recipe id comes from `makeRecipeId`; `_react.recipeReplace` and `_react.originalRecipeFn` exist and the wrapper reads the former at call time; `CardButton`, `makeCardButton`, `makeCardLabelBottomComponent`, `makePage`, `makeMainOuterCard`, `makeTabAnalogue` exist with the signatures in `menu_icon_react_util.d.tl`; **no extension point under `gui/menu`**, so hook A is required; `main_menu.tl` is plain Teal source (transpiled at run time by `base/tl.lua`); layout constants are in `main_menu_sizes.lua` (card area 1600 x 640 units). Details and effects on the design: `docs/re_notes/menu_lua_load_40444.md` §2 |
| M2 | Ghidra on a **copy** of the GOG exe | Find `lua_load` through the string chain of §3.2 (candidate A). Seed for a manual search only: MPFever's prologue bytes `48 89 5C 24 10 56 48 83 EC 50 49 8B D9 48 8B F1` (not for code). Report: found or not, caller count, signature (`L`, reader, data, chunkname, mode on the stack), whether the chunk name argument for the menu file ends in `gui/menu/main_menu.tl`. Also whether `"RegisterAppUsertypes"` and `"UI::CMenuUI::DoStep"` strings exist and are unique (candidate B and the optional frame hook). | resolver design (`symbol_resolver`), a note in `docs/re_notes/`. **Done (static):** `lua_load` found by the string chain with `count == 1` at each step and four direct callers; signature `(L, reader, data, chunkname, mode)` with `mode` on the stack; the chunk reaches it as transpiled Lua text through `tl.load` → `luaB_load` → `luaL_loadbufferx`, with the chunk name passed through unchanged (exact form and suffix match `[TO VERIFY]` in M3); `"RegisterAppUsertypes"` and `"UI::CMenuUI::DoStep"` are unique (one reference each); a bytecode cache by path means the hook must be armed before the first load. Details: `docs/re_notes/menu_lua_load_40444.md` §3-§6 |
| M3 | Logging build: detour `lua_load`, log chunk names, calling thread and time since process start for the first 60 s | Is `main_menu.tl` loaded after the proxy has finished its hooks? Thread id; which other chunks load in the menu state and when; how many Lua states are created in the menu | arming order, thread model |
| M4 | Prefix injection of a trivial file with the MF3 UI mod installed as today by `mf3_dev.ps1` | Does `require("<modId>::/file.lua")` resolve from the menu state when the mod is not active in a world? Folder name vs `modId`. Are `package.loaded.io`, `os.getenv`, `os.time`, `print` available? Does `os.getenv("__MF3_IPC_v1__:...")` reach the bridge dispatcher from the menu state (thread id in the log)? Do globals break (menu "creating globals by assignment is not allowed")? | whether the mod-file approach works; IPC reuse |
| M5 | Minimal card on `MainPage`, a page with Back (extended into a UI framework probe: `docs/research/ui_framework_probe.md`, D-108) | Card position at 1280x720, 1920x1080, 2560x1440 and an ultrawide; no assertion when opening and leaving; behaviour after the startup release-notes window; the game's Back key | card code, layout |
| M6 | Menu state, read-only calls first | `api.modhub.getBackendIdForSource("mod.io")`, `isInitialized`, `getUserInfo` (nil when signed out), `getInstalledMods` count and timing, `ModRep:exists` for known and unknown ids (timing, the `ModRep.cpp:338` assertion). Then, **only with the owner's consent and one small public mod chosen with them**: `subscribeModAsync`, state transitions, time to `Installed`, whether `ModRep:exists` and `app.loadGame` see the mod without `app.refreshMods` / restart, and what happens when signed out or offline | Mod Hub flow, `RESTART_REQUIRED` need (`mod_sync.md` §7.3 items 2, 3, 5) |
| M7 | Menu state, `app.findAllSavegames`, `app.getSavegameInfo` | Contents of `info.mods`, `info.metadata.gameModDescs`, `info.modParams` against the save's header (`mod_sync.md` §7.2); is `SaveGameInfo.path` empty on 40444 (MPFever issues #76, #80) and does `app.getUserDataFolder()` + `/save` locate the file for hashing; cost of `getSavegameInfo` on a large save | manifest source (answers `N1` for the host), `save_sha256` |
| M8 | Load from the menu state with `app.setWaitForStartReadyGame()`, `app.loadGame(id, false, details)` | Is the menu state alive during the load and does `isWaitForStartReadyGame()` / `getProgressMonitor():getProgress()` work there? Does `app.startReadyGame()` work from it? Are our in-world scripts and `GameScriptSystem::Update` hook quiet until the start (what the world gate sees)? What does `details.mods` do when the MF3 mods are not in the save (are they appended and loaded)? Behaviour of `modParams` including the `""` key | start barrier, `LOADED` signalling, `details` handling |
| M9 | Return path | After `app.stopGame` from a world, is the menu state recreated and does the injection run again? Does the tile show again with the bridge state intact? What happens on a game-language change in the menu? | state ownership in the bridge |
| M10 | Coexistence | With MPFever's `winhttp.dll` and mod present, do both injections conflict? How do we detect it reliably? | risk 6 |

## 8. Implementation slicing (proposal)

Each item is its own thread and branch from the then-current integration head (`PROGRESS.md` §4). Items 3 and 4 are heavy, need a Windows build and the game, and fit the external agent (Antigravity).

| # | Thread | Depends on | Notes |
| :--- | :--- | :--- | :--- |
| 1 | Probes M1-M10 (§7) | none | local agent with the game; result note in `docs/testing/` |
| 2 | Resolver and `menu_tile` hook + a log-only page | M2-M4 | `game_bridge/`, unit tests for the resolver on a synthetic image, flag default off |
| 3 | `net/` lobby (R1-R5, R9; R6 later) | prompt from this document | external agent; prompt template `docs/reviews/pr16_fix_prompt.md` |
| 4 | `LobbyController` and `lobby.*` IPC routes in the bridge | 3 (interface first, can start against the in-memory transport) | hashes, worker threads, snapshots |
| 5 | Menu page (Teal): card, Host, Join, Lobby, Options | 2, M5 | reads state through IPC |
| 6 | Manifest and hash scope (task 9) | `mod_sync.md` | `core/modset`, `mod_collect` |
| 7 | Mod Hub flow in the menu | 5, 6, M6 | `RESTART_REQUIRED` fallback if M6 says so |
| 8 | Load and start barrier, in-game window changes | 4, 5, M8 | replaces config-driven start for tile sessions |

## 9. Sources

- MPFever (GPL-3.0-or-later), commit `a9e75db`: `native/mpfever_native.cpp` (section "multiplayer page in the game's main menu"), `native/winhttp_proxy.cpp`, `mod/mpfever_1/content/mpfever_menu.lua`, `mod/mpfever_1/content/mpfever_auto.lua`, `mod/mpfever_1/content/mpfever_entry.res.lua`, `launcher/Core.cs`, `docs/RESEARCH.md`, `README.md`, `NOTICE.txt`. https://github.com/dkdknight/MPFever/tree/a9e75db717cdda0b370f1c9bc21fa9490ecdec67
- TPF3-MP (MIT), commit `6c63639`: `docs/LOBBY.md`, `docs/HOOKS.md` ("Loading from the main menu", "The main menu's Multiplayer window"), `investigation/TPF3_MENU_JOIN_2026-09-30.md`. https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod/tree/6c6363937df2c17a8c4dfbce7170dc468a71239e
- This repository: `docs/UI_DESIGN.md`, `docs/UI_NET_API.md`, `docs/re_notes/session_lifecycle_40444.md`, `docs/re_notes/prior_art_mpfever_feverlink.md`, `docs/spike_40444.md` §11, `docs/PROTOCOL.md`, `docs/NET_DESIGN.md`, `docs/DECISIONS.md` (D-53, D-57, D-64, D-65, D-79, D-81, D-83, D-85), `game_bridge/src/dllmain.cpp`, `game_bridge/include/mf3/bridge/lua_ipc.hpp`, `game_bridge/include/mf3/bridge/symbol_resolver.hpp`, `net/include/mf3/net/session.hpp` (PR 37 branch).
- `docs/research/mod_sync.md` (PR 67, branch `docs/mod-sync-spec`): `api.modhub` privilege findings, manifest schema, error matrix.
- Transport Fever 3 wiki, https://wiki.transportfever3.com (no main-menu extension point documented on the start page).
