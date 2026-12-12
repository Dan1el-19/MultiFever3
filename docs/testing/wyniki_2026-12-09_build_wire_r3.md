# In-game result: build_wire tree mode, round 3 (PR 83 head `33475b8`), 2026-12-09

Setup: build 40444 (GOG), two instances on one PC, DLLs from CI run 48319525729 (commit `33475b8`), save copy `MF3_TEST_B` (unchanged after the run), `config.txt` on both: `lua_bridge=1`, `sync=host|join`, `sync_intercept=1`, `resync_provider=1`, `stage_match=thread`, `build_wire=1`, `reseed=1`; `det_*` off. Mods: `mf3_bridge`, `mf3_resync`, `mf3_ui_1`, driver `mf3_auto_1`. The session was paused on the host before building (counter stationary on both instances). Five builds were made by hand on the host, in this order and without stopping after a failure: road, track, station connected to the track, second track connected to the first, second road starting at a node of the first road. Autosave interval set to 60 minutes for the run and restored afterwards.

Local data: `C:\Users\Daniel\mf3_re\gt_2026-12-09_b3wire_r3` (`logs\bridge_roundA1.log`, `stdout_roundA1.txt`, `bridge_roundA2_r0.log`, `stdout_roundA2_r0.txt`).

## 1. Summary

| # | Build | Visible on the join | References (join `refs resolve:`) | Engine error on the join | `replay_gui` |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | road | yes | none described | none | `job=3 ok=1` |
| 2 | track | yes | none described | none | `job=4 ok=1` |
| 3 | station attached to track 1 | **no** | `n=1 same=0 moved=1 missing=0 unlisted=22` | `ProposalData error: Budowa niemożliwa` | `job=5 ok=1` |
| 4 | second track attached to track 1 | yes | `n=5 same=1 moved=4 missing=0 unlisted=0` | none | `job=6 ok=1` |
| 5 | second road from a node of road 1 | **no** | `n=5 same=0 moved=5 missing=0 unlisted=0` | `ProposalData error: Nieprawidłowa konfiguracja pasma` | `job=7 ok=1` |

Visibility is the owner's observation on the join window. No `DESYNC`, no `prop factory_fail`, no `map_util.h:22` and no `GetComponentDataIndex` assertion appeared anywhere in this round (both `bridge.log` and `stdout.txt` were searched). The two engine errors above are the only ones. Compared with the previous round (head `0370817`: road, station and second track failed), the road and the second track now work; the station and the second road still fail, now with engine validation errors instead of assertions.

Host-to-join entity id difference: in every pair that the join resolved, the join id is lower than the host id by exactly 5 (`27182 -> 27177`, `27180 -> 27175`, `27179 -> 27174`, `27183 -> 27178`, `27171 -> 27166`, `27169 -> 27164`, `27170 -> 27165`, `27175 -> 27170`). The difference is constant from the first road on. Cause not established **[HYPOTHESIS]**: the host allocates ids during the preview (`builder.proposalCreate` events) that the join never sees, or the free-id queues differ (`det_free_id_sort` was off).

Log artefact: `bridge.log` lines longer than roughly 256 characters are cut and the next line is glued to the cut one without a newline. The excerpts below restore the line break before each `2026-12-09T` timestamp that was glued mid-line; no other change was made. The `refs ids host:` / `refs ids join:` lines are cut by the logger, so only their first part can be compared.

## 2. Per build (verbatim `bridge.log` lines)

Host is `pid=5616`, join is `pid=13268`. On the join, the line labelled `refs ids host:` is the id group decoded from the payload (host numbering); `refs ids join:` is the same group after resolution.

### Build 1: road (visible on the join)

Road 1: `refs describe: n=0` on the host, `refs resolve: no descriptors in the payload` on the join, nothing moved or missing. In the logged part, the host and join id groups are identical: `nodes[-1..-5]`, `edges[-6..-9]`, `ends[-1>-2,-2>-3,-3>-4,-4>-5]`, `nc[-1..-5]`, resource `country_old_small` / `lc4`; reflect, validate and encode timers read 0.00 (`reseed=1`).

