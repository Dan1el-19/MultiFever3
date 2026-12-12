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

> Probes M5-M8 and the install check of the tile are scripted (group `M` of `tools/mf3_auto.ps1`, D-144): `docs/testing/MENU_AUTOMATION.md`.

## 2. In-Game Probes (`M3`, `M4`, `M9`, `M10`)

Status: **executed 2026-12-09** (one game instance, CI build of commit `e932253`, run `48187006178`; results in section 3). The procedures below are the plan as written before the run.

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
- Expected before the run (`[HYPOTHESIS]` from `docs/re_notes/menu_lua_load_40444.md` §3.2; **not what was observed**, see section 3.3: hits `#1` and `#2` both belong to the first menu creation, and the return from a world produced no further hit):
  - Hit `#1`: `first != 0x1b`, `action=injected`, `menu_tile install ...` logged once.
  - Hit `#2+` (after return to menu / UI reload): `first=0x1b`, `action=skipped_bytecode` (cached bytecode already embeds the prefix), and the embedded prefix runs again without double injection.

### Probe M10 — Coexistence check (hook perspective)

- Static / unit-tested `[STAT]`:
  - `activate_menu_tile_hook` refuses fail-closed (`Errc::Ambiguous`) if `mpfever_native.dll` is already loaded or if `lua_load` entry bytes start with `0xE9` / `0xFF 0x25`.
  - Logs `menu_tile WARNING: winhttp.dll found in game directory ...` if a local `winhttp.dll` proxy sits beside `TransportFever3.exe`.
- In-game verification: confirm clean GOG installation produces zero coexistence warnings and clean activation; coexistence with an external `winhttp.dll` proxy is tested only if the owner provides a test setup.

---

## 3. Probe Results (2026-12-09, `[GRA]`)

Test setup: GOG build 40444 (`TransportFever3.exe` SHA-256 `fdd723f5…`), CI artifact of commit `e932253` (`mf3_bridge.dll` SHA-256 `1e98c44d…`), `mod/mf3_menu` installed in the user `mods` folder and not enabled in any save. Each run was installed, collected and restored with `tools/mf3_dev.ps1`. The game was closed by closing its window (`WM_CLOSE`); every run ended with `Normal shutdown`.

| Probe | Status | Observed evidence | Design impact |
| :--- | :--- | :--- | :--- |
| M3 | PASS | armed before the first Lua state; chunk name `::/gui/menu/main_menu.tl`; first byte `0x6c`; 12 states, all on the arming thread; **two** loads of that chunk name per menu creation | suffix match is correct; the match is not unique (section 3.1) |
| M4 | PASS | all probed symbols visible; `require` of `mf3_menu_1::/mf3_menu.lua` succeeds with the mod not enabled in a save; `ping=OK:ipc_v1`; 0 global-assignment errors | no change to the symbols used by `menu_tile_prefix()`; `ug_require` fallback not needed |
| M9 | **FAIL** (menu stable; one install per menu creation not met) | `mf3_menu.install` ran twice on the first menu creation and not at all after the return from a world; no `skipped_bytecode` line | the Loader stub must be excluded (or `install` made idempotent) before a UI adapter exists; bytecode-cache path still unverified |
| M10 | PASS on a clean installation | no `WARNING`, `DISABLED` or `FAIL` line in any of the three `bridge.log` files; no `winhttp.dll` beside the executable | none; coexistence with a third-party proxy not tested in the game |

### 3.1 M3

