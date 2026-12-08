# Mod user interfaces in Transport Fever 3: menu level versus in-game, prior art and lessons for MF3

Status: research (documentation only, no code). Target game: *Transport Fever 3* build **40444** (GOG, Windows x64). Related documents: `docs/research/menu_tile.md` (D-102, task 11), `docs/re_notes/menu_lua_load_40444.md`, `docs/research/ui_framework_probe.md` (PR 73), `docs/UI_DESIGN.md`.

Question: do third-party mods really add their own user interface to the **main menu** of Transport Fever 3, and by which techniques? Which recurring pitfalls apply to the planned MF3 menu tile?

Tags used in this document:

- **[DOC]** stated in the official modding reference (`tf3-docs.transportfever.net`), which is generated from the game's own files. Not tested here.
- **[3P]** stated in the public source, README or notes of a third-party project. It shows what the author reports or what the code does, not that it works on GOG build 40444.
- **[GAME]** observed in a running game and already recorded in this repository.
- **[HYPOTHESIS]** inference or proposal.
- **[UNVERIFIED]** could not be confirmed from the sources read; needs the game files or a running game.

Method and limits. Sources were read on 2026-12-08 through web search and page fetches (default branches; no commit pinned, except where `docs/research/menu_tile.md` pins MPFever `a9e75db` and TPF3-MP `6c63639`). GitHub code search was used for the strings `MainModButtonAreaExtension`, `ModEntryPointExtension`, `main_menu.tl`, `MainPage recipeReplace`, `react-replacement-config` and `RegisterWrapperRecipe`. The mod.io game page renders its listing with JavaScript and could not be read, so mods that exist only there (closed source) are **not covered**. Mod distribution goes through Mod Hub on mod.io (`docs/research/mod_sync.md`); the dev blog of 2026 only says that the Steam Workshop was being considered [DOC: dev blog]. The result is therefore a lower bound on what exists, not a census.

Clean-room status (`AGENTS.md` §1): nothing was copied. Only MPFever (GPL-3.0-or-later) and TPF3-MP (MIT) may be adapted, with attribution (D-57, D-53); all other projects below were read only for documented findings and observations, and only those findings (not code) are recorded here. FeverLink3 and SwiftFever were not used as sources.

## 1. Summary

1. **The premise holds for in-game UI and fails for the main menu.** Nearly every mod that has a UI adds it **inside a loaded world**, through documented extension points. Among all projects found, only **two** put UI in the main menu: MPFever (with its forks) and TPF3-MP, and both do it with **native code** that hooks the Lua loader. No project was found that reaches the main menu with ordinary mod files alone.
2. **The word "menu" is ambiguous in the community.** Several tools and mods say "main-menu button" or "menu button" for the **mod button bar of the game UI** (`MainModButtonAreaExtension`, radial menu entry "Mods"), which exists only while a world is running. The TFUI editor's "main-menu button" is exactly that: its example mod registers `react-plugin ::MainModButtonAreaExtension`. This probably explains the impression that "almost all mods add menu UI".
3. **The official reference lists no extension point for the main menu.** The extension-point list in the GUI guide contains game-bar, radial-menu, mod-entry, mod-button-area and entity-window points; the reference page for `gui/menu/main_menu` documents only shared types (`CommonMenuParams`, `Page` including `"ModManager"`, `GameEditionTextParam`) [DOC]. This agrees with TPF3-MP's finding that a mod's own copy of a menu file is not applied by the game at the menu and that the menu "has no mod extension point" [3P], and with `docs/UI_DESIGN.md` (D-64).
4. **Transport Fever 2 shows the same split.** Menu-level UI there also needed a native library (CommonAPI2, a menu in the top-left corner of the main menu); ordinary mods used the mod manager's settings files (documented for the original Transport Fever; TF2 not confirmed) or in-game UI (§3.3).
5. **For MF3:** the planned route (D-102: native `lua_load` prefix plus a `MainPage` recipe replacement) is the same family as MPFever, which is the only working prior art for a menu card without copying game files. The costs recorded by the other projects (fragility on game updates, conflicts between replacements, early arming, privileged state) are collected in §5 and mapped to MF3 in §6.