```
2026-12-09T14:38:23.615Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first streetBuilder/builder.proposalCreate argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:26.366Z pid=13268 auto tid=13348: MF3BRIDGE build wire replay: bytes=4089 | enc=0 fail=0 dec=1 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:38:26.366Z pid=13268 auto tid=13348: MF3BRIDGE refs ids host: res[1|::/infrastructure/street/country/country_old_small.street_template|::/infrastructure/street/country/country_old.street|0|-1|lc4] ids nodes[-1,-2,-3,-4,-5] edges[-6,-7,-8,-9] ends[-1>-2,-2>-3,-3>-4,-4>-5] nc[-1,-2,-3,-4,-5] eoAdd[] rmN[] 
2026-12-09T14:38:26.366Z pid=13268 auto tid=13348: MF3BRIDGE refs resolve: no descriptors in the payload
2026-12-09T14:38:26.367Z pid=13268 auto tid=13348: MF3BRIDGE prop pre n=5 e=4 c=0 nc=5 ncr=0 eo=0 lc=4/4:rebuilt rt=1 p=16693
2026-12-09T14:38:26.368Z pid=13268 auto tid=13348: MF3BRIDGE replay_gui job=3 tick=1225 ok=1
2026-12-09T14:38:26.596Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first streetBuilder/builder.proposalApply argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:26.596Z pid=5616 auto tid=3736: MF3BRIDGE build wire apply: via=create bytes=4089 nodes=629 defs=78 strings=78 committed=78 reflect_ms=0.00 validate_ms=0.00 encode_ms=0.00 | enc=32 fail=0 dec=0 dfail=0 bytes=119280 max=4801 nodes=17744 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes
2026-12-09T14:38:26.597Z pid=5616 auto tid=3736: MF3BRIDGE refs describe: n=0 node=0 edge=0 eo=0 con=0 undescribed=0 [] undescribed_ids[]
2026-12-09T14:38:26.597Z pid=5616 auto tid=3736: MF3BRIDGE refs ids host: res[1|::/infrastructure/street/country/country_old_small.street_template|::/infrastructure/street/country/country_old.street|0|-1|lc4] ids nodes[-1,-2,-3,-4,-5] edges[-6,-7,-8,-9] ends[-1>-2,-2>-3,-3>-4,-4>-5] nc[-1,-2,-3,-4,-5] eoAdd[] rmN[] rm
```

### Build 2: track (visible on the join)

Track 1: no descriptors, id groups identical in the logged part (`nodes[-1..-5]`, `edges[-6..-9]`).

```
2026-12-09T14:38:30.754Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first trackBuilder/builder.proposalCreate argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:32.570Z pid=13268 auto tid=13348: MF3BRIDGE build wire replay: bytes=2126 | enc=0 fail=0 dec=2 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:38:32.571Z pid=13268 auto tid=13348: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5] edges[-6,-7,-8,-9] ends[-1>-2,-2>-3,-3>-4,-4>-5] nc[] eoAdd[] rmN[] rmE[] rmNC[] frozen[] n2oS[] o2nS[
2026-12-09T14:38:32.571Z pid=13268 auto tid=13348: MF3BRIDGE refs resolve: no descriptors in the payload
2026-12-09T14:38:32.571Z pid=13268 auto tid=13348: MF3BRIDGE prop pre n=5 e=4 c=0 nc=0 ncr=0 eo=0 lc=1/1:rebuilt rt=0 p=16693
2026-12-09T14:38:32.573Z pid=13268 auto tid=13348: MF3BRIDGE replay_gui job=4 tick=1256 ok=1
2026-12-09T14:38:32.805Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first trackBuilder/builder.proposalApply argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:32.805Z pid=5616 auto tid=3736: MF3BRIDGE build wire apply: via=create bytes=2126 nodes=276 defs=9 strings=70 committed=9 reflect_ms=0.00 validate_ms=0.00 encode_ms=0.00 | enc=69 fail=0 dec=0 dfail=0 bytes=194036 max=4801 nodes=29894 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=1
2026-12-09T14:38:32.805Z pid=5616 auto tid=3736: MF3BRIDGE refs describe: n=0 node=0 edge=0 eo=0 con=0 undescribed=0 [] undescribed_ids[]
2026-12-09T14:38:32.805Z pid=5616 auto tid=3736: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5] edges[-6,-7,-8,-9] ends[-1>-2,-2>-3,-3>-4,-4>-5] nc[] eoAdd[] rmN[] rmE[] rmNC[] frozen[] n2oS[] o2nS[] 
```