```text
menu_tile ACTIVE (probe_m3): lua_load=0x303d320 luaB_load=0x304cad0 generic_reader=0x304cf70 call=0x304cba2 callers=4 tid=18304
probe_menu state #1: L=00000268A2821890 tid=18304 t_ms=15 mode=<null> first_chunk=function _(s) return s end
probe_menu state #12: L=00000268A483F0C0 tid=18304 t_ms=8734 mode=<null> first_chunk=function getBuildVersion() return "40444" end
menu_tile lua_load: hit=#1 L=00000268A483F0C0 tid=18304 t_ms=8750 rc=0 mode=<null> first=0x6c sz=79 has=1 action=probe_m3 chunk=::/gui/menu/main_menu.tl
menu_tile lua_load: hit=#2 L=00000268A483F0C0 tid=18304 t_ms=8828 rc=0 mode=t first=0x6c sz=29061 has=1 action=probe_m3 chunk=::/gui/menu/main_menu.tl
```

- `[GRA]` The `os.getenv` IPC and the `lua_load` hook were active before the first state was created. Menu start-up creates 12 Lua states (all within the 60 s probe window); the main menu itself is loaded in the last one.
- `[GRA]` Other `gui/menu/*.tl` modules load once each with `mode=t`. Only `main_menu.tl` is loaded twice under its own name.
- `[STAT]` The 79-byte chunk is the Loader's require stub. The executable holds the literals `local temp = require "` (22 bytes) and `" function data() return temp end` (33 bytes); with the 24-byte path `::/gui/menu/main_menu.tl` that is exactly 79. The stub is the outer chunk; the 29061-byte chunk is the transpiled module that the stub requires.

### 3.2 M4

```text
menu_tile ACTIVE (probe_m4): lua_load=0x303d320 luaB_load=0x304cad0 generic_reader=0x304cf70 call=0x304cba2 callers=4 tid=14356
menu_tile lua_load: hit=#1 ... mode=<null> first=0x6c sz=79 has=1 action=injected_m4 chunk=::/gui/menu/main_menu.tl
auto tid=14356: M4 env: pcall=function req=function ug_req=function print=function app=table api=table _react=table os=table pkg=table env_eq_g=true strict_mt=true
auto tid=14356: M4 react: detail=table makeRecipeId=table recipeReplace=table origFn=table allowed=true writable=true modhub=table
auto tid=14356: M4 os_ipc: io=nil getenv=function time=function clock=function ping=OK:ipc_v1 stack_n=1 modIdTr=nil
auto tid=14356: M4 require: OK type=table has_install=true
menu_tile lua_load: hit=#2 ... mode=t first=0x6c sz=29061 has=1 action=injected_m4 chunk=::/gui/menu/main_menu.tl
auto tid=14356: M4 os_ipc: io=nil getenv=function time=function clock=function ping=OK:ipc_v1 stack_n=2 modIdTr=
```

- `[GRA]` The prefix ran in both chunks, with identical `env` and `react` lines. Inside the module (hit `#2`) the require stack is one level deeper (`stack_n=2`) and `_currentModIdTr` is an empty string instead of `nil`.
- `[GRA]` `stdout.txt` carries the same lines under `MF3_M4` and no error. The menu opened and the "Load game" page worked.

### 3.3 M9

```text
menu_tile ACTIVE (inject): lua_load=0x303d320 luaB_load=0x304cad0 generic_reader=0x304cf70 call=0x304cba2 callers=4 tid=19444
2026-12-09T00:13:29.345Z menu_tile lua_load: hit=#1 ... mode=<null> first=0x6c sz=79 has=1 action=injected chunk=::/gui/menu/main_menu.tl
2026-12-09T00:13:29.350Z auto tid=19444: menu_tile install ok=false stage=preconditions reason=no_ui_adapter
2026-12-09T00:13:29.434Z menu_tile lua_load: hit=#2 ... mode=t first=0x6c sz=29061 has=1 action=injected chunk=::/gui/menu/main_menu.tl
2026-12-09T00:13:29.434Z auto tid=19444: menu_tile install ok=false stage=preconditions reason=no_ui_adapter
```

