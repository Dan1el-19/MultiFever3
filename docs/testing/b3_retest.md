# B3 re-test: build capture and Main-Thread replay (type 52)

Purpose: verify road, track, and station capture + join replay (`WorldBuildProposal`, type 52, `CODEC_VERSION = 4`) after `D-101` (`state` subscription) and `D-102` (TF3 build 40444 `BaseEdge.laneConfigs`, `RoadType` `TRACK=0 / STREET=1`, `BaseNodeLaneConnectionAndEntity`, `Context.new()` defaults, independent negative renumbering, exclusive Main-Thread `guiUpdate` routing, and per-stage + 1-edge probe diagnostics).

## History

1. `ce798cd` (`T3_B3`): no `guiHandleEvent` calls (`staged=0`). Fixed by `D-101` sim-side `state` event subscription (`update`/`handleEvent`).
2. `ea2f291` (`B3_pr66`): failed subscribing `guiState` in `gsGuiUpdate` (`missing subscribeToEvent / subscribeToAllEvents`, PR #66 comment 7458881660).
3. `db6c197` (`B3_pr66` run2, PR #66 comment 7460473184): host captured and staged builds (`staged=76, miss=0`), but join failed 3/3 with `Unknown exception` in `makeWorldBuildProposalCmd`:
   - `job=5` (Main Thread): `lane_config_util.cpp:157: Assertion '!laneConfigs.empty()' failed`;
   - inverted `RoadType` (`TRACK=0, STREET=1`), erased `nodeConfigsToAdd` userdata, missing `Context.new()` defaults, and `job=3` off-thread execution on `Sim Pool`.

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

- **Host capture (`bridge.log` / `stdout.txt`)**: `staged>0`, `miss=0` (or `latest` fallback), `seg1val{...,rt=1,...,lc>=4,...}` for roads.
- **Join replay (`bridge.log`)**:
  - `MF3BRIDGE prop pre n=... e=... lc=.../...:template|rebuilt rt=... p=...`
  - `MF3BRIDGE replay_gui job=... tick=... ok=1` (never dispatched on `Sim Pool` `update`).
  - Zero `replay failed` / `Unknown exception` errors; zero desyncs.
- **If a factory failure still happens**: inspect `MF3BRIDGE prop stage_fail ...`, `MF3BRIDGE prop factory_fail ...`, and `MF3BRIDGE prop min_edge_probe ok=... lc=... err=...`.
- **`staged>0` but `encode_failed type=52` or `cmd.ping` version mismatch**: stale DLL (`kApiCmdCodecVersion != 4`) or `stage_match=thread` cross-thread drop (D-82).
