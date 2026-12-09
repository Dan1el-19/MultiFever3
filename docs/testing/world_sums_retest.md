# World sums re-test (D-112, D-118)

Purpose: confirm that the lanes `finance`, `road_edges` and `road_nodes` read real data on build 40444, and that they raise a `DESYNC` when the two worlds really differ. The first in-game run (PR 37 head `c444ae3`, 2026-12-09) read nothing: `accounts=0 edges=0 nodes=0`, notes `money:no_ACCOUNT,edges:no_BASE_EDGE,nodes:no_BASE_NODE`. Change under test: D-118 (street graph from the street system, account from the player entity, inventory of the names the game offers). Second run (`1840f2a`, 2026-12-09) found that the engine functions are callable tables (`type()` reports `table`), which the first D-118 code rejected; fixed in the next head (see D-118).

Setup: as for the B3 and resync tests (two instances, save copy, exit without saving). Both instances: `lua_bridge=1`, `sync=host|join`, `sync_intercept=1`, `resync_provider=1`, `world_sums=1`. The save needs the mods it requires (`mf3_ui_1` included). `world_sums` must be on for both peers.

## Part 1: read the data (about 5 minutes, no building needed)

1. Host and join, wait for `sync: session running`.
2. Pause both (speed 0) and wait about 5 seconds without touching anything.
3. Unpause for a minute, pause again, wait 5 seconds, exit.

Read `bridge.log` of each instance:

| Line | Expected |
| :--- | :--- |
| `MF3BRIDGE world_sums_inventory ...` (about 10 to 20 lines, once per process) | Always present at the first quiet pause: the key lists of `ComponentType`, `api.engine`, `api.engine.util`, `api.engine.system`, `streetSystem`, which of `ACCOUNT`/`BASE_EDGE`/`BASE_NODE` exist, the types of the functions used, and probes (`probe street_graph nodes=N edges=M`, `probe enumeration ACCOUNT|BASE_EDGE|BASE_NODE ok=... why=...`). |
| `sync: world sums tick=T accounts=1 edges=E nodes=M` | `E` and `M` greater than 0 and identical on both instances; `accounts=1` (the player's company). Counts of 0 mean the street graph or the component read failed: see the notes and the inventory. |
| `MF3BRIDGE world_sums epoch=... notes=...` | Absent when everything was read. Otherwise `notes` name the failed lane (`edges:no_streetSystem`, `edges:error:...`, `money:player_account_nil`, `unreadable_fields:...`). |
| `sync: world sums tick=T unsampled (...)` while running | Expected. No `DESYNC` may appear anywhere in Part 1. |

If a lane is still blind, the inventory lines are the result of the run: send them back together with the first `world sums` line of both instances. They list the names the game offers, so the next change can use the right ones without another guess.

## Part 2: negative control (a deliberate difference, expected `DESYNC`)

The earlier plan (`force_desync`) changes only `sim_tick`, so it does not test these lanes. Make the two worlds differ on purpose while the session is paused:

1. Set `sync_intercept=0` in `config.txt` of **both** instances. The intercept hook is part of the hook set hashed in the handshake: a different value on the two sides is rejected (`client rejected, reason=3 (hook set differs)`, in-game run of 2026-12-09, `1840f2a`). With the intercept off on both, a command executed on one instance is neither held nor sent.
2. Host and join, pause both, wait for one `world sums tick=... accounts=1 edges=E nodes=M` line on both with equal non-zero counts.
3. While the session is paused, build one short road segment on **one** instance only (a purchase or a building placed there alone is a valid variant for the `finance` lane). The automation step that replays a build (`replay_WorldBuildProposal`) failed in that run (`proposal.lua:834`), so build by hand.
4. Wait for the next quiet pause (about 5 seconds without any command).

Expected: both instances log `DESYNC` naming the lowest differing lane: `lane road_edges` (or `finance` when only a payment was made), and the flight record shows `sum 8(road_edges)=...` different on the two sides. The `world sums` counts of the instance that built are larger (`edges`, `nodes`). If no `DESYNC` appears and the counts are equal, the lanes still cannot see the change: report the counts and the inventory.

Cleanup: exit both without saving; restore `sync_intercept=1`.

## Report

Both `bridge.log` files: the `world_sums_inventory` lines, the `world sums` lines before and after the deliberate difference, any `DESYNC`, and `notes=` lines. Also whether the pause looked longer than before (one read walks the whole street graph on the GUI thread): the read time is not logged yet, so note any visible stall at the quiet pause.
