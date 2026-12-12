# Prompt for the external agent: type 52 "tree mode" probe and B3 re-test with measurements

State: 2026-12-09 (second round after the first in-game run failed at the first native class: no `__members` on the metatable). Task for a local session on Windows with the game (build 40444, GOG, copy of a save), the repository on branch `claude/project-thread-tvzgg5` (base: `fix/b3-gui-subscribe-tf3-proposal`, PR 66). Design and rationale: `docs/DECISIONS.md` D-113, wire format: `docs/CMD_CODEC.md` §9. Nothing of tree mode has run in the game yet. `net/` is not touched by this work.

## Round 8 (after round 7 on `beb07d4`; change under test: the station conversion without the collision copy)

Round 7 passed for every build except the snapped station, which fell back to the unconnected form: the native build contained the station track twice (`duplicate base nodes: addedNodes -1 and -50`). Only the tool's own construction is now taken from the engine's conversion. Repeat only the station: a track, then a station snapped onto its end, on the host. Collect on the join: `prop station_native dry_sent / conversion cons= / fallback`, `prop pre ... var=station_native`, `prop factory_fail`, `prop result ...`, the engine lines (`duplicate base nodes`, `ProposalData error`), and whether the station is connected on screen (one junction, no doubled buffer stops). The branch now contains the PR 37 branch with the world-sums fix of PR 91 (on `beb07d4` the lanes were blind: `no_ACCOUNT`, `no_BASE_EDGE`, `no_BASE_NODE`); keep `world_sums=1` on both and report the `notes=` of the first `world_sums` line, then any `DESYNC`. For the money comparison note the balance of both instances (screen) before and after each of: a demolition on the host, a demolition on the join, a road through buildings (town population on both), and collect `build apply ... costs= to_remove=` (builder) next to `prop pre ... crm=` and `prop result ... balance=<before>><after> costs=` (replay).

## Round 7 (after round 6 on `fd4ae89`; change under test: D-121, MPFever's native forms)

Round 6: plain roads and a road through buildings replayed, the track replayed, a demolition and a road that starts at a node of an earlier road failed in every script variant, the snapped station was unconnected or missing. The join now replays a pure removal with the engine's own removal proposal (`var=engine_removal`), a street that touches existing nodes as a native `Proposal` (`var=native_full` / `native_noconf` / `native_nomaps`, tried after the script variants), and a station attached to a track through the engine's conversion in a refused dry run (`prop station_native ...`). Every type-52 command also logs the engine's own verdict (`prop result success= critical= messages= msg=`). Enable `world_sums=1` on both instances so that a build that did not arrive shows as `DESYNC`. By hand on the host, in this order, without stopping after a failure: (1) a road, (2) a road that starts at a node of road 1, (3) bulldoze one segment of road 1, (4) bulldoze one segment on the join (join to host), (5) a road through buildings, (6) a track, (7) a station snapped onto the end of the track.

Collect on the receiving side (`bridge.log`): `prop pre ... var= ncs= conf=`, `prop skip var=`, `prop stage_fail`, `prop factory_fail`, `prop variant_ok var= attempt=`, `prop station_native dry_sent` / `conversion cons=` / `fallback: <reason>` / `conversion_built`, `prop result ...`, `replay_gui ... ok=`, and the engine errors (`map_util.h:22`, `GetComponentDataIndex`, `ProposalData error`). For each build state whether it is visible on the other instance, checked in the game and not from `ok=`. Questions: which variant is accepted for builds 2 and 3, and does `prop result` say `success=true` for it? For build 7: does `conversion cons=1` appear (the refused dry run returns the converted proposal in `res.proposal`), is the station built and connected to the track, and does `prop result` report messages? If `fallback:` appears, copy its reason.

## Round 6 (after round 5 on `0f0dd73`; change under test: D-120)

Round 5 result: four roads failed in the join factory call (one `map_util.h:22` assertion per node configuration), the track and the station were built, the station was not connected to the track. The join now tries three variants of the street part and logs each attempt, and keeps the construction segment that starts at an existing node. Build, by hand on the host, without stopping after a failure: (1) a road in open terrain, (2) a second road elsewhere, (3) a road through buildings, (4) one track, (5) a station snapped onto the end of that track, (6) a road that starts at a node of road 1.