## 2. How a mod's UI reaches the game: techniques found

| # | Technique | Mechanism | Where it works | Used by (examples) |
| :--- | :--- | :--- | :--- | :--- |
| T1 | Plugin at `MainModButtonAreaExtension` | `.res.lua` resource of type `react-plugin ::MainModButtonAreaExtension` with `filePath`, `order`; the script calls `react.RegisterPluginRecipe`. The game adds a "Mods" entry to the radial menu when at least one plugin exists [DOC] | in-game GUI state only | ALiangLiang mods, TFUI output, 4 mods in TPF3-MP's Mod Hub survey |
| T2 | Plugin at `ModEntryPointExtension` | same resource type; each recipe is mounted as a full-size floating child of the game view. Always mounted and ticking, also while paused [DOC, 3P] | in-game GUI state only | Kampfmoehre window placement, MPFever and TPF3-MP in-game windows |
| T3 | Plugin at a feature extension point | entity-window points (town, industry, line, vehicle, station group, warehouse...), `GameBarInfoDisplayExtension`, `RadialMenuExtension` [DOC] | in-game | many gameplay mods (3P survey, TPF3-MP) |
| T4 | Recipe replacement | `react-replacement-config` resource with `doReplaceFn` calling `ReplaceRecipe`; `react.CallOriginalRecipe` renders the original. Applied only during GUI bootstrap [DOC]. Only one mod can own a recipe's replacement and the original is called, not the previous replacement [3P: dylanfisher, DanielSchaffer] | in-game GUI state | timetable and destination-display mods (3P survey), "don't auto-pin" mods |
| T5 | Wrapper recipe | `RegisterWrapperRecipe` wraps a builtin (for example `builtin.Window`) so every window of a kind can be adjusted | in-game | window placement, minimap, track tools, MPFever in-game UI |
| T6 | Style and resource overwrite | `.css.lua` style sheets; `gui_res_overwrite` resources re-colour the interface [3P survey]; official reference lists `OverwriteGuiRes` with no description [DOC] | scope (menu or game) **[UNVERIFIED]** | colour and theme mods |
| T7 | Native `lua_load` prefix | the DLL detours the engine's `lua_load` and prepends one statement to the chunk of `gui/menu/main_menu.tl`; that statement requires a mod file, which then replaces the `MainPage` recipe through `_react.recipeReplace` [3P, see `docs/research/menu_tile.md` §2.1] | **main menu** (privileged state) | MPFever and forks |
| T8 | Native loader redirect with a copied game file | the DLL answers a request for the game's `gui/menu/main_page.tl` with a complete modified copy shipped in the mod; also detours `RegisterAppUsertypes` to obtain `app` in each Lua state [3P] | **main menu** | TPF3-MP |
| T9 | Window outside the game | mod writes state to a file or the log; a separate program shows it or controls the game through a command file | any monitor, no game UI | dashboard mod with local web UI, Discord status app, MPFever launcher window |
| T10 | Native library (Transport Fever 2) | library loaded when the mod is installed, must match the game version; a menu in the main menu, Lua console, settings, mod list export [3P] | main menu of TF2 | CommonAPI2 |

Note on T4 and T7. The documented replacement mechanism is bootstrap-only in the **game** GUI state [DOC]. The menu card of MPFever patches `_react.recipeReplace` directly in the **menu** state. One independent author calls late patching of `react` internals possible but "not safe to publish" [3P: dylanfisher], so T7 relies on undocumented behaviour that has to be re-checked after every game update (§6).

## 3. Findings by project

### 3.1 Main-menu UI (the two confirmed cases)

**MPFever** (`dkdknight/MPFever`, GPL-3.0-or-later, forks exist, for example `sealsnipe/mpfever3_sadgeforked`). Menu card "Multiplayer" through T7; separate `MPFever.exe` launcher; module delivered as a `winhttp.dll` proxy; in-game window opened from the pause menu (0.3.4) [3P]. Details of the technique are in `docs/research/menu_tile.md` §2.1 and are not repeated. Additional points from its research notes [3P: `docs/RESEARCH.md`]:

