# In-game results 2026-12-09: type 52 tree mode (`build_wire=1`), commit `0370817` (PR 83)

Task: `docs/testing/prompts/build_wire_probe.md` (PR 83 branch), Part 1 (probe) and Part 2 (host + join, with measurements). Part 3 and the `build_wire=0` comparison were not run. This is the second in-game run of tree mode; the first (`d226456`) failed at the root `proposal` object (PR 83 comment, no member list).

Setup: build 40444 (GOG), one AMD PC, two instances over localhost. DLLs from CI run 48290198089 (commit `0370817`, installed with `mf3_dev.ps1 install -Pr 83`; the script has no `-Ref`). Save copy `MF3_TEST_B`, mods `mf3_bridge` (with `mf3_codec`), `mf3_resync`, `mf3_ui_1`. Per-slot `config.txt` on both instances: `sync=host|join`, `sync_intercept=1`, `lua_bridge=1`, `resync_provider=1`, `reseed=1`, `stage_match=thread`, `build_wire=1`; the four `det_*` hooks were off. The game was paused by the driver before building. All four builds were made by hand on the host, in this order: (1) a road, (2) one track, (3) a station connected to that track, (4) a second track connected to the first one. The run was not stopped after the first failure. Facts are [GRA] unless marked.

## Verdict

| Item | Result | Evidence |
| :--- | :--- | :--- |
| Switch reached the Lua side | PASS | `MF3BRIDGE build wire: tree mode on (D-113)` on the host at 12:37:40.111Z (logged at the first builder event, not at world load) |
| Reflection (Part 1) | PASS | every class read as `struct` or `vec`; 0 `opaque`, `badreads=0`, 0 `encode failed`, `enc=172 fail=0` |
| Decode on the join | PASS | `dec=4 dfail=0`; no `unknown dictionary id`; dictionary reuse works (`defs=0` on the fourth build) |
| Road (build 1) | **FAIL** | join: `map_util.h:22: Get: Assertion 'it != map.end()'`, then `prop factory_fail ... Unknown exception`, `replay_gui job=3 ok=0` |
| Track (build 2) | **PASS** | `replay_gui job=4 tick=701 ok=1`; visible on the join (tester observation) |
| Station (build 3, connected to the track) | **FAIL** | `replay_gui job=5 ok=1` but the engine logs `ProposalData error: Budowa niemożliwa` (build impossible); not visible on the join |
| Second track connected to the first (build 4, not in the prompt) | **FAIL** | join: `Engine.h:323 GetComponentDataIndex: Assertion 'it != components.end()'` (`Entity: 27176`), `replay_gui job=6 ok=0` |
| Desync, resync | none | no `sync: DESYNC`; `sync status: ... drift=0 remote_refused=0` |
| `staged == consumed == applied` | PASS on the host | `lua bridge stage: staged=3 consumed=3 ... miss=0` at 12:38:08Z (before build 4) |

Tester observation (matches the logs): road not visible on the join, the first track visible, the station not visible, the second track not visible.

So tree mode reads and transfers the proposals completely; the remaining failures are all in the join-side rebuild (`makeWorldBuildProposalCmd` / engine), as in the earlier PR 66 rounds. None of the three failing builds is explained by missing data on the wire.

## Part 1: what the game reports (host)

`__members` is not needed: every native class answered through `obj.index` (`via=obj.index` on all `reflect: class` lines; `via=typename` for `Vec3f`-like types). The class cache grows with the first build of each kind (`build wire class N/M`: M = classes known after that build).

| Build | Classes known (M) | New classes | Opaque | Bad reads |
| :--- | :--- | :--- | :--- | :--- |
| road | 17 | proposal root, `StreetProposal`, `NodeAndEntity`, `BaseNode`, edge and segment entries (`comp`, `streetEdge`, `playerOwned`), `BaseEdge` (16 members), `TrafficLightConfig`-related structs, lane config (`forward,height,offset,speed,transportModes,width`), `BaseNodeLaneConnectionAndEntity`, `Vec3f` | 0 | 0 |
| track | 18 | `EmissionEmitter` (7 members, reached through `addedSegments.1.emissionEmitter`) | 0 | 0 |
| station | 40 | `ConstructionEntity` (11 members: `construction,desc,fileName,frozenNodes,hasCargoPlatform,name,params,playerEntity,segmentsBefore,setAsHeadquarterHack,transf`), construction description and template classes, parameters, terminals and pools | 0 | 0 |

