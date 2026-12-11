# PROGRESS

Single entry point for project status: what works, what does not, where the current code lives, and what is next. Status as of **2026-12-09**, after the in-game tests of 2026-12-05, the integration of PRs 47-59 into the PR 37 branch, the merge of the reverse-engineering notes (PRs 60-63) into `main` and the merge of PRs 67, 68 and 70-74 (mod synchronization core, menu tile Lua layer, UI kit, UI framework probe, UI research) into `main`; updated **2026-12-11** with the lobby wiring of the menu tile (PR 95, D-124) and its hand-over to the in-game runtime (`sync=menu`, PR 100, D-127), both not merged. Everything that needs the game is collected in section 4.1.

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
| Autosave P1, further autosaves: first synchronised autosave works on both instances (~0.9 s, ~18.8 MB, no `DESYNC`), then the host's game never orders another (`game_requests=1` for ~6 min), indicator stays visible | **broken** on `90f268b`; releasing the game's command (D-103) crashed the host on `f1db7ae` (`IsCurrentlySaving()` assertion); fix in D-104 (command dropped again, host timer orders every save): **works** in the game on `8bfc645`, 9 consecutive saves on both peers in ~10 min, manual and quick save fine | [GRA] 2026-12-06 (comment on PR 37), [GRA] 2026-12-07 and 2026-12-09 (comments on PR 69, `B_autosave`) |
| `mod/mf3_bridge` without `mf3_codec` (mod fails to load after a plain install) | **bug**; fixed in the installer (`mf3_include.json`, task 3), not yet run in the game | [GRA] 2026-12-05 |
| `mf3_dev.ps1 install -Pr N` (JSON parsing of `gh` output) | **bug** (fixed by `Invoke-Gh` in PR 53) | [GRA] 2026-12-05 |
| Build (type 52) and a road built by the other player | **broken**: `encode_failed type=52` in both directions, nothing staged (`staged=0`); cause not yet identified; capture entry point and diagnostics reworked (D-95), not yet re-run in the game | [GRA] 2026-12-05 evening (comment 7446911120 on PR 37, head `bc88253`) |
| Desync check after a build: B3 on PR 66 `340c2d4` left the road unbuilt on the joiner and the balances 48 081 apart with no `DESYNC` (the sampled lanes did not include the road network or balances) | **gap**; lanes `finance`, `road_edges`, `road_nodes` added behind `world_sums=1` (D-112, task 14). First in-game run (`c444ae3`, 2026-12-09): plumbing works, all three lanes blind (`accounts=0 edges=0 nodes=0`, component not found); read paths reworked in D-118; second run (`1840f2a`): still blind because the engine functions are callable tables, not functions; third run (`0655580`): **lanes read real data** (`accounts=1 edges=457 nodes=450`, equal on both instances, no `DESYNC`); negative control (`4baa48a`, 2026-12-10): a join from a save copy with one more road raised `DESYNC lane=road_edges` and the automatic resync repaired it; so the lanes **work in the paused, quiet state** (running games are still unchecked, task 8). Side observation: a join that loads a save written while paused did not start the session until the game was set to 1x [HYPOTHESIS] | owner's B3 report 2026-12-09; comment 7551760943 on PR 37 (raw logs not in the repository) |
| Session UI (`mod/mf3_ui_1`): the log says the window opens, appearance not inspected | unverified | stdout, 2026-12-05 |
| Handshake rejection on differing hashes, rejoin after a world change | unverified / missing | 2026-12-05 |
| Stepping the game per tick, deterministic world state | **not implemented** (needs Ghidra work) | `docs/STATUS.md` section 4.2 |
| Second computer over VPN, non-AMD CPUs | unverified | single test platform: one AMD PC |

## 3. Branches and pull requests

`main` holds documentation and the portable, unit-tested code that does not need an in-game run (reverse-engineering notes from PRs 60-63, mod synchronization core, `net/` lobby phase, menu channel codec and router, menu tile Lua layer, UI kit and probes). The working base is the **PR 37** branch `claude/auto-mods-resync-debug-17964103552979` (base `main`, contains the former PRs 19, 24, 25, 28-33, 38-48, 51, 53, 54).