### Build 3: station (not visible)

Station: one reference described (the track node `27182`, resolved to `27177` on the join), 22 further entries undescribed (`undescribed=22`, `unlisted=22`; probably the new nodes of the proposal **[HYPOTHESIS]**). The join's `prop pre` shows `n=0 e=0 c=1 ... lc=0/0:none rt=-9`. `replay_gui` reports `ok=1`, but the engine rejects the proposal on the simulation thread (`stdout.txt`, 14:38:40Z): `ProposalData error: Budowa niemożliwa`, with 24 added segments (`-26 -1 -2` ... `-49 -24 -25`) and added nodes `-1` ... `-25`.

```
2026-12-09T14:38:39.164Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first constructionBuilder/builder.proposalCreate argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:40.316Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first constructionBuilder/builder.proposalPrepareForApply argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:40.799Z pid=13268 auto tid=13348: MF3BRIDGE build wire replay: bytes=65036 | enc=0 fail=0 dec=3 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:38:40.799Z pid=13268 auto tid=13348: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5,-6,-7,-8,-9,-10,-11,-12,-13,-14,-15,-16,...] edges[-25,-26,-27,-28,-29,-30,-31,-32,-33,-34,-35,-36,-37,
2026-12-09T14:38:40.804Z pid=13268 auto tid=13348: MF3BRIDGE refs resolve: n=1 same=0 moved=1 missing=0 unlisted=22 moved[27182 node@-1411.0,-1289.0,1.0 -> 27177] missing[]
2026-12-09T14:38:40.804Z pid=13268 auto tid=13348: MF3BRIDGE refs ids join: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5,-6,-7,-8,-9,-10,-11,-12,-13,-14,-15,-16,...] edges[-25,-26,-27,-28,-29,-30,-31,-32,-33,-34,-35,-36,-37,
2026-12-09T14:38:40.805Z pid=13268 auto tid=13348: MF3BRIDGE prop pre n=0 e=0 c=1 nc=0 ncr=0 eo=0 lc=0/0:none rt=-9 p=16693
2026-12-09T14:38:40.932Z pid=13268 auto tid=13348: MF3BRIDGE replay_gui job=5 tick=1297 ok=1
2026-12-09T14:38:40.998Z pid=5616 auto tid=3736: MF3BRIDGE guiHandleEvent first constructionBuilder/builder.proposalApply argc=7 types=table,userdata,userdata,string,string,string,table capture=true connected=true
2026-12-09T14:38:40.999Z pid=5616 auto tid=3736: MF3BRIDGE build wire apply: via=prepare bytes=65036 nodes=9837 defs=249 strings=319 committed=249 reflect_ms=0.00 validate_ms=0.00 encode_ms=0.00 | enc=94 fail=0 dec=0 dfail=0 bytes=1006328 max=65215 nodes=152329 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.
2026-12-09T14:38:40.999Z pid=5616 auto tid=3736: MF3BRIDGE refs describe: n=23 node=1 edge=0 eo=0 con=0 undescribed=22 [27182 node@-1411.0,-1289.0,1.0] undescribed_ids[2:node,3:node,4:node,5:node,6:node,7:node,8:node,9:node,10:node,11:node,12:node,13:node,...]
2026-12-09T14:38:40.999Z pid=5616 auto tid=3736: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5,-6,-7,-8,-9,-10,-11,-12,-13,-14,-15,-16,...] edges[-25,-26,-27,-28,-29,-30,-31,-32,-33,-34,-35,-36,-37,-3
```

