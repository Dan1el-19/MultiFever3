# World sums (D-112)

Desync detection for the parts of the world that the earlier lanes did not cover: the balances of
the accounts and the road and rail network (edges and nodes). Motivation: in the in-game test of
build capture (B3, PR 66 `340c2d4`) the road was not built on the joiner, the balances differed by
48 081 and no `DESYNC` was raised, because the only lane sampled in the game was `sim_tick` (the
number of steps the session ordered, equal on every peer by construction).

Status: **Part 1 verified in the game** (`0655580`, 2026-12-09: `accounts=1 edges=457 nodes=450` equal on both instances at every quiet pause, no `DESYNC`, no notes). **The negative control passed too** (`4baa48a`, 2026-12-10): host on `MF3_TEST_B` (`edges=457 nodes=450`), join on a copy with one more road (`edges=460 nodes=454`) raised `DESYNC tick=200 lane=road_edges`; `road_nodes` also differed, `finance`, `sim_tick` and `exec_digest` were equal; the automatic resync then brought both to the host's world. History: the first in-game run (`c444ae3`, 2026-12-09) showed the
plumbing works but **all three lanes were blind** (`accounts=0 edges=0 nodes=0`): the first version
enumerated entities with `engine.forEachEntityWithComponent`, which does not work for these
components on build 40444 (D-118 fixes the access paths; the fix is **not yet run in the game**,
test plan: [`docs/testing/world_sums_retest.md`](testing/world_sums_retest.md)). Behind
`world_sums=1` in `config.txt` (default off). Component and field names are [DO WERYFIKACJI] (see
section 5).

## 1. Lanes

| `sum_id` | Name | Content |
| :--- | :--- | :--- |
| 1 | `finance` | the `balance` and `loan` of the player's `ACCOUNT` component (entity id of the player included) |
| 8 | `road_edges` | every segment of the street graph: the positions of `node0` and `node1` (their ids when `HASH_ROAD_IDS`),  `type`, `typeIndex`, `tangent0`, `tangent1` (`BASE_EDGE`) |
| 9 | `road_nodes` | every node of the street graph: `position` (the entity id when `HASH_ROAD_IDS`) (`BASE_NODE`) |

The road lanes do not digest entity ids since D-135: the games are not stepped, so their free-id queues differ and
the same replayed road gets different ids on the two games (in-game run of 2026-12-11); `M.HASH_ROAD_IDS` brings the
ids back once they are deterministic (`docs/re_notes/free_id_queue_40444.md`, task 8), and the newest ids stay in the
log (`MF3BRIDGE world_sums ids`). The finance lane still includes the player's entity id. Floats are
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

### 2.1. World clock guard (D-157)

A pause does not stop both games at the same simulated instant either: the pause command executes
on the same lockstep tick, but each game has run a different number of simulation updates by then.
On the small test saves (no costs, no town growth) the world did not change between those two
instants, so the lanes matched. On a large, running save (PR 122, 65 mods) the economy and the towns
change balances and roads at every update, and the first scripted pause raised `DESYNC` on the
finance lane with road edges 7451 against 7452 [GRA], which started a 153 MB resync.

`world_sums_guard=1` (default off, both peers, only together with `world_sums=1`) adds lane
`10 world_clock`: the simulation update count of the sampled state (`unsampled` when the report or
the count is missing). The core `DesyncDetector` skips lanes 1, 8, 9 and 10 for a tick at which both
peers sampled lane 10 with different counts, and counts such ticks (`clock_skips`). With equal
counts every lane is compared as before. `bridge.log` shows the count as `updates=N` at the end of
the `sync: world sums` line, and `mf3_logdiff` applies the same rule.

Limit: with the guard on, a real difference is found only at a pause that both peers reach at the
same update count, which is rare while the game is not stepped per tick. The guard therefore turns a
false `DESYNC` into an unchecked pause; it is a stopgap until task 8. The negative control of
[`docs/testing/world_sums_retest.md`](testing/world_sums_retest.md) Part 2 is run with the guard off.

## 3. Data flow

1. `SyncRuntime` wraps the command executor in `ActivityExecutor` (every command that runs is
   activity) and the sampler in `WorldSumSampler` (adds the lanes to the `GameClock` sum).
2. `LuaBridge` owns a `WorldReportBook` (`sync/world_sums.hpp`). Its settle probe reads the pause
   flag, the replay queue and the clock of the bridge. Replay enqueue, ack, timeout and `reset`
   are activity too.
