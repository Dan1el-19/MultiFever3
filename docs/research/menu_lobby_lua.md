# Menu Multiplayer tile: Lua layer (skeleton)

Status: implemented as a skeleton and tested on fake game environments only (`tests/lua/test_menu.lua`). Nothing here has run in the game. Decision: `D-105` (`docs/DECISIONS.md`); parent decision `D-102`; architecture `docs/research/menu_tile.md`; static findings on the menu sources `docs/re_notes/menu_lua_load_40444.md`; mod-sync specification `docs/research/mod_sync.md`. Task: `PROGRESS.md` §4, task 11.

Tags as elsewhere: **[STAT]** read in files, **[HYPOTHESIS]** inference, **[TO VERIFY]** needs the game (probes M3-M10 of `menu_tile.md` §7).

## 1. Scope

In: the Lua code that runs in the main-menu state once the bridge has injected it: recipe replacement of `MainPage` and `ProgressPage`, the lobby controller (state machine), the host-side manifest builder, the join-side mod check and Mod Hub downloader, the loader (`app.setWaitForStartReadyGame` + `app.loadGame`), the start gate, the view model, and the client of the `lobby.*` bridge routes.

Out (separate threads, prompts in `docs/testing/prompts/`): the native `lua_load` hook and the prefix statement, the `lobby.*` IPC routes and `LobbyController` in `game_bridge/`, the lobby phase in `net/`, content hashing, the game binding of the ui adapter (needs probe M5).

## 2. Layout

`mod/mf3_menu/` (mod id `mf3_menu_1`; plain Lua 5.2 for now, Teal later with the rest of the UI tooling of the PR 37 branch). Files in `content/`:

| File | Role | Game access |
| :--- | :--- | :--- |
| `mf3_menu.lua` | entry: `install(env)`; checks all preconditions first, wires the modules, installs the page last; returns a report and never throws | via `env` |
| `mf3_menu_ipc.lua` | text codec of the channel (§4) | none |
| `mf3_menu_bridge.lua` | `lobby.*` client over an injected `transport(body) -> reply` | none |
| `mf3_menu_manifest.lua` | host: `SaveGameData` to manifest, source classification, rejection of local mods (`mod_sync.md` §5) | none (reads tables) |
| `mf3_menu_modcheck.lua` | join: manifest diff, error texts (`mod_sync.md` §6), Mod Hub `Downloader` | through ports |
| `mf3_menu_loader.lua` | menu to world with the host's mod list and `modParams` | through `env` |
| `mf3_menu_gate.lua` | start barrier: guards `app.startReadyGame` | `app` |
| `mf3_menu_lobby.lua` | controller: page and form state, flows, per-frame `step()` | through `deps` |
| `mf3_menu_view.lua` | pure view model of every page | none |
| `mf3_menu_page.lua` | recipe replacement and rendering over a `ui` adapter | `env.detail`, `env.react`, `env.ui` |
| `mf3_menu_ports.lua` | first-draft adapters for `api.modhub`, `ModRep`, save list | `app`, `api` |
| `mf3_menu_ui_theme.lua`, `mf3_menu_ui_model.lua`, `mf3_menu_ui_kit.lua` | UI kit: tokens, pure view data, four components over the `ui` adapter (D-106, `docs/research/menu_ui_kit.md`) | via `ui` only |
| `mf3_menu_compat.lua`, `mf3_menu_compat_data.lua` | statuses of detected mods (compatible / untested / broken) and detection of other multiplayer mods; the data file is generated from `docs/compat/compatibility.json` (D-110, `docs/COMPATIBILITY.md`) | none |
| `mf3_menu_ui_game.lua` | binding of the `ui` adapter to the game's react helpers: **not written** (probe M5); reports `adapter_not_implemented` | none |

Rules kept: no globals (a test loads every file in a strict environment), no floats on the channel, every call from the page into the bridge is non-blocking and wrapped in `pcall`, a failure inside a replacement returns the game's original page.

## 3. State and flows

The lobby state lives in the bridge (`menu_tile.md` §4.1). The controller keeps only menu-local state and re-reads the bridge snapshot (polled every 0.2 s in a session, 1 s otherwise). A rebuilt menu (language change, return from a world) therefore picks a running session up again (`step()` sets `in_session` when the snapshot is active; the card shows the phase; `open` goes straight to the lobby page).

Snapshot (the reply of every `lobby.*` route; the bridge side must produce exactly this):

```text
rev, phase = idle | hosting | connecting | lobby | loading | started | closed
role = host | join
error { code, detail }
players { { name, ready, loaded, self } }
save { id, name, match = match | mismatch | unknown }
manifest { rev, mp_self{version, content_hash}, dlcs{names}, mods{ {mod_id, kind, source, name, modhub_mod_id, content_hash, order, revision, size, file_count} }, mod_params{ [mod_id]{ [key] = integer } } }
start_requested   -- LOBBY_START seen
session_start     -- SESSION_START seen: the barrier is open
```