### Build 4: second track (visible)

Second track: three nodes and two edges described, four of five references moved by the same offset of 5 (`27180 -> 27175`, `27179 -> 27174`, `27183 -> 27178`, `27184 -> 22...`, the last pair is cut by the logger), none missing. Applied without an engine error and visible on the join.

```
2026-12-09T14:38:50.571Z pid=13268 auto tid=13348: MF3BRIDGE build wire replay: bytes=3555 | enc=0 fail=0 dec=4 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:38:50.572Z pid=13268 auto tid=13348: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-8] edges[-4,-5,-6,-9,-10] ends[-1>-2,-2>-3,11845>-1,-1>-8,-8>27180] nc[11845,-1,27180] eoAdd[] rmN[27179] rm
2026-12-09T14:38:50.575Z pid=13268 auto tid=13348: MF3BRIDGE refs resolve: n=5 same=1 moved=4 missing=0 unlisted=0 moved[27180 node@-1570.1,-1266.4,1.4 -> 27175; 27179 node@-1649.7,-1255.1,1.6 -> 27174; 27183 edge@-1729.2,-1243.8,1.9>-1649.7,-1255.1,1.6 -> 27178; 27184 edge@-1649.7,-1255.1,1.6>-1570.1,-1266.4,1.4 -> 2
2026-12-09T14:38:50.575Z pid=13268 auto tid=13348: MF3BRIDGE refs ids join: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-8] edges[-4,-5,-6,-9,-10] ends[-1>-2,-2>-3,11845>-1,-1>-8,-8>27175] nc[11845,-1,27175] eoAdd[] rmN[27174] rm
2026-12-09T14:38:50.576Z pid=13268 auto tid=13348: MF3BRIDGE prop pre n=4 e=5 c=0 nc=3 ncr=0 eo=0 lc=1/1:rebuilt rt=0 p=16693
2026-12-09T14:38:50.578Z pid=13268 auto tid=13348: MF3BRIDGE replay_gui job=6 tick=1346 ok=1
2026-12-09T14:38:50.804Z pid=5616 auto tid=3736: MF3BRIDGE build wire apply: via=create bytes=3555 nodes=484 defs=3 strings=86 committed=3 reflect_ms=0.00 validate_ms=0.00 encode_ms=0.00 | enc=118 fail=0 dec=0 dfail=0 bytes=1089048 max=65215 nodes=163591 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 class
2026-12-09T14:38:50.804Z pid=5616 auto tid=3736: MF3BRIDGE refs describe: n=5 node=3 edge=2 eo=0 con=0 undescribed=0 [11845 node@-1729.2,-1243.8,1.9; 27179 node@-1649.7,-1255.1,1.6; 27180 node@-1570.1,-1266.4,1.4; 27183 edge@-1729.2,-1243.8,1.9>-1649.7,-1255.1,1.6; 27184 edge@-1649.7,-1255.1,1.6>-1570.1,-1266.4,1.4] u
2026-12-09T14:38:50.804Z pid=5616 auto tid=3736: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-8] edges[-4,-5,-6,-9,-10] ends[-1>-2,-2>-3,11845>-1,-1>-8,-8>27180] nc[11845,-1,27180] eoAdd[] rmN[27179] rmE[
```

### Build 5: second road (not visible)

Second road: three nodes and two edges described, all five moved by 5 (`27171 -> 27166`, `27169 -> 27164`, `27170 -> 27165`, `27175 -> 27170`, `27174 -> ...`). `refs describe` reports `con=0` (no lane-connection references). The engine rejects the proposal on the join (`stdout.txt`, 14:39:03Z): `ProposalData error: Nieprawidłowa konfiguracja pasma`. The printed proposal removes segments `27170 27165 27166` and `27169 27164 27165`, adds node configs for `27166` and `27164` and contains the lane connections `-3 1 27173 2` / `27173 1 -3 2` for node `27164`. Segment `27173` is neither among the described references nor remapped: it is the host numbering of an edge of road 1 (the join id would be `27168` with the constant offset) **[HYPOTHESIS]**; if so, the lane-connection segment ids inside `nodeConfigsToAdd` are not covered by `refs.lua` and stay in host numbering.

