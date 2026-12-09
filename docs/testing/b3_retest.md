# B3 re-test: build capture and Main-Thread replay (type 52)

Purpose: verify road, track, and small-station capture + join replay (`WorldBuildProposal`, type 52, `CODEC_VERSION = 4`) after `D-101` (`state` subscription), `D-103` (TF3 build 40444 `BaseEdge.laneConfigs`, `RoadType` `TRACK=0 / STREET=1`, `BaseNodeLaneConnectionAndEntity`, `Context.new()` defaults, exclusive Main-Thread `guiUpdate` routing), and `D-104` (unified disjoint negative renumbering for `CreateShapes` `pr.second`, construction-segment filtering, and `cmd.stage_preview` separation so `staged` equals the number of applied builds).

## History

1. `ce798cd` (`T3_B3`): no `guiHandleEvent` calls (`staged=0`). Fixed by `D-101` sim-side `state` event subscription (`update`/`handleEvent`).
2. `ea2f291` (`B3_pr66`): failed subscribing `guiState` in `gsGuiUpdate` (`missing subscribeToEvent / subscribeToAllEvents`, PR #66 comment 7458881660).
3. `db6c197` (`B3_pr66` run2, PR #66 comment 7460473184): host captured and staged builds (`staged=76, miss=0`), but join failed 3/3 with `Unknown exception` in `makeWorldBuildProposalCmd`:
   - `job=5` (Main Thread): `lane_config_util.cpp:157: Assertion '!laneConfigs.empty()' failed`;
   - inverted `RoadType` (`TRACK=0, STREET=1`), erased `nodeConfigsToAdd` userdata, missing `Context.new()` defaults, and `job=3` off-thread execution on `Sim Pool`.
4. `36b154e` (`B3_pr66`, PR #66 comment 7473221996): Main-Thread replay ran with 4 lanes (`!laneConfigs.empty()` gone), but crashed join replay on `construction_util_street.cpp:1502: street_util::CreateShapes: Assertion 'pr.second' failed` because independent negative renumbering overlapped nodes (`-1..-5`) and edges (`-1..-4`) in `createShapesResult.boundingVolumes`. Also `staged=10, consumed=1` for 1 road because `proposalCreate` hover previews incremented `staged`. Fixed by `D-104`.
5. `340c2d4` (`B3_pr66`, PR #66 comment 7535105828, CI run 47765605163): no `CreateShapes` assertion, `staged == consumed == applied` (4/4/4). Track and small station replayed on the join (`ok=1`). Both road builds failed on the join (`ok=0`, `Unknown exception`, `map_util.h:22: Get: Assertion 'it != map.end()' failed`); the failing proposals had `nc=4` node configs, the track `nc=0`. No `DESYNC` was detected although the worlds diverged (two roads missing, money differs by 48,081). Addressed by `D-109` (retry without node configs, `ids=` diagnostics); pending re-test.

## Setup

1. Ensure CI build for PR #66 (`fix/b3-gui-subscribe-tf3-proposal`) is green and download the Windows artifact (`mf3_bridge.dll` built with `kApiCmdCodecVersion = 4` + `gui_only` routing for `type == 52`) or build locally (`windows-msvc` / `windows-mingw`) matching the commit under test.
2. Install onto the primary TF3 copy (never touch `F:\`):
   ```powershell
   tools\mf3_dev.ps1 install -Ref fix/b3-gui-subscribe-tf3-proposal
   ```
3. Run the manual interactive B3 scenario (host clicks manually while agent monitors live `bridge.log` and `stdout.txt`):
   - Step A: build a **road** on host -> verify join executes in `guiUpdate` (`MF3BRIDGE replay_gui job=... ok=1`) and road appears on both instances with zero `Unknown exception`.
   - Step B: build a **track** on host -> verify `RoadType.TRACK` (`0`) and `distance` replay cleanly.
   - Step C: build a **station / construction** on host -> verify `constructionsToAdd` + street approach replay cleanly.
4. Restore the game directory unconditionally afterward:
   ```powershell
   tools\mf3_dev.ps1 restore
   ```

## Expected pass markers & diagnostics

- **Host capture (`bridge.log` / `stdout.txt`)**: `staged == consumed == number_of_applied_builds` (previews buffered via `cmd.stage_preview` without incrementing `staged`), `miss=0`, `MF3BRIDGE build apply id=... n=...` logged on every applied build for latency measurement.
- **Join replay (`bridge.log`)**:
  - `MF3BRIDGE prop pre n=... e=... lc=.../...:template|rebuilt rt=... p=...`
  - `MF3BRIDGE replay_gui job=... tick=... ok=1` (never dispatched on `Sim Pool` `update`).
  - Zero `replay failed` / `Unknown exception` errors; zero desyncs.
- **If a factory failure still happens**: inspect `MF3BRIDGE prop stage_fail ...`, `MF3BRIDGE prop factory_fail ...`, and `MF3BRIDGE prop min_edge_probe ok=... lc=... err=...`.
  `prop pre`/`factory_fail` lines carry `ids=e=[..] n=[..] nc=[..] lcseg=[..]` (D-109); a road with `nc>0` that fails once should be followed by `MF3BRIDGE prop retry_no_nc_ok` (road replayed without node configs) or `retry_no_nc_fail`. Report the `ids=` of the failing build. Also check that both instances show the same roads and money after each build: the current checksums did not flag the failed replays.
- **`staged>0` but `encode_failed type=52` or `cmd.ping` version mismatch**: stale DLL (`kApiCmdCodecVersion != 4`) or `stage_match=thread` cross-thread drop (D-82).
