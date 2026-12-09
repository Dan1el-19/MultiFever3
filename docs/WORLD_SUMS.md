# World sums (D-111)

Desync detection for the parts of the world that the earlier lanes did not cover: the balances of
the accounts and the road and rail network (edges and nodes). Motivation: in the in-game test of
build capture (B3, PR 66 `340c2d4`) the road was not built on the joiner, the balances differed by
48 081 and no `DESYNC` was raised, because the only lane sampled in the game was `sim_tick` (the
number of steps the session ordered, equal on every peer by construction).

Status: implemented and unit-tested, **not run in the game**. Behind `world_sums=1` in
`config.txt` (default off). Component and field names are [DO WERYFIKACJI] (see section 5).

## 1. Lanes

| `sum_id` | Name | Content |
| :--- | :--- | :--- |
| 1 | `finance` | the `balance` of every entity with an `ACCOUNT` component |
| 8 | `road_edges` | every `BASE_EDGE`: entity id, `node0`, `node1`, `type`, `typeIndex`, `tangent0`, `tangent1` |
| 9 | `road_nodes` | every `BASE_NODE`: entity id, `position` |

Entity ids are part of the digests on purpose: a build that gives the two games different ids is
one of the failures this check exists for (`docs/re_notes/free_id_queue_40444.md`). Floats are
compared rounded to a millimetre. Objects on edges, street and track details, lines, vehicles,
towns and buildings are not covered yet.

Each digest is the sum, over the entities, of one avalanched 32-bit word, computed twice with
different seeds (64 bits in total), so it does not depend on the iteration order of the engine.
The count of entities is mixed in. A value of 0 means "not read" (see below). The lanes exist
next to `sim_tick` (3) and `exec_digest` (0x100).

## 2. Why the check is blind while the game runs

The game is not stepped per network tick (PROGRESS.md section 6, open point). The peers execute
the same commands on the same lockstep tick, but not at the same simulated instant, and money
changes continuously. Comparing the world at an arbitrary moment would flag a desync on every
healthy session. The lanes are therefore read only when the world cannot change:

1. the session shows the game as paused (`LuaBridge::paused`),
2. the replay queue is empty and nothing is in flight,
3. no command has been executed (local release or remote enqueue), no replay acknowledged and no
   timeout reaped for `world_settle_ms` (1000 ms), and
4. the report is read after that, for exactly that state (epoch check).

At every other sum tick the peer reports the three lanes as `kSumUnsampled`
(`0xFFFFFFFFFFFFFFFF`). `DesyncDetector` skips a lane whose value is `kSumUnsampled` on either
side; a lane that is missing on one side still counts as a mismatch, so **`world_sums` must be on
for both peers**. Consequence: **in a session that runs unpaused, builds and balances are not
checked.** A check while running needs per-tick stepping (task 8, hook 2).

## 3. Data flow

1. `SyncRuntime` wraps the command executor in `ActivityExecutor` (every command that runs is
   activity) and the sampler in `WorldSumSampler` (adds the lanes to the `GameClock` sum).
2. `LuaBridge` owns a `WorldReportBook` (`sync/world_sums.hpp`). Its settle probe reads the pause
   flag, the replay queue and the clock of the bridge. Replay enqueue, ack, timeout and `reset`
   are activity too.
3. The GUI script (`mf3_bridge.script.lua`, `gsGuiUpdate`, after the replay pump) calls
   `mf3_world_sums.pump`: IPC `cmd.state_want` answers `OFF`, `NONE` or `WANT:<epoch>`; on `WANT`
   the module reads the three lanes and sends `cmd.state_report:<epoch>:<money>:<edges>:<nodes>:
   <accounts>:<edge_count>:<node_count>` (digests are 16 hex digits). The bridge refuses a report
   whose epoch is no longer current (`ERR:stale`). A lost reply is asked for again after 5 s.
4. At a sum tick `WorldSumSampler::sample` takes the report if it is still settled, otherwise it
   marks the lanes unsampled. `bridge.log` gets `sync: world sums tick=T accounts=A edges=E
   nodes=N` for a sampled tick and `... unsampled` when the state changes. The counts show on a
   desync which side has more edges or nodes; the digests are in the flight record
   (`sum 8(road_edges)=...`) and the desync names the lowest differing lane.

## 4. What it would have shown in B3

Joiner without the road, host with it: both lanes `road_edges` and `road_nodes` differ (and
`finance` if only one side paid). The session halts with `DESYNC ... lane road_edges` (or
`finance`, the lowest id) at the first sum tick after the world is paused and quiet, instead of
carrying on silently. Whether the automatic resync then repairs the world is not part of this
change.

## 5. Unverified facts

- `api.engine.forEachEntityWithComponent(callback, componentType)` and
  `api.engine.getComponent(entity, componentType)` are taken from the public Transport Fever 2 API
  documentation (`wiki.transportfever2.com`); build 40444 has not been probed.
- `ComponentType.ACCOUNT`, `BASE_EDGE`, `BASE_NODE` exist in that documentation. Field names:
  `ACCOUNT.balance` was seen in the game (`docs/spike_40444.md`); `BaseEdge` fields come from
  `mod/mf3_codec/schema.lua` (`verified = false`) and `BaseNode.position` from `docs/CMD_CODEC.md`.
- Only these fields are read, because a failed read of an unknown field of a native object can
  cost a crash dump (`docs/re_notes/prior_art_mpfever_feverlink.md` section 4, item 4).
- A lane that cannot be read (missing API or component type, an error while iterating) is sent as
  0 and ends up unsampled with a note `notes=...` in `bridge.log` (`MF3BRIDGE world_sums ...`):
  the failure is visible and never a false desync.
- Cost of one read on a large map is not measured. It runs once per quiet paused state, on the GUI
  script thread. If it is noticeable, the lanes can be read in alternating groups.
- Whether iteration order or other engine state can make equal worlds hash differently (for
  example `BASE_NODE_CONFIG` order, see the same prior-art list, item 18) is not known.

## 6. Test plan in the game

1. Both instances: `lua_bridge=1`, `sync_intercept=1`, `resync_provider=1`, `world_sums=1` (the
   `X_B3_*` scenarios set it), save copy, exit without saving.
2. Host and join, then pause (the scenarios use speed 0). Build one road segment on the host.
3. Expected in both `bridge.log`: `sync: world sums tick=... accounts=N edges=E nodes=M` with the
   same `E` and `M`, no `DESYNC`. `MF3BRIDGE world_sums ... notes=` lines mean a lane could not be
   read: report them with the first `world sums` line (counts of 0 mean the component type or
   field is not what the code assumes).
4. Negative control: with `resync_debug=1` use `force_desync` as usual; it changes `sim_tick`, so
   it is not a test of these lanes. To test them, build on one instance only while the session is
   paused (for example with `sync_intercept=0` on one side) and expect `DESYNC` with lane
   `road_edges`.
5. Unpause, run a minute, pause again: the lines must say `unsampled` while running and no
   `DESYNC` may appear.
