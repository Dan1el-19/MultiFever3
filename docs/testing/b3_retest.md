# B3 re-test: build capture (type 52)

Purpose: verify road/track/station build capture and codec v3 alignment after fixing both the `ce798cd` (`T3_B3`) missing event subscription and the `ea2f291` (`B3_pr66`) failure where `gsGuiUpdate` tried to subscribe `guiState` (`GameScriptTableHelper`) instead of simulation `state` (`GameScriptStateNotificationHelper`), and confirm a manually built road (plus track and station) reaches the other instance. Changes under test: D-95, D-101.

Setup: as for B3 in `docs/testing/README.md` (two instances, `sync_intercept=1`, `lua_bridge=1`, mods `mf3_bridge` with `mf3_codec` v3, `mf3_resync`; rebuilt `version.dll` / `mf3_bridge.dll` with `kApiCmdCodecVersion = 3`; save copy, exit without saving). Keep `stage_match=thread` for the first run.

Steps (one run, about 5 minutes):
1. Host and join, wait for `sync: session running`.
2. On the host, open the road tool, move the cursor over the map for about 5 seconds, place one road segment.
3. Repeat on the join.
4. Exit both without saving.

Read `bridge.log` of each instance (lines are per process; `stdout.txt` is shared and can lose lines):

| Line | Meaning |
| :--- | :--- |
| `MF3BRIDGE cb <update\|handleEvent\|guiUpdate\|guiHandleEvent> args argc=N ...` | One-shot argument type/key/metatable diagnostic printed the first time each callback runs. |
| `MF3BRIDGE <update\|handleEvent> subscribed mode=events\|all had=... now=...` | Simulation callback subscribed `state` (`GameScriptStateNotificationHelper`) to `builder.*` events (`events`) or fell back to `subscribeToAllEvents` (`all`). Absent: neither `update` nor `handleEvent` ran with writable `state`. |
| `MF3BRIDGE guiHandleEvent first <id>/<name> argc=N types=... capture=<bool> connected=<bool>` | The `guiHandleEvent` entry point is called. Absent while the tool is used: the game did not call `guiHandleEvent` of this mod even after sim-side `state` subscription. `capture=false`: `mf3_build_capture` failed to load. |
| `build capture: first event id=... param=...` | The event reached the capture; `param` shows the shape of the argument. |
| `build capture: result ... -> staged p=... street=... seg1=... seg1val{...}` | A preview was encoded and staged. The member lists and `seg1val{type,ct,ti,rt,tmpl,style,lock,po,p0,p1}` show exact extracted values from native `SegmentAndEntity` / `BaseEdge` / `BaseEdgeStreet` / `PlayerOwned`. |
| `build capture: result ... -> empty_proposal p=...` | The proposal was judged empty: compare `street=` member names with the code (`has_proposal_content`). |
| `build capture: result ... -> <error text> p=...` | The codec rejected the shape; the text names the field. |
| `lua bridge status: staged=N ... miss=M` and `lua bridge stage: ... last_staged tid=X` after the click | `staged>0` means the capture works; `miss=0` and a road on the other instance means the chain works. |

Outcomes:
- Road appears on the other instance, no `encode_failed type=52`: capture fixed. Then run `stage_match=latest` only if `miss>0` or `cross_thread>0`.
- `staged>0` but `encode_failed type=52` or `miss>0`: thread mismatch (D-82) or `CODEC_VERSION` mismatch if DLLs were not rebuilt; check `cmd.ping` version and rerun with `stage_match=latest`.
- No `update subscribed` / `handleEvent subscribed` or no `guiHandleEvent first` line: check `subscribe` and `MF3BRIDGE cb ... args` logs; the rest of the chain is untested.
- `empty_proposal` or an encode error: capture the `result` lines (they contain the shape and `seg1val{...}`) to adjust the codec field mapping.

Report with the `subscribed`, `first`, and `result` lines of both instances, `lua bridge status` / `lua bridge stage` after the click, and whether the road appeared on the other instance.