| PR | Branch | State | Next |
| :--- | :--- | :--- | :--- |
| **37** | `claude/auto-mods-resync-debug-17964103552979` | open, base `main`; integration branch (contains PRs 65, 69, 82, 84 and `main`) | merge to `main` only after the in-game re-test and on the owner's explicit instruction |
| **91** | `claude/project-thread-95h2t8` | open, base: PR 37 branch (task 14: world sums read paths, D-118, `world_sums_inventory` diagnostics, negative control `docs/testing/world_sums_retest.md`); CI green on `4baa48a`; in-game Part 1 and Part 2 PASS | merge into the PR 37 branch only on the owner's instruction |
| **66** | `fix/b3-gui-subscribe-tf3-proposal` | open, base: PR 37 branch (task 7, B3 build capture and replay, D-101, D-116, D-117, `CODEC_VERSION 4`); synchronized with the PR 37 branch 2026-12-09 (its former decisions D-103 and D-104 were renumbered to D-116 and D-117 because they collided with the autosave decisions); CI green | in-game re-test (`docs/testing/b3_retest.md`) |
| **83** | `claude/project-thread-tvzgg5` | open, base: PR 66 branch (tree mode of type 52, `build_wire=1`, D-113); CI green | in-game probe and re-test; follows PR 66 |
| **76** | `feat/menu-tile-lua-load` | open, base: PR 37 branch (task 11, Task A: `lua_load` hook and one-line prefix, D-109; contains PR 78); synchronized with the PR 37 branch 2026-12-09; CI green | in-game probes M5-M8 |
| **95** | `claude/project-thread-vp5kz7` | open (draft), base `main`; lobby wiring of the menu tile (`LOBBY_STATE` / `LOBBY_READY` in `net/`, `NetMenuLobby` adapter, D-124) | review; in-game run after the wiring into the menu channel (section 4.1) |
| **100** | `claude/project-thread-vp5kz7-menu-wiring` | open (draft), base: PR 37 branch, contains PR 95; `sync=menu`: `MenuLobbyService` on the `lobby.` IPC route and the hand-over of the started lobby session to `SyncRuntime` (D-127) | review; merge after PR 95; in-game run needs the menu tile transport of PR 76 (section 4.1) |
| **103** | `claude/project-thread-vp5kz7-lobby-save` | open (draft), base: PR 95 branch; save transfer in the lobby (`LOBBY_SAVE_*` in `net/`, `ILobbySaveSource` / `ILobbySaveSink`, D-128, R6 of `menu_tile.md` §5) | review; bridge source and sink over the save folder, `NetMenuLobby` and Lua wiring (follow-up); in-game run with the lobby (section 4.1) |
| **104** | `claude/project-thread-vp5kz7-lobby-save-bridge` | open (draft), base: PR 100 branch, contains PR 103; bridge side of the save transfer in the lobby: save folder source and sink (never replaces a save), automatic download by the join, route `lobby.fetch_save`, progress and retry in the menu (D-129) | review; merge after PRs 100 and 103; in-game run with the lobby (section 4.1) |
| **105** | `claude/project-thread-vp5kz7-lobby-kick` | open (draft), base: PR 104 branch; the host removes a player from the lobby (`lobby.kick`, `IMenuLobbyNet::kick`, "Remove" button in the menu, D-130); no `net/` change | review; merge after PR 104; in-game run with the lobby (section 4.1) |
| **106** | `claude/project-thread-vp5kz7-lobby-save-change` | open (draft), base: PR 105 branch; the host selects another save in the open lobby (`LockstepHost::set_lobby_save`, a second `MOD_MANIFEST` replaces the first in the lobby, `lobby.change_save`, "Change the save" in the menu, D-131) | review; merge after PR 105; in-game run with the lobby (section 4.1) |
| 77 | `claude/project-thread-d0bcyy` | closed 2026-12-09, superseded by PR 83 | none |
| 78 | `claude/project-thread-a9c3oy` | merged into the PR 76 branch 2026-12-09 (skip the Loader require stub, M9) | none |
| 65, 69, 82, 84 | `feat/determinism-hooks`, `claude/project-thread-deibcg`, `-aqe70x`, `-r6x44u` | merged into the PR 37 branch (determinism hooks D-96..D-100; autosave D-103/D-104; world sums D-112; resync stage timings) | none |
| 64, 67, 75, 80, 81, 87, 88 | docs and progress threads | merged to `main` (PROGRESS updates, `docs/research/mod_sync.md`, mod sync package index D-111) | none |
| **59** | `claude/project-thread-lbzemo` (base: PR 37 branch) | merged into the PR 37 branch (tasks 4 and 5, D-93; contains PR 49) | none |
| 49 | `claude/project-thread-myx65o` | closed (merged through PR 59) | none |
| 26 | `fix/reseed-second-world` | closed (superseded by PR 56) | none |
| 19, 24, 25 | `claude/project-thread-rnqozp`, `feat/save-provider-bridge`, `feat/lua-cmd-bridge` | closed (content is in PR 37) | none |
| 35, 36, 50 | `docs/testy-w-grze-2026-12-04`, `claude/auto-fixes-...`, `fix/pr37-port-2026-12-05` | closed (content ported by PR 53) | none |
| 47, 48, 51, 53, 54, 56 | integration PRs (56 = D-92, task 2) | merged into the PR 37 branch | none |
| 52, 55 | `claude/project-thread-jerhnk` | merged to `main` (this file, language rule) | none |
| 68 | `claude/project-thread-lv61df` | merged to `main` (docs only: `docs/research/menu_tile.md`, D-102, task 11) | none |
| 70, 71, 73 | `claude/project-thread-tjiaed`, `-l4s29k`, `-ipii0u` | merged to `main` 2026-12-08 (task 11: Lua layer skeleton of the menu tile `mod/mf3_menu/` D-105; UI kit D-106; UI framework probe `mod/mf3_ui_probe/` and `tools/ui_inventory_static.py` D-108) | none |
| 72 | `claude/project-thread-g5sm46` | merged to `main` 2026-12-08 (task 9: mod synchronization core `core/modset`, D-107) | none |
| 74 | `claude/project-thread-n2eeif` | merged to `main` 2026-12-08 (docs only: `docs/research/menu_ui_mods.md`, `docs/COMPATIBILITY.md`) | none |
| 85 | `claude/project-thread-adtw61` | merged to `main` 2026-12-09 (task 9: `net/` lobby phase and mod manifest exchange, D-114) | none |
| 86 | `claude/project-thread-jy8he5` | merged to `main` 2026-12-09 (task 9: menu channel codec `menu_ipc`, router `MenuRoutes`, interface `IMenuLobbyNet`, MF3 version comparison in Lua, `IndexStats`, D-115) | none |
| 79 | `claude/project-thread-tcaedn` | merged to `main` 2026-12-09 (task 12: detected-mods screen, compatibility data and generator, D-110) | none |
| 60, 61, 62, 63 | `re/thread-pools-40444`, `re/loop-state-ptr-40444`, `re/free-id-queue-40444`, `re/getlocaltime-40444` | merged to `main` 2026-12-06 (documentation only: `docs/re_notes/`) | none; basis of the determinism plan (section 6) |
| 57, 58 | `claude/project-thread-4rmn3s`, `claude/project-thread-paqhf9` | merged into the PR 37 branch (task 7, task 3) | none |

