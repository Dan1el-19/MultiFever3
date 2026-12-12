# Scripted menu and lobby suite (`M_menu`, `L_lobby*`)

Status: implemented and unit-tested (Lua, C++, Pester); **not yet run in the game**. The first run is also the test of the automation itself, so every job has a timeout and every result carries the lobby state (`why=`, `page=`, `phase=`, `players=`, `msg=`) instead of hanging.

The suite runs the main-menu tile (task 11, D-102) and the lobby over the network (task 9, PRs 95, 100, 103-106, 108) without a click: probe M5 (the game binding of the UI adapter, `mf3_menu_ui_game`, D-132), probes M6-M8 (Mod Hub read-only, save info, load from the menu) and the lobby on two instances (host, join, ready, start, session takeover, removal of a player, change of the save). Decision: D-145.

## 1. Run

From a checkout of the branch under test on the Windows machine with the game. `-Pr` takes the DLL from CI of that pull request; the build must carry the menu prefix of PR 76, the lobby chain and the UI adapter, i.e. the lobby test build PR 107 or a branch on it.

```powershell
# M5-M8 in one instance (about 10 minutes)
.\tools\mf3_auto.ps1 run M -Pr <N> -Save MF3_TEST_B -Comment

# lobby on two instances: start and takeover, then removal of a player
.\tools\mf3_auto.ps1 run L_lobby L_lobby_kick -Pr <N> -Save MF3_TEST_B -Comment

# change of the save in the open lobby (needs a second save copy)
.\tools\mf3_auto.ps1 run L_lobby_save -Pr <N> -Save MF3_TEST_B -Save2 <second copy> -Comment

# everything in groups M and L
.\tools\mf3_auto.ps1 run M L -Pr <N> -Save MF3_TEST_B -Save2 <second copy> -Comment
```

