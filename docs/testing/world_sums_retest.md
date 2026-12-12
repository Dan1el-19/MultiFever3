# World sums re-test (D-112, D-118)

Purpose: confirm that the lanes `finance`, `road_edges` and `road_nodes` read real data on build 40444, and that they raise a `DESYNC` when the two worlds really differ. The first in-game run (PR 37 head `c444ae3`, 2026-12-09) read nothing: `accounts=0 edges=0 nodes=0`, notes `money:no_ACCOUNT,edges:no_BASE_EDGE,nodes:no_BASE_NODE`. Change under test: D-118 (street graph from the street system, account from the player entity, inventory of the names the game offers). Second run (`1840f2a`, 2026-12-09) found that the engine functions are callable tables (`type()` reports `table`), which the first D-118 code rejected; fixed in the next head (see D-118).

Setup: as for the B3 and resync tests (two instances, save copy, exit without saving). Both instances: `lua_bridge=1`, `sync=host|join`, `sync_intercept=1`, `resync_provider=1`, `world_sums=1`. The save needs the mods it requires (`mf3_ui_1` included). `world_sums` must be on for both peers.

## Part 1: read the data (about 5 minutes, no building needed)

1. Host and join, wait for `sync: session running`.
2. Pause both (speed 0) and wait about 5 seconds without touching anything.
3. Unpause for a minute, pause again, wait 5 seconds, exit.

Read `bridge.log` of each instance:

| Line | Expected |
| :--- | :--- |
| `MF3BRIDGE world_sums_inventory ...` (about 10 to 20 lines, once per process) | Always present at the first quiet pause: the key lists of `ComponentType`, `api.engine`, `api.engine.util`, `api.engine.system`, `streetSystem`, which of `ACCOUNT`/`BASE_EDGE`/`BASE_NODE` exist, the types of the functions used, and probes (`probe street_graph nodes=N edges=M`, `probe enumeration ACCOUNT|BASE_EDGE|BASE_NODE ok=... why=...`). |
| `sync: world sums tick=T accounts=1 edges=E nodes=M` | `E` and `M` greater than 0 and identical on both instances; `accounts=1` (the player's company). Counts of 0 mean the street graph or the component read failed: see the notes and the inventory. |
| `MF3BRIDGE world_sums epoch=... notes=...` | Absent when everything was read. Otherwise `notes` name the failed lane (`edges:no_streetSystem`, `edges:error:...`, `money:player_account_nil`, `unreadable_fields:...`). |
| `sync: world sums tick=T unsampled (...)` while running | Expected. No `DESYNC` may appear anywhere in Part 1. |

If a lane is still blind, the inventory lines are the result of the run: send them back together with the first `world sums` line of both instances. They list the names the game offers, so the next change can use the right ones without another guess.

## Part 2: negative control (a real difference between the two worlds, expected `DESYNC`)

The earlier plan (`force_desync`) changes only `sim_tick`, so it does not test these lanes. The plan with `sync_intercept=0` cannot work: the hook set differs between the peers if only one has it off (handshake rejected, `reason=3`), and with it off on both the session never sees the pause (`LuaBridge::paused` is fed by the commands the intercept observes), so the lanes are never sampled (in-game run of 2026-12-09, `0655580`). Keep `sync_intercept=1` and make the worlds differ before the session starts instead:

1. Prepare a second save copy: load `MF3_TEST_B` alone (no session), build one short road segment, save it as `MF3_TEST_B_PLUS`, exit without further saves. Both copies need the same mods.
2. Start the session with the host on `MF3_TEST_B` and the join on `MF3_TEST_B_PLUS` (the handshake does not compare the saves while `sync_save` is not set). All options as in Part 1, `sync_intercept=1` on both.
3. Pause both and wait for the first quiet pause (about 5 seconds without any command).

Expected: `DESYNC` on both instances at the first sampled sum tick, naming the lowest differing lane: `road_edges` (or `finance` if the road cost money; the save may also differ in time and money in other ways, so a `sim_tick` or `exec_digest` difference is not expected but check the lane named). The `world sums` counts differ (the join has one more edge and at least one more node than the host: `edges=457 nodes=450` on `MF3_TEST_B` in the run of 2026-12-09). The flight record shows `sum 8(road_edges)=...` different on the two sides. The automatic resync that follows is not part of this check. If no `DESYNC` appears while the counts differ, the lane comparison has a defect; if the counts are equal, the second save does not differ from the first.

Cleanup: exit both without saving; delete `MF3_TEST_B_PLUS`.

## Report

Both `bridge.log` files: the `world_sums_inventory` lines, the `world sums` lines before and after the deliberate difference, any `DESYNC`, and `notes=` lines. Also whether the pause looked longer than before (one read walks the whole street graph on the GUI thread): the read time is not logged yet, so note any visible stall at the quiet pause.

## Results

| Run | Head | Part 1 | Part 2 |
| :--- | :--- | :--- | :--- |
| 2026-12-09 | `c444ae3` | lanes blind (`no_ACCOUNT`, `no_BASE_EDGE`, `no_BASE_NODE`) | not run |
| 2026-12-09 | `1840f2a` | lanes blind (`no_streetSystem`: the engine functions are callable tables, `type()` is `table`) | not executable (`sync_intercept=0` handshake rejected) |
| 2026-12-09 | `0655580` | **PASS**: `accounts=1 edges=457 nodes=450` equal on both peers, no `DESYNC` | not executable (`sync_intercept=0` on both: the pause is never seen, lanes never sampled) |
| 2026-12-10 | `4baa48a` | n/a | **PASS**: host `edges=457 nodes=450`, join (second save) `edges=460 nodes=454`; `DESYNC tick=200 lane=road_edges`; automatic resync (about 25 s) leaves both at the host's world |

Observations of the last run: a join that loaded a save written while paused did not start the session for about 170 s (`updateCount` stayed at 745) until the game was set to 1x a few seconds after loading [HYPOTHESIS: the start gate needs a running simulation]; `finance` was equal although the second save has a hand-built road (the cost was not checked); `world_sums_inventory` is logged once per process start and again after a resync reload; a visible stall of one read was not assessed.