### Branches pending deletion

The automation proxy used by the agents refuses ref deletion, so these must be deleted by the repository owner. Every listed branch belongs to a merged or closed PR whose content is in `main`, in the PR 37 branch or in the PR 76 branch (PR 78), or was intentionally dropped (PR 77, superseded by PR 83). The branches deleted earlier (2026-12-05/06 lists) are no longer present on the remote.

```bash
git push origin --delete \
  claude/project-thread-72abts claude/project-thread-a9c3oy claude/project-thread-adtw61 \
  claude/project-thread-aqe70x claude/project-thread-d0bcyy claude/project-thread-deibcg \
  claude/project-thread-g5sm46 claude/project-thread-ipii0u claude/project-thread-jy8he5 \
  claude/project-thread-jy8he5-progress claude/project-thread-l4s29k claude/project-thread-lv61df \
  claude/project-thread-n2eeif claude/project-thread-r6x44u claude/project-thread-tcaedn \
  claude/project-thread-tjiaed claude/project-thread-x5uoap docs/mod-sync-spec
```

Kept: `main`, the PR 37 branch `claude/auto-mods-resync-debug-17964103552979`, and the branches of the open PRs 66, 76 and 83 (`fix/b3-gui-subscribe-tf3-proposal`, `feat/menu-tile-lua-load`, `claude/project-thread-tvzgg5`). The 2026-12-02/03 test results are preserved in `docs/testing/`.

