# Main-menu Lua loading and recipe structure: probes M1 and M2 (build 40444)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64), SHA-256 `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab` (the file analysed in Ghidra and the installed file have the same hash, checked 2026-12-06).
- **Method:** static and read-only. M1 reads the game's own Teal/Lua sources in `base/content/gui.zip`, `base/content/base.zip` and `api/tealdef`; M2 reads the executable in Ghidra 12.2 through GhidraMCP (no renames, comments or type changes). The game was not started. No game source is reproduced here beyond identifiers and short phrases.
- **Parent document:** `docs/research/menu_tile.md` (§7 probes M1 and M2, D-102).
- **RVAs:** build-40444 documentation only. Runtime code never stores RVAs, offsets or byte signatures; targets are resolved with exact-count anchors (§6).
- **Tags:** `[STAT]` read in files or in the binary; `[GAME]` observed in a running game (none new here); `[HYPOTHESIS]` inference; `[TO VERIFY]` needs a running game (probes M3 onward).

## 1. Summary

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | Is `main_menu.tl` source or bytecode in the game files? | Plain Teal source (first bytes `local react = ug…`) in `gui.zip`, `gui/menu/main_menu.tl`. The `.tl` files are transpiled at run time by `base/tl.lua` inside the Lua state. | `[STAT]` |
| 2 | Does the menu have an extension point? | **No.** No `RegisterExtensionPoint` and no `react-plugin` type exists anywhere under `gui/menu`. All extension points of the base game (`ModEntryPointExtension`, `MainModButtonAreaExtension`, entity windows, game bar, radial menu) are in the in-game UI. `main_menu.tl` asserts `api.util.hasPrivilegedApis()` ("not moddable"). | `[STAT]` |
| 3 | How is the card page built? | `main_page.tl` returns `react.RegisterRecipe("MainPage", …)`; `main_menu.tl` imports it with `ug_require` and selects the page recipe from its own `state`. The card grid is a fixed 2 x 2 nesting of boxes inside a floating layout. | `[STAT]` |
| 4 | Can the page be replaced without copying game files? | Yes, by the recipe-replacement mechanism of `gui/main/react.lua`: every recipe wrapper looks up `_react.recipeReplace[recipeId]` at call time and the original stays in `_react.originalRecipeFn[recipeId]`. | `[STAT]` |
| 5 | Which API does the menu context have? | `app.*` (`loadGame`, `setWaitForStartReadyGame`, `isWaitForStartReadyGame`, `startReadyGame`, `getProgressMonitor`, `getSavegameInfo`, `findAllSavegames`, `refreshMods`, `getUserDataFolder`, `getUserProfile`), the privileged `api.modhub.*`, and the page callbacks in `commonParams` (§3). | `[STAT]` |
| 6 | Which function loads `main_menu.tl` and where does Lua source enter the VM? | `UI::CMenuUI::CreateReactMenu` creates a `lua::Loader` for `gui/menu/main_menu.tl`; the Loader's lambda calls `tl.load(source, chunkname)`, which calls Lua's `load`, i.e. `luaB_load` → `luaL_loadbufferx` → **`lua_load`**. Bytecode of every loaded file is cached by path (`lua_dump`) and fed back through `luaL_loadbufferx`. | `[STAT]` |
| 7 | Can `lua_load` be resolved uniquely at run time? | Yes: string → function → single code reference → following call, `count == 1` at every step, plus a call-site count check (§6). | `[STAT]` |
| 8 | Would a hook run before the first statement of `main_menu.tl`? | Yes by construction (the prefix is part of the chunk), if the hook is armed before the first load of that path in the process, because later loads come from a bytecode cache. Chunk name, thread and arming order are open. | `[STAT]` + `[TO VERIFY]` (M3, M4) |

## 2. M1: structure of the menu sources

Files read (all in `gui.zip` under `gui/menu/` unless noted): `main_menu.tl`, `main_page.tl`, `menu_icon_react_util.tl` and `.d.tl`, `main_menu_sizes.lua`, `main_menu.css.lua`, `progress_page.tl`, `load_game_page.tl`, `menu_util.tl`, `dialog_react_util.tl`, `savegame_react_util.d.tl`; `gui/main/react.lua`, `gui/main/builtin.lua`, `gui/main/main_mod_button_area.tl`.