Selected class lines, verbatim:

```
MF3BRIDGE build wire class 8/17: struct{distance,edgeDecorations,laneConfigs,node0,node1,objects,position0,position1,roadDevelopmentLocked,roadStyle,roadTemplate,roadType,tangent0,tangent1,type,typeIndex} via=obj.index
MF3BRIDGE build wire class 12/17: struct{old2new,parcelsToRemove,proposal,segmentTags,terrain,terrainAlignSkipEdges,toAdd,toRemove} via=obj.index
MF3BRIDGE build wire class 20/40: struct{construction,desc,fileName,frozenNodes,hasCargoPlatform,name,params,playerEntity,segmentsBefore,setAsHeadquarterHack,transf} via=obj.index
```

Answers to (a)-(d):

- **(a)** Yes. Every class that matters (proposal, street proposal, nodes, segments, lane configs, node configs, constructions, vectors) is a `struct` or `vec` through `obj.index`; none was classified as `map` or `opaque`. The root cause of the first run (`d226456`) is gone.
- **(b)** The member lists include fields that `api/tealdef` does not document (for `ConstructionEntity` on the proposal: `frozenNodes`, `segmentsBefore`, `setAsHeadquarterHack`, `name`, `params`). No exhaustive field-by-field comparison with `api/tealdef` was done.
- **(c)** Methods are reported only where they exist (`methods=equals`, `methods=at`); no data-like member was skipped as a method.
- **(d)** Lists read by `#` and index worked for every list (no failure line, `fail=0`).

## Part 2: builds (host log, `build wire apply`)

| Build | via | bytes | tree nodes | dictionary defs | strings in dictionary | reflect/validate/encode ms |
| :--- | :--- | ---: | ---: | ---: | ---: | :--- |
| 1 road | create | 4205 | 637 | 78 | 78 | 0.00 / 0.00 / 0.00 |
| 2 track | create | 1703 | 216 | 9 | 70 | 0.00 / 0.00 / 0.00 |
| 3 station | prepare | 65445 | 9837 | 245 | 315 | 0.00 / 0.00 / 0.00 |
| 4 second track | create | 1008 | 152 | 0 | 70 | 0.00 / 0.00 / 0.00 |

- All millisecond fields are `0.00` (also `decode_ms=0.0` on the join). [HYPOTHESIS] `os.clock` is replaced by the deterministic time hook under `reseed=1`, so the in-Lua timers cannot measure anything in this configuration. No timing of the reflection, validation or encoding is available from this run.
- Dictionary: the track after the road needed 9 new definitions (road had 78); the second track needed 0 and was 1008 bytes. The class cache (`probes`) did not grow after the first build of each kind.
- Host-to-join delay: for the station, host capture (`build capture: result ... -> staged`) 12:38:04.821Z, join `build wire replay: bytes=65445` 12:38:05.165Z, `replay_gui job=5 ok=1` 12:38:05.297Z (0.34 s to the start of the replay, 0.48 s to completion). For the other builds the host logs `build wire apply` after the join has already replayed (host log lines are written later), so no delay can be derived from the two logs.
- The 8 ms preview cooldown (`build preview ... took ...ms`) never fired (0 lines). The `build_wire=0` comparison was not run.

## Failures on the join

Build 1, road (`prop pre n=5 e=4 c=0 nc=5 ncr=0 eo=0 lc=4/4:rebuilt rt=1`):