## 4. Task queue

Each development task is a separate thread and a separate branch from the current PR 37 head. Changes to `net/` are delivered only as a prompt for the external agent. In-game testing is batched into one local session (task 6).

| # | Task | Depends on | Status |
| :--- | :--- | :--- | :--- |
| 0 | Merge PRs 47, 51, 48 into the PR 37 branch | | done |
| 1 | Port the PR 50 fixes (session start after world load, session cycle on world change, `app.saveGame` callback, `Invoke-Gh`, resync diagnostics, per-session flight record, `mf3_auto` capture) without the PR 26 line, renumber decisions | 0 | done (PR 53); not yet run in the game |
| 2 | Getter only at the entry of the script update, safe on a second world load, no pause regression (D-92), with a unit test (`tests/bridge/test_command_log.cpp`, CI Windows); in-game plan: `docs/testing/second_world_load.md` | 1 | done (PR 56, CI green); not run in the game |
| 3 | Ship `mf3_codec` inside the mod on every install (`mf3_dev.ps1 install`), with a Pester test (`mod/mf3_bridge/mf3_include.json`, `New-Mf3StagedMod` in `mf3_dev.ps1`) | 1 | done (PR open against the PR 37 branch; in-game check pending) |
| 4 | Autosave: instance-specific file name for single-PC tests (`autosave_tag`, set by `mf3_auto`), no `saved` without the file, count of the game's autosave requests with a warning when they stop (whether the game orders again after a dropped command stays open until the game test; fallbacks in `docs/AUTOSAVE_DESIGN.md` section 7) | 1 | done (D-93); in-game 2026-12-06: first autosave OK, then the game stopped ordering, fixed by task 13 |
| 5 | PR 49: `B_autosave` (file collision, deletion of the player's autosaves by rotation) and `B.rewound` (false PASS: `max: 0` on every unexpected `sync: STOPPED`) | 2, 4 | done: PR 49 merged into the PR 37 branch with `autosave_tag` per slot, `protectSaves`, `A.requests`/`A.silent`, widened `B.rewound`/`R.rewound` (D-93); not run in the game |
| 6 | Re-test in the game: `B_session`, autosave, manual B3 (both `stage_match` modes); then Lua time (`mf3_ostime`, `reseed=1`), N1 (active mod list and save path), UI part C | 1-5 | owner, one local session |
| 7 | B3 capture (type 52): entry point independent of the pump and of the argument layout, `builder.*` diagnostics in `bridge.log` (D-95); re-test plan in `docs/testing/b3_retest.md` | 1 | PR open against the PR 37 branch; in-game re-test pending (part of task 6) |
| 8 | Determinism hooks (section 6): single-worker script pool (`det_script_pool`), per-step `CGameTime` plus world start/stop (`det_sim_step`), sorted free-ID insertion (`det_free_id_sort`), simulation-thread `getLocalTime` (`det_getlocaltime`), each behind a default-off flag with `count == 1` runtime resolution and fail-closed Host/Join blocking (`D-96`..`D-100`) | RE notes (PRs 60-63) | implemented in PR open against PR 37 branch (unit tests + offline build-40444 `resolve_check` green); in-game check pending (`docs/testing/determinism_hooks.md`) |
| 9 | Host-to-join mod synchronization (v1 scope, section 5): specification & build 40444 verification ([`docs/research/mod_sync.md`](docs/research/mod_sync.md)), in-game probe plan ([`docs/testing/mod_sync_probe.md`](docs/testing/mod_sync_probe.md)); core implementation: manifest, host build, join diff, status and byte codec with mock tests ([`docs/MOD_SYNC.md`](docs/MOD_SYNC.md), D-107); `net/` agent prompt: [`docs/testing/prompts/mod_sync_net.md`](docs/testing/prompts/mod_sync_net.md) | D-83 hashes | research done (`docs/research/mod_sync.md`); core done and unit-tested, not wired (`net/` side done in D-114 below; open: bridge `IPackageIndex` and active-list reading (N1), Lua parity, in-game probes); bridge side done in portable code and unit-tested, not wired (D-111, [`docs/MOD_SYNC.md`](docs/MOD_SYNC.md) §8): `HashingPackageIndex` with a hashing worker and a Mod Hub root, the `lobby.hashes` answer, conversions between the menu's tables and the core model; the Lua diff compares built-in hashes and hashes the MF3 digest over the manifest's `mp_self` ids. The IPC text codec (`menu_ipc`, byte-identical to the Lua codec), the route dispatch (`MenuRoutes`: `lobby.hashes`, `lobby.host`, `lobby.mod_status`, `lobby.snapshot`; the network-bound routes through the interface `IMenuLobbyNet`, mapped onto the `net/` lobby API in `docs/MOD_SYNC.md` §8), the MF3 version comparison in Lua and `IndexStats` are done and unit-tested (D-115, PR 86). The `IMenuLobbyNet` adapter over `net/` is done and unit-tested (`NetMenuLobby`, PR 95, D-124: own pump thread in the menu without a world, `LOBBY_STATE` / `LOBBY_READY` for the player list, save and ready marks, in-memory and loopback TCP tests). The wiring is done and unit-tested in PR 100 (D-127, base: PR 37 branch): `sync=menu` creates `MenuLobbyService` (index, `NetMenuLobby`, `MenuRoutes`) on the `lobby.` route of the `os.getenv` IPC channel and `SyncRuntime` takes the started session over when the world runs (Windows glue compiled by CI only). Open: the menu tile transport (PR 76 prefix) on the same branch, active-list read in the game, in-game probes (prompt for the external agent: [`docs/testing/prompts/mod_sync_bridge.md`](docs/testing/prompts/mod_sync_bridge.md)); runs in the menu page of task 11 (Mod Hub is privileged and menu-only). `net/` side done and unit-tested on the in-memory transport, not driven by the bridge and not run in the game (D-114, [`docs/MOD_SYNC.md`](docs/MOD_SYNC.md) §9): `MOD_MANIFEST` `0x000B`, `MOD_SYNC_STATUS` `0x000C`, `LOBBY_START` `0x000D`, the lobby phase of `LockstepHost`/`LockstepClient` entered through `client_caps` bit 0, start gated on every client `Ready`, separate lobby timeouts; the pump without a world and `LOBBY_STATE` / `LOBBY_READY` are done in PR 95 (D-124); the save transfer in the lobby is done in `net/` and unit-tested (PR 103, D-128: `LOBBY_SAVE_*`, `ILobbySaveSource` / `ILobbySaveSink`) and on the bridge side with the menu view (PR 104, D-129: save folder source and sink, automatic download, `lobby.fetch_save`); a host removes a player from the lobby with `lobby.kick` (PR 105, D-130) and selects another save in the open lobby with `lobby.change_save` (PR 106, D-131); open: in-game runs |
| 10 | Large-save acceptance measurement (section 5) | 6, 8, 9 | not started |
| 11 | Own "Multiplayer" tile in the main menu (D-102): lobby, mod check and download, then load and start of the world, no launcher. Research and architecture: `docs/research/menu_tile.md` (requirements for `net/` in §5, probe checklist M1-M10 in §7, slicing in §8). Probes M1-M10 and the `net/` prompt are heavy local work for the external agent | RE of `lua_load` (M2), `net/` lobby phase | research done (PR 68 against `main`); static probes M1 and M2 done 2026-12-06 (`docs/re_notes/menu_lua_load_40444.md`: hook route confirmed, `lua_load` resolvable with `count == 1`, lobby must live in the `MainPage` replacement, start barrier needs a `ProgressPage` replacement); Lua layer skeleton written and tested on fake environments (`mod/mf3_menu/`, `tests/lua/test_menu.lua`, `docs/research/menu_lobby_lua.md`, D-105; merged to `main` with PRs 70 and 71): lobby controller, manifest and mod check, Mod Hub downloader, loader, start gate, page recipes, bridge client; UI kit (player list, ping indicator, mod status bar, session status bar; `docs/research/menu_ui_kit.md`, D-106; PR 71) wired into the lobby and loading pages; the game binding of the ui adapter is missing (probe M5), `ping_ms` per player must come from the bridge; the UI framework probe (`mod/mf3_ui_probe/`, `tools/ui_inventory_static.py`, D-108; design `docs/research/ui_framework_probe.md`, prompt `docs/testing/prompts/ui_probe_m5.md`; PR 73; merged) is written and tested on a fake game, not run in the game, and precedes the adapter. Bridge Task A (`lua_load` resolver `resolve_lua_load_targets`, `menu_tile=1` / `probe_menu=1` SafetyHook detour, one-line prefix with require-stack restoration and M4 log-only probe, M10 conflict guard, D-109) is implemented on branch `feat/menu-tile-lua-load` against PR 37 with synthetic PE, SafetyHook, Lua 5.2 strict-mode tests and offline build-40444 `mf3_resolve_check` green (`docs/testing/menu_tile_probes.md`); in-game probes run 2026-12-09 (`docs/testing/menu_tile_probes.md` §3): M3, M4 and M10 passed, M9 failed (the Loader require stub has the same chunk name as `main_menu.tl`, so the prefix and `mf3_menu.install` run twice per menu creation; no second execution after returning from a world, bytecode-cache path unverified), the hook now passes the Loader stub through unchanged (`skipped_stub`, unit-tested; M9 re-run 2026-12-09 passed: one prefix execution per menu creation, none after the return from a world; bytecode-cache path and language change still unverified, `docs/testing/menu_tile_probes.md` §3.3a). Open: probes M5-M8 (game needed), the `lobby.*` routes (`MenuRoutes`, D-115), the `net/` lobby phase (D-114) and the network side of the lobby (`NetMenuLobby`, D-124) and its wiring into the bridge with the hand-over of the session to `SyncRuntime` (`sync=menu`, D-127, PR 100) are done in portable code and unit-tested, not run in the game (prompt: `docs/testing/prompts/menu_tile_bridge.md`); behind `menu_tile=1`, default off |
| 12 | Compatibility list and lobby screen of detected mods: statuses compatible / untested / broken per mod; detection of other multiplayer mods with a clear message (they are unsupported). Data: `docs/compat/compatibility.json` generates the tables of `docs/COMPATIBILITY.md` and the shipped `mod/mf3_menu/content/mf3_menu_compat_data.lua` (`tools/gen_compat_data.py`, checked in CI); screen: `mf3_menu_compat` plus the "Detected mods" page (host page after a save check, lobby), UI kit component `compat_list`, error line on home / host / join / lobby when another multiplayer mod is installed or in the save (informational, does not block); D-110 | 11 (lobby), 9 (mod manifest) | implemented and unit-tested on mocks (PR 79, merged to `main`); not run in the game; open: `ModRep:getInstalledMods` shape (probe M6), game build and mod version sources for `build_min/build_max/version` entries, statuses of the remote players' installed mods (needs the bridge/`net/`), the list itself is filled after the first release |
| 13 | Autosave P1: further autosaves. Release of the game's command (D-103) crashed the host in the game; the game's command is dropped again and the host's own timer orders every save (D-104, `docs/AUTOSAVE_DESIGN.md` sections 8 and 9); test plan in `docs/testing/autosave_p1.md` (3 or more consecutive autosaves, slot 2, manual save). Proper fix (hook `UI::CGameUI::AutoSave`) needs a Ghidra note: `docs/testing/prompts/ghidra_game_autosave.md` | 4 | PR 69 open against the PR 37 branch; in-game re-test PASS 2026-12-09 (`8bfc645`); merge into the PR 37 branch only on the owner's instruction |
| 14 | World sums for the desync check: balances of the accounts and the road and rail network (edges, nodes) as `STATE_SUM` lanes 1, 8, 9, read in Lua only while the game is paused and settled, skipped (`kSumUnsampled`) otherwise; `world_sums=1`, default off, on for both peers (D-112, [`docs/WORLD_SUMS.md`](docs/WORLD_SUMS.md)). Motivation: B3 on PR 66 `340c2d4` left a road unbuilt on the joiner and balances 48 081 apart without a `DESYNC` | 7 | PR open against the PR 37 branch; unit and two-peer simulation tests green, no `net/` change; first in-game run (`c444ae3`) showed blind lanes because `forEachEntityWithComponent` does not serve these components; fixed in D-118 (street graph from `streetSystem.getNode2SegmentMap()`, account from the player entity, callable tables accepted, `world_sums_inventory` diagnostics); in-game on `0655580` (2026-12-09) and `4baa48a` (2026-12-10): lanes read real data and the negative control raised `DESYNC` on `road_edges` ([`docs/testing/world_sums_retest.md`](docs/testing/world_sums_retest.md)); open: the cost of a read on a large map and the balance lane under a real difference in money; limit: builds and balances are not checked while the game runs (needs task 8 stepping) |
| 13 | Resync stage timings: `HostResyncTimings` / `ClientResyncTimings` in the completion events of `net/` (wall-clock stages, read/SHA/compress/decompress/write time, polls and chunks), `resync SUMMARY` lines in `bridge.log` on both sides, game-side split in the provider (`game_save_ms`, `game_load_ms`, client `client load done`); no wire change, no flag. Reading guide and in-game step: `docs/testing/resync_timing.md` | 1 | done and unit-tested (net, bridge); in-game read pending (part of task 6); motivation: a resync took about 26 s for an 18.9 MB save with an unknown stage split |
| Ghidra | `steps_for_batch` is covered by PR 61 (no further session). `entity_exists` and `terrain_brush_save` are deferred; prompts remain in `docs/testing/prompts/` | | deferred |

### 4.1. Next in-game batch

Single list of everything that waits for the game. No item is run by the cloud threads; the owner runs the batch in one local session (`docs/testing/README.md`, `tools/mf3_dev.ps1`, save copy, exit without saving).

1. **PR 93 `D_build_suite`** (scripted build suite, D-122): third run, pending after the agent fixes of the second run (`ee393f4`: every road dry run `critical`, empty-lane track variant asserting); together with the build cost booking of PR 94 (D-123) once it is on that branch.
2. **Task 6 re-test on the PR 37 branch**: `B_session`, autosave P1 (`B_autosave`, needs PR 59), second world load (D-92, `docs/testing/second_world_load.md`), `mf3_codec` shipped by the installer (task 3), Lua time (`mf3_ostime`, `reseed=1`), N1 (active mod list and save path), UI part C.
3. **Type 52 build replay**: PR 66 re-test (`docs/testing/b3_retest.md`) and the PR 83 tree-mode probe (`build_wire=1`).
4. **Determinism hooks** on the PR 37 branch (D-96 to D-100, each behind its flag).
5. **Main-menu tile**: PR 76 probes M5-M8 (`lua_load` hook), the UI framework probe (`mod/mf3_ui_probe`, `docs/testing/prompts/ui_probe_m5.md`), probes M3-M10 of `docs/research/menu_tile.md` §7, the shape of `ModRep:getInstalledMods` for the detected-mods screen (M6, task 12).
6. **Mod synchronization**: probes of `docs/testing/mod_sync_probe.md` (Mod Hub download and active-list read in the menu).
7. **Lobby over the network** (PRs 95 and 100, D-124, D-127): two instances with `sync=menu` (and `menu_tile=1` from PR 76), host and join in the menu over TCP (statuses, ready marks, start, `JOIN_READY`, session start), then the world: both logs show `lobby session taken over as host|join` and the session ticks without `DESYNC`; a world loaded without a lobby start logs `single player`. A join whose save differs or is missing downloads the host's save in the lobby (PRs 103 and 104): check the progress line, the stored copy (`<name> (mf3).sav` when a save of that name exists) and that the game's load list shows it. The host removes a join with "Remove <name>" (PR 105) and the join returns to the menu with the reason. The host selects another save with "Change the save" (PR 106): the joins' ready marks clear, they check the new save (and download it when missing) and the start loads the new save on every instance. Needs PRs 95, 100 and 76 (and 103 to 106 for the save transfer, removal and save change) on one build and the game binding of the UI adapter (`mf3_menu_ui_game`, after probe M5): until then `mf3_menu.install` stops at `no_ui_adapter` (`docs/testing/menu_tile_probes.md` §3.3) and the lobby pages do not appear.
8. **Large-save acceptance measurement** (task 10, section 5), after items 2, 4 and 6.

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

Decisions D-85, D-86, D-87, D-89, D-90 and D-91 were ported from the former fix branch (PR 53); D-85 of that branch (shared `commands.log`) was intentionally not ported because it contradicts D-52 (per-process logs). D-88 is reserved by PR 49 and D-94 is used. D-92 is used (task 2). D-93 is used (task 4). D-96 through D-100 are used by task 8 (determinism hooks, PR 65) and D-101 by PR 66 (both on the PR 37 branch); D-102 is used by task 11 (main-menu tile). D-103 and D-104 are used by task 13 (autosave, PR 69); D-105 is used by the Lua layer of the menu tile and D-106 by its UI kit and D-108 by the UI framework probe (task 11); D-107 by the mod synchronization core (task 9). D-110 is used by the detected-mods screen (task 12); D-111 by the bridge side of mod synchronization (task 9); D-112 by task 14 (world sums); D-114 by the `net/` lobby phase of mod synchronization (task 9); D-115 by the menu channel codec and router (task 9); D-109 is already used on other open branches (PRs 76 and 77), D-113 on another. D-118 is used by the fix of the world sums read paths (task 14). D-119 is used on the PR 83 branch; D-116, D-117 and D-120 to D-122 on the branches of PRs 66, 83 and 93, D-123 by PR 94, D-124 by the lobby adapter (PR 95), D-125 by PR 96, D-126 by PR 99, D-127 by `sync=menu` (PR 100), D-128 by the save transfer in the lobby (PR 103), D-129 by its bridge side (PR 104), D-130 by the lobby kick (PR 105), D-131 by the save change in the open lobby (PR 106). Free numbers: D-132 onwards (D-95 is used by task 7). `tools/check_docs.py` enforces uniqueness in CI.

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
| MF3 UI kit (menu tile widgets, ui adapter contract) | `docs/research/menu_ui_kit.md` |
| Main-menu tile: Lua layer (modules, channel grammar, unverified seams) and prompt for the bridge side | `docs/research/menu_lobby_lua.md`, `docs/testing/prompts/menu_tile_bridge.md` |
| Main-menu `lua_load` hook probes (M3, M4, M9, M10) and offline verification | `docs/testing/menu_tile_probes.md` |
| UI framework probe (native react components, style, images, input; menu and in game) and its prompt | `docs/research/ui_framework_probe.md`, `docs/testing/prompts/ui_probe_m5.md` |
| World sums of the desync check (balances, road network; gating, data flow, in-game test plan) | [`docs/WORLD_SUMS.md`](docs/WORLD_SUMS.md) |
| Mod synchronization: manifest, diff, wire format (core) | [`docs/MOD_SYNC.md`](docs/MOD_SYNC.md) |
| Mod UI techniques, menu level vs in-game, pitfalls from other projects (research) | `docs/research/menu_ui_mods.md` |
| Compatibility policy and list (other multiplayer mods unsupported; list filled after release); source data `docs/compat/compatibility.json`, generator `tools/gen_compat_data.py` | `docs/COMPATIBILITY.md` |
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
- Changes to `net/`: prompt for the external agent (template: `docs/reviews/pr16_fix_prompt.md`). Temporary exception from 2026-12-09, on the owner's instruction: cloud threads implement `net/` changes themselves (first one: D-114).