### 2.1 Pages and recipes

- `MainMenu` (registered in `main_menu.tl`, exported as `defaultElem`) keeps a page `state` (initially `"Main"`). It imports the page recipes with `ug_require` and picks one by name: `Main`, `NewGame`, `NewGameOrMapSettings`, `LoadGame`, `Tutorial`, `Campaign`, `ModManager`, `Achievements`, `Settings`, `Credits`, `LicensePage`, `ProgressPage`. A page name outside this closed set falls through to `MainPage` (the recipe variable defaults to it) **[STAT]**.
- `MainPage` is registered in `main_page.tl` through `react.RegisterRecipe("MainPage", fn)`. Its recipe id comes from `api.gui.react.detail.makeRecipeId("MainPage")`; `react.GetRecipeId(recipeFn)` maps a recipe function back to its id **[STAT]**. `ProgressPage` is registered the same way (`progress_page.tl`) **[STAT]**.
- The page parameter type is `MenuPageParam<…>`: `{ commonParams, params }`. `commonParams` is built in `main_menu.tl` and contains `setPage(page, params)`, `showReleaseNotes`, `windowContainer`, `calloutContainerRef`, `setBlockedForModal`, `getDLCModState`, `triggerBackgroundEvent`, `triggerBackgroundEventBig` and `fadeIn` (`"FadeIn"`, `"Invisible"` or nil) **[STAT]**.

### 2.2 Recipe replacement in `react.lua`

- `RegisterRecipeInner` builds the wrapper that is returned to the caller. On every call the wrapper reads `_react.recipeReplace[recipeId]`; if set, the replacement is called instead of the original. The original function is stored in `_react.originalRecipeFn[recipeId]` **[STAT]**.
- `GloballyReplaceRecipeBeforeInitInternal(recipeFn, replacementFn)` writes the same table but only while `_react.recipeReplacementAllowed` is true (it logs a warning and ignores the call otherwise). A direct write to `_react.recipeReplace` does not consult that flag **[STAT]**. Which of the two the prior art uses and whether `_react` is visible to a `require`d file in the menu state is **[TO VERIFY]** (M4). `CallOriginalRecipe` refuses builtin recipes but not page recipes **[STAT]**.
- Recipe identity: the engine's react layer asserts when a node's recipe changes between draws (recorded by TPF3-MP; `menu_tile.md` §2.2). The replacement should return the original's tree wrapped, not swap recipes per frame **[STAT]** (prior art) / **[TO VERIFY]**.
- `_react` and `makeRecipeId` are not declared in the public `api/tealdef` files; they are internal to the privileged GUI state **[STAT]**.

### 2.3 Card grid of `MainPage`

- The page ends in `menu_icon_react_util.makePage(nil, nil, nil, nil, { floating children })`. The floating children are: the top bar (profile, edition text, Mod Hub management status on the left; settings, achievements, credits, quit icon buttons on the right) at `{0.5, 0.0}`; `startMenu` (edition logo plus `cardWrap`) at `{0.5, 0.5}`; the version string at `{1.0, 1.0}` **[STAT]**.
- `cardWrap` is a vertical box of two horizontal boxes (style classes `card-wrap`, `level1`, `level2`, `level2b`): row 1 = New Game card and a vertical box of Map Editor over Mod Hub; row 2 = a vertical box of Continue (or Quickstart Tutorial) over Load Game, and the Campaign card. Small cards carry `small-card` plus `top-right` or `bottom-left` **[STAT]**.
- Constructors: `menu_icon_react_util.makeCardButton(text, onClick, onAttention(x, y), tooltip, images, initialImageIndex, imageSwapOffsetSeconds?, displayDurationSeconds?, class?, extraChildren?, enabled?)`; the lower-level `CardButton` recipe takes `{ bottomComponent, onClick, onAttention, tooltip, images, initialImageIndex, imageSwapOffsetSeconds, displayDurationSeconds, class, extraChildren, localKey, enabled, clipper }`; `makeCardLabelBottomComponent(title, description, textRight, postTitleChild, mainTitleCard)`; `makePage(commonParams, text, back, centerItem, extra, campaignBriefingScreen?)`; `makeMainOuterCard(addSpacer, children)`; `makeTabAnalogue(headerChildren, bodyChildren)`; the module is a plain table obtained with `ug_require` **[STAT]** (`menu_icon_react_util.d.tl`).
- Layout constants (`main_menu_sizes.lua`, in the 1920 x 1080 layout units): `mainCardWidth` 1600, `mainCardHeight` 640 (width / 2.5), `mainMargin` 5, `mainPadding` 1, from which half cards are 794 x 314 and quarter cards 391 x 151.5; the page cards inside other menu pages use `baseCardWidth` 1646 and `baseCardHeight` 774. The numbers agree with MPFever's constants recorded in `menu_tile.md` §2.1 **[STAT]**.
- Consequence for the tile: adding a fifth card inside the grid would need a copy of `main_page.tl` (rejected, `menu_tile.md` §2.2). Wrapping the original's returned tree in an extra floating layout, as MPFever does, needs no copy of game code **[STAT]** for the types (recipes return `TreeNodeId`); the visual result at other resolutions is `M5`. **[HYPOTHESIS]** alternative: replace `menu_icon_react_util.makePage` (a field of a shared module table) with a wrapper that appends one floating child when called from the `MainPage` recipe; not recorded as used by any prior art, not tried.

