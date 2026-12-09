# Prompt for the external agent (Antigravity): bridge wiring of mod synchronization

Context to read first: `PROGRESS.md` (tasks 9 and 11), `docs/MOD_SYNC.md` (§6 and §8: what exists and what is open), `docs/research/mod_sync.md` (§7.3 open points, §8), `docs/testing/mod_sync_probe.md`, `docs/research/menu_lobby_lua.md` (§3 routes, §4 channel grammar), `docs/testing/prompts/menu_tile_bridge.md` (task B), `AGENTS.md`. Base branch: the PR 37 integration branch (the in-game bridge lives there); the portable pieces below are on `main`. Do not change `core/modset/mod_sync*` (report a needed model change in the PR) and do not touch `net/` here: its prompt is `mod_sync_net.md`.

## What already exists (portable, tested on Linux, never run in the game)

- `mf3::bridge::HashingPackageIndex` and `IndexWorker` (`game_bridge/.../package_index.*`): the `IPackageIndex`; `refresh()` after a download.
- `handle_lobby_hashes`, `to_host_request`, `to_menu_manifest`, `to_sync_status`, `to_hex`/`from_hex` (`menu_mod_sync.*`): typed structs that mirror the decoded Lua tables of `lobby.hashes`, `lobby.host` (manifest), the snapshot manifest and `lobby.mod_status`.
- The Lua side (`mod/mf3_menu`): built-in hash comparison, `lp.mp_hash(ids)`, `bridge:hashes(mods, mp_mods)`.

## Task

1. **IPC codec in C++** (`menu_tile_bridge.md` task B.1): decoder and encoder of the grammar in `docs/research/menu_lobby_lua.md` §4, tested with the vectors of `tests/lua/test_menu.lua` (round trip with the empty key and dotted keys, truncation, mutation, limits). Map decoded tables onto the structs above and back; the field names are the Lua ones (`mods`, `mp_mods`, `pending`, `hashes` keyed by id, `mp_self`, `unavailable`; `manifest.mods[i].{mod_id, kind, source, name, modhub_mod_id, order, revision, size, file_count, content_hash}`; `mod_params[mod_id][key]`).
2. **Routes** `lobby.hashes`, `lobby.host` (the manifest part: `to_host_request`, then `build_host_manifest` on every call until `pending` is false; `blockers` become the error codes of the snapshot), `lobby.mod_status` (`to_sync_status`; forward to `net/` when its API lands, until then keep the last status per player in the snapshot). Every route answers immediately.
3. **Windows glue**: a streaming `IFileHasher` over `BcryptSha256` (`bcrypt_sha256.cpp` streams in chunks; `WholeFileHasher` loads whole files and is for tests), the Mod Hub directory from the Windows public folder (`<Public>\mod.io\10640\mods`, [STAT] `mod_sync.md` §8; fall back to "not found" with a log line, never a hard-coded drive), `IndexWorker` started with the bridge and stopped on unload, `refresh()` when the menu reports a finished download or after `app.refreshMods`. Measure and log the time to hash 40-70 packages (acceptance task 10 needs the figure).
4. **Active list (N1)** as far as the host needs it: the menu already reads the save's mods with `app.getSavegameInfo` (probe M7). If the bridge must read it itself for `mod_set_sha256` (D-83), reuse `docs/MOD_SET.md` §4; record what the game gives (`GameModDesc`, `modParams`, load order) in a note under `docs/testing/`.
5. **In-game probes** that decide the open points (plan in `mod_sync_probe.md`): the Mod Hub path and layout, whether the two excluded cache files change after a load, which copy the game uses when an id is installed twice (`ModRep:getModSource` against the roots), time to hash. Results go to a note in `docs/testing/` and into `docs/MOD_SYNC.md` §8 limits.

## Constraints

Fail closed on any unresolved target; every experiment behind a default-off flag in `config.txt`; English for all repository text; update `PROGRESS.md`, `ENTRY.md`, `docs/MOD_SYNC.md` and `docs/DECISIONS.md` with the change; PR with scope, verification and open points; no merge to `main` without the owner's instruction. Re-run only the tests that fail while fixing.
