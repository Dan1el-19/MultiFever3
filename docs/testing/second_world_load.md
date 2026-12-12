# In-game test: second world load and pause (D-92)

Checks the fix that restricts the `GameTime.updateCount` getter to the entry of the script update (D-92). Same setup as the 2026-12-05 evening session (`docs/testing/wyniki_2026-12-05.md`, results comment on PR 37): build 40444, two instances on one PC, a copy of the save, exit without saving, install and restore through `tools/mf3_dev.ps1`. Config: `sync_intercept=1 lua_bridge=1 resync_provider=1 reseed=1`; mods `mf3_bridge` (with `mf3_codec`), `mf3_resync`, `mf3_ui_1`. Do not run `run C`, `B_autosave` or `autosave=1`.

Use the DLLs of the CI run for the head of the PR that contains D-92.

| # | Step | Pass criteria |
| :--- | :--- | :--- |
| 1 | Pause 10 s and 30 s (host only), then unpause (scenario `T1_pause`) | No `sync: STOPPED`, no `counter_unreadable_timeout`, no `DESYNC`; the join's `updateCount` stands during the pause and advances afterwards. This is the regression check for the rejected PR 26 line. |
| 2 | Pause on the **join** side and pause set while a session is starting | Same as 1. |
| 3 | Second world load in one process: both to the menu with `app.stopGame`, load the save again, host first (scenario `T2_reload`) | Host `loadGame` reaches `ready` in about 10 s (the join took about 10 s on 2026-12-05); a new session starts on both (`a new world is running, starting a new session`, `sync: session running`). No `0xc0000005`. |
| 4 | Repeat step 3 three times | Same as 3 each time; `bridge.log` shows `reseed callbacks=... nocounter=...` growing only slightly per load (callbacks before the first `Update` of a world). |
| 5 | First world load on the join, 5 launches | No `ecs::Engine::GetComponentDataIndex` assertion (2 of 5 on 2026-12-05). |
| 6 | `reseed=1` only, no session (`sync=` off), two world loads | No crash; `commands_<pid>.log` has `reseed pending` lines after each load. |

Cross-check every PASS of the automation in `bridge.log` (`sync: STOPPED` must not appear unexpectedly).

If step 3 still hangs: keep the minidump (`%APPDATA%\Transport Fever 3\crash_dump`) and the host's `bridge.log`; the getter is then not the cause, and the next suspects are the remaining readers of game memory on the loading path (`probe_game_time_changed` is off unless `probe_gametime=1`) and the session start gate. If step 1 fails: the `update_count`/entity handling in `on_update` is the place to look; the entity is not reset on an engine change by design.

## Open points

- The entity of the world's GameTime component is not reset when the engine changes. In all logs so far the entity is 2; if a second world ever reports another entity before its `GameTimeChanged`, the first `Update` reads with the old one.
- Confirmation of the cause (stale engine in `on_script_callback`) comes only from this test; the unit test pins the intended call pattern of the getter, not the game's behaviour.