Pages (`vm.page`): `none` (only the card over the original `MainPage`), `home`, `host`, `join`, `options`, `lobby`, `loading`. All but `loading` are drawn inside the `MainPage` replacement (`re_notes/menu_lua_load_40444.md` §2.6: an unknown page name would disable mod management); `loading` is the banner over the `ProgressPage` replacement.

Host: choose a save (autosaves and crash saves hidden by default), `app.getSavegameInfo` through the async adapter, `manifest.build` classifies every mod; any `UserMods` or `StagingArea` mod blocks hosting with `HOST_UNSUPPORTED_LOCAL_MOD` and the id list (`mod_sync.md` §6); then `lobby.host`. Start is enabled when two or more players are present and all others are ready.

Join: address, port, name, `lobby.join`; the manifest arrives in the snapshot and is diffed against the local installation (`MATCH`, `MISSING_MODHUB`, `STAGING_OVERRIDE`, `HASH_MISMATCH`, `MISSING_DLC`, `MP_MOD_MISMATCH`, ...). Hashes come from the bridge (`lobby.hashes {mods, mp_mods}`, `pending` until the worker thread is done and `unavailable` for an id it cannot hash, so the diff is repeated while any entry is `PENDING`; `mp_mods` are the ids of the manifest's `mp_self` entries; built-in mods are compared too, D-111). **Downloads start only after the player presses "Download N missing mods"** (consent; also keeps probe M6 from subscribing without a person's decision). The `Downloader` subscribes at most three mods at a time, polls `getModInstallState`, calls `app.refreshMods` once after the first install, and ends in `done`, `failed` or `restart_required`; when it ends with mods installed, the lobby drops its cached hashes and asks the bridge to rescan its packages (`lobby.refresh_index`), since the bridge's scan predates the download (an installed mod that `ModRep` does not list within 15 s; persisting `pending_join` across the restart is bridge work, `mod_sync.md` §6). Since D-151 the Mod Hub port builds the engine's own `ModId` and request records (variants logged, none verified), the downloader logs every state change and fails a mod whose install state stays `None` (60 s) or that never finishes (1800 s), and a join can repeat the check (`recheck`, "Check mods again"). Progress and the result are reported with `lobby.mod_status` only when they change (`CHECKING`, `DOWNLOADING`, `READY`, `FAILED` plus codes). A mismatch on a mod that was just downloaded becomes `HOST_OUTDATED_MOD`.

