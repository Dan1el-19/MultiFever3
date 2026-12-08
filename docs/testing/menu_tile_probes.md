# Main-Menu `lua_load` Hook: Verification and Probes M3, M4, M9, M10 (`D-109`)

Scope: Task A of `docs/testing/prompts/menu_tile_bridge.md` — runtime resolution of Lua 5.2 `lua_load`, the `SafetyHookInline` detour behind `menu_tile=1` (and probe flag `probe_menu=1`), and the one-line prefix injected into `gui/menu/main_menu.tl`.

Tags: `[STAT]` static binary/source inspection or offline tool run; `[GRA]` observed in a running game; `[HYPOTHESIS]` inference pending in-game confirmation.

Both `menu_tile` and `probe_menu` default to `0` in `mf3\config.txt` (`D-109`). Every in-game run installs and restores the game directory through `tools/mf3_dev.ps1`, uses a save copy when loading a world (M9), and exits without saving.

---

## 1. Static and Offline Verification (`[STAT]`)

| Check | Result | Evidence | Tag |
| :--- | :--- | :--- | :--- |
| `resolve_lua_load_targets` on synthetic PE32+ images (`tests/bridge/test_menu_tile_resolver.cpp`) | PASS (6 cases) | happy path (4 callers including tail-jmp), invalid PE, missing/duplicate reader error string, ambiguous `generic_reader` / `luaB_load` / `LEA`, `=(load)` cross-check, missing/distant call, 3 and 5 callers | `[STAT]` |
| Portable suffix filter, mode guard, `PrefixReaderState` (`tests/bridge/test_menu_tile.cpp`) | PASS (6 cases) | suffix match on `gui/menu/main_menu.tl`, multi-block text injection, `0x1B` bytecode skip, empty/null-prefix pass-through, single-line prefix invariants (zero CR/LF) | `[STAT]` |
| Config flags `menu_tile` / `probe_menu` (`tests/bridge/test_config.cpp`) | PASS | both default off, only `=1` enables, independent, included in `any()` | `[STAT]` |
| Windows SafetyHook detour (`tests/bridge/test_menu_tile_hook.cpp`) | PASS (3 cases) | `Inject` prefixes text `main_menu.tl` and skips `0x1B` bytecode, binary-only `"b"` mode, and non-matching chunks; `ProbeM3` observes without mutation; `ProbeM4` injects M4 probe prefix; M10 fails closed when `lua_load` prologue starts with `0xE9` | `[STAT]` |
| Real Lua 5.2 strict-mode prefix execution (`tests/lua/test_menu_prefix.lua`) | PASS (4 cases) | both prefixes compile with `main_menu.tl` line 1/2 preserved (`debug.getinfo`), create zero globals under `base/init.lua`-equivalent `__newindex`, restore `_ug_filePathRequireStack` length and `_currentModIdTr` on `require` failure (including submodule load failure), and wire `env` into `install(env)` | `[STAT]` |
| `base/init.lua` require-stack mechanics (`base/content/base.zip`) | Verified | `_ug_filePathRequireStack` is a Lua table mutated with `table.insert`/`table.remove`; `_currentModIdTr` is explicitly exempted from the `_G` `__newindex` global guard (`base/init.lua:75-86,244`) | `[STAT]` |
| Offline `mf3_resolve_check.exe` on GOG build 40444 (`TransportFever3.exe`) | PASS (180 ms) | `lua_load=0x303d320 luaB_load=0x304cad0 generic_reader=0x304cf70 call=0x304cba2 callers=4` — matches `docs/re_notes/menu_lua_load_40444.md` §3.1/§3.3 exactly | `[STAT]` |

---

## 2. In-Game Probes (`M3`, `M4`, `M9`, `M10`)

Status: **pending in-game execution** (sequenced after the concurrent PR 69 / PR 66 local game test session completes; only one game instance may run at a time on the test PC).

### Probe M3 — Arming order, chunk name, thread, states (read-only)

- Config (`mf3\config.txt`):
  ```ini
  probe_menu=1
  ```