Log lines to collect on the join: `MF3BRIDGE prop pre ... var=<name> ncs=<sent>/<dropped> conf=<dropped>/<kept>/<total>` (one per attempt), `prop factory_fail`, `prop variant_ok var=<name> attempt=<n>`, `replay_gui ... ok=`, `refs describe ... via <slot>` (host), and the engine errors (`map_util.h:22`, `GetComponentDataIndex`, `ProposalData error`). Questions: which variant does the engine accept for a road (the first line without `factory_fail` after it)? Is road 6 built once road 1 exists? Is the station now connected to the track, and does the join show `ProposalData error` or a doubled track piece at the connection?

## Round 3 (after the second in-game run, results in PR 90)

Reflection and the wire passed in round 2. The failures were in the join-side replay: builds that referred to an entity built earlier (a station and a second track attached to the first track) failed because entity ids differ between the instances. The change under test is D-119 (`mod/mf3_codec/refs.lua`): referenced existing entities travel as descriptions (positions, file names) and are resolved in the local world. Build the same four things as in round 2, by hand on the host, in this order, and do not stop after a failure: (1) a road, (2) one track, (3) a station connected to that track, (4) a second track connected to the first one, (5) a second road that starts at a node of the first road.

Log lines to collect (host `bridge.log` unless stated):

- `MF3BRIDGE refs describe: n=... node=... edge=... [...] undescribed_ids[...]` (at `build wire apply`): the existing entities each build refers to, with their positions;
- `MF3BRIDGE refs ids host: res[...] ids nodes[...] ...`: every id group of the host's proposal; the `res[...]` part lists the street resources of the added segments;
- join: `MF3BRIDGE refs resolve: n=... same=... moved=... missing=... moved[host id -> join id] missing[...]`, then `MF3BRIDGE refs ids join: ...` (same layout after translation), then the usual `prop pre` / `factory_fail` / `replay_gui ok=` lines;
- the engine errors on the join (`map_util.h:22`, `GetComponentDataIndex`, `ProposalData error`).

Questions to answer: for builds 3, 4 and 5, are the references `moved` (host id differs from join id) and does the build then appear on the join? Are any `missing` (the entity was not found by position)? For the road (build 1) compare `res[...]` and the id groups of host and join: which key could the factory fail to find (`map_util.h:22`)? Timers in `build wire apply` read 0.00 under `reseed=1` (probably the time hook replaces `os.clock`): repeat the track build once with `reseed=0` to get reflect, validate and encode times, and note whether the world stays in sync without the hook for that short run. Everything else of this prompt (Parts 1 to 3 below) applies only where not yet answered by round 2.

## Background (do not re-derive)

Type 52 (`WorldBuildProposal`) used to be captured by a hand-written, field-by-field extraction, and every B3 run exposed one more missing field. Tree mode (`build_wire=1`, default off) instead:

1. reads every data member of the native proposal through `__members` (`mod/mf3_codec/reflect.lua`), with a RAM cache per native class (member list, methods, members whose read threw), filled by the first real build;
2. sends the result as a binary value tree with a session string dictionary (`tree.lua`, `build_wire.lua`): the first use of a name sends the text and a number, later uses only the number;
3. on the join decodes the tree and feeds the existing rebuild (`SimpleProposal` / engine helpers).

Open questions that only the game can answer: does `__members` exist and list the complete fields for the road, track and station proposals; do member reads throw; does the rebuilt command execute; what do the builds cost.

## Setup