```
[2026-12-09 12:37:41Z - WARNING  - Main Pool 1      - Main           ]  ...framework/core/map_util.h:22: Get:  Assertion 'it != map.end()' failed
MF3BRIDGE prop factory_fail n=5 e=4 c=0 nc=5 ncr=0 eo=0 lc=4/4:rebuilt rt=1 p=16693 st=factory err=Unknown exception stack traceback:     =[C](-1): orig_maker     mf3_bridge_1::/mf3_ui_wrap.lua(146): ?     =[C](-1): ...
MF3BRIDGE prop min_edge_probe ok=true lc=4 err=ok
MF3BRIDGE replay_gui job=3 tick=615 ok=0
sync: lua replay FAILED job=3 tick=615 type=52 detail=WorldBuildProposal: fabryka rzuciła błąd: [string "mf3_bridge_1::/mf3_ui_wrap.lua"]: 146: Unknown exception
```

The assertion fires on five `Main Pool` threads (1, 2, 3, 9, 10) at the same second, i.e. inside the parallel part of the factory. The same assertion was seen for the schema path on PR 66 (`340c2d4`), so tree mode does not change this outcome. The wire carried the whole proposal (`dec=1 dfail=0`).

Build 2, track (`prop pre n=4 e=3 c=0 nc=0 ncr=0 eo=0 lc=1/1:rebuilt rt=0`): `replay_gui job=4 tick=701 ok=1`, no assertion.

Build 3, station (`prop pre n=0 e=0 c=1 nc=0 ncr=0 eo=0 lc=0/0:none rt=-9`):

```
MF3BRIDGE build wire replay: bytes=65445 | enc=0 fail=0 dec=3 dfail=0 ...
MF3BRIDGE replay_gui job=5 tick=735 ok=1
[2026-12-09 12:38:05Z - MESSAGE  - Simulation Threa - Main           ]  ProposalData error: Budowa niemożliwa
```

The engine dumps a proposal with 24 added segments (ids -26..-49), 25 added nodes (-1..-25) and 25 node configs (the construction's own street part) and rejects it without a reason. The replay is counted `ok=1` because the command was queued; the build did not happen. The station was connected to the track of build 2.

Build 4, second track connected to the first (`prop pre n=2 e=2 c=0 nc=0 ncr=0 eo=0 lc=1/1:rebuilt rt=0`):

```
[2026-12-09 12:38:27Z - WARNING  - Main Pool 4      - Main           ]  ...train_fever/src/Lib/ecs/Engine.h:323: ecs::Engine::GetComponentDataIndex:  Assertion 'it != components.end()' failed
    | Entity: 27176
    | Notified Entity: 27176
    | Component Type Index: 26
MF3BRIDGE prop factory_fail n=2 e=2 ... st=factory err=Unknown exception ...
MF3BRIDGE replay_gui job=6 tick=849 ok=0
```

## Open points (no code changed in this PR)

1. [HYPOTHESIS] Builds 3 and 4 both depend on build 2: the station and the second track attach to nodes or segments of the first track by entity id. If the entity ids of the first track differ between host and join, those references point at nothing (`Entity: 27176` has no component on the join). The free-ID sort hook (`det_free_id_sort`, hook 3 of the determinism plan in `PROGRESS.md` section 6) was off in this run. Check: log the entity ids created by each replay (`old2new` of the result on both instances) and repeat builds 2 to 4 with `det_free_id_sort=1`.
2. If the entity-id hypothesis is right, the wire needs an id translation (host id to join id) for existing entities referenced by a proposal; otherwise the fix belongs to the id allocation order.
3. Road (build 1): the missing map key is not identified. Candidates to log on the join before the factory call: the keys of `roadType`/`roadTemplate`/lane config references and `nodeConfigsToAdd` of the decoded tree against the resources known to the join. `lc=4/4:rebuilt` shows that the join rebuilds lane configs instead of using the transferred ones; whether the rebuild is the source is not established.
4. Station: `ProposalData error` carries no reason. A join-side dump of `frozenNodes`, `segmentsBefore` and `playerEntity` of the decoded `ConstructionEntity` would show whether they point at host-only ids.
5. Timers: the in-Lua timers read `0.00` under `reseed=1`; to get reflect/encode costs either read a timer that the reseed hook does not replace or measure with `build_wire` on a run with `reseed=0`.
6. Not run: Part 3 (dictionary after resync or world reload, preview without click) and the `build_wire=0` comparison of the 8 ms preview cooldown.

Local artifacts (raw `bridge.log`, `stdout.txt` of both instances, runner output, report) are kept outside the repository.