- `-Save` names a copy of a save with `mf3_bridge_1` and `mf3_resync_1` enabled (the lobby compares mods with the host's manifest; `MF3_TEST_B` is enough). `-Save2` is a second such copy; without it `L_lobby_save` is skipped with a SKIP line, not failed.
- The mods `mf3_menu`, `mf3_bridge`, `mf3_resync` and `mf3_ui_1` are installed from the working tree, which must be on the same branch.
- The games are started in the main menu and stay there until a job loads a save; both exit without saving and `mf3_dev` restores the installation afterwards.

## 2. How it works

```
scenario step { op: "job", target: "menu", job: "host save={SAVE}" }   (driver, --script Lua state)
   -> IPC cmd.auto_put_mjob          -> C++ AutoMailbox, menu queue (bounded, off unless auto_jobs=1)
   <- IPC cmd.auto_take_mjob         <- menu agent (mf3_menu_auto.lua) in the menu Lua state, on the
                                        lobby controller's step inside the page recipe of the UI adapter
        acts through the controller (ctl:act, host, join, ready, kick, change_save, start)
        or reads the game API (Mod Hub, save list, save info, loadGame)
   -> IPC cmd.auto_put_res           -> shared result queue -> driver logs MF3AUTO ev=JOBRES ...
```

- The agent drives the same controller the page's buttons call, so a lobby run exercises the routes `lobby.*`, the `net/` lobby phase and the takeover by `SyncRuntime` exactly as a player would; only the drawing of the page is not inspected.
- The agent runs on the controller's step, so it runs only when the tile is installed and the replacement page steps (UI adapter, step timer). A `hello` that comes back proves probe M5's functional part: the tile installed and the page recipe runs. If the install stops (`menu_tile install ok=false stage=... reason=...`), the agent never arms and every job times out; the reason is in `bridge.log`.
- The menu has no world, so the agent keeps the in-game build agent's queue untouched: the menu jobs have their own queue (`cmd.auto_put_mjob` / `cmd.auto_take_mjob`), the results share one queue. The game agent never sees a menu job and the other way round.
- Job lines carry values without spaces or `=`; the orchestrator writes the save names from `-Save` / `-Save2` in percent encoding (`{SAVE}`, `{SAVE2}`), the agent decodes them.
- A result line is `id=<id> op=<op> status=<ok|fail|unsupported> key=value ...` (sorted keys). A job that waits (`wait`, `join`, `ready`, `start`, `kick`) answers once, at the end: `ok`, or `fail why=timeout` with the last state summary.

## 3. Jobs

| Job | Arguments | What it does |
| :--- | :--- | :--- |
| `hello` | | install report: `install`, `stage`, `reason`, `ui_reason`, `kit_reason`, `page_ok`, `installed` (page recipes), `async` (shape of the save info answer) |
| `state` | | the state summary (below) |
| `act id=<button>` | `arg=`, `name=`/`value=` for `set_field` | one button of the page through `ctl:act` (`open`, `back`, `go_host`, `go_join`, `go_options`, `select_save`, `leave`, ...) |
| `wait key=value ...` | `timeout=` | until every key of the summary has the value, or `>=N` for numbers |
| `host save=<name>` | `player=`, `port=`, `timeout=` | opens the tile, selects the save by name (autosaves included when needed), waits for the host check (save info and manifest), hosts |
| `join address=<ip> port=<n>` | `player=`, `retry_s=`, `timeout=` | connects to a host, retrying until it listens |
| `ready` | `value=0` to clear, `timeout=` | waits until the mods and the save allow it, then marks ready |
| `start` | `timeout=` | host: waits until every join is ready, then starts |
| `kick player=<name>` | `timeout=` | host: removes that player (`lobby.kick`) |
| `change_save save=<name>` | `timeout=` | host: selects another save in the open lobby (`lobby.change_save`) |
| `fetch_save`, `leave` | | the page's buttons of the same names |
| `probe_modhub` | `known=<id>`, `unknown=1` | M6, read-only: backend, user, installed mods, `ModRep:exists` (an unknown id only with `unknown=1`); never subscribes |
| `probe_saves` | `save=<name>` | M7: `findAllSavegames` (count, time), the user folder, `getSavegameInfo` of the save through the default `await_info` adapter (mods, `gameModDescs`, `modParams`, path, shape, time) |
| `probe_load save=<name>` | `details=1`, `start=1`, `timeout=` | M8: `setWaitForStartReadyGame`, `loadGame` from the menu, progress samples, `startReadyGame` at progress 1 |

State summary keys: `page`, `session`, `phase`, `role`, `players`, `names`, `ready`, `loaded`, `self_ready`, `save`, `save_match`, `transfer`, `stored`, `changing`, `manifest_rev`, `diff` (`none`, `pending`, `ready`, `blocked`), `diff_errors`, `load`, `start_requested`, `session_start`, `can_host`, `can_ready`, `can_start`, `host_check`, `error`, `msg`, `bridge_error`, `agent_steps`.

## 4. Scenarios

| Scenario | Instances | Covers |
| :--- | :--- | :--- |
| `M_menu` (group `M`) | 1 | M5: install, `hello`, the pages open and close through the controller, the game's menu returns (`page=none`); M6: `probe_modhub`; M7: `probe_saves` with the default `await_info` adapter (closes the `SAVE_INFO_FAILED` gap of PR 111 if the shape is understood; `M7.shape` reports it); M8: `probe_load` of `-Save` from the menu up to the driver's `ready` |
| `L_lobby` (group `L`) | 2 | host and join in the menu over TCP on 127.0.0.1:27150, mod and save check, ready, start, load on both instances, `lobby session taken over as host|join`, session running, no single player fallback, no `DESYNC` in the first minute |
| `L_lobby_kick` | 2 | the host removes the join, the join returns to the menu with the reason and joins again, the host closes the lobby |
| `L_lobby_save` | 2 | the host changes the save to `-Save2` in the open lobby: manifest revision 2 on the join, ready cleared, mods and save checked again, ready again, start loads `-Save2` on both instances |

Probe M5 and the UI probe mod: the menu prefix of PR 76 requires only `mf3_menu_1::/mf3_menu.lua`, so `mod/mf3_ui_probe` never runs in the menu. M5 is therefore run through the tile itself: what it needs from the probe (react, builtin components, the recipe and its timer) is exactly what `mf3_menu_ui_game` uses, and the install report names the first missing piece (`no_ui_adapter:<reason>`). Running the UI probe in the menu would need the prefix to require a second module (for example `mf3_ui_probe_1::/...` behind a separate flag) or `mf3_menu` to load the probe when a flag is set; neither is done.

## 5. Limits

- **Save download.** On one computer both instances read and write the same save folder, so the join's copy always matches the host's save and the bridge refuses a download (`fetch_save` answers, the bridge says the save matches). The download itself (progress, `<name> (mf3).sav`, the load list) needs two computers or two user folders and stays a manual item; `L_lobby_save` checks the change of the save and the refusal only.
- **Visual part of M5.** Layout, resolutions, the Back and Esc keys, the release-notes window: manual items of `M_menu`.
- **Mod Hub subscription** is never scripted (it changes the player's account); M6 is read-only.
- **Shapes are unverified on build 40444**: the async answer of `getSavegameInfo`, the fields of the save info, `loadGame` with the wait flag, the progress getter. Every probe reports what it found instead of assuming, and an answer it cannot read ends as `unsupported` with the reason.
- `L_lobby` and `L_lobby_save` load the world on both instances and need about 25 minutes each with two games; `L_lobby_kick` stays in the menu.
