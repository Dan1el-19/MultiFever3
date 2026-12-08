# Prompt for the external agent: UI framework probe (M5 extension)

Heavy local work: needs the game (GOG build 40444), a Windows build of the bridge, screenshots. Suited to the external agent (Antigravity). Read first: `PROGRESS.md` (task 11), `docs/research/ui_framework_probe.md` (design, settings, stage table), `docs/research/menu_tile.md` §7 (M3, M4, M5), `docs/testing/prompts/menu_tile_bridge.md` (task A: the `lua_load` prefix), `AGENTS.md`. Base branch: the branch of this probe (it contains `mod/mf3_ui_probe/` and `tools/ui_inventory_static.py`); the menu part additionally needs the bridge hook of task A.

Rules: use a copy of a save, leave the game without saving, do not touch other game installations, do not modify game files (the probe only reads), do not subscribe to Mod Hub items. Keep one launch per risky stage (below). Repository text in English.

## Part 1: static inventory (no game run, do this first)

1. `python tools/ui_inventory_static.py --game "C:\GOG Games\Transport Fever 3" --out <folder outside the game and outside the repo>`. Check `SUMMARY.md`: a report listed as empty means a pattern did not match the real files; fix the pattern in the tool (with a test in `tests/tools/test_ui_inventory_static.py`) and run again.
2. Copy the generated `mf3_ui_probe_modules.lua` into `mod/mf3_ui_probe/content/` (do not commit it; it lists paths from the game).
3. From `records.txt`, `enums.txt`, `events.txt`, `capabilities.txt`, `css.txt`, `asset_refs.txt`, `assets.txt`, `recipes.txt`, `extension_points.txt` write `docs/re_notes/ui_framework_40444.md` (identifiers, signatures and short phrases only, no copied source; tags [STAT]). Answer:
   - the full field list of every `builtin` component (TextView, Component, BoxLayout, FloatingLayout, FloatingLayoutChild, Button, ImageView, TextInputField, CheckBox, ScrollArea, ProgressBar, Window and any other), with event fields;
   - the fields of `api.gui.StyleSheet`, `api.gui.NinePatch` and the value types (Vec2f, Vec4f, ...);
   - which widgets, drawing primitives, animation helpers and input events exist that MPFever does not use (use `capabilities.txt`; a slider, combo box, tab widget, list view, canvas, line, polygon, tooltip, drag and drop, wheel or hover handler would change the design);
   - font handling: class names, whether a font file or family can be chosen, which font files exist (`assets.txt`);
   - how the game references images and nine-patches (path forms in `asset_refs.txt`), and whether a mod can add its own;
   - the `react-plugin` extension points and which of them exist in the menu (menu_tile.md M1 found none under `gui/menu`);
   - how `meta.class` styling is resolved (css modules, class combination with a comma).
4. Use the answers to fill the real parameters of the `guess` stages (`S4` NinePatch, `I2` path forms, `E2` handler names) in `mod/mf3_ui_probe/content/mf3_ui_probe_stages.lua`; stage code stays pure Lua without globals (`lua5.2 tests/lua/run.lua`). If the static report shows a component that the stages do not draw, add a stage for it (`low` when its fields are declared, `guess` otherwise).

## Part 2: in-game state (needs only the mod)