### 2.4 Load flow and the start barrier (game's own)

- Continue and Quickstart Tutorial call `commonParams.setPage("ProgressPage", { saveGameId, mission, onMount })`, with `onMount = function() app.setWaitForStartReadyGame(); app.loadGame(id, false, details?) end`. `ProgressPage` runs `onMount` on its second step **[STAT]**.
- `ProgressPage` shows the progress and, when progress is 1 and `app.isWaitForStartReadyGame()` is true, a **Start Game** button whose click calls `app.startReadyGame()` **[STAT]**.
- `MainMenu` also switches to `ProgressPage` by itself whenever `app.getProgressMonitor():getTask()` is non-empty and the page is not already `ProgressPage` **[STAT]**. A load started by any other code therefore ends on the game's own page with the game's own Start button.
- `setPage` maps the target page to a mod-management mode: `Full` for `Main`, `LicensePage`, `ModManager`, `Achievements`, `Settings`, `Credits`; `Restricted` for `NewGame`, `NewGameOrMapSettings`, `LoadGame`, `Campaign`; **`Disabled` for any other name, including `ProgressPage`**. Leaving `Full` while mod management is busy opens a "Downloading Mods" dialog (Continue Anyway / Wait) **[STAT]**.
- `MainPage` calls `app.refreshMods()` on every mount **[STAT]**.

### 2.5 API available in the menu context

- `app` (`api/tealdef/app.d.tl`): `loadGame(saveId, isMapEditor, info?, isTutorialInit?)`, `setWaitForStartReadyGame()`, `isWaitForStartReadyGame()`, `startReadyGame()`, `getProgressMonitor()` (`getProgress()`, `getTask()`), `getSavegameInfo(saveId)` returning `Async<SaveGameData>`, `findAllSavegames(namespace)`, `SaveGameNamespace.getSavegame()`, `getUserDataFolder()`, `refreshMods()`, `stopGame()`, `saveGame`, `getUserProfile()` (with `getModRep()` used by the menu for the installed-mod list), `quit`, `restart`, `loadUserdata`/`saveUserdata`. The climate, economy and terrain-generator repositories under `app.res` are populated in the menu only **[STAT]** (`app.d.tl`).
- `api.modhub.*` (`api/tealdef/api/modhub.d.tl`): every function is marked "privileged api, not available to mods": `getBackendIDs`, `getBackendIdForSource`, `getUserInfo`, `getCapabilities`, `subscribeModAsync`, `unsubscribeModAsync`, `refreshAsync`, `restartModBackendAsync`, `setModManagementMode`, `getModSubscriptionState`, `getModInstallState`, `getInstalledMods`, `getModInstallInfo`, `getModManagementState`, `isInitialized`, `getModHubModIdForModId`, `stageSavegame`, `hasPendingSessionInvalidNotice` and others **[STAT]**.
- Page-level helpers used by the game's pages: `api.util.getAppConfig`, `api.util.setAppConfig`, `api.gui.musicPlayer`, `api.gui.backend.isInitialized`, `engine_react_util.useStepState` and `useStepStateTimer` (polling the engine every step) **[STAT]**.

### 2.6 Effects on the design in `menu_tile.md`

