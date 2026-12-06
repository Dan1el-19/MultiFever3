# B3 re-test: build capture (type 52)

Purpose: verify road build capture and codec v3 alignment after fixing the `ce798cd` (`T3_B3`) failure (`encode_failed type=52 error=bad value`, `staged=0`, `miss=1`, zero `gsGuiHandleEvent` invocations because `gsGuiUpdate` did not subscribe `guiState` to GUI events), and confirm a manually built road reaches the other instance. Changes under test: D-95, D-101.

Setup: as for B3 in `docs/testing/README.md` (two instances, `sync_intercept=1`, `lua_bridge=1`, mods `mf3_bridge` with `mf3_codec` v3, `mf3_resync`; rebuilt `version.dll` / `mf3_bridge.dll` with `kApiCmdCodecVersion = 3`; save copy, exit without saving). Keep `stage_match=thread` for the first run.

Steps (one run, about 5 minutes):
1. Host and join, wait for `sync: session running`.
2. On the host, open the road tool, move the cursor over the map for about 5 seconds, place one road segment.
3. Repeat on the join.
4. Exit both without saving.

Read `bridge.log` of each instance (lines are per process; `stdout.txt` is shared and can lose lines):

| Line | Meaning |
| :--- | :--- |
| `MF3BRIDGE gsGuiUpdate subscribed mode=events\|all` | `gsGuiUpdate` subscribed `guiState` to builder events (`events`) or fell back to `subscribeToAllEvents` (`all`). Absent: `gsGuiUpdate` never ran with `guiState`. |
| `MF3BRIDGE gsGuiHandleEvent first <id>/<name> argc=N types=... capture=<bool> connected=<bool>` | The entry point is called. Absent while the tool is used: the game did not call `gsGuiHandleEvent` of this mod even after subscription. `capture=false`: `mf3_build_capture` failed to load. |
| `build capture: first event id=... param=...` | The event reached the capture; `param` shows the shape of the argument. |
| `build capture: result ... -> staged p=... street=... seg1=... seg1val{...}` | A preview was encoded and staged. The member lists and `seg1val{type,ct,ti,rt,tmpl,style,lock,po,p0,p1}` show exact extracted values from native `SegmentAndEntity` / `BaseEdge` / `BaseEdgeStreet` / `PlayerOwned`. |
| `build capture: result ... -> empty_proposal p=...` | The proposal was judged empty: compare `street=` member names with the code (`has_proposal_content`). |
| `build capture: result ... -> <error text> p=...` | The codec rejected the shape; the text names the field. |
| `lua bridge status: staged=N ... miss=M` and `lua bridge stage: ... last_staged tid=X` after the click | `staged>0` means the capture works; `miss=0` and a road on the other instance means the chain works. |

Outcomes:
- Road appears on the other instance, no `encode_failed type=52`: capture fixed. Then run `stage_match=latest` only if `miss>0` or `cross_thread>0`.
- `staged>0` but `encode_failed type=52` or `miss>0`: thread mismatch (D-82) or `CODEC_VERSION` mismatch if DLLs were not rebuilt; check `cmd.ping` version and rerun with `stage_match=latest`.
- No `gsGuiUpdate subscribed` or no `gsGuiHandleEvent first` line: check `subscribe` log and event subscription; the rest of the chain is untested.
- `empty_proposal` or an encode error: capture the `result` lines (they contain the shape and `seg1val{...}`) to adjust the codec field mapping.

Report with the `subscribed`, `first`, and `result` lines of both instances, `lua bridge status` / `lua bridge stage` after the click, and whether the road appeared on the other instance.
