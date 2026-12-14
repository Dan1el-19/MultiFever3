# Scripted menu tile, probes M5-M8 and lobby run (group `M`)

Status: implemented and unit-tested (Lua, Pester); **not yet run in the game**. The first real run is the test of the automation itself: every probe reports shapes and reasons instead of assuming them, and no scenario needs a click. Decision: D-144.

Group `M` replaces the manual rounds of `docs/testing/menu_tile_probes.md` (M5-M8) and of item 10 of the in-game batch in `PROGRESS.md` §4.1 (lobby over the network). It also makes the install of the Multiplayer tile a checked result: the in-game run of PR 107 showed `menu_tile install ok=false stage=preconditions reason=no_ui_adapter` with the adapter's own reason missing from the log.

## 1. Run

From a checkout of the branch under test on the Windows machine with the game (the Lua mods are installed from the working tree, the DLL from CI):

```powershell
.\tools\mf3_auto.ps1 run M_tile     -Pr <N> -Comment                       # tile install check, ui adapter diagnosis, M6
.\tools\mf3_auto.ps1 run M_ui_probe -Pr <N> -Comment                       # M5: UI framework probe in the menu state
.\tools\mf3_auto.ps1 run M_saves    -Pr <N> -Save MF3_TEST_B -Comment      # M7 (driver state), M8 (menu state of the tile)
.\tools\mf3_auto.ps1 run M_lobby    -Pr <N> -Save MF3_TEST_B -Comment      # host and join through the tile, over TCP, then the world
.\tools\mf3_auto.ps1 run M          -Pr <N> -Save MF3_TEST_B -Comment      # all four, one after the other
# a specific CI run instead of a pull request: -CiRun <id> -CommentPr <N> (the runner accepts only one of -Pr, -CiRun and -From)
```

- `-Pr N` is the pull request that carries these scenarios. The DLL of the PR 107 chain alone is not enough: the prefix change of D-144 (the tile's log reaches `bridge.log`, the adapter's reasons are logged) is in `game_bridge/src/menu_tile.cpp`.
- `M_lobby` and `M_saves` need a save copy with `mf3_bridge_1` and `mf3_resync_1` enabled (`MF3_TEST_B`); both install those mods and set `lua_bridge=1` (without it no `ev=M7_*` line reaches `bridge.log`, and the game refuses a save whose required mods are missing [GRA] 2026-12-12). `M_lobby` uses the same save for both instances and needs no other game running. `M_tile` and `M_ui_probe` need no save.
- Everything runs unattended. After the run read report.md (and comment.md, which `-Comment` posts), then the `MF3MENUAUTO` and `MF3UIP` lines of `bridge.log`.

## 2. How it works

The tile (`mod/mf3_menu`) runs in the game's **menu Lua state**, which the bridge enters through its `lua_load` hook (`menu_tile=1`). The driver of `mf3_auto` runs in the `--script` state, which cannot see the menu. So the work is split:

| Part | State | What |
| :--- | :--- | :--- |
| `mf3_menu_auto.lua` | menu | probes `diag`, `m6`, `m5` and the lobby autoplay; output is `MF3MENUAUTO <section> <text>` lines through the tile's `log` |
| env variables per slot (`env` in the scenario) | process | `MF3_AUTO_MENU_PROBES`, `MF3_AUTO_MENU_LOBBY`, `_SAVE`, `_NAME`, `_ADDR`, `_PORT`, `_TIMEOUT`; `{SAVE}` in a value is replaced by `-Save`; the runner passes them to the game process (`Start-AutoInstance -ExtraEnv`) |
| driver ops `probe_saves`, `load_wait_start` | `--script` | M7 (`probe_saves`). `load_wait_start` is the old M8 in the driver: it stalls at the start barrier because the driver is not stepped while a world loads [GRA] 2026-12-12 (last line at progress 0.79); M8 is driven by `MF3_AUTO_MENU_PROBES=m8` in the menu state now |

`mf3_menu_auto` is not part of `mf3_menu.MODULES`. `mf3_menu.install` reads the two variables first and loads the module only when one is set; a player's game never has them, so nothing of this runs there (unit test: "a player's game loads no automation").

Log path: the menu prefix passes `log = _log`, which sends the line over the bridge's IPC (`auto.log:`) and lands in `bridge.log` of the instance as `auto tid=N: ...`. Before D-144 the prefix passed `print`, which does not reach any file we read. Lines are capped at 400 bytes by the IPC.