1. **Hook A is required.** There is no extension point in `gui/menu` (§1 row 2).
2. **The lobby must be drawn inside the replaced `MainPage`**, not on a page name of its own. A custom `setPage` name is treated as `Disabled` (no Mod Hub download) and falls through to `MainPage` anyway; of the pages that show the main card grid only the logical page `Main` gets `Full` mode (§2.4). (`menu_tile.md` §4.2, §4.6.)
3. **The start barrier needs a `ProgressPage` replacement.** Once the load begins, `MainMenu` leaves `MainPage` (task non-empty), so a lobby drawn in `MainPage` is unmounted and has no step callback; `ProgressPage` shows the game's own Start button, which calls `startReadyGame()` without waiting for `SESSION_START`. `ProgressPage` is a plain `RegisterRecipe` and can be replaced like `MainPage`: the replacement would hide or disable the Start button and poll the bridge for `SESSION_START` **[HYPOTHESIS]**, to be checked in M8. (`menu_tile.md` §4.5.)
4. **`app.refreshMods()` runs on every `MainPage` mount.** The statement in `menu_tile.md` §4.6 that MPFever's source never calls it "suggests that the engine refreshes by itself" is weaker than it looked: the game's own page refreshes on each mount. Whether a Mod Hub install becomes visible without another refresh is still M6.
5. **`ModManagementMode.Full` only on `Main`** also means the lobby page may start Mod Hub downloads while the logical page is `Main`, but the "Downloading Mods" dialog appears if the player leaves `Full` mode (e.g. the load starts) while a download is busy (§2.4).

## 3. M2: `lua_load` and the loading path in Ghidra

### 3.1 Chain from source file to the VM `[STAT]`

1. `UI::CMenuUI::CreateReactMenu(lua::Table const&, ResName const&, std::optional<SaveGameId> const&)` (RVA `0x6a0b30`) is the only code that references the string `gui/menu/main_menu.tl` (RVA `0x371aa30`, one reference). It creates a `lua::Loader`-backed react root for that resource name, sends events such as `setInitialGraphicsPreset`/`startupCheckGraphicsPreset` to it and, at the end, `mainMenuReady`. It can run more than once per process (return to the menu, UI restart) **[STAT]**; the number of calls is `[TO VERIFY]` (M9).
2. The loader's lambda (`framework/lua/Loader.cpp`, `MakeState::<lambda_8>::()::<lambda_1>`, RVA `0x30208b0`, assertion `false` at line 383) reads the file through the virtual file system and branches on the extension:
   - `.lua`: `luaL_loadbufferx(L, buffer, size, chunkname, mode)` directly;
   - `.tl`: if the global `tl` is nil it loads `base/tl.lua` first; then it calls `tl.load(source, chunkname)` with `pcall`. In `base/tl.lua` (`tl.load`, near line 13546) the transpiled Lua text is passed to Lua's `load(code, chunkname, mode, …)` **with the chunk name unchanged** **[STAT]**.
3. Lua's `load` is `luaB_load` (RVA `0x304cad0`). For a string argument it calls `luaL_loadbufferx` (RVA `0x3032ad0`) with the chunk name taken from argument 2 (default `=(load)`); for a function argument it calls `lua_load` with the reader `generic_reader` (RVA `0x304cf70`). `luaL_loadbufferx` wraps `lua_load` with the string reader (RVA `0x3031e60`) **[STAT]**.
4. **`lua_load`** is RVA `0x303d320`: `int lua_load(lua_State *L, lua_Reader reader, void *data, const char *chunkname, const char *mode)`, the Lua 5.2 signature. In the x64 calling convention the first four arguments are in `rcx, rdx, r8, r9` and `mode` is the fifth, on the stack (`luaB_load` stores it at `[rsp+0x20]` before the call, so the callee sees it at `[rsp+0x28]`). Its body initialises the zio reader (RVA `0x30416d0`), calls the protected parser (RVA `0x3042070`) and then sets the first upvalue to the globals table **[STAT]**.
5. After a successful load the Loader lambda dumps the resulting function with `lua_dump` (RVA `0x303cca0`, writer RVA `0x3027850` appending to a vector) and inserts the bytes into a global hash map keyed by the chunk path under a `SRWLOCK` (insert RVA `0x3026f70`, lookup RVA `0x3026d00`). A loader entry (RVA `0x30236e0`, one caller) calls the lookup before the file loader; on a hit it feeds the cached **bytecode** to `luaL_loadbufferx` **[STAT]** (order of lookup and load: `[HYPOTHESIS]`, from the call order in the loader entry). The map is in memory; no file write was seen in the insert function **[STAT]**.

