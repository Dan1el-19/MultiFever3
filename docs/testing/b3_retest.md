# B3 re-test: build capture (type 52)

Purpose: find out where a road built by hand is lost between the build tool and `cmd.stage` (in-game test 2026-12-05 evening: `encode_failed type=52`, `staged=0`), and confirm the road reaches the other instance. Changes under test: D-95.

Setup: as for B3 in `docs/testing/README.md` (two instances, `sync_intercept=1`, `lua_bridge=1`, mods `mf3_bridge` with `mf3_codec`, `mf3_resync`; save copy, exit without saving). Keep `stage_match=thread` for the first run.

Steps (one run, about 5 minutes):
1. Host and join, wait for `sync: session running`.
2. On the host, open the road tool, move the cursor over the map for about 5 seconds, place one road segment.
3. Repeat on the join.
4. Exit both without saving.

Read `bridge.log` of each instance (lines are per process; `stdout.txt` is shared and can lose lines):

| Line | Meaning |
| :--- | :--- |
| `MF3BRIDGE gsGuiHandleEvent first <id>/<name> argc=N types=... capture=<bool> connected=<bool>` | The entry point is called. Absent while the tool is used: the game does not call `guiHandleEventScript` of this mod (check the layout and location of `mf3_bridge.gs.lua` against `docs/testing/mods/mf3_spike`). `capture=false`: `mf3_build_capture` failed to load. |
| `build capture: first event id=... param=...` | The event reached the capture; `param` shows the shape of the argument. |
| `build capture: result ... -> staged p=... street=... seg1=...` | A preview was encoded and staged. The member lists show whether a native segment keeps `streetEdge`, `trackEdge`, `playerOwned` outside `comp`. |
| `build capture: result ... -> empty_proposal p=...` | The proposal was judged empty: compare `street=` member names with the code (`has_proposal_content`). |
| `build capture: result ... -> <error text> p=...` | The codec rejected the shape; the text names the field. |
| `lua bridge status: staged=N ... miss=M` and `lua bridge stage: ... last_staged tid=X` after the click | `staged>0` means the capture works; `miss=0` and a road on the other instance means the chain works. |

Outcomes:
- Road appears on the other instance, no `encode_failed type=52`: capture fixed. Then run `stage_match=latest` only if `miss>0` or `cross_thread>0`.
- `staged>0` but `encode_failed type=52` or `miss>0`: thread mismatch (D-82); rerun with `stage_match=latest`.
- No `gsGuiHandleEvent first` line: entry point not called; the rest of the chain is untested.
- `empty_proposal` or an encode error: send the `result` lines (they contain the shape) back; the codec or `has_proposal_content` needs the real member names.

Report with the `result` and `first` lines of both instances, `lua bridge status` / `lua bridge stage` after the click, and whether the road appeared on the other instance.