**Pump.** The menu has no non-UI timer. The lobby controller is stepped by the tile's page (`use_step`, 0.25 s). The lobby autoplay is attached to `ctl.step`, so it runs only while the page is stepping, which needs the ui adapter to resolve (the state found in the PR 107 run). Time inside the autoplay is the larger of the clock delta and `ticks * 0.25`, because `reseed=1` freezes `os.clock`.

## 3. Scenarios

| Id | Instances | What it checks | Needs |
| :--- | :--- | :--- | :--- |
| `M_tile` | 1 | hook (`T.hook`), the Loader stub pass-through, the report line, **`T.install` (`menu_tile install ok=true`)**, one prefix run per menu creation, `ui resolve=ok` and, if it fails, the full `diag` list; M6 read-only Mod Hub and ModRep calls | CI build, no save needed to read the menu |
| `M_ui_probe` | 1 | M5: the probe mod `mf3_ui_probe_1` in the menu state (`MF3_UI_PROBE_MODE=gallery`, `OPEN=1`, `AUTO=4` so no click is needed): install, settings read through plain `os.getenv` names, MainPage caught and restored, react members, at least 10 stages drawn, tour finished | CI build |
| `M_saves` | 1 | M7: `app.findAllSavegames`, the async object of `app.getSavegameInfo`, `info.mods`, `gameModDescs`, `modParams`, user data folder; M8 in the menu state of the tile (`m8_player`, stepped by the page's timer also on the ProgressPage): `setWaitForStartReadyGame`, `loadGame`, progress, the barrier (`isWaitForStartReadyGame` and progress 1), a 3 s hold, `startReadyGame`, the world runs | a save copy |
| `M_lobby` | 2 | host and join drive the tile's controller without clicks: install, saves listed, host check, hosting, join (the bridge connects asynchronously, so a connection that ends before the lobby phase is retried every 4 s; `joined` is logged only when the lobby phase is reached), diff, player list, ready marks, start, barrier, takeover by `SyncRuntime` on both sides (`lobby session taken over as host|join`), `sync: session running`, no `single player`, no `DESYNC`; `L.fail` (no `lobby FAIL` line) | CI build, `MF3_TEST_B`, no other game |

Checks at `warn` level report a deviation that does not fail the run (for example the pass-through stub, or M6 members the game does not have).

## 4. Reading the result

- `T.install` FAIL: read the `menu_tile install ... reason=... ui_reason=... kit_reason=...` line (D-144 adds the two reasons), then the `MF3MENUAUTO ui <what>=<ok|reason>` lines of `M_tile` (`diag`): one line per member the ui adapter needs (`ug_require`, `module_react`, `builtin`, the react members, `Orientation`, `menu.CardButton`, `StyleSheet`, `Vec2f`, `Vec4f`) and a final `resolve=`. The first missing member is the next code change.
- `M_lobby` stops at the first stage that does not finish within `MF3_AUTO_MENU_TIMEOUT` (150 s; loading 3 times that): the line `MF3MENUAUTO lobby FAIL stage=<s> reason=<r>` names it. Stages: host `open, go_host, check, host, wait_players, start, loading`; join `open, go_join, join, wait_diff, (wait_save), ready, loading`.
- `M_saves`: the `M7_*` driver events (`driver.txt`) carry the shapes of the results; M8 is in `bridge.log` as `MF3MENUAUTO m8 ...` lines (`api`, `load`, `progress`, `barrier`, `start`, `FAIL`), and the driver then waits a fixed 90 s (`M8_WORLD_RUNNING` mark): without a session it has no game counter (`wait_game_updates` ended `unsupported` in the first run), so the mark only shows that the game survived the start, and `M8.start` is the check for the start itself.

## 5. Limits and unverified items

- Every shape the automation reads from the game's menu state is `[HYPOTHESIS]` until the first run: `os.getenv` of a plain name passes through the bridge's hook to the real environment (check `P.settings`), `api.modhub` and `ModRep` members (M6), the async object of `app.getSavegameInfo` (`isCompleted()`, `get()`, result `info` or the object itself, from MPFever; M7), and the order of `loadGame` and the barrier calls (M8).
- M7 runs in the `--script` state, not in the menu state of the tile: it tells the shapes of the app functions; the menu state's privileges are what `M_tile` (M6) and `M_lobby` (the tile's own load) show.
- Hosting a save needs `await_info` for `app.getSavegameInfo`. `mf3_menu_ports.info_awaiter` (D-144) polls the async object from the controller's step; it is a best-effort adapter built on the MPFever shape, unverified. If it is wrong `M_lobby` stops at `host check` with `SAVE_INFO_FAILED` or a timeout and M7 shows the real shape.
- `M_ui_probe` leaves the tile uninstalled in that run (`reason=auto_m5`): the probe and the tile both replace MainPage.
- M6 does not ask `ModRep:exists` for an unknown id (it may assert, `ModRep.cpp:338`) and never subscribes to a mod: no Mod Hub changes without the owner's consent.
- The lobby run uses `127.0.0.1` and the default port 27150; two instances on one PC share the save folder, so no other game may run.

