# In-Game Test Plan: Determinism Hooks (`D-96` .. `D-100`)

Scope: in-game validation of the four default-off determinism hooks in `game_bridge/`:

- `det_script_pool=1` (`D-96`, `docs/re_notes/thread_pools_40444.md`)
- `det_sim_step=1` (`D-97`, `docs/re_notes/loop_state_ptr_40444.md`)
- `det_free_id_sort=1` (`D-98`, `docs/re_notes/free_id_queue_40444.md`)
- `det_getlocaltime=1` (`D-99`, `docs/re_notes/getlocaltime_40444.md`)

All four hooks default to `0` when absent from `mf3\config.txt` (`D-100`). Run all in-game tests on a **copy** of a savegame and exit without saving, installing and restoring via `tools/mf3_dev.ps1`. Back up `autosave_*` before launching if testing with autosave enabled.

---

## 0. Offline Pre-Check (Before Launching the Game)

Run `mf3_resolve_check.exe` against the clean game binary to confirm exact `count == 1` resolution for every hook chain:

```powershell
.\build\windows-msvc\tools\resolve_check\mf3_resolve_check.exe "C:\GOG Games\Transport Fever 3\TransportFever3.exe"
```

Expected: exit code `0`, `OK` lines printed for `det_script_pool`, `det_sim_step`, `det_free_id_sort`, and `det_getlocaltime`, zero `FAIL` lines.

---

## 1. Individual Hook Smoke Checks (Single Instance)

### 1.1 Hook 1 — `det_script_pool=1`

1. Configure `mf3\config.txt`:
   ```ini
   det_script_pool=1
   log_scripts=1
   ```
2. Load a save with active base/mod scripts, let simulation run for ~10 s, then exit to menu cleanly.
3. Inspect `mf3\bridge.log` and `mf3\commands_<pid>.log`:
   - `det_script_pool ACTIVE: pool=0x... hwc1=0x... hwc2=0x... tp_ctor=0x...` appears in `bridge.log`.
   - Exit summary reports `det_script_pool branch_overrides=1 count_overrides=1`.
   - Script update events in `commands_<pid>.log` (`updates total=... switches=...`) report **1 thread** (`switches=1` initial assignment, 0 ongoing worker-pool thread switches).
4. Reload a second world in the same process and confirm script updates still run sequentially on the simulation thread (verify whether `GetGameScriptSystemPool` is invoked once per process or per world; expect `overrides=1/1` on first world).

### 1.2 Hook 2 — `det_sim_step=1`

1. Configure `mf3\config.txt`:
   ```ini
   det_sim_step=1
   probe_gametime=1
   ```
2. Perform in one session:
   - Load world 1; verify session starts after the initial world-load pause without timing out on the ~11.4 s load gap (`WorldStartGate`).
   - Run 1x, 2x, and 4x speeds for 5 s each, then pause (`0x`) for 30 s.
   - Trigger a manual save (large map if available, observing the ~12–16 s save stall).
   - Exit to the main menu, then load world 2 in the same process, run for 5 s, and close the game.
3. Inspect `mf3\bridge.log`:
   - `det_sim_step ACTIVE: start=0x... stop=0x... loop=0x... step=0x... get_speed=0x... get_update_count=0x... get_game_time=0x...`.
   - `sim_step: world started gen=1 ...` on world 1; zero `world stopped` events during the 30 s pause or during manual `GameSave`; immediate `sim_step: world stopped (StopGameSim) gen=1` on exit to menu; `gen=2` on world 2 without crash, hang, or `read_fail`.
   - `det_sim_step gen=2 stops=1..2 steps=... speed_sim=... speed_other=... read_fail=0` at exit (verifying external UI `GetSpeed` callers continue seeing true speed).

### 1.3 Hook 3 — `det_free_id_sort=1`

1. Configure `mf3\config.txt`:
   ```ini
   det_free_id_sort=1
   ```
2. Load world 1, build and demolish multiple road/track segments and vehicles, reload world 2, build/demolish again, and exit.
3. Inspect `mf3\bridge.log`:
   - `det_free_id_sort ACTIVE: end_mod=0x... insert=0x... call=0x...`.
   - `det_free_id_sort calls=... sorted_batches=... sorted_ids=...` is non-zero; no assertions, entity ID corruptions, or `ecs::Replicator::Apply` mismatches occur.

### 1.4 Hook 4 — `det_getlocaltime=1`

1. Configure `mf3\config.txt` (both with `reseed=0` to verify standalone `_localtime64 -> _gmtime64` sharing, and with `reseed=1` to verify conflict-free coexistence):
   ```ini
   det_sim_step=1
   det_script_pool=1
   det_getlocaltime=1
   ```
2. Load a save whose time-of-day mode is set to `"Local"` (or switch the Time of Day cycle control to `Local Time` in the game bar).
3. Observe for 10 s running and 10 s paused, and open the Pause Menu so `WallClock` renders on `Main Thread`.
4. Inspect `mf3\bridge.log`:
   - `os._localtime64 UTC ACTIVE: ...` and `det_getlocaltime ACTIVE: ... localtime_utc=1`.
   - During pause, in-game time-of-day stops advancing once simulation ticks freeze.
   - `det_getlocaltime applied=... outside=... nocounter=0`: `applied > 0` from simulation callbacks (`game_time.script`) and `outside > 0` from Pause Menu `WallClock` (still displaying the OS wall clock).