```
2026-12-09T14:39:03.569Z pid=13268 auto tid=13348: MF3BRIDGE build wire replay: bytes=3911 | enc=0 fail=0 dec=5 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:39:03.569Z pid=13268 auto tid=13348: MF3BRIDGE refs ids host: res[1|::/infrastructure/street/country/country_old_small.street_template|::/infrastructure/street/country/country_old.street|0|-1|lc4] ids nodes[-1,-2] edges[-3,-5,-6] ends[-1>-2,-1>27171,27169>-1] nc[-1,-2,27171,27169] eoAdd[] rmN[27170] rmE[
2026-12-09T14:39:03.572Z pid=13268 auto tid=13348: MF3BRIDGE refs resolve: n=5 same=0 moved=5 missing=0 unlisted=0 moved[27171 node@-1399.1,-1224.7,1.6 -> 27166; 27169 node@-1555.3,-1203.7,1.2 -> 27164; 27170 node@-1477.2,-1214.2,0.5 -> 27165; 27175 edge@-1477.2,-1214.2,0.5>-1399.1,-1224.7,1.6 -> 27170; 27174 edge@-15
2026-12-09T14:39:03.573Z pid=13268 auto tid=13348: MF3BRIDGE refs ids join: res[1|::/infrastructure/street/country/country_old_small.street_template|::/infrastructure/street/country/country_old.street|0|-1|lc4] ids nodes[-1,-2] edges[-3,-5,-6] ends[-1>-2,-1>27166,27164>-1] nc[-1,-2,27166,27164] eoAdd[] rmN[27165] rmE[
2026-12-09T14:39:03.574Z pid=13268 auto tid=13348: MF3BRIDGE prop pre n=2 e=3 c=0 nc=4 ncr=2 eo=0 lc=4/4:rebuilt rt=1 p=16693
2026-12-09T14:39:03.574Z pid=13268 auto tid=13348: MF3BRIDGE replay_gui job=7 tick=1411 ok=1
2026-12-09T14:39:03.800Z pid=5616 auto tid=3736: MF3BRIDGE build wire apply: via=create bytes=3911 nodes=756 defs=0 strings=86 committed=0 reflect_ms=0.00 validate_ms=0.00 encode_ms=0.00 | enc=158 fail=0 dec=0 dfail=0 bytes=1235157 max=65215 nodes=190789 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=0.0 class
2026-12-09T14:39:03.800Z pid=5616 auto tid=3736: MF3BRIDGE refs describe: n=5 node=3 edge=2 eo=0 con=0 undescribed=0 [27169 node@-1555.3,-1203.7,1.2; 27170 node@-1477.2,-1214.2,0.5; 27171 node@-1399.1,-1224.7,1.6; 27174 edge@-1555.3,-1203.7,1.2>-1477.2,-1214.2,0.5; 27175 edge@-1477.2,-1214.2,0.5>-1399.1,-1224.7,1.6] u
2026-12-09T14:39:03.800Z pid=5616 auto tid=3736: MF3BRIDGE refs ids host: res[1|::/infrastructure/street/country/country_old_small.street_template|::/infrastructure/street/country/country_old.street|0|-1|lc4] ids nodes[-1,-2] edges[-3,-5,-6] ends[-1>-2,-1>27171,27169>-1] nc[-1,-2,27171,27169] eoAdd[] rmN[27170] rmE[27
```

## 3. Timing with `reseed=0` (one track, `config.txt` with `reseed=0`, `makeseed` hook still logged)

Both instances were restarted with `reseed=0` (confirmed by the `config:` line, `reseed=0`) and one track was built on the host. With `reseed=1` all timers read 0.00; with `reseed=0` they are measurable (the timer resolution appears to be 1 ms):

