# Starting a session from a save stored while paused (D-165)

Switch: `unpause_to_start=1` in `config.txt` (default off; needs `lua_bridge=1`). Set it on every instance that
should start from a paused save, for example `.\tools\mf3_dev.ps1 config -Set unpause_to_start=1`.

## Problem

A save stored while the game was paused loads paused. The start gate of `SyncRuntime` needs the game's update
counter, which is learned while the simulation runs, and a script update that keeps coming. Without a running
simulation the log says `sync: waiting for the world reason=no_counter` (or `no_update_streak`) and the lobby session
is not taken over until a player sets 1x. [GRA] 2026-12-13, `V_large_lobby`.

## Behaviour with the switch

After the runtime has waited for 4 s with a live GUI state, it queues one `GameSetSpeed(1)` and logs
`sync: unpause_to_start asks for 1x to start the session attempt=1`. At most two more attempts follow, 10 s apart.
Once the gate opens, `sync: world found, starting ...` follows and the session start sets pause and speed for all
peers as usual. With the switch off nothing changes.

## In-game check (one local session, on a save copy)

1. Prepare a save written while paused (pause, save, exit without saving the copy).
2. Host and join through the lobby (`.\tools\mf3_auto.ps1 run V_large_lobby ...` on a copy that was stored paused, or
   `M_lobby` with such a save), `unpause_to_start=1` on both instances, no manual unpause.
3. Read `bridge.log` of both instances. Expected: `waiting for the world reason=no_counter`, then one
   `unpause_to_start asks for 1x` line (attempt 1), then `world found, starting` and `lobby session taken over`.
4. Check that the main menu and a world that is still loading produce no `unpause_to_start` line (loading a large
   save takes about 55 s; the GUI state does not poll before the world runs).
5. Note any `DESYNC` after the take-over: the two games ran unsynchronised at 1x for the time between the command and
   the session start.

If attempts 2 and 3 are needed, or the line appears and the gate stays shut, record the `waiting for the world` lines
(`counter=`, `update_calls=`, `gui_hb=`) and report them.

## Result

2026-12-14, head `e8d178f`, two instances on one PC, `M_lobby` with a save copy written while paused (18 MB):

- `unpause_to_start=0`: both instances stay at `reason=no_counter` for the 60 s wait; no take-over.
- `unpause_to_start=1`: PASS. Each instance asks once (`attempt=1`), the join takes the session over 1.2 s and the host 1.4 s after its request, no `DESYNC` in 90 s (`world_sums=1`). No request line in the main menu or while the world loads.

Not covered: a large save (loading about 55 s) with the switch.