---

## 2. Combined Two-Instance & Fail-Closed Checks

### 2.1 Combined Activation & Handshake Enforcement

1. Launch Host and Join (`sync=host` / `sync=join`) with identical flags:
   ```ini
   det_script_pool=1
   det_sim_step=1
   det_free_id_sort=1
   det_getlocaltime=1
   reseed=1
   ```
   - Confirm both instances compute matching `hook=` SHA-256 digests in `bridge.log` (`sync: handshake digests hook=...`) and reach `sync: session running`.
2. Repeat with `det_free_id_sort=0` on Join only:
   - Confirm Host rejects Join at handshake with `HookHashMismatch` (`hook set differs`).

### 2.2 Fail-Closed Blocking Check

1. On a test binary/config where a target resolver intentionally fails (or via unit verification when testing build upgrades):
   - Confirm `bridge.log` emits `FAIL-CLOSED: <hook> failed at <step> (...); Host/Join blocked`.
   - Confirm any previously installed `det_*` hooks in the same startup pass are rolled back cleanly.
   - Confirm `sync=host` / `sync=join` refuse to activate (`sync DISABLED: Host/Join blocked (fail-closed): ...`).
   - With `resync_provider=1` and `mod/mf3_ui_1` enabled, confirm the MF3 status panel displays `ERR:fail_closed:<hook>: <step> (<errc>)`.

## 3. Per-Tick Stepping (`det_tick_step=1`, D-161)

Not yet run in the game. The assumptions behind it (A1 to A6) were checked statically on build 40444 in `docs/re_notes/tick_step_40444.md` (PR 135); what changed in the code because of it is D-162. The pause-batch scripts remain an open source of drift (D-162 item 5, `docs/testing/prompts/ghidra_tick_step.md` follow-up).

1. Configuration on both instances (in addition to the session keys of the scenario):
   ```ini
   det_sim_step=1
   det_tick_step=1
   tick_step_max_per_batch=4
   sync_steps_per_tick=1
   ```
   `sync_steps_per_tick` (default 1) is the number of game updates granted per network tick at 1x; the network runs at 5 Hz and the native game runs about one update per 200-400 ms batch at 1x [STAT], so 1 is confirmed for the 5 Hz network tick (tick_step_40444.md section 6.3). `tick_step_max_per_batch` defaults to 4, the most the game runs in one batch itself.
   `det_tick_step=1` without `det_sim_step=1` is refused at start-up (`FAIL-CLOSED: det_tick_step ... det_sim_step=1 required`), so Host/Join stay blocked.
2. Scripted run (the build suite with stepping enabled, group `D_tick`):
   ```powershell
   .\tools\mf3_auto.ps1 run D_build_suite_tick -Pr <N> -Save MF3_TEST_B -Comment
   ```
3. Expected `bridge.log` lines:
   - start-up: `det_tick_step ACTIVE: swap=0x... (post-call) get_tick_count=0x... max_steps_per_batch=4 (world free until a session engages the stepper)`; a refusal names the step (`det_tick_step DISABLED: CGameTime::GetTickCount (Ambiguous)` means the structural resolver found zero or several candidates: run `mf3_resolve_check` on the image and report the candidates);
   - the first engaged call of `GetTickCount`: `det_tick_step: GetTickCount check ok (tickCount=... updateCount=...)`; `check FAILED, override disabled` means the resolved function is not the tick count (the world then diverges again, stop the run);
   - session start: `sync ACTIVE: ... tick_step=1 (EXPERIMENTAL)` (without `game stepping not controlled`);
   - no `sync: tick stepper refused tick` (the queue overflowed or the stepper was disengaged);
   - at exit: `det_tick_step engaged=... granted=... completed=... short=... resets=... orphaned=...` and `det_tick_step batches grant=... idle=... pass=... gate_waits=... swaps=... hook_swaps=... overrides=...`.
4. Checks of the scenario (`K.*`): `K.active` and `K.sync` (the stepper is installed and wired), `K.failclosed` (no fail-closed line), `K.refused` (no refused tick), `K.completed` (granted updates completed), `K.short` (warning only: a batch ran fewer updates than granted), `K.orphaned` (the orphan guard never freed the world). The checks of `D_build_suite` apply unchanged.
5. What to read beyond the checks:
   - both instances' `updateCount` at the same network tick: with stepping, a pause or a build on tick T must leave both games at the same count (the false drift of PR 125 came from different counts);
   - `gate_waits` against `grant`: a high share of waits means commands of a tick reach `CommandList::Add` late, so the world idles for a batch;
   - the game's speed at 1x, 2x and 4x compared with a run without stepping (`steps_per_tick_1x` is not calibrated, so the world may run faster or slower than the native game; record both).
