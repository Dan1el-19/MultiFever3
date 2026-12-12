# Scripted build suite (`D_build_suite`)

Status: implemented and unit-tested (Lua, C++, Pester); **not yet run in the game**. The first real run is the test of the automation itself, so every step has a timeout and reports a reason (`why=`, `verdict=`) instead of hanging or raising.

The suite replaces the manual build rounds of the tree-mode work (PR 83, task 7): it builds and demolishes roads, a track and a station on the host and on the join through the same code path a player's tool uses, waits for the other instance to replay them, and compares the two games.

## 1. Run

One command, on the Windows machine with the game, from a checkout of the branch under test:

```powershell
.\tools\mf3_auto.ps1 run D_build_suite -Pr <PR number> -Save MF3_TEST_B -Comment
```

- `-Pr N` installs the DLL built by CI for that pull request; the Lua mods (`mf3_bridge`, `mf3_resync`, the driver) are installed from the working tree, which must be on the same branch.
- `-Save` is a copy of a save with a map that has towns (for the road through buildings). Both games load it; both exit without saving; `mf3_dev` restores the installation afterwards.
- `-Comment` posts the result as a comment on the pull request (`-CommentPr N` selects another one). The same text is always written to comment.md in the run folder, next to report.md, `driver.txt` and the logs.
- Nothing needs to be clicked. The scenario starts both games, loads the save, starts the session (host and join), runs about 15 to 20 minutes of jobs, triggers one resync at the end and quits both games.

## 2. How it works

```
scenario step { op: "job", job: "build site=R1" }          (driver, --script Lua state)
   -> IPC cmd.auto_put_job            -> C++ AutoMailbox (bounded, thread safe, off unless auto_jobs=1)
   -> native.auto_take_job            <- build agent (mf3_auto_agent.lua) in the GUI state of mf3_bridge
        plans / builds / demolishes / probes through the game API
        build: proposal -> mf3_build_capture (Prepare) -> api.cmd.sendCommand(cmd, callback) -> Apply
   <- native.auto_put_result          -> IPC cmd.auto_take_res  -> driver logs MF3AUTO ev=JOBRES ...
```

The agent runs in the GUI state because that is where a player's builds and the replays of the other player's builds already run; the `--script` state of the driver is not known to see the build API. The mailbox is the only link between the Lua states (they share no memory). A build therefore exercises the real capture, staging, `CommandList::Add`, network and join replay path; the engine's verdict comes back in the command callback and, on the join, in `MF3BRIDGE prop result`.

Both instances plan the same sites before anything is built (same save, same deterministic search), so the join knows the coordinates of what the host will build without any message between the games. The join synchronizes with the host through the world: `wait_edge` waits until the road of a site exists in its own world. The host pauses the game after each build (the join replays only while paused, and the world sums are sampled only while paused and settled).

The agent lives in the GUI Lua state, which a resync or a change of the world reloads; the bridge process does not. The plan (sites, unsupported sites, anchor, area) and the job in flight are therefore kept in two text slots of the bridge (`cmd.auto_set:<slot>:<text>`, `cmd.auto_get:<slot>`, D-133) and a new agent reads them when it starts (`MF3AGENT restored sites=N job=...`): the sites are back, a job in flight that only reads (`caps`, `scan`, `probe`, `wait_edge`) is asked again, and a build, demolition or plan that was in flight is answered `fail why=agent_restarted` and not repeated.

Everything is off by default: `auto_jobs=1` in `config.txt` (set by the scenario, never by a player) opens the mailbox; without it the agent asks once and stays idle.

## 3. Jobs

A job line is `<op> key=value ...` (values without spaces). The result line is `id=<id> op=<op> status=ok|fail|unsupported key=value ...`, logged by the agent as `MF3AGENT result ...` (one line per job, `bridge.log` of that instance) and by the driver as `MF3AUTO ... ev=JOBRES part=N ...` (split in parts of about 120 characters).