Callers of `lua_load` (direct code references): `luaL_loadbufferx`, `luaL_loadstring` (RVA `0x3032dd0`), `luaL_loadfilex` (RVA `0x3032b00`, uses `fopen`/`getc`, not used for game content) and `luaB_load`: **four** **[STAT]**. The other three references reported by Ghidra lie in `.pdata` and `.rdata` and are unwind records, not code. Callers of `luaL_loadbufferx` (five): `lua::State::DoBuffer` (RVA `0x302b210`), the Loader lambda (`.lua` branch), the cache-hit path (RVA `0x3026d00`), `luaB_load`, and the `lua_debug` console (RVA `0x30541f0`) **[STAT]**.

### 3.2 What `lua_load` sees for `main_menu.tl` `[STAT]` / `[TO VERIFY]`

- First load in the process: the **transpiled Lua text** (not Teal), through `luaB_load` → `luaL_loadbufferx` → `lua_load` with the string reader; first byte is not `0x1B`.
- Later loads of the same path (another state, a UI restart, a second menu creation): the cached **bytecode** dumped from the function the first load produced. If the first load was prefixed, the prefix is part of that function and therefore of the cached bytecode, so it runs again in every state without any further hook activity **[STAT]**. Consequence: the hook must be armed before the first load of `main_menu.tl`; once the unprefixed bytecode is cached, a late hook cannot change it. A flag read at the first load stays in effect until the process ends **[HYPOTHESIS]** (to be confirmed in M9 by a second menu creation).
- Chunk name: it is passed through `tl.load` unchanged. The Loader builds it with a helper (RVA `0x2fec390`) that appends the resource path to the prefix `::/`; the form `::/gui/menu/main_menu.tl` is therefore likely **[HYPOTHESIS]**. The prior-art projects match on the suffix `gui/menu/main_menu.tl`; the resolver-independent hook should do the same, and M3 must log the exact string **[TO VERIFY]**.
- Thread: the menu state is driven from the main thread per prior art; not established here **[TO VERIFY]** (M3).

### 3.3 Anchors that are unique in this build `[STAT]`

| Anchor | Count | Where |
| :--- | :--- | :--- |
| string `reader function must return a string` (RVA `0x38b7018`) | 1 string, 1 code reference | `generic_reader` |
| `lea` of `generic_reader`'s address | 1 code reference (the second is the function's `.pdata` record) | `luaB_load`, at RVA `0x304cb95` |
| first `call rel32` after that `lea` (RVA `0x304cba2`, 13 bytes later) | 1 | `lua_load` |
| string `=(load)` (RVA `0x38b7040`) | 1 string, 1 reference | `luaB_load`, cross-check |
| string `Could no load file ` (sic, RVA `0x38b3d10`) | 1 string, 2 references | Loader lambda and cache-hit path |
| string `gui/menu/main_menu.tl` | 1 string, 1 reference | `CreateReactMenu` (optional anchor for menu (re)creation) |
| string `RegisterAppUsertypes` (exact, RVA `0x378fa18`) | 1 string, 1 reference | function RVA `0xdd0d80` |
| string `UI::CMenuUI::DoStep` (exact, RVA `0x371b490`) | 1 string, 1 reference | function RVA `0x6a2150` |

`RegisterAppUsertypes` takes five arguments: `lua::State&`, `UI::CMenuUI&`, `std::function<bool()> const&`, `bool` and `std::weak_ptr<bool const>` by value (read from the mangled RTTI names of its lambdas). TPF3-MP's description of the last parameter as a `shared_ptr` does not match this build **[STAT]**.

## 4. Assessment of the hook