- Procedure: launch the game to the main menu, wait 10 s, exit without loading a world, run `tools\mf3_dev.ps1 restore`.
- Inspect `mf3\bridge.log` for:
  - `menu_tile ACTIVE (probe_m3): ...` (arming timestamp and tid before entry point)
  - `probe_menu state #K: ...` (number of Lua states created during menu start-up)
  - `menu_tile lua_load: hit=#1 ... first=0x.. sz=.. action=probe_m3 chunk=...` (exact `chunkname`, `tid`, `t_ms`, whether `first != 0x1b`, and `mode`)

### Probe M4 — Menu state globals, IPC, and `mf3_menu_1::/mf3_menu.lua` reachability (log-only prefix)

- Config (`mf3\config.txt`):
  ```ini
  menu_tile=1
  probe_menu=1
  ```
- Mod installation: install `mod/mf3_menu` via `tools/mf3_dev.ps1` (mod id `mf3_menu_1`, not enabled in any save).
- Procedure: launch to the main menu, wait 5 s, exit cleanly, run `tools\mf3_dev.ps1 restore`.
- Inspect `mf3\bridge.log` (`auto tid=...: M4 ...`) and `stdout.txt` (`MF3_M4 ...`) for:
  - `M4 env:` (`pcall`, `require`, `ug_require`, `print`, `app`, `api`, `_react`, `os`, `package`, `_ENV==_G`, `strict_mt`)
  - `M4 react:` (`api.gui.react.detail`, `makeRecipeId`, `_react.recipeReplace`, `originalRecipeFn`, `recipeReplacementAllowed`, `writable`)
  - `M4 os_ipc:` (`package.loaded.io`, `os.getenv`, `os.time`, `os.clock`, `ping=OK:ipc_v1`, `stack_n`, `modIdTr`)
  - `M4 require:` (and fallback `M4 ug_require:`): whether `mf3_menu_1::/mf3_menu.lua` resolves from the menu state, and if not, whether `_ug_filePathRequireStack` and `_currentModIdTr` stay intact
- Follow-up: if any symbol in `menu_tile_prefix()` differs from `[HYPOTHESIS]` (for example `ug_require` vs `require`, or `api`/`_react` visibility), adapt `menu_tile_prefix()` before re-testing `menu_tile=1` standalone.

### Probe M9 — Return from world and menu rebuild (hook perspective)

- Config (`mf3\config.txt`):
  ```ini
  menu_tile=1
  ```
- Procedure: launch to the main menu, load a **copy** of a save, exit back to the main menu without saving, optionally change UI language in Settings and revert, then exit and run `tools\mf3_dev.ps1 restore`.
- Expected (`[HYPOTHESIS]` from `docs/re_notes/menu_lua_load_40444.md` §3.2):
  - Hit `#1`: `first != 0x1b`, `action=injected`, `menu_tile install ...` logged once.
  - Hit `#2+` (after return to menu / UI reload): `first=0x1b`, `action=skipped_bytecode` (cached bytecode already embeds the prefix), and the embedded prefix runs again without double injection.

### Probe M10 — Coexistence check (hook perspective)

- Static / unit-tested `[STAT]`:
  - `activate_menu_tile_hook` refuses fail-closed (`Errc::Ambiguous`) if `mpfever_native.dll` is already loaded or if `lua_load` entry bytes start with `0xE9` / `0xFF 0x25`.
  - Logs `menu_tile WARNING: winhttp.dll found in game directory ...` if a local `winhttp.dll` proxy sits beside `TransportFever3.exe`.
- In-game verification: confirm clean GOG installation produces zero coexistence warnings and clean activation; coexistence with an external `winhttp.dll` proxy is tested only if the owner provides a test setup.

---

## 3. Probe Results Table (to be filled after in-game session)

| Probe | Status | Observed Evidence (`[GRA]`) | Design Impact |
| :--- | :--- | :--- | :--- |
| M3 | pending | — | confirms arming order, exact chunk name, menu thread and state count |
| M4 | pending | — | confirms/adapts prefix globals, `require` vs `ug_require`, `_react.recipeReplace` writability, and `os.getenv` IPC in menu state |
| M9 | pending | — | confirms `0x1B` bytecode-cache hit on menu re-creation and prefix re-execution |
| M10 | partial (`[STAT]`) | fail-closed on pre-hooked `lua_load` (`0xE9`/`0xFF 0x25`) and `mpfever_native.dll` verified in unit tests; clean-install warning check pending `[GRA]` | prevents silent double-injection on `lua_load` |