| op | Arguments | Meaning |
| :--- | :--- | :--- |
| `caps` | | Which game functions exist (`proposal_data`, `remove_proposal`, `terrain`, `town_buildings`, `build_cmd`, ...), the balance. |
| `scan` | | Number of street nodes and edges, the anchor (the node nearest to the centre of the network), the area of the network, balance, number of buildings (town map, else all constructions). |
| `probe` | `label=`, `site=` | Balance, loan, node and edge counts, the game's update counter (`uc`), edges at a site. |
| `site` | `name=`, `kind=road\|track`, `len=`, `near=anchor\|x,y\|site:NAME.a\|b`, `dir=site:NAME`, `start=existing`, `plan=1`, `through=buildings`, `rot=`, `catalog=1` (a track without a track edge in the save: the game's own track list, D-138), `max_tries=` | Searches a straight site the engine accepts in a dry run (`makeProposalData`) without any message, inside the area of the street network, at least 40 m from earlier sites and at least 18 m from the centre line of every existing street or track (12 m for `through=buildings`; a build that starts at an existing node may touch the streets of that node), and registers it under `name`. The clearance exists because a scripted proposal adds a free-standing edge: it does not turn a crossed street into a junction as the game's tool does, and a new node on an existing one collides (fourth run, 2026-12-11: no candidate around the town centre was free of a message). Candidates dropped by geometry (outside the area, near a site, near a street, buildings on or off the way) cost no dry run; `tries=` counts the dry runs and `checked=` every candidate. A rejected dry run names what the proposal collides with when the engine reports it (`coll=N/auto=M`, the counts of `collisionInfo.collisionEntities` and `autoRemovalCollisionEntities`; field names unverified on build 40444). The street part is tried with the template, style and lanes of an existing edge of that kind in the save first (`profile_edge`, the closest thing to what the game's tool sends; the segment carries the positions, the distance and the player entity like a captured one), then with the template alone (`profile`), then with explicit road lanes (`profile_lanes`, `const`); the variant that passed is stored and used by `build`. A candidate whose dry run is not critical but carries a message is rejected too (`variant:message <text>`): the build is sent with `ignoreErrors=false`, as every replay is, and the engine refuses such a proposal when it executes (third run, 2026-12-11: `critical=false messages=1 msg=Kolizja` on both instances). A road across buildings (`through=buildings`) for which the engine flags every candidate with a message is `unsupported` (`why=through_buildings_message`, with `engine_messages=` and `reasons=`) and so are the steps that use the site. A track is only planned when the save has a track edge to copy from (a guessed track layout asserts in the engine); otherwise `site` and the steps that use the site report `unsupported` (`no_track_profile`). A failed search reports `reasons=` (the most frequent rejections) and the first rejections are logged as `MF3AGENT reject ... why=` with the outcome of every variant. A dry run that raises is an engine assertion (a minidump and a stall of several seconds each): after the first one for a kind the agent stops trying that kind for the rest of the run (`circuit_open` in the log, `raised=` in `reasons=`). |
| `build` | `site=`, `start=existing` | Builds the site as the game's tool would; completes with the engine's verdict (callback, 30 s timeout). The proposal is dry-run again right before it is sent; when that dry run carries any message nothing is staged or sent and the job fails with `why=dry_run_message`, `check_messages=` and `check_text=` (the world changed since the site was planned). The result line carries `check_messages=` of the dry run in every case. |
| `demolish` | `site=`, `pick=first\|mid\|last\|all` | Sends the engine's own removal proposal for segments of the site. |
| `wait_edge` | `site=`, `gone=1`, `min=`, `timeout=` | Waits until the road of the site exists (or is gone) in this world. |
| `station` | `site=`, `name=`, `file=`, `gap=20`, `plan=1` | A rail station beyond the end `b` of the track site (D-125). The station file is `file=` or the first rail station of `res.constructionRep` (a small one first, in name order; `MF3AGENT station inventory`). The engine converts the construction in a dry run (`makeProposalData` of a proposal with only the construction) at 150 m beyond the end, once per orientation (`station conv try=1/2`, with `lon=`, `lat=`, `par=` of the free end nearest the track end); the orientation whose track is parallel to the site is shifted so that the free end lies `gap` metres beyond the track end, in line, and converted again (`station shifted`). The build is the tool's form of a snapped station: the conversion with a stretch of track (template and lanes of the site's variant) from the existing end node of the track to that free end, first in the street part, and the free end frozen in the construction (`station build stretch=... sb=... fz=...`). It goes through the capture path without a dry run of its own (the dry run is not known to take a native proposal). The stretch is registered as site `name` (default `S_st`) for `wait_edge`. `plan=1` only places and registers (the join). A raised conversion stops station attempts for the run (`circuit_open`). |

## 4. Scenario and verdicts

Host: plans five sites (road R1, road R2 from the end of R1, road R3 through buildings, track T1 when the save has a track, road RJ for the join), then builds R1, builds R2 from an existing node, demolishes the middle of R1, builds R3 and T1, each followed by a 15 s pause and a `probe`, and then the station at the end of T1 (its stretch is site TS). It then stays paused while the join builds RJ and demolishes R2, waits until both replays arrived, probes the final state and triggers one resync.

Join: plans the same sites and the station's stretch (`station ... plan=1`), waits until R3 exists in its world (the host built it and the join replayed it), then up to 150 s for the stretch TS, builds RJ, demolishes R2, probes the final state. In a save without a track edge T1, the station and TS are `unsupported` (warning) and cost no time.

| Check | Fails when |
| :--- | :--- |
| `S.running`, `S.agent`, `L.bridge_alive` | the session did not start, the agent did not come up (`auto_jobs`), the Lua bridge is not alive |
| `S.plan1`, `S.plan2`, `S.plan_equal` | a site could not be planned, or the two instances planned different coordinates |
| `B.host_builds`, `B.host_demolish`, `B.join_build`, `B.join_demolish` | the engine did not accept a scripted build or demolition |
| `B.job_failed` (and warning `B.job_unsupported`, `B.capture`) | any job failed (reason in `why=` or `verdict=`) |
| `R.host_to_join`, `R.join_to_host`, `R.refused` | the engine of the other instance refused a replayed command (`prop result success=false`) |
| `E.asserts` | the engine asserted (`map_util.h:22`, `GetComponentDataIndex`, `ProposalData error`; the rail scenario leaves the last one out because the refused dry runs of the station's conversion print it by design, D-142) |
| `D.desync`, `D.blind`, `D.sums_seen` | a `DESYNC` was raised, or the world sums were blind or never read real data |
| `P.balance`, `P.edges`, `P.nodes` | the last `final` probe of the two instances differs (balance, number of road edges, nodes) |
| `M.carried`, `M.compared`, `M.book_failed` | (warnings here, failures in `D_build_suite_costs`) the builder's cost did not travel with a scripted build, a replay did not compare it, or a difference could not be booked (D-123) |
| `X.resync_host`, `X.resync_client` | (warning) the final resync did not complete |

Both slots run with `build_costs=1` (D-123): the builder's cost travels with every build in tree mode and a replaying game books the difference to its own cost. On `MF3_TEST_B` every cost is 0, so the money checks are warnings there.

**Variant with costs: `D_build_suite_costs`** (group `D_costs`, not run by `run D`). The same steps and configuration on a save in which building costs money, so that the demolition refund and the road through buildings really move the balances:

```powershell
.\tools\mf3_auto.ps1 run D_build_suite_costs -Pr <PR number> -Save MF3_TEST_C -Comment
```

`MF3_TEST_C` is any copy of a save with towns, without the mod `urbangames_no_costs`, with `mf3_bridge_1` and `mf3_resync_1` enabled. Extra verdicts: `M.live` (a balance other than 0 on both instances), the money checks above as failures, the warning `M.booked` (at least one difference was booked), and `P.balance` that now means something. The sign of the booked amount and the booking command are unverified on build 40444: the `MF3BRIDGE money book done ... balance=b>a` line shows whether the balance moved the right way, and the first booking logs `MF3BRIDGE money inventory` (what the game offers for journal bookings). A Pester test keeps the steps of the two scenarios equal.

**Variant with a track: `D_build_suite_rail`** (group `D_rail`, not run by `run D`). The same steps and configuration on a save with at least one track edge, so that T1 and the station really run:

```powershell
.\tools\mf3_auto.ps1 run D_build_suite_rail -Pr <PR number> -Save MF3_TEST_B -Comment
```

`MF3_TEST_B` is enough: a save without a track gets one built from scratch (D-138). The agent copies the template and lanes of an existing track edge when there is one; otherwise it takes track templates from the game's own resource lists (every repository under `res` that answers `getAll`; names with a `track` folder or a `track_template` name, never crossings, signals or stations; the inventory is logged as `MF3AGENT catalog repos=N with_tracks=... tracks=N` and `MF3AGENT catalog trackK=<name>` and `MF3AGENT catalog styleK=<name>`; the style of a template is its name without `_template`), dry-runs up to three of them (first with one train lane, then without lanes) and keeps the first that the engine accepts; the circuit breaker stops after the first engine assertion, then the track and the station are `unsupported` with the reasons. Both instances sort the names, so they plan the same site. This path is unverified on build 40444. Extra verdicts: `T.track` (the host built T1), `T.station_plan` and `T.station_equal` (both instances placed the station at the same free end), `T.station_built` (the engine accepted the station), `T.stretch_join` (the stretch exists on the join after the replay), `B.job_unsupported` as a failure, and `R.host_to_join` with six replays. The station is the game's modular station: its `params.modules` come from the construction's own `createTemplateFn` (D-139; `MF3AGENT station params` lines, `unsupported` with `station_params_<why>` when that fails; unverified on build 40444). The engine's conversion of the station is obtained like the join does it: a build command with the construction twice, sent inside a replay scope, whose callback carries the converted proposal (D-140; `MF3AGENT station conv ... success=`). The join replays the station through the native route of D-121 (`MF3BRIDGE prop station_native ...`). A Pester test keeps the steps of the three scenarios equal.

The `pair` check type compares the last value of one key per instance; the probes are keyed by their label, so both instances must probe `final` while the game is paused and settled.

## 5. Reading a result

report.md has the table of checks with evidence; `driver.txt` has every `JOB` and `JOBRES` line in order, and `bridge.log` of each instance has the `MF3AGENT` lines (`job`, `result`) next to the replay and engine lines (`prop pre`, `prop variant_ok`, `prop result`). A `FAIL` of a build job names the engine's verdict. A `FAIL` of `P.balance` with equal edges is a money divergence: the `prop result` lines of the replaying instance show `host_costs=` (the builder's cost), `local_costs=` (this game's), `correction=` and `book=` (`sent`, `equal`, `off`, `failed`, `no_cost_carried`, `no_local_cost`, `no_scope`, `no_build`), and the host's `build apply` lines show `costs=` and `sent_costs=` (D-123). The join's `MF3BRIDGE build wire money:` line says what the decoder found in each received tree-mode build (`host_costs=`, `src=`, and `root=` the keys of the tree): `none` next to a host's `sent_costs=` means the cost was lost between the two games (run 3 of 2026-12-11: `no_cost_carried` on the join, `sent_costs=13745` on the host, cause not yet known).

## 6. Limits (stated, not hidden)

- The **station** (D-125) is built from the engine's conversion and assumes, unverified on build 40444: that `makeProposalData` returns the converted construction as `proposal` with `toAdd` and a street part `proposal.addedNodes/addedSegments`; that a rail station's track ends are nodes of one segment in that street part; that the tool's form puts the stretch first, counts it in `segmentsBefore` and freezes the free end by its 0-based index; that the build command takes the conversion itself. Each step logs its numbers, and a missing piece makes the job `fail` or `unsupported` with the reason. Only a straight station in line with the track is tried, and the GUI station tool stays a manual item.
- The proposals are **built by the agent**, not produced by the game's tools; they are straight segments with fixed templates (`country_new_small.street_template`, `standard.track_template`). They exercise capture, tree or schema wire, replay variants and the engine's acceptance, not every shape a tool can produce.
- **Unverified on build 40444** (each under `pcall`, reported by `caps` and as `unsupported`/`fail` with a reason, never an exception): `engine.util.proposal.makeProposalData` (dry run), `engine.terrain.getHeightAt`, `engine.system.townBuildingSystem.getTown2BuildingMap` (needed for the road through buildings; without it that site is `unsupported`), the template names, `cmd.sendCommand` with a callback for these proposals.
- The comparison of balances needs a save in which money matters: with the mod `urbangames_no_costs` active every probe reads `balance=0`, and `P.balance` then proves nothing (the road and node counts and the world sums still do). `D_build_suite_costs` is the run on such a save.
- The booking of a cost difference (D-123) uses a journal command that is unverified on build 40444, and its sign is a hypothesis; a booking that the game does not offer is reported (`book=failed`, `why=`), never raised. Since D-126 the entry takes MPFever's form (construction category of the build's kind, `time = -1`, whole units), and a replay that the engine priced but that did not move the balance books nothing (`book=free_build`): `D_build_suite` (free-build save) expects no booking (`M.free_no_book`, warn), `D_build_suite_costs` fails on any `book=free_build` (`M.not_free`), which would mean that the balance read in the command's callback lags behind the charge.
- The world sums, and with them `DESYNC`, are only sampled while the game is paused and settled (D-112); balances and builds are not checked while the game runs.
- A resync reloads the world; the driver may report a restart afterwards, so the resync is the last step.
- Timing between the two instances is bounded by waits and by world conditions (`wait_edge`), not by messages; a very slow machine may need `-TimeoutScale`.

## Run of 2026-12-11 (`bf9c0ac`) and the fixes of D-134

- The join received the schema form of a scripted build, not the tree form: `mf3_ui_wrap` also wraps the Lua factory and `sendCommand`, so a type-52 command made by the agent was staged a second time, in the schema form, over the capture's tree-form bytes. The wrapper now leaves a build staged by the capture's Prepare event alone (`kept_prepared` in its statistics). Check `M.wire_money` (warning) shows the join's `build wire money:` line, which must name the builder's cost.
- The road across buildings is reported `unsupported` when the engine flags it, so the plan checks expect the three plannable roads (R1, R2, RJ).
- The driver op `ensure_running {timeout, probe_sec}` repeats the speed command until the game's update counter advances; the host steps use it after every `set_speed 1` because a world loaded by a resync starts paused. The session keeps pumping while it shows a pause and the counter is unknown, so that the speed request is delivered (D-136). The scenarios exercise it on purpose: after the final probes the game is paused and a manual resync is triggered (`RESYNC_PAUSED`), the reloaded world comes up paused, and `ensure_running` must bring it back (`X.not_running` fails otherwise); a second resync follows while the game runs. `X.resync_host` and `X.resync_client` expect two completions.
- `MF3BRIDGE world_sums ids` logs the newest edge and node ids next to the counts; compare the two instances when `DESYNC lane=road_edges` appears with equal counts.
