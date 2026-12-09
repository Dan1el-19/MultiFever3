# PROGRESS

Single entry point for project status: what works, what does not, where the current code lives, and what is next. Status as of **2026-12-06**, after the in-game tests of 2026-12-05, the integration of PRs 47-59 into the PR 37 branch and the merge of the four reverse-engineering notes (PRs 60-63) into `main`.

Update this file in the same pull request that changes the state (merge, in-game test result, change of the task queue). Technical details live in `docs/STATUS.md`, decisions in `docs/DECISIONS.md`, the module map in `ENTRY.md`, working rules in `AGENTS.md`.

## 1. Goal and summary

Goal of v1: a playable two-player session (shared company, LAN/VPN) for *Transport Fever 3* (build **40444**, GOG, Windows x64) using lockstep over TCP, without Steamworks or a launcher.

Networking, protocol, resync, the C++/Lua command bridge and the in-game test automation are implemented, and parts of them have been verified in the game. **No player action such as building has yet been replicated between two game instances end to end**, and the game is not stepped per network tick, so world state can still diverge. `main` has not changed since PR 34 apart from documentation and reverse-engineering notes; all current code work is on the branch of **PR 37**. The v1 scope and acceptance criteria are in section 5; the determinism hook plan is in section 6.

## 2. Verified in the game

`[GRA]` = observed in a running game. Sources: `docs/testing/wyniki_2026-12-04.md`, `docs/testing/wyniki_2026-12-05.md`, the results comment on PR 37 (2026-12-05).

The table reflects tests run **before** the fixes were ported to the PR 37 branch (PR 53). The ported code has not been run in the game yet; rows marked "with PR 50 fixes" await the re-test (task 6).