| Item | Value |
| :--- | :--- |
| Payload | `bytes=3315 nodes=336 defs=70 strings=70 committed=70` |
| Host, this build | `reflect_ms=1.00 validate_ms=0.00 encode_ms=1.00` |
| Host, cumulative since start | `enc=22 fail=0 bytes=51517 max=3315 nodes=4452 reflect_ms=19.0 validate_ms=1.0 encode_ms=18.0` |
| Join, decode | `dec=1 dfail=0 decode_ms=1.0` |
| Join | `refs resolve: no descriptors in the payload`, `prop pre n=6 e=5 c=0 nc=0 ncr=0 eo=0 lc=1/1:rebuilt rt=0`, `replay_gui job=3 ok=1`, no engine error |

Visibility of this track on the join was not recorded. The cumulative figures include the reflection of each new class (22 encodes in total), so the per-build value is the figure to use for the cost of a build.

Verbatim lines:

```
2026-12-09T14:44:20.653Z pid=4616 auto tid=7776: MF3BRIDGE build wire replay: bytes=3315 | enc=0 fail=0 dec=1 dfail=0 bytes=0 max=0 nodes=0 reflect_ms=0.0 validate_ms=0.0 encode_ms=0.0 decode_ms=1.0 classes=0 hits=0 probes=0 badreads=0 opaque=0 dict=0 committed=0
2026-12-09T14:44:20.653Z pid=4616 auto tid=7776: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5,-6] edges[-7,-8,-9,-10,-11] ends[-1>-2,-2>-3,-3>-4,-4>-5,-5>-6] nc[] eoAdd[] rmN[] rmE[] rmNC[] frozen[] 
2026-12-09T14:44:20.653Z pid=4616 auto tid=7776: MF3BRIDGE refs resolve: no descriptors in the payload
2026-12-09T14:44:20.654Z pid=4616 auto tid=7776: MF3BRIDGE prop pre n=6 e=5 c=0 nc=0 ncr=0 eo=0 lc=1/1:rebuilt rt=0 p=16693
2026-12-09T14:44:20.656Z pid=4616 auto tid=7776: MF3BRIDGE replay_gui job=3 tick=653 ok=1
2026-12-09T14:44:20.938Z pid=4840 auto tid=14200: MF3BRIDGE build wire apply: via=create bytes=3315 nodes=336 defs=70 strings=70 committed=70 reflect_ms=1.00 validate_ms=0.00 encode_ms=1.00 | enc=22 fail=0 dec=0 dfail=0 bytes=51517 max=3315 nodes=4452 reflect_ms=19.0 validate_ms=1.0 encode_ms=18.0 decode_ms=0.0 classe
2026-12-09T14:44:20.938Z pid=4840 auto tid=14200: MF3BRIDGE refs describe: n=0 node=0 edge=0 eo=0 con=0 undescribed=0 [] undescribed_ids[]
2026-12-09T14:44:20.938Z pid=4840 auto tid=14200: MF3BRIDGE refs ids host: res[0|::/infrastructure/track/simple/simple.street_template|::/infrastructure/track/simple/simple.street|0|-1|lc1] ids nodes[-1,-2,-3,-4,-5,-6] edges[-7,-8,-9,-10,-11] ends[-1>-2,-2>-3,-3>-4,-4>-5,-5>-6] nc[] eoAdd[] rmN[] rmE[] rmNC[] frozen[]
```

## 4. Open points

- Station: the join resolves the track node but the proposal is rejected as impossible. The engine's reason is not logged. Whether the 22 undescribed entries collide with existing entities on the join, or whether the constant id offset causes a different geometry check to fail, is not established.
- Second road: the lane connections in the node configs keep host segment ids (`27173`). A candidate fix is to describe and remap segment ids inside `nodeConfigsToAdd` lane connections (`con` descriptors) **[HYPOTHESIS]**.
- Constant id offset of 5 between host and join from the first road on: find which entity ids the host allocates that the join does not (preview entities, free-id queue order). Logging the id of the first created node on each side after build 1 would show it directly.
- The logger cuts long lines; raising the limit for `refs ids host:` / `refs ids join:` would allow a complete comparison of the id groups.
- Visibility of the `reseed=0` track on the join was not recorded.
