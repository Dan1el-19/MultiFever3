# Prompt: re-run of probe M9 after the Loader-stub exclusion (menu `lua_load` hook)

Audience: local agent with Windows, the game (GOG build 40444) and a build of this branch. Language of repository text: English.

## Context

Probe M9 (2026-12-09, commit `e932253`) failed: the prefix and `mf3_menu.install` ran twice per menu creation, because the game's loader also loads a 79-byte outer chunk (`local temp = require "::/gui/menu/main_menu.tl" function data() return temp end`) under the same chunk name. Details: `docs/testing/menu_tile_probes.md` §3.1, §3.3, §3.4. The hook now passes a first block that starts with `local temp = require "` through unchanged (`action=skipped_stub`).

## Task

1. Build the branch (CI Windows artifact or local MSVC). Run `ctest -R menu_tile` and report the result (the new stub cases must pass).
2. Install through `tools/mf3_dev.ps1` with `menu_tile=1` and `probe_menu=1` (probe window 60 s only logs `gui/menu/*` chunks; it does not call `install` twice) in a first run, then with `menu_tile=1` alone in a second run. Install `mod/mf3_menu` (not enabled in any save). Use a save copy and exit without saving.
3. Run A (`menu_tile=1`, `probe_menu=1`): main menu, wait 20 s, close the window. Expected in `bridge.log`: hit `#1` with `action=skipped_stub sz=79`, hit `#2` with `action=injected_m4 sz=29061`, exactly one `M4 env:` block.
4. Run B (`menu_tile=1`): main menu, load a save copy, return to the main menu without saving, wait 30 s, close the window. Expected: exactly one `menu_tile install ...` line before the world and **none or a second one after the return**; report which. Record every `menu_tile lua_load: hit=#N` line with `first`, `sz`, `mode`, `action`.
5. Run C (bytecode-cache path, optional): change the UI language in Settings and revert (or restart the menu by any other in-game means), without `probe_menu`. Report new `hit` lines and whether any has `first=0x1b` (`skipped_bytecode`). Note: if the game builds the menu again under a chunk name other than `gui/menu/main_menu.tl`, the hook cannot see it; log `probe_menu=1` for that run and list every `gui/menu/*` chunk.
6. Record the results in `docs/testing/menu_tile_probes.md` §3 (new subsection, English, `[GRA]` tags) and in `PROGRESS.md` task 11, push to the branch, and post a PR comment with the summary table.

## Acceptance

- Exactly one prefix execution (one `install` line) per menu creation.
- No `ERROR` line or global-assignment error in `stdout.txt`.
- Run ends with `Normal shutdown`; `tools/mf3_dev.ps1 restore` was run.