- Install the build of the branch above with `tools\mf3_dev.ps1 install -Ref claude/project-thread-tvzgg5` (CI must be green on that commit), copy of a save, exit the game without saving, restore with `tools\mf3_dev.ps1 restore`. Never touch `F:\`.
- `config.txt` on both instances: `lua_bridge=1`, `sync=host`/`sync=join`, `sync_intercept=1`, `build_wire=1`, plus what `docs/testing/b3_retest.md` lists for B3 (keep `stage_match=thread`). Run the session the same way as the previous B3 runs.
- Make sure the log line `MF3BRIDGE build wire: tree mode on (D-113)` appears on the host in `bridge.log`. If it does not, the switch did not reach the Lua side (`cmd.build_wire`): stop and report.

## Part 1: probe of what the game reports (host, no join needed)

Build once each, on the host: a short road (2 nodes), a track, a small station (construction with approach). For each, collect the lines from `bridge.log` / `stdout.txt`:

- `reflect: class N path=... type=... kind=... via=... members=K{...} mt{...} probe[...]` (logged at first sight of every class, before its members are read, so it exists even when the dump fails; `via=` is `obj.index`, `mt.raw`, `mt.propget`, `role:<name>` (fallback candidate list) or `typename` (vectors, matrices); `probe[...]` shows what `mt.__members`, `obj.__members` and `mt.__propget` returned) and, after a failure, `MF3BRIDGE build wire class (after failure) ...` plus `MF3BRIDGE build wire failure summary: ...`;
- `MF3BRIDGE build wire class N/M: ...` (one line per learned native class: `struct{members...} methods=... bad=...`, `list`, `matrix`, `map`, `opaque`). Report the full list per tool and whether the classes cover: the proposal, the street proposal, nodes, segments (`comp`, `streetEdge`, `playerOwned`), lane configs, edge objects, node configs, constructions, `Vec3f`, the 16 element matrix, the context.
- `MF3BRIDGE build wire opaque: <paths>` (objects the reflection could not read). Any path listed is a gap to explain.
- `badreads=` in the summary (members whose read threw; each is remembered per class and read once). Report their names (`bad=` in the class lines).
- `MF3BRIDGE build wire apply: ... encode failed` or `build capture encode error` lines (what the sender-side validation rejected and why).

Questions to answer in the report: (a) does every class that matters expose `__members` (struct kind), or are some classified as `map`/`opaque` because the metatable has no `__members`; (b) is the member list complete compared with `api/tealdef` for the same type; (c) are there members of kind method that look like data (so the cache would wrongly skip them); (d) does reading a native list by `#` and index 1..n work for every list.

If a class shows `via=role:<name>`, the fallback candidate names were used (members that do not exist are remembered as bad per class, each costing one crash dump of about 0.1 s once): report which candidates failed. If a class is `opaque`, report its `mt{...}` keys, `len=` and `v16=`. Do not stop after the first failure: finish building all three tools (road, track, station) so that every class is logged, then report everything in one results file; the run is expensive, so collect Part 1 for all three tools and Part 2 if any tool replays.

## Part 2: B3 re-test with measurements (host + join)

Same scenario as `docs/testing/b3_retest.md` (steps A road, B track, C small station), with tree mode on. For every executed build record from the logs:

- host: `MF3BRIDGE build wire apply: via= bytes= nodes= defs= strings= committed= reflect_ms= validate_ms= encode_ms=` and the delay between `build apply` on the host and `replay_gui ... ok=` on the join (`docs/testing/b3_retest.md` markers);
- join: `MF3BRIDGE build wire replay: bytes= | enc=... dec=... decode_ms=...`, `MF3BRIDGE prop pre ...`, `replay_gui job=... ok=1`;
- the second and third build of the same kind: `defs=` should drop to 0 or near 0 and `bytes` fall (dictionary), `probes=` in the summary must not grow (class cache);
- hover/drag previews: whether the 8 ms budget cooldown (`build preview ... took ...ms (>8ms)`) fires more or less often than with the schema path (run the same road once with `build_wire=0` for the comparison and report both).

Pass criteria: road, track and station appear on both instances, zero `replay failed` / `Unknown exception` / `unknown dictionary id`, `staged == consumed == applied`, no desync. Failure modes to report precisely: `stage_fail`, `factory_fail`, `min_edge_probe` lines (existing diagnostics), decode errors, `dict` errors after a world reload.

## Part 3: dictionary and class-cache edge cases (short)

- Build, then host resync (manual `resync.trigger`) or world reload on both, then build again: expect no `unknown dictionary id` (both VMs restart together). If a one-sided restart is possible in the test setup, try it and report the error text.
- Build while a preview was shown but not clicked (move the cursor, then click elsewhere): the executed build must replay (previews do not commit dictionary entries).

## Deliverable

A results file in `docs/testing/` named wyniki_2026-12-09_build_wire.md, in English, with the tables of Part 1 (per tool: classes, members, opaque paths, bad reads), Part 2 (per build: bytes, ms, delay) and the verdict per question (a) to (d), the log excerpts quoted verbatim, and the commit under test. Open a PR with only that file. Do not change code in the same PR; list suspected code changes as open points.