Load and barrier: when `start_requested` is seen, the gate is installed, the loader reads the save info, sets `details.mods` from the manifest (DLCs, then load order, then MF3 mods that are absent) and `details.modParams` unchanged (so the base-game key `""` and the 1-based indices survive), calls `app.setWaitForStartReadyGame()` and `app.loadGame(id, false, details)`. `isWaitForStartReadyGame()` with progress 1 is reported as `lobby.loaded`. The gate keeps `app.startReadyGame` a no-op until `session_start` arrives, then calls the original once. This **[HYPOTHESIS]** (field assignment on `app` works and the game's Start button looks the function up per click) is probe M8; if the assignment fails, `install` reports `app_readonly` and the `ProgressPage` banner is the only protection.

## 4. Channel to the bridge

Transport: one string in, one string out per call (the existing `os.getenv` IPC of `mf3_native` carries it; the `lobby.*` routing is bridge work). Body grammar:

```text
request: <route>\n<path>=<t>:<value>\n...        reply: ok\n<path>=...   |   err:<code>\n<path>=...
t = s (string, percent-escaped) | i (integer) | b (true/false) | l (empty table)
path = dotted key components; digits-only = integer key (1-based arrays); "~" = empty string key;
       other keys percent-escaped outside [A-Za-z0-9_-]
```

Limits: 65536 bytes, 4096 lines, depth 8, integers within 2^53, no floats. Routes and payloads are listed in the header of `mf3_menu_bridge.lua`. The C++ side needs the mirror decoder and encoder; the Lua test vectors in `tests/lua/test_menu.lua` (round trip with `""` and dotted keys, mutation and truncation) are the reference.

## 5. Seams that are not verified

| # | Seam | Where | Probe |
| :--- | :--- | :--- | :--- |
| 1 | The prefix statement hands `app`, `api`, `_react`, `api.gui.react.detail` to `install`; `_react.recipeReplace` is writable from a required file | `mf3_menu.lua` env | M4 |
| 2 | Calling convention of `_react.originalRecipeFn[id]` (assumed: same arguments as the replacement) and stable recipe identity of the returned tree | `mf3_menu_page.lua` | M5 |
| 3 | The `ui` adapter: floating layout with anchors, `CardButton`, text field primitive, panel | `mf3_menu_ui_game.lua` (D-132, written before M5) | M5, measured by the UI framework probe (`docs/research/ui_framework_probe.md`, D-108) |
| 4 | Per-step callback for `step()`: with the game adapter the page recipe uses `react.onStepTimer` (0.25 s) and a `useState` counter to draw again (D-132); without the adapter the controller steps once per draw | `mf3_menu_page.lua`, `mf3_menu_ui_game.lua` | M5 |
| 5 | Shape of `SaveGameData` and `GameModDesc` fields (tolerant readers with several candidate names), asynchronous `getSavegameInfo` | `mf3_menu_manifest.lua`, `mf3_menu_ports.lua` | M7 |
| 6 | `api.modhub` constructor locations (`SubscribeModRequest`, `ModId` wrapper), enum values of `InstallState`, visibility of new mods in `ModRep` | `mf3_menu_ports.lua`, `Downloader` | M6 |
| 7 | `details.mods` element type (string vs `Mod.ModId`), effect of `modParams`, behaviour of a ProgressPage that we did not start through `setPage` | `mf3_menu_loader.lua` | M8 |
| 8 | Start gate by wrapping `app.startReadyGame` | `mf3_menu_gate.lua` | M8 |

Every seam fails closed: a missing piece at install time installs nothing (report `reason`), a failure at run time returns the original page.

Seam 1, partly answered by probe M4 (`docs/testing/menu_tile_probes.md`, 2026-12-09, [GAME]): `app`, `api`, `_react`, `api.gui.react.detail` and `getmetatable` are visible and `_react.recipeReplace` is writable, but `type(api.gui.react.detail.makeRecipeId)` is `"table"`, not `"function"`. A check for a plain function would have stopped `install` at `no_makeRecipeId` once a UI adapter exists. The page, the start gate and the menu host of the UI probe therefore accept a table or userdata whose metatable has `__call` (the engine functions of the game state are such tables too, D-118); A run of 2026-12-12 ([GAME], PR 107 at `7de04a3`) still stopped at `makeRecipeId_not_callable`: the engine's callable namespace tables carry `__metatable = false` (`docs/re_notes/getlocaltime_40444.md`, [STAT] for `api.util.*`), so `getmetatable` returns `false` and `__call` cannot be seen. Since `main_page.tl` calls `makeRecipeId(name)` itself (probe M1, [STAT]) and react calls `_react.originalRecipeFn[id]`, a wrapper that calls them the same way adds no failure the game would not hit; the page and the UI probe's menu host therefore accept any function, table or userdata for these two values. The page logs `page makeRecipeId shape=<function|__call|no_call|hidden|no_metatable>` so the next menu run records what the menu state exposes. The start gate keeps the stricter check for `app.startReadyGame`.

Seams 2 to 4, the game binding (D-132, not run in the game): `mf3_menu_ui_game.lua` loads `react.lua`, `builtin.lua` and `menu_icon_react_util.tl` through `ug_require` and builds the page's primitives from the builtin components that MPFever's menu page and the UI probe use in the same state [THEIR CODE]. The replacement no longer draws inline when the adapter is present: it returns an element of a recipe of its own, registered on the first draw, and that recipe calls `_react.originalRecipeFn[id]` with the replacement's arguments, as MPFever's `MPFeverMainPage` does; react hooks then belong to that recipe. Probe M5 checks the shapes; the tile itself shows whether the card appears and the lobby page opens. In the first in-game run of the tile (2026-12-12, PR 107 at `b6c3f01`) `install` stopped at `no_ui_adapter` [GAME] and the adapter's own reason was not in the log, because the menu prefix logs `reason` before `ui_reason`; `install` now reports `no_ui_adapter:<reason>`. The loader lookup also reads `ug_require` through the metatable of `_G` when `rawget` finds nothing, in case the strict menu state serves declared globals that way [HYPOTHESIS].

Seam 5, open (since D-144 `mf3_menu_ports.info_awaiter` is a best-effort default adapter built on the MPFever shape below, polled from the controller's step; unverified until probe M7 has run, `docs/testing/MENU_AUTOMATION.md`): neither the prefix of D-109 nor the game binding supplies `env.await_info`, so `saves.info` reports `async_adapter_missing` and `select_save` leaves `host_check` at `SAVE_INFO_FAILED`. Until an adapter exists, the lobby page can open but no save can be hosted. The adapter waits for probe M7, which fixes how the `Async` returned by `app.getSavegameInfo` is completed and read (MPFever's save tile polls `isCompleted()` and reads `get()` once per step [THEIR CODE]; not checked on build 40444).

## 6. Installation

The mod is not yet part of the installer (`tools/mf3_dev.ps1` on the PR 37 branch copies `mod/mf3_*`; verify that the new folder is picked up, and that the menu state resolves `mf3_menu_1::/mf3_menu.lua`, probe M4). The native prefix is specified in `docs/testing/prompts/menu_tile_bridge.md`.

## 7. Tests

`lua5.2 tests/lua/run.lua` (CI job `lua-tests`): 48 cases in `tests/lua/test_menu.lua` covering the codec (round trip, determinism, malformed, truncation and mutation), the bridge client, manifest classification, the diff and the downloader (parallel limit, refresh once, login, failure, full disk, invisible install), the gate (including read-only and silent-write `app`), the loader, the lobby controller (host and join flows through the barrier, consent, status deduplication, session end, dead bridge, rebuilt menu), the view model, the page (recipe capture, card, wiring, fail-closed), and the entry (preconditions, failing module).