3. The GUI script (`mf3_bridge.script.lua`, `gsGuiUpdate`, after the replay pump) calls
   `mf3_world_sums.pump`: IPC `cmd.state_want` answers `OFF`, `NONE` or `WANT:<epoch>`; on `WANT`
   the module reads the three lanes (the first time it also logs the inventory, section 7) and sends `cmd.state_report:<epoch>:<money>:<edges>:<nodes>:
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

## 5. Where the data comes from, and unverified facts

**Callable tables, not functions** (in-game run `1840f2a`, 2026-12-09): the functions of `api.engine`
(`getComponent`, `forEachEntityWithComponent`, `getEntitiesWithComponent`, `util.getPlayer`,
`system.streetSystem.getNode2SegmentMap`) report `type() == "table"`. The component types
(`ACCOUNT`, `BASE_EDGE`, `BASE_NODE`) do exist in `api.type.ComponentType`. The first D-118 code
tested `type(fn) == "function"` and so still read nothing (`no_streetSystem`, `no_ACCOUNT`); the
module now tests for presence only and calls under `pcall`. `api.type.ComponentType` is not
enumerable with `pairs` (it shows `__index`, `__newindex`).

Read paths (D-118), after the in-game run of 2026-12-09 showed `no_ACCOUNT`, `no_BASE_EDGE`,
`no_BASE_NODE` (the notes of the first version; all from one failed access path):

- **Edges and nodes:** `api.engine.system.streetSystem.getNode2SegmentMap()` (node id to the list
  of segment ids) gives the street graph; the keys are the nodes, the unique values the edges.
  `BASE_EDGE` and `BASE_NODE` are then read per entity with `api.engine.getComponent`. The engine
  enumeration `forEachEntityWithComponent` is refused for exactly these two component types
  ("Cannot loop over this component type", as observed by the prior art MPFever, commit `a9e75db`,
  `mpfever_refs.lua` `R.allEdges` / `R.allNodes`; no code was copied).
- **Money:** `api.engine.getComponent(api.engine.util.getPlayer(), api.type.ComponentType.ACCOUNT)`
  (the same read as MPFever's money check: `balance`, `loan`). In the single shared company this
  is the one account of the session. Fallback when that read is impossible: the engine
  enumeration of `ACCOUNT` (`forEachEntityWithComponent`, then `getEntitiesWithComponent`).
- Not covered: separate companies (one account per company, Phase 4).

Still unverified on build 40444 (the reason the run of `world_sums_retest.md` exists):

- That `getNode2SegmentMap` exists with that shape on this build (MPFever uses it on the same
  game family), that `pairs` and `#` work on the native map and its lists, and that
  `getComponent` accepts the ids it returns.
- Field names: `ACCOUNT.balance` was seen in the game (`docs/spike_40444.md`) and `loan` is read
  by MPFever; `BaseEdge` fields come from `mod/mf3_codec/schema.lua` (`verified = false`) and
  `BaseNode.position` from `docs/CMD_CODEC.md`.
- A field that returns nothing for the first three objects is not read again in the same pass and
  is named in the notes (`unreadable_fields:...`): a failed read of an unknown field of a native
  object can cost a crash dump of about 0.1 s each
  (`docs/re_notes/prior_art_mpfever_feverlink.md` section 4, item 4), which would add up to
  minutes on thousands of edges.
- A lane that cannot be read (missing API or component type, an error while iterating) is sent as
  0 and ends up unsampled with a note `notes=...` in `bridge.log` (`MF3BRIDGE world_sums ...`):
  the failure is visible and never a false desync.
- Cost of one read on a large map is not measured. It runs once per quiet paused state, on the GUI
  script thread. If it is noticeable, the lanes can be read in alternating groups.
- Whether iteration order or other engine state can make equal worlds hash differently (for
  example `BASE_NODE_CONFIG` order, see the same prior-art list, item 18) is not known. The digests
  are order independent by construction; entity ids and rounded floats are the remaining inputs.

## 6. Test plan in the game

The step-by-step plan, including the negative control (a deliberate difference that must raise
`DESYNC`), is [`docs/testing/world_sums_retest.md`](testing/world_sums_retest.md). In short: both
instances `world_sums=1`, pause, expect `world sums tick=... accounts=1 edges=E nodes=M` with equal
non-zero counts and no `DESYNC`; then start the join from a save copy that has one more road (the worlds differ from the start) and expect `DESYNC` with lane `road_edges`; unpause for a minute, pause again: `unsampled`
while running and no `DESYNC`. `force_desync` (`resync_debug=1`) changes `sim_tick` only and is not
a test of these lanes.

## 7. Inventory (diagnostics)

Verified output of the run on `0655580`: `ComponentType(2,pairs)` shows only `__index,__newindex` (not enumerable), `api.engine` has `forEachEntity`, `forEachEntityWithComponent`, `getComponent`, `getEntitiesWithComponent`, `entityExists`, `system`, `util`, and `probe enumeration ACCOUNT|BASE_EDGE|BASE_NODE` answers `Cannot loop over this component type` (the enumeration works for none of the three), while `probe street_graph nodes=450 edges=457` works.


On the first read of every process the Lua module logs `MF3BRIDGE world_sums_inventory ...` lines,
whatever the lanes did, so that a failed run still shows what the game offers: the key lists of
`api.type.ComponentType`, `api.engine`, `api.engine.util`, `api.engine.system` and `streetSystem`
(read with `pairs`, then `__members`, then the metatable, all protected), whether `ACCOUNT`,
`BASE_EDGE`, `BASE_NODE`, `GAME_TIME`, `BASE_NODE_CONFIG` exist, the types of the functions used,
and probes of both access paths (`probe street_graph nodes=N edges=M`, `probe enumeration <type>
ok=... why=...`). Each line is at most 400 characters (the limit of one bridge log line); long
lists are split (`#2`, `#3`, ...).
