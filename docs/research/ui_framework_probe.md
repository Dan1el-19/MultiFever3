# UI framework probe: what the game's native UI offers for MF3 screens (build 40444)

Status: probe written and tested on a fake game only (`tests/lua/test_ui_probe.lua`, `tests/tools/test_ui_inventory_static.py`); **nothing here has run in the game**. Decision: `D-108` (`docs/DECISIONS.md`). Extends probe `M5` of `docs/research/menu_tile.md` §7. Prompt for the local agent: `docs/testing/prompts/ui_probe_m5.md`.

Tags as elsewhere: **[STAT]** read in files or source code (for third-party code: what it does at the pinned commit, not that it works on our GOG build 40444), **[GAME]** observed in a running game and recorded in this repository, **[HYPOTHESIS]** inference, **[TO VERIFY]** answered by this probe.

## 1. Question

All MF3 screens (the in-game session window, the main-menu tile, lobby, mod check) should look like the game and behave like it, while leaving as much freedom in layout and graphics as the engine allows. Two directions were considered:

1. **Native framework** (the game's Teal/Lua react layer, `gui/main/react.lua` and `builtin.lua`): consistent by construction, no new native code.
2. **Own rendering** (an overlay drawn by the bridge, for example Dear ImGui or a Vulkan hook): free, but not consistent with the game, and excluded by `AGENTS.md` §2 point 6 (no hooking of Vulkan or ImGui).

This probe answers how much freedom direction 1 really has, so the choice does not rest on guesses. It is read-only and changes no game state.

## 2. What is already known from third-party code

Source: MPFever commit `a9e75db`, `mod/mpfever_1/content/mpfever_menu.lua` (GPL-3.0-or-later; read for API shapes only, **no code was copied**; if a later task copies code, attribution follows `AGENTS.md` §1). All rows are **[STAT]** and none was run on our build; the probe stages verify each of them.

| Area | What the code uses | Probe stage |
| :--- | :--- | :--- |
| Modules | `ug_require("::/gui/main/react.lua")`, `::/gui/main/builtin.lua`, `::/gui/menu/menu_icon_react_util.tl`, `::/gui/main/tile_list_react_util.tl`, `::/gui/main/gui_react_util.tl` | inventory `modules` |
| Components (`builtin.*`) | `TextView`, `Component`, `BoxLayout`, `FloatingLayout` + `FloatingLayoutChild{h, v, item}`, `Button`, `ImageView`, `TextInputField`, `CheckBox`, `ScrollArea`, `ProgressBar`; `Window` in game | T, C, L |
| Enums | `builtin.type.Orientation` (Vertical, Horizontal), `ImageViewScaling` (AutoFit, AutoZoom), `ScrollBarPolicy` (AlwaysOff, AsNeeded) | inventory `builtin` |
| Inline style | `api.gui.StyleSheet.new()` with `size` (Vec2f), `padding` (Vec4f), `color`, `backgroundColor`, `backgroundColor1`, `borderColor`, `borderWidth` (Vec4f), `backgroundImage1` (`api.gui.NinePatch` with `fileName`, `horizontal`, `vertical`); one property at a time under `pcall` because a refused value loses only that property | S1, S2, S4, inventory `stylesheet` |
| Style classes | `meta.class`: `font-scale-title-1..4`, `font-scale-body`, `font-scale-annotation`; colour modifiers (`font-scale-body, warning`, `font-scale-title-4, success`); `primary` and `secondary` buttons; `small-rectangle-card`; `search-field` | T1, C1, S3 |
| Images | `ImageView{ path = "::/gui/menu/images/....tga", scaling }`; `data_native` with a native image and `size = Vec2i` for screenshots | I1, I2 |
| Layout | `FloatingLayoutChild` `h`, `v` in 0..1 relative to the edges, `-1` fills; `Component{ mouseTransparent = true }`; padding order read as top, right, bottom, left (inferred from comments, not stated) | L2, L3 |
| Hooks | `react.useState` (`:old()`, `:set()`), `useRef`, `useStateLazy`, `onStep`, `onStepTimer(fn, seconds)`, `onMount`, `onUnmount` | A1, A2 |
| Events | `Button.onClick()`, `TextInputField.onTyping(value)`, `CheckBox.onValueChange(value)`, `CardButton.onAttention(x, y)`; no hover, wheel or key handler is used by that code | E1, E2 |
| Recipes | `react.RegisterRecipe(name, fn)` (called with a table: `Recipe{...}`); replacement of an existing recipe through `_react.recipeReplace[id]` and `_react.originalRecipeFn[id]`; a replacement may return a different tree but must keep the recipe identity of its own node | menu entry |

**Reading of this table for the question in §1 [HYPOTHESIS]:** a sized, coloured, bordered, alpha-capable rectangle (`Component` + `StyleSheet`), a nine-patch background, images, absolute-ish placement (`FloatingLayout`) and per-frame state (`onStep`) are enough to build custom widgets (bars, charts, gauges, panels) from primitives that carry the game's look. What is **not** known: a canvas or line/polygon primitive, custom fonts, rotation or scaling, shadows, rounded corners, hover and wheel handlers, animation helpers, and whether images shipped inside a mod can be shown. These are exactly what the probe measures.

## 3. Probe design

Mod `mod/mf3_ui_probe/` (mod id `mf3_ui_probe_1`, plain Lua 5.2, no globals), two hosts, one shared core:

| File | Role |
| :--- | :--- |
| `mf3_ui_probe_core.lua` | output sink (flushed per line), bounded cycle-safe reflection (`keys_of`, `describe`, `walk`); every access under `pcall` |
| `mf3_ui_probe_inventory.lua` | read-only inventory of one Lua state, sections below |
| `mf3_ui_probe_stages.lua` | 22 gallery stages (specimens) |
| `mf3_ui_probe_gallery.lua` | page with stage selector, risky-stage switch, automatic tour, crash trail; one recipe per stage |
| `mf3_ui_probe_run.lua` | settings from environment variables, log file, start-up shared by both hosts |
| `mf3_ui_probe_menu.lua` | main-menu host: `install(env)`, called by the bridge's `lua_load` prefix; in gallery mode replaces `MainPage` with the original page plus one floating button that opens the gallery |
| `mf3_ui_probe.script.lua`, `mf3_ui_probe.res.lua` | in-game host: plugin on `ModEntryPointExtension` (form of `mod/mf3_ui_1`) that opens a window with the gallery |
| `mf3_ui_probe_wrap.res.lua` | in-game fallback: `react-replacement-config` (the mechanism `mf3_bridge` already runs in the GUI state **[GAME]**); runs the inventory only, so a failing plugin does not cost the result |
| `content/gfx/probe.png`, `probe.tga` | 64 x 64 test pattern (quadrants, white border, magenta corner mark top-left, semi-transparent corner) for stage I2 |
| `tools/ui_inventory_static.py` | static counterpart (no game run): record and enum declarations of the builtin components, event fields, recipe names, extension points, style class names, asset references, generated module list `mf3_ui_probe_modules.lua` |

### 3.1 Settings (environment variables of the game process)

| Variable | Meaning |
| :--- | :--- |
| `MF3_UI_PROBE_MODE` | `inventory` (default: logs only, draws nothing), `gallery` (inventory and page), `off` |
| `MF3_UI_PROBE_RISKY` | `1`: stages marked `guess` are on from the start |
| `MF3_UI_PROBE_STAGES` | comma list of stage ids to offer (default all) |
| `MF3_UI_PROBE_START` | stage shown first |
| `MF3_UI_PROBE_AUTO` | seconds per stage: the page walks through all visible stages by itself, then logs `tour done` (for screenshot runs) |
| `MF3_UI_PROBE_DIR` | directory of the log; default `<user data>/mf3/`, then `<user data>/`, then the working directory |

Whether `os.getenv` of the menu state passes plain names through the bridge's `getenv` hook unchanged is part of probe M4; if it does not, the entry reads no settings and runs in `inventory` mode (the log says so).

### 3.2 Output

One line per fact, `MF3UIP|<state>|<section>|<text>`, appended to `mf3_ui_probe_<state>.log` (`state` = `menu` or `game`) and printed. Lines are flushed one by one. Inventory sections:

| Section | Content |
| :--- | :--- |
| `caps` | which standard libraries and loaders the state has (`io`, `os`, `debug`, `ug_require`, ...), whether `io.open` and `os.getenv` work |
| `react` | keys of the engine's internal `_react` (`recipeReplace`, `originalRecipeFn`, `builtin`, ...) |
| `api` | `api.gui` tree (depth 3), UI-looking names of `api.type` and `api.util`, UI-related `app` functions, capability flags |
| `modules` | for every candidate game GUI module: loaded or error, its exported names and, for Lua functions, `nparams` and defining file and line (shows where a helper lives) |
| `builtin` | all component names, all enum tables with their values, the exports of `react.lua`, capability flags |
| `css` | tables of the css and sizes modules, class-like keys (feed the stage S3) |
| `stylesheet` | calibration (does reading an unknown field fail?), then for the known and about 60 candidate fields whether the field reads and which value types an assignment accepts (number, bool, string, Vec2f, Vec4f) |
| `globals` | visible global names and types |

Capability flags (`capability[widget|drawing|motion|input|layout|style] owner.name`) are substring matches meant for a quick look: slider, combo box, canvas, polygon, animation, drag and drop, and so on. A missing flag is itself a result.

### 3.3 Stages

`low` stages use only constructs and field names that existing mods use on this build. `guess` stages use candidate field names or values; they are off until switched on, because a wrong value can trip an engine assertion that `pcall` cannot catch.

| Id | Category | Risk | Question |
| :--- | :--- | :--- | :--- |
| T1 | text | low | which `font-scale-*` classes exist; colour modifiers |
| T2 | text | low | glyph coverage: Polish, German, Czech, Cyrillic, Greek, CJK, arrows, symbols, box drawing |
| T3 | text | low | `TextView.width` wrapping; `guiUtil` spacers |
| C1 | widget | low | `Button` classes, disabled state, tooltip, click handling |
| C2 | widget | low | `TextInputField`: typing, paste, diacritics, `onTyping` arguments |
| C3 | widget | low | `CheckBox` value type, `ProgressBar` range |
| C4 | widget | low | `ScrollArea`: wheel, bar policy, clipping to a fixed size |
| L1 | layout | low | nested `BoxLayout`, default orientation |
| L2 | layout | low | which side each `padding` value applies to |
| L3 | layout | low | `FloatingLayoutChild` anchors (nine positions and the fill child) |
| S1 | style | low | colour, background, gradient (`backgroundColor1`), border, alpha, text colour |
| S2 | style | low | hand-made bar chart from rectangles, fractional sizes |
| S3 | style | guess | every class-like key of the css modules applied to a `TextView` |
| S4 | style | guess | `NinePatch` object (real values come from the static report) |
| I1 | image | low | `ImageView` with game `.tga` paths, AutoFit vs AutoZoom |
| I2 | image | guess | which path form loads an image shipped in a mod; png vs tga; alpha |
| A1 | motion | low | `onStep` rate and smoothness of a state-driven animation (rectangle sliding in a `FloatingLayout`) |
| A2 | motion | low | `onStepTimer(fn, 0.1)` accuracy; behaviour in a paused game |
| E1 | input | low | arguments of `onClick` |
| E2 | input | guess | which candidate handler names the engine calls (hover, wheel, key, focus, drag, double and right click) |
| M1 | menu | low | the game's `CardButton` with image rotation and `onAttention` (menu state only) |
| M2 | menu | low | presence of `makePage`, `makeMainOuterCard`, `makeTabAnalogue` (menu state only) |

**Crash trail.** Before a stage is entered the log gets `stage|enter <id>`; after its first successful build `built <id>`; one second later `drawn <id>`. The last `enter` without `built` or `drawn` names a stage that threw, asserted or crashed. Stage errors are caught and drawn as a warning line; asserts cannot be caught, which is why guess stages run one per launch (`MF3_UI_PROBE_STAGES`, `MF3_UI_PROBE_START`).

**Recipe identity.** Every stage is its own recipe, so hook order inside a stage is fixed; switching stages swaps the child recipe under one layout. Whether the engine accepts that is itself observed (the stage selector); the menu replacement delegates to one registered recipe, as MPFever does.

### 3.4 Menu host and the bridge prefix

The menu host is entered through the prefix of task A in `docs/testing/prompts/menu_tile_bridge.md` (not implemented yet; the first milestone is the log-only build of probes M3 and M4). For these probes the prefix statement can be:

```lua
pcall(function() local L = function(n) return require("mf3_ui_probe_1::/" .. n .. ".lua") end; L("mf3_ui_probe_menu").install({ load = L, G = _G, api = api, app = app, react_internal = _react, ug_require = ug_require, require = require, print = print, getenv = os.getenv, clock = os.clock, debug = debug, io = io, os = os, package = package, detail = api.gui.react.detail, mod_id = "mf3_ui_probe_1" }) end);
```

One line, no newline (keeps the game's line numbers), and the same `_ug_filePathRequireStack` / `_currentModIdTr` restoration on failure as specified for the tile prefix. Which of these names are visible at the top of `main_menu.tl` is probe M4; the local agent adapts the statement and records what it found. The menu host arms its `MainPage` replacement **before** the inventory loads any game module, because loading a page module registers its recipe; page modules (`main_page`, `progress_page`, `main_menu.tl`) are never loaded by the inventory.

## 4. Results and how they feed the design

Results go to `docs/testing/ui_probe_results_<date>.md` (one row per inventory question and per stage: observed, evidence such as a screenshot name and log lines, effect on the design) and a note `docs/re_notes/ui_framework_40444.md` from the static report. Expected effects:

| Result | Effect |
| :--- | :--- |
| Rectangles with colour, border and alpha work (S1, S2) | custom MF3 widgets from primitives are possible; the `ui` adapter of `mod/mf3_menu` (`mf3_menu_ui_game.lua`) is written on `Component` + `StyleSheet`; a small MF3 widget set (panel, bar, gauge, badge) is specified |
| Images from a mod load (I2) | MF3 icons and logos ship in the mod; otherwise only game images are used |
| Glyph coverage is partial (T2) | UI texts stay within the covered set; Polish texts depend on the Latin-Extended line |
| Hover or wheel handlers exist (E2) | richer custom widgets (tooltips, drag, sliders from rectangles) |
| Only `onClick`, `onTyping`, `onValueChange`, `onAttention` exist | widgets limited to those; sliders built from buttons or the game's progress bar |
| No canvas, polygon or line primitive | charts as rectangle grids only (S2); no rotated or curved shapes |
| Inventory shows a builtin or helper not used by MPFever (slider, combo box, tab widget, list view) | use it instead of building one |
| The menu replacement works at the three resolutions (M5) | the tile card position can use the same `FloatingLayoutChild` scheme |

If the native framework turns out too limited for something v1 needs, the next option is an additional proposal for an overlay, which needs its own decision because of `AGENTS.md` §2 point 6.

## 5. Risks and limits

| # | Risk | Mitigation |
| :--- | :--- | :--- |
| 1 | Loading game GUI modules from a mod file may have side effects (a module that registers recipes or touches game state) | each module is announced in the log before it is loaded (`modules|try`); page modules and, in the menu state, game-only modules are excluded; the list of paths is data, extendable only by the static report |
| 2 | Engine assertions cannot be caught | guess stages off by default, one per launch, crash trail in the log |
| 3 | `_react.recipeReplace` or `api.gui.react.detail.makeRecipeId` may not be writable from a required file in the menu state | reported (`menu|replacement not armed`); the inventory still runs |
| 4 | The prefix may run before `io`, `os`, `debug` are reachable | the sink falls back to `print`; `caps` records what is visible |
| 5 | `StyleSheet` probing assigns values to a throw-away object only; an unknown field may still be accepted silently (the userdata may ignore names) | the calibration line records whether unknown reads fail; accepted types are reported, not assumed meaningful; stages S1 and S4 show the real effect |
| 6 | The gallery in the menu replaces the main page while open | Back returns; the game's own page is returned on any failure; released only behind `MF3_UI_PROBE_MODE=gallery` |
| 7 | Output size: the inventory can produce thousands of lines | bounded (40000 lines, per-table limits); the log is a file, not the stdout |

The probe never writes outside its log file, never calls `app.loadGame`, Mod Hub or any save function, and makes no network or bridge call.