1. Install the mod folder `mod/mf3_ui_probe` as `%APPDATA%\Transport Fever 3\mods\mf3_ui_probe_1\` (the folder name equals the `modId`, as for `require("<modId>::/...")`), enable it in the game's mod list for the save copy. Settings are environment variables of the game process (`docs/research/ui_framework_probe.md` §3.1); for example in the shell that starts the game.
2. Inventory: start with `MF3_UI_PROBE_MODE=inventory`, load the save copy, wait 30 s, exit without saving. Result: `mf3_ui_probe_game.log` (`%APPDATA%\Transport Fever 3\mf3\` or the folder in the first `run|start` line). If the log is missing, the plugin did not run: check `stdout.txt` for `MF3UIP script:` lines, then rely on the `react-replacement-config` entry (`mf3_ui_probe_wrap.res.lua`), which runs the same inventory; record which entry worked (this also answers whether the `ModEntryPointExtension` plugin of `mod/mf3_ui_1` loads).
3. Gallery tour: `MF3_UI_PROBE_MODE=gallery MF3_UI_PROBE_AUTO=6`. The window opens by itself; take one screenshot per stage (name `game_<stage>.png`) when the log shows `enter <id>` + `drawn <id>`; stop after `tour done`. Then interact by hand with the stages that need it: C1 (clicks, hover tooltip), C2 (typing incl. Polish letters, paste), C3, C4 (wheel), A1 and A2 (also with the game paused and at 4x speed), E1.
4. Guess stages, one launch each: `MF3_UI_PROBE_MODE=gallery MF3_UI_PROBE_RISKY=1 MF3_UI_PROBE_STAGES=<id> MF3_UI_PROBE_START=<id>` for `S3`, `S4`, `I2`, `E2`. After each launch note: `built`/`drawn` present, warnings in the log, crash or assertion text (last 30 lines of `stdout.txt`). For E2 interact with the blue box (hover, click, double click, right click, wheel, keys) and list the `SWEEP` lines that appeared.

## Part 3: main-menu state (needs the bridge hook, task A)

1. Use the log-only bridge build of probes M3 and M4 with the prefix statement of `docs/research/ui_framework_probe.md` §3.4 (adapt it to what is visible at the top of `main_menu.tl`; record the final statement and which names were visible). Install the mod as above. The mod must be reachable from the menu state (M4).
2. Inventory: `MF3_UI_PROBE_MODE=inventory`, start the game to the main menu, wait 30 s, exit. Result: `mf3_ui_probe_menu.log`. Record whether `getenv` settings arrive (the first `run|start` line shows the mode).
3. Gallery: `MF3_UI_PROBE_MODE=gallery MF3_UI_PROBE_AUTO=6`. The main page shows the game's page plus a button "MF3 UI probe" in the top-left corner (check it hides nothing, with the release notes window open and closed); the button opens the gallery in place of the page, `Back` returns. Screenshots per stage (`menu_<stage>.png`). Repeat the L2, L3, M1 stages and the button at 1280x720, 1920x1080, 2560x1440 and one ultrawide mode (this is probe M5: card position, no assertion on opening and leaving, behaviour after the release notes window, the game's Back key).
4. Return path (M9 part): open the gallery, go back, load a save, return to the menu with `app.stopGame` from the pause menu: does the probe button show again, is the log appended (second `run|start` line or none)?
5. Guess stages in the menu as in Part 2, one launch each.

## Part 4: results

Write `docs/testing/ui_probe_results_<date>.md`:

1. A table per inventory section: the questions of `ui_framework_probe.md` §3.2 and §4, answer, evidence (log line or screenshot).
2. A table per stage and state (`game`, `menu`): id, `built`/`drawn`, what was seen, what did not work, screenshot name.
3. A short section "Freedom assessment": what custom widgets can be built from the primitives that work (bars, gauges, badges, panels, tooltips, animations), what cannot (rotation, curves, custom fonts, ...), what is missing for the main-menu tile and the session window, and a recommendation for the `ui` adapter of `mod/mf3_menu`.
4. Attach the three log files (trim personal paths) and the screenshots under `docs/testing/ui_probe/` only if each file is below 1 MB; otherwise list them with sizes.

Update `PROGRESS.md` (task 11 row), `docs/DECISIONS.md` (D-106 consequence) and `ENTRY.md` if files were added. PR with scope, verification and open points; no merge to `main` without the owner's instruction.

## Constraints

No change to game behaviour; every experiment behind `MF3_UI_PROBE_MODE`; no globals in the mod's Lua; no addresses or offsets in code; fail closed (a failure returns the game's own page); do not send anything to external services.
