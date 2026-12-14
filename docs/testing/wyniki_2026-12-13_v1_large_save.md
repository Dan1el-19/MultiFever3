# Large-save run, 2026-12-13 (v1 acceptance, task 10)

First measurement of the v1 acceptance case (`PROGRESS.md` section 5): a large save with many mods, two instances. **The acceptance criterion is not met.** The session with mods and building ended in a host crash, and several of the four measurements could not be taken.

## Setup

- Two instances on one PC (AMD, 32 GB), build 40444 (GOG). `version.dll` and `mf3_bridge.dll` from CI run 49088174774 (`main`, `3bad175`).
- Save: a copy of a large single-player continuation of a save from another multiplayer mod. The original lists 68 mods: 65 Mod Hub mods, 2 DLC and the other multiplayer mod. The test copy drops that mod and adds `mf3_bridge_1`, `mf3_resync_1` and `mf3_ui_1` (70 mods, about 153 MB). The original save was not modified.
- Scenarios: `V_large_baseline`, `V_large_session`, `V_large_drift`, `V_large_lobby` (`tools/auto/scenarios/`); summary tool `tools/mf3_session_metrics.py`.
- The two session runs used the direct path (`sync=host` / `sync=join`) with the Mod Hub mods copied into the user `mods` folder, because the lobby refuses locally copied mods. For the lobby run the copies were removed and the 65 mods were subscribed on the Mod Hub account; a few of them were updated to newer versions on installation.

## Resources

| Measure | Value per instance |
| :--- | :--- |
| Load time of the save | about 44 s (single instance) |
| Working set | 6.5 to 7.9 GB |
| Private memory | 10.1 to 12.5 GB |
| CPU | 4.8 to 6.0 cores |
| Free RAM with two instances | down to 8.2 GB |

## Simulation speed and frame rate

`upd/s` is the rate of the driver's update callback per instance. That it follows the frame rate is a **[HYPOTHESIS]**; no in-game FPS counter was read. Two heavy instances share one PC, so these figures are not the cost for one player.

| Run | Phase | upd/s | updates of the simulation per second |
| :--- | :--- | :--- | :--- |
| Baseline (bridge loaded, no session), 2 instances | 1x | 36 and 40 | 4.8 and 4.9 |
| Baseline | 4x requested | 33 and 37 | 7.2 and 8.1 |
| Session without world sums, host | 1x | 32 | 4.75 |
| Session without world sums, host | 4x requested | 28 to 31 | 5.9 to 6.6 |

The "4x" figures are **not** a measurement of 4x: in the session the speed fell back to 2x shortly after every switch to 4x (see below), and the speed was not recorded in the baseline.

Not measured: a run without MF3 (criterion 4). The baseline has the bridge loaded and no session.

## Session with world sums (`V_large_session`)

- Handshake equal on both sides (84 mods, 2 DLC, 73670 files).
- **DESYNC at tick 1050 (about 3.5 min)**: finance lane, road edges 7451 on the host and 7452 on the joiner.
- Automatic resync: host game save 8.2 s, transfer of 153,064,586 bytes 7.1 s. The joiner's load then hung (all threads suspended, no CPU, empty crash dump). The dump is 17 ms after the automation sent a speed command to the loading instance, so the automation may have caused the hang **[HYPOTHESIS]**.
- The host waited for the 300 s limit (`ResyncTimeout`), reloaded its save (60 s) and continued alone. Total resync time 376 s.

## Session without world sums (`V_large_drift`)

Ran for about 19 minutes with manual building on the joiner, until the host crashed.

- **Host crash** while replaying a track edit built on the joiner (the sixth replayed build; five before it applied): assertion ``it != components.end()`` in `ecs::Engine::PostRemoveComponent`. The edit removes one node and three edges, and five of its nine entity references had moved ids on the host **[GRA]**. That the replay caused the assertion is a **[HYPOTHESIS]**; the joiner applied the same edit and kept running.
- **Speed**: every switch to 4x fell back to 2x after 10 to 100 seconds without a click from the player or a step of the scenario. From the first switch to 4x, both instances also issued about 23 speed commands per second with a value outside 0, 1, 2 and 4, which the bridge suppressed (36,136 lines). The source is unknown and the rejected value is not logged. The bundled mod that changes calendar speed contains no simulation speed command.
- **Joiner autosave dialog** ("Autozapis…") stayed on screen: the game's own autosave command was dropped (`game_saves_dropped=1`) and its dialog did not close **[HYPOTHESIS]** for the link between the two.
- **Script events lost**: 4 `ScriptingSendEvent` commands (2 per instance) were not sent (`encode_failed type=27 error=bad value`), so those mod actions ran on neither side.
- **Drift** (the simulation is not stepped per tick): the joiner was 868 simulation updates ahead of the host at the end.
- The host replay and the joiner's own execution of one build were 0.3 to 0.6 s apart. The delay from the click to the execution was not measured.
- Autosave of the session: 8.7 s and 9.4 s.
- Not reached: the manual resync and the scripted road builds at the end of the scenario.

## Lobby and mod check (`V_large_lobby`)

Four runs with the 65 mods subscribed on the Mod Hub account.

1. **FAIL** (`HOST_UNSUPPORTED_LOCAL_MOD`): the test copy had been saved while the mods were local copies, and the host check takes each mod's source from the save's metadata, not from what is installed now. The error did not name a mod in the log. The copy was saved again with the Mod Hub versions active (65 `mod.io`, 2 DLC, 3 MF3 mods).
2. **FAIL**: check, start and load passed, but neither instance took the session over. The save was made in pause and loads in pause, and the sync runtime reads the game's update counter only while the simulation runs (`waiting for the world reason=no_counter`). **[GRA]**
3. **FAIL**: only the host unpaused, 30 s after its world was ready. The host's session started; the joiner kept waiting.
4. **PASS** (24 of 24 checks, 1 warning on the ready-mark pattern), with each instance unpausing 30 s after its world was ready.

Subscribing also updated 6 of the mods in the shared Mod Hub folder to newer versions, among them three station packs of the save; unsubscribing does not restore the earlier versions.

| Measure | Value |
| :--- | :--- |
| Host check (68 mods, 2 DLC, 65 from the Mod Hub) | about 3 s |
| Joiner let into the lobby, from its first attempt | 75 s in run 2 (17 attempts), about 28 s in runs 3 and 4 (7 attempts); cause of the wait not examined |
| Joiner's mod check, from being let in to `ready=true` | about 30 s (runs 2 to 4) |
| Start to world loaded, two instances | about 55 to 60 s |
| Session after take-over | 750 ticks without stopping; world sums off, so no desync check |

The 65 subscriptions were removed after the runs.

## Open points

1. Host crash on the replay of a joiner's track edit that removes segments: needs a reproduction and an analysis of the reference resolution under drift.
2. Spontaneous speed change and the flood of speed commands: log the rejected value and its source.
3. Joiner autosave dialog left open.
4. Script events that cannot be encoded.
5. Resync with a large save: repeat without automation commands during the load.
6. A lobby start with a save made in pause needs every player to unpause; the take-over should not depend on a running simulation.
7. The lobby's local-mod rejection uses the source recorded in the save; a save last written while a mod was a local copy is rejected although the Mod Hub version is installed.
8. Delay per action, resyncs per hour, frame rate and speed at 4x, and the comparison without MF3 remain unmeasured.
