# Prompt for the external agent: bridge side of the main-menu Multiplayer tile

Context to read first: `PROGRESS.md` (task 11), `docs/research/menu_tile.md` (§3.2, §4, §7, §8), `docs/re_notes/menu_lua_load_40444.md`, `docs/research/menu_lobby_lua.md` (the Lua layer that already exists on `main`: `mod/mf3_menu/`), `AGENTS.md` (clean-room, resolver rules, fail-closed). Base branch: the PR 37 integration branch (the bridge code lives there); the Lua layer is on `main`.

## Task A: `lua_load` hook and the prefix (menu_tile.md §3.2 candidate A, slicing item 2)

1. Resolver target for `lua_load` through the string chain of `re_notes/menu_lua_load_40444.md` §6 (`count == 1` at every step, plus the four-callers check; no byte signatures, no RVAs in code), fail closed. Unit tests on a synthetic image (`tests/bridge/pe_builder.hpp`).
2. Detour behind `menu_tile=1` in `config.txt` (default off). Fast path: suffix comparison of the chunk name with `gui/menu/main_menu.tl`, no allocation or lock for other chunks. Skip buffers that start with `0x1B` (cached bytecode). The hook must be armed before the first load of that path (the proxy already loads the bridge before the entry point).
3. The prefix is ONE line (keep the game's line numbers). It requires `mf3_menu_1::/mf3_menu.lua` under `pcall`, restores `_ug_filePathRequireStack` and `_currentModIdTr` if the require fails (menu_tile.md §2.1), and then calls `install(env)` under `pcall` with:
   `load = function(name) return require("mf3_menu_1::/" .. name .. ".lua") end`, `app`, `api`, `detail = api.gui.react.detail`, `react = _react`, `transport = function(body) ... end` (the IPC of task B), `clock = os.clock`, `log = print`. Which of these are visible as globals or upvalues at the top of `main_menu.tl` is probe M4: log what is available and adapt the statement; no new globals (the menu forbids them).
4. Probes M3, M4 (log-only build first), then M9, M10 as far as they concern the hook. Result note in `docs/testing/`.

## Task B: `lobby.*` IPC routes and `LobbyController`

1. Route `lobby.*` over the existing `os.getenv` IPC. The body grammar and limits are in `docs/research/menu_lobby_lua.md` §4; the reference vectors are in `tests/lua/test_menu.lua` (ipc tests). Write the C++ decoder/encoder with its own tests that reuse those vectors (round trip with the empty key and dotted keys, truncation, mutation, limits).
2. Routes and snapshot schema: header of `mod/mf3_menu/content/mf3_menu_bridge.lua` and `docs/research/menu_lobby_lua.md` §3. Every route answers immediately with a snapshot (or `err:<code>`); no blocking on network or hashing.
3. `LobbyController` owns the session state across menu rebuilds, computes `lobby.hashes` on a worker thread (answer `pending=true` until done) over the manifest hash scope of task 9 (`docs/research/mod_sync.md` §3, §8), adds `content_hash` and `mp_self.content_hash` to the host manifest, and talks to the `net/` lobby API (task C; develop against the in-memory transport until it lands).
4. Hand over to the in-world side: after `session_start` the existing world gate (D-85) starts lockstep; `config.txt` `sync=` stays as the automation path.

## Task C: `net/` lobby phase

Separate prompt, from `docs/research/menu_tile.md` §5 (R1-R9) with the template `docs/reviews/pr16_fix_prompt.md`. Not started.

## Constraints

Fail closed on any unresolved target; every experiment behind a default-off flag; English for all repository text; update `PROGRESS.md`, `ENTRY.md` and `docs/DECISIONS.md` with the change; PR with scope, verification and open points; no merge to `main` without the owner's instruction.