- the lobby was first placed in the main menu, later moved to a dedicated multiplayer page (0.3.8 and 0.3.18): the placement was revised twice;
- the game's GUI Lua forbids new globals; a mod file that fails while loading leaves the game's `require` stack corrupted, after which the game looks for its own `::/gui/...` files in the mod's folder and crashes at start (restored in 0.3.13);
- the main chunk of a file is limited to 200 locals, and the game allows 7 fewer than the project's test harness, so tests keep at least 12 free;
- a language change calls `app.restart()` and stops the `--script` state (issue #103);
- native patch sites are found by byte signatures that must match exactly once; in 0.4.1 the signature file was not shipped, so every hook was off on build 40423; supported builds are listed per release (40408, 40420, 40423, 40425);
- Smart App Control can block the unsigned `winhttp.dll` proxy (0.6.4); the launcher warns about it;
- asking Mod Hub for the id of a mod that is not installed makes the engine assert slowly (issue #92).

**TPF3-MP** (`Juliansgith/Transport-Fever-3-Multiplayer-Mod`, MIT). Tested three routes for a main-menu entry on build 40408; only T8 worked. A mod copy of `main_page.tl` was not applied; `--script` ran before any menu with an empty `_react` [3P: `docs/LOBBY.md`]. Recorded costs and pitfalls [3P: `docs/LOBBY.md`, `investigation/TPF3_MENU_JOIN_2026-09-30.md`]:

- every game patch requires re-finding hook targets and re-applying the marked additions to a new copy of the game file; a mod that ships a copy of a game file also redistributes game source;
- the game's React layer closes the game when a node's recipe changes between draws (assertion, not catchable with `pcall`); hidden menu cards must stay attached or the game asserts;
- the entry must be armed before the game builds its main menu; a start order once left the entry missing, so the launcher starts the game suspended;
- races found in native testing: a Lua-state race during world generation, a frozen menu overlay during loading, a leave response blocked by an unrun simulation step;
- a false "menu" detection (a world that stopped stepping) once hung the owner's game; menu logic now acts only if no world has ever stepped;
- hook overhead was 37-42% of each step under Sandboxie because of repeated `VirtualQuery` calls, reduced with a per-thread region cache;
- `RegisterAppUsertypes` gives `app` to the menu, in-game GUI and react UI states, and a state adopted while `CMenuUI::m_game` is set belongs to a world (that the menu state is the privileged one is this project's own static finding, `docs/research/mod_sync.md`);
- conflicts with another mod that replaces `main_page` are not addressed by the project (**[UNVERIFIED]** how they would behave).

### 3.2 In-game UI (selected, to separate it from the menu question)

| Project | What it adds | Technique | Notes relevant here |
| :--- | :--- | :--- | :--- |
| ALiangLiang mods (achievements, animal radar, connoisseur tracker, UFO summoner) | one button per mod in the top-left button bar; each opens a window | T1, `builtin.Window`, `RegisterWrapperRecipe` | the README does not claim any menu-level change [3P] |
| Kampfmoehre window placement | places entity windows next to a pinned one | T2, wrapper of `builtin.Window` | uses the extension instead of replacing `view_manager.tl`, because "mods can't replace that file" [3P] |
| asser-dk (BetterNames, DontAutoPin, DontExpandThere) | naming prompt, pinning behaviour | T4 and T2 | documents a workaround list with a fallback and an in-game re-test per entry; falls back to unchanged game behaviour and logs a warning when an internal is missing [3P] |
| schbrongx minimap, wildwestrom track geometry, igudelj scenario toolkit, Staery planner, bruceyboy24804 network tools | windows, tool menus | T1, T2, T5 | see §5 for crash causes recorded by these authors |
| DanielSchaffer line-of-credit | project purpose not checked | T1-T4 (documented) | the repository holds reference notes on extension points and replacement limits [3P] |
| Spit8 TFUI | visual editor that generates `*.script.lua`, `*.css.lua`, `*.res.lua` and a "main-menu button" | T1 (`MainModButtonAreaExtension`, `order = 100` in the example) | the "main-menu button" is the in-game mod button bar; the tool also lists engine crashes caused by some layouts (§5) [3P] |
| Dashboard mod with companion program (M1r077) | live control room on a second monitor | T9 | file exchange; "the game only lets mods write to a few userdata folders" [3P] |
| Discord status app (Zagrthos) | presence | T9 | "a TF3 mod can't talk to other programs"; the mod must be enabled per savegame [3P] |

### 3.3 Transport Fever 2 (labelled as such; TF3 is not thin on in-game UI, only on the menu)

- **CommonAPI2** (author named as `eis_os` on the page): a native library (DLL on Windows, shared object on Linux) loaded when the mod is installed and tied to the game version; adds a menu in the top-left corner of the **main menu** (Right Alt + C), a Lua console, mod settings, mod list export and update checks. Recorded limits: on the Steam build it had no functionality because the game crashed when it used the TF2 UI toolkit; an unsupported game build shows a red error in the main menu; mod upgrades only work from the main menu because the game must reload mods from disk [3P: transportfever.net lexicon].
- **Mod settings** in TF2 were provided by the external mod manager (TPFMM) from a `settings` entry in `mod.lua` and a `settings.lua` file, not by a game menu [3P: transportfever.net lexicon "Mod Settings (Modder)"; page covers the original Transport Fever, not TF2 (**[UNVERIFIED]** for TF2)].
- **Dark UI** (Nexus Mods, APasz): a restyle of the standard interface. Version 1.2 "stopped replacing vanilla files, so it shouldn't break when Urban Games updates"; some tooltips remained unreachable [3P: Nexus Mods page].

## 4. Verdict on the premise

| Claim | Verdict | Evidence |
| :--- | :--- | :--- |
| "Many mods add their own UI" | **True**, in-game | official extension points; at least a dozen public projects (§3.2) |
| "Almost all mods that add UI do it in the menu" | **Not supported** | only MPFever and TPF3-MP (and forks) touch the main menu, both with native hooks; no extension point exists [DOC] |
| "A mod can add a main-menu element without native code" | **No evidence**; TPF3-MP's attempt to do so did not work on build 40408 [3P] | `docs/LOBBY.md` |
| Sources of the impression | "menu" used for the in-game mod button bar; the Mod Hub itself is a page of the game's main menu (`Page "ModManager"`) [DOC]; Mod Hub makes mods easy to install from the menu [dev blog] | §1 point 2 |

Caveat: closed-source mods on mod.io were not inspected. A mod that restyles through `gui_res_overwrite` or `.css.lua` (T6) may change the look of the menu without adding elements; whether such resources apply in the menu state is **[UNVERIFIED]**.

## 5. Recurring pitfalls (all [3P] unless marked)

### 5.1 Game updates
- Native hooks and signatures are per build; a patch requires re-resolution (MPFever per-build lists, TPF3-MP profiles).
- A copied game file must be regenerated after every patch (TPF3-MP); mods that shadow game files were abandoned in favour of extension points (Dark UI 1.2, window placement).
- "Updates can change base layouts. Recipe names that mods target may shift" (dylanfisher).
- A mod that wraps a builtin depends on undocumented internals: keep a list of them with a fallback and an in-game re-test each (asser-dk).

### 5.2 Privileged and separate Lua states
- On TF3 the GUI and game scripts are separate Lua states; a GUI script reads a game script's state through a component; GUI-only APIs on worker threads (HUD icon recipes, `onStepTimer`) cause a native null dereference or "API is currently restricted" [3P: TPF3-MP survey, dylanfisher]. Save-data reads in `onStepTimer` raise a catchable error, but caching it as "unreadable" breaks the mod for that load.
- Menu state versus world state: states adopted while a world is loaded must not be used for menu logic (TPF3-MP); the menu state can be rebuilt (UI restart on language change, return from a world) so state must live outside Lua (MPFever launcher process; MF3: bridge, see `menu_tile.md` §4.1).
- Mods are active per savegame: a mod's in-game window and its game-state export exist only when the mod is in the save's mod list (dashboard, Discord status, TPF3-MP's "load with `info = nil` uses the save's own mod list").
- `debug` is absent from the GUI state; `io`, `os`, `load` availability for Mod Hub mods was unknown to the TPF3-MP survey (MF3 already observes `os.getenv` in the UI state, **[GAME]**).

### 5.3 Conflicts between mods
- Only one mod can own a recipe replacement and `CallOriginalRecipe` does not chain other mods' replacements [3P: dylanfisher, DanielSchaffer]. A second mod replacing the same recipe overrides or breaks the first.
- Assigning a custom function to `builtin.X` makes the recipe id lookup fail for every mod; swap it in for one call and restore it (dylanfisher).
- `ug_require` returns a shared module table: a mod that overwrites a field changes it for the whole GUI (TPF3-MP survey).
- The game asserts when a node's recipe changes between draws; replacements must return the same recipes with other parameters (TPF3-MP).
- Two native loaders (MPFever's `winhttp.dll` proxy, MF3's `version.dll`) in one game folder: no project describes this; **[UNVERIFIED]**. Out of scope for MF3: combining two multiplayer mods is unsupported (§6 point 3).

### 5.4 Crashes caused by layout and API misuse
Collected from dylanfisher, wildwestrom, TFUI and TPF3-MP; each entry is an observation by that author:
- a recipe root must be a layout; a custom recipe returning a component crashes the GUI; wrong element type from a window or badge layout "kills the GUI";
- a `BoxLayout` directly inside a tab or list, `ScrollArea` with a `BoxLayout` as content, `ImageView` with wrong byte size or missing fields;
- opening a window from the per-frame step crashes; open from a click handler;
- a window recipe must be wrapped with the wrapper registration or the game fails an assertion;
- only one `ProposalViewer` may exist; calling `require` outside module load time throws;
- an expired react state prints a traceback on `:old()` and `:set()`; check `hasExpired()` first.

### 5.5 Performance
- Recipe render and `react.onStep` run on the main thread; `onStepTimer` and HUD icon scripts run on worker threads; `os.clock` overstates frame time under load, `api.type.Clock` is safe everywhere (dylanfisher).
- A failing game call costs about 300 ms even inside `pcall`; remember failures instead of retrying every frame (wildwestrom).
- Hot native hooks must avoid per-call page queries (TPF3-MP, `VirtualQuery`); Mod Hub queries for unknown mods are slow (MPFever #92).
- Snapshot-style exporters cost milliseconds per snapshot and cause stutter on large networks (dashboard).
- A paused game still ticks GUI hosts; samplers must check that game time advanced (dylanfisher).

### 5.6 Styling (the "look like the game" question)
- Class and id names accept letters, digits and dashes only; an underscore silently truncates the name and the rule never applies (dylanfisher).
- Inline style sheets on layouts do nothing; inline sheets work on components, text views and recipe-call nodes; inline sheets lack `margin`, `gravity`, `minSize`, `textAutoWrap`.
- Text views do not wrap by themselves; button rows hold about seven characters; labels are cut off, not wrapped (dylanfisher, wildwestrom).
- Shared rule budget of about 200 mod rules; stylesheet properties cannot be read back (reading crashed the game).
- The game's font lacks several symbols (`⇧ ▲ ✓ ⌛` and others) while `↑` and `√` render; use image icons. This matches the open font-coverage question in D-81.
- Window frames need roughly 92 UI px of height; window placement uses `anchorPoint` with `initialX/Y`.
- Preview tools are approximations: TFUI states the game is the reference. Its useful idea is a validator of known crash patterns plus a test bench that executes generated UI on the game's own `react.lua` outside the game.
- Console builds differ from PC (a `Window` class that rejects `closable`, missing base functions); irrelevant for MF3 (Windows only) but a reason not to treat PC type definitions as a universal contract.

### 5.7 Startup, lifecycle and distribution
- Arm native entry points before the menu is built (TPF3-MP); a failed arming leaves the plain menu.
- No unmount callbacks run when quitting from the pause menu; clean up on the `openPauseMenu` event (dylanfisher).
- A release-notes window left open over the main page stays over the loaded game (MPFever).
- Upload review on Mod Hub rejected `api.util.saveAppConfig()` in one project (dylanfisher); the criteria are not public in the sources read (**[UNVERIFIED]**). Mods distributed through the "curated" programme or Mod Hub may face review of the APIs they call; MF3's native part is outside that path.
- Mods that cannot talk to other programs push authors to T9 (companion process).

## 6. What applies to MF3

Observations that follow from the evidence; none is a decision (decisions go through `docs/DECISIONS.md`).

1. **The route in D-102 is the established one.** There is no non-native route to the menu; T7 is preferred over T8 because it ships no game file (consistent with `menu_tile.md` §3.2).
2. **Two independent layers should be kept.** Menu card and lobby through T7 (needs the native hook); in-game status window through documented points (`ModEntryPointExtension`, already used by `mf3_ui_1`, D-81), which survive patches best and are the fallback if the menu hook target disappears. The official docs state that `ModEntryPointExtension` is "used 1× in the base game" and that no shipped mod uses it [DOC], while many community mods rely on it [3P]: it is stable in practice but not a contract.
3. **Plan for T4 conflicts: unsupported, with simple detection.** The `MainPage` replacement is a single-owner slot. If another mod (MPFever and forks do exactly this) replaces `MainPage`, one of them silently loses. Project position (owner, 2026-12-08): running MF3 together with another multiplayer mod is **not supported**; this is stated in the README and a list of compatible and incompatible modifications is kept in `docs/COMPATIBILITY.md` and extended after the release. No coexistence work is planned. Implementation scope [HYPOTHESIS]: before installing the replacement, detect an already replaced `MainPage` (compare the stored original function) and, if so, do not install a second one, write a line to the log and show a clear message instead of silently failing; the same message for a known multiplayer mod found in the active mod list or the game folder. The lobby also shows a screen of detected mods with a status per mod (compatible, untested, broken) taken from `docs/COMPATIBILITY.md` (owner requirement, 2026-12-08; `PROGRESS.md` task 12).
4. **Treat `_react` internals as a versioned dependency.** Record the build and the names used (`_react.recipeReplace`, `originalRecipeFn`, `makeRecipeId` wrapper) in one place, fail soft when missing (the pattern of asser-dk: log a warning and keep the game's own behaviour), and re-run the menu probes after every game update. This extends the fail-closed rule (`AGENTS.md` §2.3) to the Lua side.
5. **Keep recipe identity stable between draws** and keep hidden cards attached (TPF3-MP assertion); wrap menu callbacks in `pcall` but remember that this assertion cannot be caught.
6. **Restore the require stack on failure** and never create globals in menu or GUI Lua (MPFever); budget locals per file (200 limit, 7 fewer than a plain Lua 5.2 harness).
7. **Keep state in the bridge, not in menu Lua**, and re-read it on every (re)build of the page: UI restart on language change and returning from a world rebuild the menu state (`menu_tile.md` §4.1 already specifies this).
8. **Use the game's own classes and recipes for a native look** (PR 73 direction): from the pitfalls above, the cheapest safeguards are a validator for known crash patterns (layout root types, `ScrollArea` content, class names with underscores) and a test bench that runs the generated Lua on the game's `react.lua`. The MF3 UI kit tests (PR 71) could adopt both ideas; no code from TFUI is to be used (licence not checked here).
9. **Mind glyph coverage and text wrapping** in every label (no wrap, missing symbols); use ASCII and image icons.
10. **Mods are per savegame**: the in-game window and bridge scripts exist only if the save's mod list contains the MF3 mod; the join flow already appends it (`menu_tile.md` §4.4, J7).
11. **Performance budget.** The `lua_load` detour sees every chunk of every state; keep the fast path to a suffix comparison. Poll the bridge from the menu at a few Hz with non-blocking calls; never issue Mod Hub queries for mods that are not installed (`ModRep:exists` first).
12. **Distribution**: native components that block (Smart App Control with unsigned DLLs, MPFever 0.6.4) should be detected and explained in the UI or installer rather than failing silently.

## 7. Open points and suggested checks

| # | Question | How to settle |
| :--- | :--- | :--- |
| U1 | Do `gui_res_overwrite` or `.css.lua` resources from an active mod affect the main menu? (T6) | probe in the game: a mod with a harmless colour overwrite, observe the menu before and after loading a world; add to the PR 73 probe list |
| U2 | Is the `MainPage` slot used by other installed mods or by the Mod Hub page? | list `_react.recipeReplace` keys at menu build time (log only) |
| U3 | What exactly happens when MPFever and MF3 are installed together (for the wording of the README and the detection message)? | optional single observation; no coexistence work (unsupported by decision) |
| U4 | Which `os`/`io` functions are available to a Mod Hub mod and what do reviewers reject? | read the current Mod Hub submission rules; not found in the sources used here |
| U5 | Are there closed-source mod.io mods with menu UI? | browse the mod.io listing in a browser (not readable here) |
| U6 | Does the replacement approach survive a game update of `main_menu.tl` (new recipe ids)? | re-run the M-probes of `menu_tile.md` §7 on the next build; keep the update checklist (§6 point 4) |

## 8. Sources

Official
- [Transport Fever 3 modding reference: GUI guide](https://tf3-docs.transportfever.net/en/guides/gui.html), [mod entry point](https://tf3-docs.transportfever.net/en/reference/base/gui/main/mod_entry_point.html), [main mod button area](https://tf3-docs.transportfever.net/en/reference/base/gui/main/main_mod_button_area.html), [main menu types](https://tf3-docs.transportfever.net/en/reference/base/gui/menu/main_menu.html), [GUI resource modding](https://tf3-docs.transportfever.net/en/reference/base/gui/main/gui_res_modding.html)
- [Dev Blog, episode 5: Highlights](https://www.transportfever3.com/news/dev-blog-episode-5-highlights/) (Mod Hub in the main menu, mod.io, fixed mod ids)

Menu-level projects
- [MPFever](https://github.com/dkdknight/MPFever) and its [research notes](https://github.com/dkdknight/MPFever/blob/main/docs/RESEARCH.md); [fork by sealsnipe](https://github.com/sealsnipe/mpfever3_sadgeforked); [MoDDB page](https://www.moddb.com/mods/mpfever)
- [TPF3-MP](https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod): [docs/LOBBY.md](https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod/blob/main/docs/LOBBY.md), [menu join investigation](https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod/blob/main/investigation/TPF3_MENU_JOIN_2026-09-30.md), [mod survey](https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod/blob/main/investigation/TF3_MODS_2026-09-27.md), [Mod Hub script mods](https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod/blob/main/investigation/TF3_MODHUB_SCRIPT_MODS_2026-09-29.md)

In-game UI projects and notes
- [dylanfisher/tf3-mods, GUI findings](https://github.com/dylanfisher/tf3-mods/blob/main/docs/findings/gui.md)
- [DanielSchaffer/tv3-line-of-credit, react plugin notes](https://github.com/DanielSchaffer/tv3-line-of-credit/blob/main/docs/api/gui-react-plugins.md)
- [asser-dk/TransportFever3-DontAutoPin](https://github.com/asser-dk/TransportFever3-DontAutoPin), [Kampfmoehre/tpf3-window-placement](https://github.com/Kampfmoehre/tpf3-window-placement), [ALiangLiang/transport_fever_3_mods](https://github.com/ALiangLiang/transport_fever_3_mods), [wildwestrom/track-geometry-engine notes](https://github.com/wildwestrom/track-geometry-engine/blob/main/mod/NOTES.md)
- [Spit8/TFUI](https://github.com/Spit8/TFUI) (UI editor), [M1r077/tf3-dashboard](https://github.com/M1r077/tf3-dashboard) (second screen), [Zagrthos/TF3-DRPC](https://github.com/Zagrthos/TF3-DRPC) (Discord status)

Transport Fever 2
- [CommonAPI2 quickstart guide](https://www.transportfever.net/lexicon/entry/361-commonapi2-quickstart-guide/), [Mod Settings (Modder)](https://www.transportfever.net/lexicon/entry/200-mod-settings-modder/), [Dark UI on Nexus Mods](https://www.nexusmods.com/transportfever2/mods/35)
