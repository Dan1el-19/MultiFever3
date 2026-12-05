# PROGRESS

Single entry point for project status: what works, what does not, where the current code lives, and what is next. Status as of **2026-12-05 (evening)**, after the in-game tests of 2026-12-05 and the integration of PRs 47, 48, 51, 53 and 54 into the PR 37 branch.

Update this file in the same pull request that changes the state (merge, in-game test result, change of the task queue). Technical details live in `docs/STATUS.md`, decisions in `docs/DECISIONS.md`, the module map in `ENTRY.md`, working rules in `AGENTS.md`.

## 1. Goal and summary

Goal of v1: a playable two-player session (shared company, LAN/VPN) for *Transport Fever 3* (build **40444**, GOG, Windows x64) using lockstep over TCP, without Steamworks or a launcher.

Networking, protocol, resync, the C++/Lua command bridge and the in-game test automation are implemented, and parts of them have been verified in the game. **No player action such as building has yet been replicated between two game instances end to end**, and the game is not stepped per network tick, so world state can still diverge. `main` has not changed since PR 34 apart from documentation; all current work is on the branch of **PR 37**.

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
| Build (type 52) and a road built by the other player | **broken**: `encode_failed type=52` in both directions, nothing staged (`staged=0`); cause not yet identified; capture entry point and diagnostics reworked (D-95), not yet re-run in the game | [GRA] 2026-12-05 evening (comment 7446911120 on PR 37, head `bc88253`) |
| Session UI (`mod/mf3_ui_1`): the log says the window opens, appearance not inspected | unverified | stdout, 2026-12-05 |
| Handshake rejection on differing hashes, rejoin after a world change | unverified / missing | 2026-12-05 |
| Stepping the game per tick, deterministic world state | **not implemented** (needs Ghidra work) | `docs/STATUS.md` section 4.2 |
| Second computer over VPN, non-AMD CPUs | unverified | single test platform: one AMD PC |

## 3. Branches and pull requests

`main` is at the PROGRESS/cleanup commits only. The working base is the **PR 37** branch `claude/auto-mods-resync-debug-17964103552979` (base `main`, contains the former PRs 19, 24, 25, 28-33, 38-48, 51, 53, 54).

| PR | Branch | State | Next |
| :--- | :--- | :--- | :--- |
| **37** | `claude/auto-mods-resync-debug-17964103552979` | open, base `main`; integration branch | merge to `main` only after the in-game re-test and on the owner's explicit instruction |
| **59** | `claude/project-thread-lbzemo` (base: PR 37 branch) | merged into the PR 37 branch (tasks 4 and 5, D-93; contains PR 49) | none |
| 49 | `claude/project-thread-myx65o` | closed (merged through PR 59) | none |
| 26 | `fix/reseed-second-world` | closed (superseded by PR 56) | none |
| 19, 24, 25 | `claude/project-thread-rnqozp`, `feat/save-provider-bridge`, `feat/lua-cmd-bridge` | closed (content is in PR 37) | none |
| 35, 36, 50 | `docs/testy-w-grze-2026-12-04`, `claude/auto-fixes-...`, `fix/pr37-port-2026-12-05` | closed (content ported by PR 53) | none |
| 47, 48, 51, 53, 54, 56 | integration PRs (56 = D-92, task 2) | merged into the PR 37 branch | none |
| 52 | `claude/project-thread-jerhnk` | merged to `main` (this file) | none |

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

Kept: `main`, `claude/auto-mods-resync-debug-17964103552979` (PR 37). `claude/project-thread-myx65o` (PR 49) and `claude/project-thread-lbzemo` (PR 59) can be deleted after the merge. `fix/reseed-second-world` (PR 26, closed) and `claude/project-thread-cm56ui` (PR 56, merged) can be deleted too. The 2026-12-02/03 test results from `docs/testy-w-grze-2026-12-02` are preserved in `docs/testing/`.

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
| 7 | B3 capture (type 52): entry point independent of the pump and of the argument layout, `builder.*` diagnostics in `bridge.log` (D-95); re-test plan in `docs/testing/b3_retest.md` | 1 | PR open against the PR 37 branch; in-game re-test pending (part of task 6) |
| parallel | Ghidra sessions (prompts in `docs/testing/prompts/`): stepping (`StepsForBatch`), simulation loop, ID queue, `getLocalTime` | | required for determinism |

## 5. Rules

- **Language and style (public repository).** All repository text is written in English in a neutral, professional tone and does not address individuals: documentation, code comments, commit messages, pull request titles and descriptions, issue and review comments. Pull requests follow the repository template when one exists. Chat with the owner outside the repository is in Polish. See `AGENTS.md` section 6.
- Merge to `main` only on the owner's explicit instruction; green CI is necessary but not sufficient.
- `run C` and `B_autosave` may be run only on a build that contains PR 59 (per-instance autosave files); without it autosave on two instances of one PC crashes both games.
- In-game tests: use a save copy, exit without saving, move the player's `autosave_*` files away first (the game rotation deletes older ones), install and restore through `tools/mf3_dev.ps1`. A PASS from the automation must be cross-checked in `bridge.log` (`sync: STOPPED`).
- Label facts about the binary as [STAT] / [GRA] / [HYPOTHESIS]; do not guess. RVAs live in notes only; code uses the runtime resolver.
- Experimental functions in `game_bridge/` are disabled by default and enabled through `config.txt`.
- Clean-room: MPFever code may be copied with attribution (D-57); SwiftFever and FeverLink3 may not.
- Every development task: own thread, own branch, PR with scope, verification and open points; update this file and `docs/STATUS.md` on state changes.
- Changes to `net/`: prompt for the external agent (template: `docs/reviews/pr16_fix_prompt.md`).

## 6. Decision numbering

Decisions D-85, D-86, D-87, D-89, D-90 and D-91 were ported from the former fix branch (PR 53); D-85 of that branch (shared `commands.log`) was intentionally not ported because it contradicts D-52 (per-process logs). D-88 is reserved by PR 49 and D-94 is used. D-92 is used (task 2). D-93 is used (task 4). Free numbers: D-96 onwards (D-95 is used by task 7). `tools/check_docs.py` enforces uniqueness in CI.

## 7. Documentation language

Until the migration is complete, older documents are in Polish. Rule: every new or substantially edited document is written in English; no mass translation is done opportunistically inside feature PRs. A dedicated translation task (see `AGENTS.md` section 6) converts the remaining documents, starting with `README.md`, `AGENTS.md`, `ENTRY.md`, `docs/STATUS.md`, `docs/DECISIONS.md`.

## 8. Documents

| Topic | Location |
| :--- | :--- |
| Detailed technical status | `docs/STATUS.md` |
| Decision register | `docs/DECISIONS.md` |
| Module map | `ENTRY.md` |
| Rules, clean-room, build | `AGENTS.md` |
| In-game test plan and automation | `docs/testing/README.md`, `docs/testing/AUTOMATION.md` |
| Test results | `docs/testing/wyniki_2026-12-02.md`, `-12-03`, `-12-04`, `-12-05` (PR 37 branch) |
