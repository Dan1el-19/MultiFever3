# MF3 UI kit (menu tile)

Status: implemented and tested on fake environments only (`tests/lua/test_menu_ui.lua`). Nothing here has run in the game. Decision: `D-106` (`docs/DECISIONS.md`). Parent documents: `docs/research/menu_lobby_lua.md` (Lua layer of the menu tile, D-105), `docs/research/menu_tile.md` (architecture, probe list). Task: `PROGRESS.md` §4, task 11.

Tags: **[STAT]** read in files, **[HYPOTHESIS]** inference, **[TO VERIFY]** needs the game (probe M5 of `menu_tile.md` §7).

## 1. Purpose and scope

The lobby, the loading page and later the in-session window need the same few widgets: who is in the session and how good their connection is, whether the mods match the host, and what state the session is in. The kit draws these four widgets once, from a handful of primitives, so every MF3 screen looks the same and follows the game's own text classes and layout units. It is deliberately small: it does not draw anything itself and it does not replace the game's UI framework.

In scope: four components, their data model, the primitive contract of the `ui` adapter, wiring into the lobby view and the page recipes. Out of scope: the game binding of the adapter (`mf3_menu_ui_game.lua`, probe M5), the in-session window (`mod/mf3_ui_1` on the PR 37 branch), any change in `net/` or `game_bridge/`.

## 2. Layers

| File (`mod/mf3_menu/content/`) | Role | Game access |
| :--- | :--- | :--- |
| `mf3_menu_ui_theme.lua` | design tokens: tones, abstract spacing, ping thresholds, name length, ASCII glyphs | none |
| `mf3_menu_ui_model.lua` | pure helpers: ping class, name shortening, player rows, mod summary, session summary | none |
| `mf3_menu_ui_kit.lua` | the four components over the `ui` adapter | only through `ui` |
| `mf3_menu_ui_game.lua` | binding of the adapter to the game's react framework (D-132): written in the shapes MPFever and the UI probe use, **not run in the game** (probe M5) | `env` |

The view (`mf3_menu_view.build(ctl, kit_data)`) adds `session`, `player_rows` and `mod_summary` to the lobby and loading pages when `kit_data = { model, theme }` is given; the page (`mf3_menu_page`) draws them through the kit when `env.kit` is present and otherwise renders exactly as before. The entry (`mf3_menu.install`) builds the kit and reports `kit_reason` when it cannot.

## 3. Components

| Component | Props | Draws |
| :--- | :--- | :--- |
| `kit:player_list{ rows, title }` | `rows` from `model.player_rows` | header "Players (n)", one row per player: marker (`>` for the local player), name, `[ready]` / `[waiting]` (lobby) or `[loaded]` / `[loading]` (world loading), ping indicator |
| `kit:ping_indicator{ ping }` | `ping` from `model.ping(theme, ms)` | bars (or `[|||.]` as text) and "42 ms"; "-- ms" when unknown |
| `kit:mod_status_bar{ summary }` | `summary` from `model.mod_summary(diff, downloads)` | "Mods: 41/43 checking" and a progress bar of the matching mods |
| `kit:session_status_bar{ summary }` | `summary` from `model.session_summary(snapshot, bridge_error)` | state dot, phase, role (host / guest), player count, save name, save mismatch warning, error code |

Rules: a component never reads the controller or the game, tolerates missing props and always returns a node. Tones (`normal`, `muted`, `ok`, `warn`, `error`, `accent`) are the only color vocabulary; an unknown tone is passed on as `normal`. Text is plain ASCII because the glyph coverage of the game's UI font is unknown (D-81).

Ping classes (milliseconds, integers only): up to 60 good (4 bars, `ok`), up to 150 fair (2 bars, `warn`), above poor (1 bar, `error`); a missing, negative, fractional or non-numeric value is unknown (0 bars, `muted`); values above 9999 are shown as "9999+ ms". The thresholds are in `mf3_menu_ui_theme.lua` and are a starting point, not a measurement.

Mod summary states: `waiting` (no manifest yet), `checking` (hash checks pending), `downloading` (Mod Hub downloads running), `ready`, `blocked` (at least one mod missing or different and not being downloaded), `restart` (installed but not visible in `ModRep`). The lobby page lists only the mods that do not match when the bar is present; without the kit it lists all of them as before.

## 4. Primitive contract of the `ui` adapter

| Primitive | Needed by | Required |
| :--- | :--- | :--- |
| `ui.text{ text, tone }` | all | yes |
| `ui.row{ children, gap }` | all | yes |
| `ui.column{ children, gap }` | all | yes |
| `ui.dot{ tone }` | session bar | no (omitted) |
| `ui.bar{ value, max, tone }` | ping indicator, mod bar | no (ASCII bars) |

`gap` is a spacing unit from the theme (1 tight, 2 normal, 4 loose); the adapter multiplies it by the menu's base unit. The existing primitives of the page (`floating`, `card_button`, `panel`, `button`, `text_field`, `list_item`, `banner`) are unchanged. If a required primitive is missing, `kit.new` returns `nil, "missing_primitive:<name>"` and the page keeps the plain text rendering; if a component fails at run time, the page returns the game's original page (the existing fail-closed rule).

**Game binding (D-132), pending probe M5 [TO VERIFY]:** `row` and `column` are `Component`s with a `BoxLayout` of the orientation and fixed-size spacer components (one theme unit = 6 layout units), tones other than `normal` set `styleSheet.color` on a `TextView` of class `font-scale-body`, `bar` is the game's `ProgressBar`, `dot` a 10 x 10 styled component. Open: how `row` and `column` map to the game's layout (flow layouts of the react framework against `FloatingLayout` anchors), which text class each tone maps to, whether a bar can be built from the game's own primitives or needs a styled box, and what unit the spacing is expressed in. All of it is isolated in the adapter; the kit and the tests do not change when probe M5 is done.

## 5. Data the bridge must supply

`ping_ms` per player in the `lobby.*` snapshot (integer milliseconds of round trip between this instance and that player; for a guest the entry of the host is the measurable one). It is optional: without it the indicator shows "-- ms". Producing it is bridge and `net/` work (the lobby phase; `docs/research/menu_tile.md` §5) and is not part of this change. The kit makes no assumption about how the value is measured.

## 6. Tests

`lua5.2 tests/lua/run.lua` (CI job `lua-tests`): 21 cases in `tests/lua/test_menu_ui.lua`: no globals, ping classes and bad input, name shortening on UTF-8 boundaries, player rows by phase, mod summary states including downloads, session summary, kit construction, each component on a recording fake `ui`, rendering without the optional primitives, view and page wiring (with and without the kit, `ProgressPage`), fail-closed behaviour and the entry. The fakes only prove the logic; they prove nothing about how the game draws the primitives.