| Area | Status | Evidence |
| :--- | :--- | :--- |
| Test automation (`discover`, `smoke`), probes A1 (IPC reply allocator) and A2 (counter in `GameTimeChanged`) | works | [GRA] 2026-12-04, 2026-12-05 |
| `reseed=1`, three world reloads without a crash | works | [GRA] 2026-12-03/04 (PRs 19, 26) |
| Command bridge: `EntitySetName` in both directions | works | [GRA] 2026-12-03 (PR 25) |
| Host/join session, network handshake (equal hook and mod hashes) | works **only with the PR 50 fixes** | [GRA] 2026-12-05 |
| Manual and forced-desync resync, exit to menu, world change (B_resync, B_desync, B_exit, A3) | works **only with the PR 50 fixes** | [GRA] 2026-12-05 |
| Clean PR 37 head `d064b6d`: session dies while the world is loading (`heartbeat_timeout` after ~4 s) | **broken** | [GRA] 2026-12-05 |
| Pause longer than ~3 s closes the session (`counter_unreadable_timeout`); the joiner stays paused | **broken on the PR 50 build** (suspected PR 26 regression) | [GRA] 2026-12-05; the automation gave a false PASS (`B.rewound`) |
| Pause 10 s and 30 s on PR 37 head `bc88253` (no PR 26 line) | works | [GRA] 2026-12-05 evening (comment on PR 37) |
| Second world load in the same process: host hangs (`loadGame` never `ready`, then `0xc0000005`); first load on the join: `GetComponentDataIndex` assertion in 2 of 5 launches | **broken** on `bc88253`; fix in D-92 (getter only at the entry of the script update), **not yet run in the game** | [GRA] 2026-12-05 evening; cause [HYPOTHESIS], see `docs/re_notes/command_layer_40444.md` section 6 |
| Autosave P1 on two instances of one PC: both games crash ~3.5 min after the save; `saved` is logged despite the write error | **broken**; shared files fixed with `autosave_tag`, `saved` now needs the file, ordering of further autosaves instrumented (D-93), **not yet run in the game** | [GRA] 2026-12-05 |
| `mod/mf3_bridge` without `mf3_codec` (mod fails to load after a plain install) | **bug**; fixed in the installer (`mf3_include.json`, task 3), not yet run in the game | [GRA] 2026-12-05 |
| `mf3_dev.ps1 install -Pr N` (JSON parsing of `gh` output) | **bug** (fixed by `Invoke-Gh` in PR 53) | [GRA] 2026-12-05 |
| Build (type 52) and a road built by the other player | **`36b154e` (`B3_pr66` t1): host capture/transport succeeded (8 ms host `proposalApply` to join `replay_gui`), join crashed in `street_util::CreateShapes` (`construction_util_street.cpp:1502`, `Assertion 'pr.second' failed`, PR #66 comment 7473221996).** Root cause (`D-104`, TF3 40444 `[BIN]` + MPFever `a9e75db`): `CreateShapes` inserts both `nodeShapes` and `edgeShapes` into one shared `boundingVolumes` map, colliding when `renumber_street` numbered nodes and edges both from `-1`; hover previews also incremented `staged` (`staged=10, consumed=1`). Fixed in `fix/b3-gui-subscribe-tf3-proposal` with unified disjoint negative renumbering (edges `-1..-M`, nodes `-(M+1)..-(M+N)`), construction-segment filtering for station proposals, and `cmd.stage_preview` separation (`staged == consumed == applied`); **in-game re-test pending** | [GRA] 2026-12-07 `B3_pr66` on `36b154e` (comment 7473221996 on PR #66) |
| Build (type 52) and a road, schema path with the PR 77 retry-less variant | **`340c2d4` (`B3_pr66`): road FAIL.** The road was not built on the join (`map_util.h:22`), the balances of the two instances differed by 48 081, and no `DESYNC` was raised because only `sim_tick` was sampled in the game. PR 77 (retry without `laneConfigs`) is closed as superseded by PR 83 (tree mode, D-113); the missing world-state coverage is addressed by `world_sums=1` (D-112, PR 82) | [GRA] 2026-12-09 `B3_pr66` on `340c2d4` (record of PR 77) |
| Session UI (`mod/mf3_ui_1`): the log says the window opens, appearance not inspected | unverified | stdout, 2026-12-05 |
| Handshake rejection on differing hashes, rejoin after a world change | unverified / missing | 2026-12-05 |
| Stepping the game per tick, deterministic world state | **not implemented** (needs Ghidra work) | `docs/STATUS.md` section 4.2 |
| Second computer over VPN, non-AMD CPUs | unverified | single test platform: one AMD PC |

## 3. Branches and pull requests

`main` holds documentation only (PROGRESS, cleanup, reverse-engineering notes from PRs 60-63). The working base is the **PR 37** branch `claude/auto-mods-resync-debug-17964103552979` (base `main`, contains the former PRs 19, 24, 25, 28-33, 38-48, 51, 53, 54).

| PR | Branch | State | Next |
| :--- | :--- | :--- | :--- |
| **37** | `claude/auto-mods-resync-debug-17964103552979` | open, base `main`; integration branch | merge to `main` only after the in-game re-test and on the owner's explicit instruction |
| **59** | `claude/project-thread-lbzemo` (base: PR 37 branch) | merged into the PR 37 branch (tasks 4 and 5, D-93; contains PR 49) | none |
| 49 | `claude/project-thread-myx65o` | closed (merged through PR 59) | none |
| 26 | `fix/reseed-second-world` | closed (superseded by PR 56) | none |
| 19, 24, 25 | `claude/project-thread-rnqozp`, `feat/save-provider-bridge`, `feat/lua-cmd-bridge` | closed (content is in PR 37) | none |
| 35, 36, 50 | `docs/testy-w-grze-2026-12-04`, `claude/auto-fixes-...`, `fix/pr37-port-2026-12-05` | closed (content ported by PR 53) | none |
| 47, 48, 51, 53, 54, 56 | integration PRs (56 = D-92, task 2) | merged into the PR 37 branch | none |
| 52, 55 | `claude/project-thread-jerhnk` | merged to `main` (this file, language rule) | none |
| 68 | `claude/project-thread-lv61df` | open, base `main` (docs only: `docs/research/menu_tile.md`, D-102, task 11) | merge only on the owner's instruction |
| 60, 61, 62, 63 | `re/thread-pools-40444`, `re/loop-state-ptr-40444`, `re/free-id-queue-40444`, `re/getlocaltime-40444` | merged to `main` 2026-12-06 (documentation only: `docs/re_notes/`) | none; basis of the determinism plan (section 6) |
| 57, 58 | `claude/project-thread-4rmn3s`, `claude/project-thread-paqhf9` | merged into the PR 37 branch (task 7, task 3) | none |
| (new) | `claude/project-thread-tvzgg5` (base: `fix/b3-gui-subscribe-tf3-proposal`) | tree mode of type 52 (D-113): complete reflective dump with RAM caches per native class, binary value tree with a session string dictionary, per-build size and time log, behind `build_wire=1` (default off); PR open against the PR 66 branch; replaces the field-by-field patching of the schema path | first in-game run (`d226456`, PR 83 comment 7543342004) failed at the first native class (metatables carry no `__members`; `pairs` raised on a userdata); fix: member list via `obj.__members`, vectors by type name, opaque instead of abort, per-role fallback names, class diagnostics logged before the dump (D-113); next: in-game probe and B3 re-test with measurements: `docs/testing/prompts/build_wire_probe.md` (external agent); not to be merged without the in-game result |
| (new) | `fix/b3-gui-subscribe-tf3-proposal` (base: PR 37 branch) | open PR #66 against PR 37 branch (`D-101`, `D-103`, `D-104`, codec v4, Main-Thread GUI build replay, disjoint ID renumbering, `stage_preview`) | in-game `docs/testing/b3_retest.md` (road, track, small station) |

### Branches pending deletion

The automation proxy used by the agents refuses ref deletion, so these must be deleted by the repository owner. All content is already in `main` or in the PR 37 branch (or intentionally dropped).

```bash
git push origin --delete \
  fix/pr37-stack-2026-12-04 fix/pr37-port-2026-12-05 claude/port-pr50-to-pr37 \
  claude/auto-fixes-179639156119774 claude/mod-ids-check claude/project-thread-50f48u \
  claude/project-thread-jerhnk claude/project-thread-rnqozp \
  docs/testy-w-grze-2026-12-04 docs/testy-w-grze-2026-12-02 docs/porzadek \
  feat/lua-cmd-bridge feat/save-provider-bridge
```

```bash
git push origin --delete \
  claude/project-thread-myx65o claude/project-thread-lbzemo claude/project-thread-cm56ui \
  claude/project-thread-4rmn3s claude/project-thread-paqhf9 fix/reseed-second-world \
  re/thread-pools-40444 re/loop-state-ptr-40444 re/free-id-queue-40444 re/getlocaltime-40444
```

The second list covers branches of merged or closed PRs (49, 59, 56, 57, 58, 26 and the four `re/*` note branches). Kept: `main` and `claude/auto-mods-resync-debug-17964103552979` (PR 37). The 2026-12-02/03 test results from `docs/testy-w-grze-2026-12-02` are preserved in `docs/testing/`.

## 4. Task queue

Each development task is a separate thread and a separate branch from the current PR 37 head. Changes to `net/` are delivered only as a prompt for the external agent. In-game testing is batched into one local session (task 6).

| # | Task | Depends on | Status |
| :--- | :--- | :--- | :--- |
| 0 | Merge PRs 47, 51, 48 into the PR 37 branch | | done |
| 1 | Port the PR 50 fixes (session start after world load, session cycle on world change, `app.saveGame` callback, `Invoke-Gh`, resync diagnostics, per-session flight record, `mf3_auto` capture) without the PR 26 line, renumber decisions | 0 | done (PR 53); not yet run in the game |
| 2 | Getter only at the entry of the script update, safe on a second world load, no pause regression (D-92), with a unit test (`tests/bridge/test_command_log.cpp`, CI Windows); in-game plan: `docs/testing/second_world_load.md` | 1 | done (PR 56, CI green); not run in the game |
| 3 | Ship `mf3_codec` inside the mod on every install (`mf3_dev.ps1 install`), with a Pester test (`mod/mf3_bridge/mf3_include.json`, `New-Mf3StagedMod` in `mf3_dev.ps1`) | 1 | done (PR open against the PR 37 branch; in-game check pending) |
| 4 | Autosave: instance-specific file name for single-PC tests (`autosave_tag`, set by `mf3_auto`), no `saved` without the file, count of the game's autosave requests with a warning when they stop (whether the game orders again after a dropped command stays open until the game test; fallbacks in `docs/AUTOSAVE_DESIGN.md` section 7) | 1 | done (D-93); not run in the game |
| 5 | PR 49: `B_autosave` (file collision, deletion of the player's autosaves by rotation) and `B.rewound` (false PASS: `max: 0` on every unexpected `sync: STOPPED`) | 2, 4 | done: PR 49 merged into the PR 37 branch with `autosave_tag` per slot, `protectSaves`, `A.requests`/`A.silent`, widened `B.rewound`/`R.rewound` (D-93); not run in the game |
| 6 | Re-test in the game: `B_session`, autosave, manual B3 (both `stage_match` modes); then Lua time (`mf3_ostime`, `reseed=1`), N1 (active mod list and save path), UI part C | 1-5 | owner, one local session |
| 7 | B3 capture & replay (type 52): sim-side `state` subscription (`D-101`) + TF3 build 40444 `BaseEdge.laneConfigs`, `RoadType`, `nodeConfigsToAdd`, `Context.new()`, Main-Thread `guiUpdate` routing (`D-103`) + unified disjoint negative renumbering for `CreateShapes` `boundingVolumes`, station construction-segment filtering, and `cmd.stage_preview` (`D-104`); re-test plan in `docs/testing/b3_retest.md` | 1 | `ea2f291` failed subscription; `db6c197` failed `Unknown exception`; `36b154e` crashed join on `CreateShapes` `pr.second` with 8 ms latency (comment 7473221996); `D-104` fixes landed on `fix/b3-gui-subscribe-tf3-proposal` (PR #66), waiting for CI and in-game re-test; **2026-12-09 direction change (owner):** no further field-by-field patching of the replay; tree mode `build_wire=1` (D-113: complete reflective dump via `__members`, RAM caches per class and per asset name, binary tree, per-build size/time log) on `claude/project-thread-tvzgg5`, unit-tested on mocks, **in-game probe and re-test pending** (`docs/testing/prompts/build_wire_probe.md`); PR 77 (retry without `laneConfigs`) is expected to be superseded, to be closed only on the owner's word |
| 8 | Determinism hooks (section 6): single-worker script pool (`det_script_pool`), per-step `CGameTime` plus world start/stop (`det_sim_step`), sorted free-ID insertion (`det_free_id_sort`), simulation-thread `getLocalTime` (`det_getlocaltime`), each behind a default-off flag with `count == 1` runtime resolution and fail-closed Host/Join blocking (`D-96`..`D-100`) | RE notes (PRs 60-63) | implemented in PR open against PR 37 branch (unit tests + offline build-40444 `resolve_check` green); in-game check pending (`docs/testing/determinism_hooks.md`) |
| 9 | Host-to-join mod synchronization (v1 scope, section 5): specification & build 40444 verification ([`docs/research/mod_sync.md`](docs/research/mod_sync.md)), in-game probe plan ([`docs/testing/mod_sync_probe.md`](docs/testing/mod_sync_probe.md)); implementation design & `net/` agent prompt next | D-83 hashes | research done (`docs/research/mod_sync.md`); runs in the menu page of task 11 (Mod Hub is privileged and menu-only) |
| 10 | Large-save acceptance measurement (section 5) | 6, 8, 9 | not started |
| 11 | Own "Multiplayer" tile in the main menu (D-102): lobby, mod check and download, then load and start of the world, no launcher. Research and architecture: `docs/research/menu_tile.md` (requirements for `net/` in §5, probe checklist M1-M10 in §7, slicing in §8). Probes M1-M10 and the `net/` prompt are heavy local work for the external agent | RE of `lua_load` (M2), `net/` lobby phase | research done (PR 68 against `main`); static probes M1 and M2 done 2026-12-06 (`docs/re_notes/menu_lua_load_40444.md`: hook route confirmed, `lua_load` resolvable with `count == 1`, lobby must live in the `MainPage` replacement, start barrier needs a `ProgressPage` replacement); probes M3-M10 (game needed), hook and implementation not started; behind `menu_tile=1`, default off |
| Ghidra | `steps_for_batch` is covered by PR 61 (no further session). `entity_exists` and `terrain_brush_save` are deferred; prompts remain in `docs/testing/prompts/` | | deferred |

## 5. v1 scope and acceptance criteria

**Scope additions.** The host synchronizes its mods to the joining players, as the prior-art mod MPFever does (task 9). Verification only (equal `mod_set_sha256`, D-83) is already implemented; transfer or enforcement of the host's mod set is not.

**Why large saves matter.** Prior art (MPFever) is reported to become unstable in large games: with 40-70 mods and an extensive map, a heavy save, frequent resyncs because the game drifts out of sync, long delays of player actions, a strongly slowing simulation and a large FPS drop ([owner report], not measured by this project). v1 targets exactly this case.

**Acceptance criterion for v1.** A large save with 40-70 mods, played by two instances, with measurements of:

1. delay between a player action and its execution on the other instance;
2. resyncs per hour;
3. FPS and simulation speed at 4x;
4. the same measurements with and without the mod installed (overhead of the mod itself).

The criterion is measured in the single batched in-game session (task 10) once tasks 6, 8 and 9 are done. Until then v1 is not considered complete regardless of the state of the individual features.

## 6. Determinism plan (four hooks)

Basis: the reverse-engineering notes `docs/re_notes/thread_pools_40444.md`, `loop_state_ptr_40444.md`, `free_id_queue_40444.md`, `getlocaltime_40444.md` (statically derived, build 40444; none of this has been run in the game). All hooks use SafetyHook, runtime resolution with exact-count targets, fail-closed behaviour, and are **disabled by default behind a flag** in `config.txt`. No addresses or offsets are stored in code.

| # | Hook | Purpose | Source / Decisions |
| :--- | :--- | :--- | :--- |
| 1 | `GameScriptSystem` pool forced to one worker (`det_script_pool=1`, Option A) | two post-call `SafetyHookMid` hooks inside `GetGameScriptSystemPool` set `_Thrd_hardware_concurrency()` returns to `1` without touching `MSVCP140.DLL`, so script updates and Lua-state initialization run inline on the simulation thread in a fixed order | `thread_pools_40444.md`, `D-96`, `D-100` |
| 2 | Simulation step (`det_sim_step=1`): `CGameTime*` captured from `CGameTime::GetSpeed` inside `GameSim::Step` plus `StartGameSim`/`StopGameSim` Method A lifecycle | replaces PR 56 (`D-92`) getter-at-script-update workaround with live per-step `GetUpdateCount`/`GetGameTime` reads and explicit world start/stop lifecycle immune to 12–16 s `GameSave` pauses | `loop_state_ptr_40444.md`, `D-97`, `D-100` |
| 3 | Sorting of `[first, last)` inserted into `m_freeIds` at `EndModification`'s unique bulk-insert callee (`det_free_id_sort=1`) | canonical ascending entity ID reuse order per modification batch with zero `std::deque` layout dependency | `free_id_queue_40444.md`, `D-98`, `D-100` |
| 4 | `getLocalTime` (`det_getlocaltime=1`): Option A1a post-call `MidHook` after `_Xtime_get_ticks` plus shared `_localtime64 -> _gmtime64` UTC redirect | deterministic game time only on the simulation thread (GUI `WallClock` untouched) so `"Local"` time-of-day mode does not depend on wall clock, timezone, or DST | `getlocaltime_40444.md`, `D-99`, `D-100` |

Open points: whether hook 2 can drive stepping per network tick (`steps_per_tick_1x` calibration), interaction of hook 1 with simulation speed on large saves (acceptance criterion 3), and the persistence of the single-worker pool across a second world load (analysed statically only).

## 7. Decision numbering

Decisions D-85, D-86, D-87, D-89, D-90 and D-91 were ported from the former fix branch (PR 53); D-85 of that branch (shared `commands.log`) was intentionally not ported because it contradicts D-52 (per-process logs). D-88 is reserved by PR 49 and D-94 is used. D-92 is used (task 2). D-93 is used (task 4). D-95 is used (PR 57). D-96 through D-100 are used by task 8 (determinism hooks, PR 65). D-101 is used (B3 `state` subscription, PR 66). D-102 is used by task 11 (main-menu tile, PR 68). D-103 is used (`WorldBuildProposal` TF3 40444 reconstruction, codec v4, Main-Thread GUI routing, PR 66). D-104 is used (`CreateShapes` disjoint negative renumbering, construction-segment filtering, `cmd.stage_preview`, PR 66). D-113 is used (tree mode of type 52, thread branch `claude/project-thread-tvzgg5`). Free numbers: D-105 onwards on this branch; on the integration branches D-114 onwards (check the base before pushing). `tools/check_docs.py` enforces uniqueness in CI.

## 8. Documentation language

Until the migration is complete, older documents are in Polish. Rule: every new or substantially edited document is written in English; no mass translation is done opportunistically inside feature PRs. A dedicated translation task (see `AGENTS.md` section 6) converts the remaining documents, starting with `README.md`, `AGENTS.md`, `ENTRY.md`, `docs/STATUS.md`, `docs/DECISIONS.md`.

## 9. Documents

| Topic | Location |
| :--- | :--- |
| Detailed technical status | `docs/STATUS.md` |
| Decision register | `docs/DECISIONS.md` |
| Module map | `ENTRY.md` |
| Rules, clean-room, build | `AGENTS.md` |
| In-game test plan and automation | `docs/testing/README.md`, `docs/testing/AUTOMATION.md` |
| Main-menu tile: prior art, architecture, `net/` requirements, probe checklist | `docs/research/menu_tile.md` |
| Mod synchronization research & probe plan | [`docs/research/mod_sync.md`](docs/research/mod_sync.md), [`docs/testing/mod_sync_probe.md`](docs/testing/mod_sync_probe.md) |
| Test results | `docs/testing/wyniki_2026-12-02.md`, `-12-03`, `-12-04`, `-12-05` (PR 37 branch) |

## 10. Rules

- **Language and style (public repository).** All repository text is written in English in a neutral, professional tone and does not address individuals: documentation, code comments, commit messages, pull request titles and descriptions, issue and review comments. Pull requests follow the repository template when one exists. Chat with the owner outside the repository is in Polish. See `AGENTS.md` section 6.
- Merge to `main` only on the owner's explicit instruction; green CI is necessary but not sufficient.
- `run C` and `B_autosave` may be run only on a build that contains PR 59 (per-instance autosave files); without it autosave on two instances of one PC crashes both games.
- In-game tests: use a save copy, exit without saving, move the player's `autosave_*` files away first (the game rotation deletes older ones), install and restore through `tools/mf3_dev.ps1`. A PASS from the automation must be cross-checked in `bridge.log` (`sync: STOPPED`).
- Label facts about the binary as [STAT] / [GRA] / [HYPOTHESIS]; do not guess. RVAs live in notes only; code uses the runtime resolver.
- Experimental functions in `game_bridge/` are disabled by default and enabled through `config.txt`.
- Clean-room: MPFever code may be copied with attribution (D-57); SwiftFever and FeverLink3 may not.
- Every development task: own thread, own branch, PR with scope, verification and open points; update this file and `docs/STATUS.md` on state changes.
- Changes to `net/`: prompt for the external agent (template: `docs/reviews/pr16_fix_prompt.md`).