## Start barrier and injected clicks (D-150; the fallback since D-151)

[GRA] 2026-12-12: once the world UI of a load is built the menu state's step timer stops and the world waits for the start; neither the tile's page nor the `--script` driver is stepped, but a click on the game's Start button still runs Lua. The barrier is therefore driven by that click:

- Lua: the wrapped `app.startReadyGame` calls `gate.on_click`. The lobby controller's handler reports `lobby.loaded` once (`start clicked: world loaded, reported to the bridge: true`), then spins on `lobby.snapshot` until `session_start` (at most 60 s per click) and releases the world (`start clicked: session start seen, releasing the world`). The probe M8 of `M_saves` logs `barrier ... via=click` and `start ... via=click` from the same kind of wrapper.
- Runner: a slot of a scenario may carry `clicks`, a list of entries `{ after, until, delay_s, every_s, max, x, y }`. `after` is a regex on the lines of that instance in `bridge.log` (the lines are attributed by `pid=`); the countdown of `delay_s` starts when it first matches; then every `every_s` seconds the runner brings the window of that process to the front and clicks at the fraction `x`, `y` of its client area, until a line matching `until` appears or `max` clicks were made. Each click is printed as `slot N: kliknięcie k/max: ok x=.. y=.. client=WxH`. `M_lobby` and `M_saves` use `x=0.932`, `y=0.907` (the Start button on a 1920x1080 client area, from the owner's screenshot).
- Read after a run: in `bridge.log` the lines `blocked early startReadyGame`, `start clicked: ...`, `load poll: ...`, `step alive: ...` of both instances; in the console the click lines. If the console shows `no_window` or `client_too_small`, the process has no usable main window; if the clicks are `ok` but no `blocked early startReadyGame` follows, the click missed the button (exclusive full screen or another layout) and the fractions or the resolution need to be adjusted.
- Limit: a real player who clicks Start before the host has started sees the window blocked for up to 60 s per click. Since D-151 this holds only while the page's pump is dead; the scenarios no longer inject clicks.

## Start without a click: the page's pump (D-151)

`M_lobby` and `M_saves` no longer inject a click. The page now steps the controller from two sources: `react.onStepTimer` (worker thread, the source that stops at the barrier, D-150) and `react.onStep` (every frame, main thread; [HYPOTHESIS] it keeps running at the barrier because the game's own page still draws the Start button there). The controller reports `loaded` when the world waits for the start (progress 1) and releases it itself on `SESSION_START`.

- Command (no click, the runner does not touch the window): `.\tools\mf3_auto.ps1 run M_lobby -CiRun <id> -CommentPr <N> -Save MF3_TEST_B -Comment` (`-Pr` and `-CiRun` exclude each other); likewise `M_saves`.
- Read in `bridge.log`: `ui_game: step pump source=frame|timer ...` (which sources ran, first run and every 200 runs), `step alive: ... src=frame:N,timer:M` (counts per source while the world loads), `load poll: waiting=true progress=1` (the barrier), `world loaded, reported to the bridge`, `session start seen, world released by the step source=frame|timer`. Checks: `L.pump_release` (fail) and `M8.no_click` (fail) need the pump to start the world; `L.no_click` and `L.blocked_start` (warn) show that nobody clicked.
- If the run stalls at the barrier with `step alive` lines that stop (frame count frozen too), the frame hook is not stepped there either: the result is then the evidence for the next option (native start from the bridge, needs a Ghidra note; synthetic input is rejected, D-151). The click fallback stays: add the `clicks` entry of the section above to the slots to run the old path.
- A click on the game's Start button while the pump runs is harmless: it reports `loaded` if needed and returns at once (`start clicked: the pump is running, no wait in the click`); the 60 s blocking wait of D-150 remains only for a stalled pump.

## Mod download in the lobby (D-152, groups `MS`)

Status: implemented and unit-tested (Lua, Pester); in the game 2026-12-13 on `5ee66b8` (PR 119 comments 7668668118 and 7668766009): `M_modsync_hide` **PASS** (27 of 27) and `M_modsync` **PASS** (28 of 28) on the save copy `MF3_TEST_D` [GRA]. Limit of the PASS (PR 119 comment 7668801107): `M_modsync` does not prove a download from the network on that PC. The files of the mod in the shared `mod.io` folder kept their old timestamps, the install state still read `Installed` after the unsubscribe, and the step from `downloading` to `installed` took 0.16 s; likely another mod.io profile on the same PC holds the mod [HYPOTHESIS]. Verified [GRA]: the unsubscribe call, `ModRep` no longer listing the mod, the diff showing it as missing, the subscribe call, `ModRep` listing the mod again without a restart, and the diff turning ready. Open: a run in which the mod is absent from disk before the download, which would also show the intermediate `InstallState` values. The first guesses of the port were wrong and were corrected before the passing runs: the Mod Hub records live under `api.type.modhub` (lower case), so every subscribe ended with `no_modid_ctor`, and a callback result is an `AsyncResult` with `isSuccess()` / `getError()` that the field checks read as success even on failure (`5ee66b8`). Two scenarios, both on two instances of one PC, both end at "ready" without starting the world:

```powershell
.\tools\mf3_auto.ps1 run M_modsync_hide -CiRun <id> -CommentPr <N> -Save <save with a Mod Hub mod> -Comment   # first: touches nothing
.\tools\mf3_auto.ps1 run M_modsync      -CiRun <id> -CommentPr <N> -Save <save with a Mod Hub mod> -Comment   # removes one small Mod Hub mod and fetches it again
# or, for a pull request that carries the scenarios: -Pr <N> instead of -CiRun and -CommentPr
```

Prerequisites: the save needs `mf3_bridge_1`, `mf3_resync_1` and at least one Mod Hub (`mod.io`) mod (`L.host_check` requires `modhub=1` or more in the host's manifest line); Mod Hub is signed in on this PC (`D.started` requires `logged_in=true`); no other game running. `M_tile` must pass first (the tile must install).

| Variable (join slot) | Meaning |
| :--- | :--- |
| `MF3_AUTO_MENU_DOWNLOAD=1` | the script presses "Download N missing mods" itself (the consent a player gives by clicking) |
| `MF3_AUTO_MENU_DROP=smallest` | after the first diff matched, make the smallest Mod Hub mod of the host's manifest missing here (a mod id names a specific one) |
| `MF3_AUTO_MENU_DROP_MODE=unsubscribe` (default) / `hide` | `unsubscribe`: `api.modhub.unsubscribeModAsync`, `app.refreshMods`, wait until `getInstalledMods` no longer lists it; `hide`: the mod stays installed and only the mod check treats it as missing until the subscribe call returns |
| `MF3_AUTO_MENU_END=ready` (host and join) | the script ends when the lobby is ready; the world is not started |

Stages of the join after `joined`: `diff ready=true` (everything matches) → `drop` (`drop mod=<id> hub_id=<n> size=<bytes> mode=<m>`, `drop unsubscribe ok=...`, `drop done: ... is no longer installed`) → `wait_missing` (`diff after drop ready=false ... downloadable=1`) → `download` (`download requested`, `download state=...`, `download done ready=true`) → `ready` (`ready sent`, `DONE lobby ready, world skipped`). The lobby's own lines (`downloads started: ...`, `download <id>: subscribing|downloading|installed|visible`, `downloads finished: ...`) and the Mod Hub port's lines (`modhub: modhub ModId from ... value reads back`, `modhub subscribeModAsync result ...`) come from the product code and are the evidence for the guesses of D-152. The host's script ends with `DONE lobby ready, start skipped` once the join's ready mark arrived.

Reading a failure:

- `FAIL stage=drop reason=drop_unsubscribe_failed`: the constructor of the request or the call is wrong; read the `modhub: ...` lines (variants tried, `raised:` text). Use `M_modsync_hide` to test the rest meanwhile.
- `FAIL stage=drop reason=drop_still_installed`: the engine keeps listing an unsubscribed mod; whether a game restart is needed is then the open question of `mod_sync.md` §7.3.
- `FAIL stage=download reason=download_failed MODHUB_UNAVAILABLE:<detail>`: the detail is the callback's error, `install_state_none` (subscribed but the install state never left `None`, so the ModId passed to `getModInstallState` or the backend is wrong) or `download_timeout`.
- `FAIL stage=download reason=download_restart_required`: the mod was installed on disk but `ModRep` did not list it within 15 s after `app.refreshMods`; a restart (and a persisted join) would be needed.
- `restore:` lines: the run failed after the removal and the script subscribed to the mod again; check in the game's Mod Hub page that the mod is back.

Limits: the removal changes the owner's Mod Hub subscriptions for the time of the run (one small mod). Both instances share `C:\Users\Public\mod.io\10640`, so the host process sees the mod disappear and return; the host never loads the world in this scenario. Which Mod Hub calls work for a non-owner or an unsigned PC is not covered.

## Removal and save change in the lobby (D-158, group `ML`)

Status: implemented and unit-tested (Lua, Pester); in the game 2026-12-14 both scenarios PASS (23/23 each) on `MF3_TEST_B` with `MF3_TEST_C` as the second save [GRA]. The first `M_lobby_save` run failed: the host script started from the old snapshot, whose ready marks the bridge had already reset (`start err=not_ready`); the script now waits for the new manifest revision. Both scenarios run on two instances of one PC through the same autoplay as `M_lobby` and end with the world started, so the start after a removal or a save change is covered as well:

```powershell
.\tools\mf3_auto.ps1 run M_lobby_kick -Pr <N> -Save MF3_TEST_B -Comment                        # host removes the join once, the join comes back
.\tools\mf3_auto.ps1 run M_lobby_save -Pr <N> -Save MF3_TEST_B -Save2 <second save> -Comment   # host switches to the second save in the open lobby
.\tools\mf3_auto.ps1 run ML           -Pr <N> -Save MF3_TEST_B -Save2 <second save> -Comment   # both
```

Prerequisites: those of `M_lobby`; for `M_lobby_save` a second save copy with `mf3_bridge_1` and `mf3_resync_1` enabled, in the same save folder (both instances share it, so no download happens). Without `-Save2` the runner skips `M_lobby_save` (`brak: -Save2`).

| Variable | Slot | Meaning |
| :--- | :--- | :--- |
| `MF3_AUTO_MENU_KICK=<name>` | host | the first time every player is ready, remove the player with this name once (`ctl:kick`, D-130), then wait until the player list no longer shows it |
| `MF3_AUTO_MENU_SAVE2=<name>` | host | the first time every player is ready, select this save in the open lobby once (`begin_change_save`, the host check of the new save, `host`, D-131); `{SAVE2}` in a value is replaced by `-Save2` |
| `MF3_AUTO_MENU_REJOIN=1` | join | after a removal join the same host once more; without it a removal ends the run with `FAIL ... reason=removed_by_host` |

Host stages added after `wait_players`: `kick` → `wait_gone` (lines `kick sent player=<name> id=<n>`, `kick done: player <name> is no longer listed after <s> s, players=<n>`) and `change_save` → `check_save2` (lines `saves listed=...`, a second `host check ok mods=...`, `save changed to <name> rev=<rev> players=<name>+|-`, where `-` marks a player whose ready mark was cleared). The host then waits for every player to be ready again and starts the world. On the join, every ready mark is logged as `ready sent rev=<manifest rev> count=<n>`; the removal is logged as `removed by the host message=...` and is followed by a new `joined after ...`; a change of the host's manifest after the ready mark is logged as `host changed the save rev=<old>-><new> self_ready=<bool>` and sends the join back to the mod and save check (`wait_diff`, `wait_save`). The snapshot lines carry `rev=`.

Checks: `K.kick`, `K.gone`, `K.reason`, `K.rejoin` (two `joined after` lines), `K.ready_twice`; `S.save2_check` (two host checks), `S.change`, `S.cleared` (warn: the join's ready mark was cleared at the change), `S.rev`, `S.ready_twice`; then the start, takeover and `DESYNC` checks of `M_lobby`.

Limits: one PC shares the save folder, so the save transfer after a change (D-129) is not exercised; the "Remove" and "Change the save" buttons themselves are not pressed (the script calls the controller the buttons call), so their look and placement stay a manual check. Whether the game accepts a second host check of another save in the same menu session is [HYPOTHESIS] until the first run.