- Procedure: main menu, load a copy of a test save, start, return to the main menu without saving (`Main menu is ready` logged again at 00:14:56Z), close the game.
- `[GRA]` The whole run has exactly these two hits and two install lines. `stdout.txt` has no `MF3MENU` line, no global-assignment error and no `ERROR` line. The menu worked before and after the world.
- `[GRA]` **Two injections and two `install` calls per menu creation.** Harmless now (`install` stops at `no_ui_adapter`), but with a UI adapter the page recipes would be replaced twice.
- `[HYPOTHESIS]` The menu state survives while a world is loaded, which would explain why neither the stub nor the cached module ran again. The run cannot exclude a cached load under another chunk name that does not execute the prefix: `probe_menu` was off.
- Not performed: the language change. The top-bar icon buttons of the main menu did not react to synthetic clicks (also seen in M3, without any injection), so the UI rebuild path is open.

### 3.3a M9 re-run after the stub exclusion (2026-12-09, `[GRA]`)

CI artifact of head `f4df98c` (run `48195949319`), GOG build 40444, `mod/mf3_menu` installed and not enabled in any save, one instance, save copy, exit without saving, `tools/mf3_dev.ps1 restore` afterwards. Run B was driven by `tools/mf3_auto.ps1` (load save copy, `app.stopGame`, wait 30 s, quit). Run C (bytecode cache, language change) was not performed.

| Criterion | Run A (`menu_tile=1`, `probe_menu=1`) | Run B (`menu_tile=1`) |
| :--- | :--- | :--- |
| Hits per menu creation | 2 (`#1` stub `skipped_stub`, `#2` module `injected_m4`) | 2 (`#1` stub `skipped_stub`, `#2` module `injected`); none after the return from the world |
| Prefix executions | one `M4 env:` block | one `menu_tile install` line, none after the return |
| `ERROR` lines in `stdout.txt` | 0 | 0 (one unrelated `WARNING` about PDX SDK session tokens) |
| Shutdown | `Normal shutdown. Bye!` | `Normal shutdown. Bye!`, exit code 0, no crash dump |

- Result: **PASS** for one prefix execution per menu creation. The game reported `Main menu is ready` twice in run B and produced no further `lua_load` hit, consistent with the menu Lua state surviving a world load `[HYPOTHESIS]`. The bytecode-cache path (`first=0x1b`) and the UI language change remain unverified.

### 3.4 Follow-up

- Status: the stub exclusion is implemented (`kLoaderStubStart` in `game_bridge/include/mf3/bridge/menu_tile.hpp`, `PrefixReaderState::skipped_stub`, log action `skipped_stub`, counter `MenuTileStats::skipped_stub`) with unit cases in `tests/bridge/test_menu_tile.cpp` and `tests/bridge/test_menu_tile_hook.cpp`. Re-run result: section 3.3a (PASS). The re-run plan for M9 is `docs/testing/prompts/menu_tile_m9_retest.md`. `Get-KnownConfigKey` now lists `menu_tile` and `probe_menu`.
- Root cause of the double install `[STAT]` + `[GRA]`: the stub (79 bytes, hit `#1`, `mode=<null>`) is the outer chunk; running it calls `require`, which loads the 29061-byte module (hit `#2`, `mode=t`) under the same chunk name. Both received the prefix.

- Exclude the Loader stub from injection. Preferred: `menu_prefix_reader` passes a first block that starts with `local temp = require "` through unchanged (unit case in `tests/bridge/test_menu_tile.cpp`); the module chunk alone then carries the prefix, and M4 shows that every symbol it needs is available there. Alternative: make `mf3_menu.install` idempotent, which relies on both calls receiving the same module table (`[HYPOTHESIS]`, not checked).
- After that change, repeat M9 and look for the second menu creation with a probe that is not limited to the first 60 s, so that the bytecode-cache path can be confirmed or ruled out.
- Tooling: `Get-KnownConfigKey` in `tools/mf3_dev.ps1` does not list `menu_tile` or `probe_menu`, so `config` warns that they will be ignored although the bridge reads them.