| Option | Signature at the hook | What the detour does | Remarks |
| :--- | :--- | :--- | :--- |
| **A. `lua_load`** (as in `menu_tile.md` §3.2) | `(L, reader, data, chunkname, mode)` | If the chunk name ends with `gui/menu/main_menu.tl`, replace `reader` and `data` with a wrapper reader that returns the prefix statement once and then forwards to the original reader | Sees every chunk, including bytecode from the cache (skip when the first byte is `0x1B`, the prefix is already inside) and `luaL_loadfilex`, `luaL_loadstring` users. The wrapper's state must outlive the call only. Four direct callers |
| **A'. `luaL_loadbufferx`** | `(L, buff, size, chunkname, mode)` | If the chunk name matches and `buff[0] != 0x1B`, load a concatenation of prefix and source instead | Same coverage of the game's own loaders (it is what the Loader, the cache and `luaB_load` call). No reader wrapping; the combined buffer only has to live until the call returns because the parser copies the text. Five direct callers. Resolved from `luaB_load` through the `=(load)` string (the call before the mode-literal `lea`) **[HYPOTHESIS]** |
| B. `RegisterAppUsertypes` + running a chunk | five arguments, `weak_ptr` by value | see `menu_tile.md` §3.2 | Not needed for the tile |

Both A and A' put the prefix into the same function and therefore into the same bytecode cache entry. The prefix should end on the same line as the first statement (no newline) so that line numbers in error messages of the game file stay valid **[HYPOTHESIS]**. If the prefix's `require` fails, the prior art restores `_ug_filePathRequireStack` and `_currentModIdTr` (both are global names assigned by the engine's `require` machinery; the strings exist in the binary) **[STAT]**.

Performance and safety: the detour runs for every chunk of every Lua state on every thread (thousands of files at start-up, plus script updates). The fast path must be a suffix comparison on a short `const char*` with no allocation and no lock; no global state is mutated except an atomic "armed" flag. The detour must be reentrant. `noexcept` on the detour (`AGENTS.md` §3).

### 4.1 Does the injection run before the first statement of `main_menu.tl`?

**Yes by construction** [STAT]: the prefix is text inside the same chunk, before the file's own first statement. Conditions: (1) the hook is installed before the first load of that path in the process (the version-proxy loads `mf3_bridge.dll` before the game's entry point, `menu_tile.md` §3.1, while `CreateReactMenu` runs after engine start-up) **[TO VERIFY]** (M3); (2) the chunk name matches (§3.2) **[TO VERIFY]**; (3) `pcall` and `require` are reachable from the chunk in that state **[TO VERIFY]** (M4); the game's own files use `ug_require`, a global declared in `api/tealdef/main.d.tl`, and the engine's `require` support exists (`_ug_filePathRequireStack` strings) **[STAT]**.

## 5. What remains open for the local probes

| Probe | Question this note leaves open |
| :--- | :--- |
| M3 | exact chunk name string, thread id and time since start of the first load of `main_menu.tl`; first byte of the buffer; number of states in the menu; whether the hook is armed before the first load |
| M4 | whether `require "<modId>::/file.lua"`, `pcall`, `_react` and `package.loaded.io` are reachable from the prefix in the menu state; whether `_react.recipeReplace` can be written directly |
| M5 | rendering of a floating card at several resolutions; behaviour when the replacement wraps the original tree; the `makePage` wrapper alternative |
| M8 | whether a `ProgressPage` replacement can hide the Start button and keep polling; whether the menu state keeps running during the load |
| M9 | whether `CreateReactMenu` runs again after `app.stopGame` and whether the cached prefixed bytecode reappears (this note predicts it does) |

## 6. Resolver recipe (for `symbol_resolver`)

All steps fail closed (no hook) on any count other than the one stated; nothing here is a byte signature. An instruction decoder (Zydis, already a dependency) is needed for the rip-relative and call steps.

1. Find the one read-only string `reader function must return a string`.
2. Find the one function with a rip-relative reference to it (`generic_reader`).
3. Find the one function with a rip-relative `lea` of `generic_reader`'s entry (`luaB_load`; ignore `.pdata` records).
4. In that function, take the first `call rel32` after the `lea` (within a short distance); its target is `lua_load`.
5. Sanity: `lua_load` has exactly four direct callers in `.text`, and `luaB_load` also references the one string `=(load)`.
6. For variant A' take instead the call target that receives the same four leading arguments and is called from `luaB_load` before the `=(load)`/`generic_reader` branch (`luaL_loadbufferx`); require five direct callers.

The result is a candidate list of two functions at most, both inside the Lua library, so a build change that moves them leaves the chain intact as long as the library code (stock Lua 5.2.2, statically linked) is unchanged.
