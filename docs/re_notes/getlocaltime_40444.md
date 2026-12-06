# `api.util.getLocalTime` Time Source Analysis — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 and read-only scan of the GOG installation (`api/`, `base/`, `dlcs/`, `mods/`, loose files and `.zip` archives). No game execution, no binary modification, no hook code.
- **Scope:** `api.util.getLocalTime` Teal signature and return type, C++ implementation and time source in `TransportFever3.exe`, exhaustive caller audit across game scripts, `timeOfDayMode` lifecycle and `GameSetTimeOfDay` dispatch, evaluation of determinism options (a)/(b)/(c), runtime target resolution (`count == 1`, fail-closed), and hook contract. Incorporates threading, simulation-loop, and `CGameTime` findings from `docs/re_notes/thread_pools_40444.md` (PR 60) and `docs/re_notes/loop_state_ptr_40444.md` (PR 61), and existing `os.*` hook architecture from `docs/re_notes/lua_os_time_40444.md` (PR 19 / PR 37).
- **Note on RVAs and struct offsets:** All RVAs and struct offsets in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; every hook target is resolved at runtime with exact uniqueness (`count == 1`, fail-closed otherwise).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation or game files), `[GAME]` (prior in-game observations cited from `docs/re_notes/command_layer_40444.md` or `docs/re_notes/lua_os_time_40444.md`), `[HYPOTHESIS]`, `[TO VERIFY]`, `undetermined`.

---

## Summary Table

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | `api/tealdef` signature, return type, unit, and contradiction with TPF3-MP (`table(6 keys)` vs `os.date("*t", ...)`) | `api/tealdef/api/util.d.tl:154` declares `getLocalTime : function() : integer`. Calling `api.util.getLocalTime()` pushes a single Lua `number` (`LUA_TNUMBER = 3`, via `lua_pushinteger` `RVA 0x303d6b0`) containing **integer Unix epoch seconds** (`int64_t` seconds since `1970-01-01T00:00:00Z`). The TPF3-MP API dump's `table(6 keys)` refers to the **function object itself** (`type(api.util.getLocalTime) == "table"`), not its return value: the engine's LuaBridge registrar (`RVA 0xe595b0`) wraps every `api.util.*` function in a callable namespace table with **6 raw keys** (`__index`, `__newindex`, lightuserdata `0x6e7` [propget with `__doc__ = "() -> Number"`], lightuserdata `0x5e7` [propset], `__metatable = false`, and `__call`). | `[STAT]` |
| 2 | C++ function in exe: registration, time source, UTC vs local/DST, dependency on game settings | Unconditionally registered in `SetupCoreInterface` (`RVA 0xe84890`) via `RVA 0xe595b0` -> `__call` C closure `RVA 0xe7dd20` -> invoke body `RVA 0xe788c0`. Calls `MSVCP140.DLL::_Xtime_get_ticks` (unique IAT thunk `RVA 0x31d2a58`, `std::chrono::system_clock::now()`, 100-ns ticks since Unix epoch **UTC**) and performs exact signed division by `10,000,000` (`10^7`). **Despite its name, it returns UTC Unix seconds**, with **zero** timezone offset, **zero** DST adjustment, and **zero** dependency on game settings. Timezone conversion occurs downstream in callers (`os.date("*t", ...)` via `_localtime64`, or `api.util.formatTime(...)` via Boost.Locale). | `[STAT]` |
| 3 | Callers across `base/`, `dlcs/`, `mods/` (loose + `.zip`), `game_time.script.tl` thread/state, and `timeOfDayMode` storage | Exhaustive scan (744 loose files, 1,184 `.zip` archives) finds **2 runtime call sites** (both in `base/`, 0 in `dlcs/`, 0 in `mods/`): (1) `game_mechanics.zip::game_mechanics/game_time/game_time.script.tl:193` inside the simulation `update` callback (`game_time.gs.lua` registers only `updateScript` and `handleEventScript`, no `guiUpdate`), which runs on `"Simulation Thread"` (inline after PR 60) even during pause (`dt == 0.0f`); (2) `gui.zip::gui/main/pause_menu.tl:248` (`WallClock` React `onStep` on `Main Thread`, display only). `timeOfDayMode` is initialized at new-game creation from `modParams["gameTimeConfig.timeOfDayMode"]` (`base/mod.script.tl:731` -> `game_time_config.res`, default `"Dynamic"`), stored in ECS `ecs::component::GameScript::state` of `game_time.gs` (**persisted in `.sav` savegames** via `RVA 0x18eef0` / `RVA 0x19f490`), and mutated in-game by `ScriptingSendEvent("", "GameTime", "SetMode", ...)` (command type 27). | `[STAT]` |
| 4 | Determinism options (a) vs (b) vs (c) and least-invasive choice | **Option (a) is recommended** (post-call SafetyHook MidHook inside `RVA 0xe788c0` immediately after `CALL _Xtime_get_ticks`, returning `game_unix_time(updateCount) * 10,000,000`, scoped identically to PR 19 `os_hooks.cpp` and activated atomically with `_localtime64 -> _gmtime64`). Option (b) fails because `GameScript` `sendCommand` bypasses `CommandList::Add` and calls `apply_command` (`RVA 0x9ea530`) directly, while allowing local `GameSetTimeOfDay` mutates authoritative ECS `GameTime.timeOfDaySec` (`+0x38`) and revision/replication state. Option (c) requires both intercepting `SetMode` commands and mutating loaded savegame `GameScript` state, and still leaves third-party mods unhooked. | `[STAT]` |
| 5 | Runtime target resolution (`count == 1`, fail-closed) and hook contract | Every resolution step from `"getLocalTime"` -> `SetupCoreInterface` -> registration function -> `__call` closure -> invoke body -> `CALL MSVCP140.DLL::_Xtime_get_ticks` is verified to yield **exact `count == 1`** on build 40444 with zero hardcoded RVAs, offsets, or AOBs. Recommended post-call MidHook at `site + 5` (`RVA 0xe7894a`, `MOV RCX, RAX`) overwrites 13 B (5 B near JMP) or 16 B (14 B far JMP) with **0 RIP-relative relocations**, **0 branches**, and **0 `ctx.rip` redirection**. | `[STAT]` |

---

## 1. `api/tealdef` Signature and Resolution of the TPF3-MP Contradiction

### 1.1 Official Teal Declaration

In the GOG build-40444 installation (`C:\GOG Games\Transport Fever 3\api\tealdef\api\util.d.tl:152-159`) `[STAT]`:

```teal
	--- Get the local real time of the user machine
	--- @return the time
	getLocalTime : function() : integer

	--- Formats given time
	--- @param time the time to format
	--- @return string with formatted time
	formatTime : function(time : integer) : string
```

No unit is stated in the Teal docstring, but both the binary implementation (§2.2) and the two callers (`os.date("*t", api.util.getLocalTime())` and `api.util.formatTime(api.util.getLocalTime())`) establish that the return value is an **integer Unix timestamp in whole seconds** (`time_t`) `[STAT]`.

### 1.2 Why TPF3-MP's API Dump Reports `getLocalTime : table(6 keys)`

The contradiction between TPF3-MP's API dump (`getLocalTime : table(6 keys)`) and `game_time.script.tl:193` (`os.date("*t", api.util.getLocalTime())`) is fully resolved `[STAT]`:

- Urban Games' LuaBridge API binder does **not** bind `api.util.*` entries as bare Lua functions (`LUA_TFUNCTION`). Instead, each API entry is registered by its per-function template (`RVA 0xe595b0` for `getLocalTime`) using `beginNamespace` (`RVA 0xc77b80`), which creates a **callable Lua table** so that `__doc__` metadata can be exposed as a property alongside `__call` `[STAT]`.
- Exact raw keys inserted into the `api.util.getLocalTime` table by `RVA 0xc77b80` and `RVA 0xe595b0` (**exact count = 6**):
  1. `"__index"` -> LuaBridge `indexMetaMethod` (`RVA 0xc86750`)
  2. `"__newindex"` -> LuaBridge `newindexMetaMethod` (`RVA 0xc87140`)
  3. lightuserdata `0x6e7` (LuaBridge `propget` subtable via `rawsetp` `RVA 0x303db50`, holding the `"__doc__"` getter returning `"() -> Number"` built by `RVA 0xdc8170`)
  4. lightuserdata `0x5e7` (LuaBridge `propset` subtable via `rawsetp` `RVA 0x303db50`, holding the read-only `"__doc__"` guard)
  5. `"__metatable"` -> `false` (`lua_pushboolean(L, 0)`)
  6. `"__call"` -> C closure `RVA 0xe7dd20` (with 1 upvalue: a 1-byte functor userdata whose metatable defines `"__gc"` -> `RVA 0xdb2d10`)
- An automated API dumper inspecting `type(api.util.getLocalTime)` and counting `pairs(api.util.getLocalTime)` therefore observes **`table` with 6 keys** — the callable wrapper table itself.
- **Invoking** `api.util.getLocalTime()` triggers `"__call"` (`RVA 0xe7dd20` -> `RVA 0xe788c0`), which pushes a single Lua **`number`** (`LUA_TNUMBER = 3`, via `lua_pushinteger` `RVA 0x303d6b0`, storing `(double)(int64_t)seconds`, exact for all timestamps within ±2^53 seconds) `[STAT]`. That single numeric return value is what `os.date("*t", ...)` and `api.util.formatTime(...)` consume.

---

## 2. C++ Implementation in `TransportFever3.exe`

### 2.1 Registration in `SetupCoreInterface` (`RVA 0xe84890`)

- The string `"getLocalTime"` occurs **once** in the binary (`RVA 0x3791c90`, exact NUL-terminated length 13), adjacent to neighboring `api.util` names in `.rdata`: `"formatGameTime"`, `"formatDate"`, **`"getLocalTime"`**, `"time"`, `"formatTime"`, `"formatKMB"`, `"getRainbowColors"`, ..., `"getApplicationTime"` `[STAT]`.
- `"getLocalTime"` has **1 xref** in `.text`: `LEA RDX, [0x143791c90]` at `RVA 0xe86649` inside `SetupCoreInterface` (`RVA 0xe84890`, anchored by its unique profiler string `"SetupCoreInterface"` at `RVA 0x3791a18`) `[STAT]`.
- `SetupCoreInterface` has **6 direct callers** covering both simulation (`GameScript`) and GUI Lua states (including `lua_loader_factory::MakeLoaderWithApiType` `RVA 0xc6ff90`, `RVA 0xc70610`, `RVA 0xc7ae40`, `RVA 0x1099c80`, `RVA 0x693420`, `RVA 0x699140`). Zero conditional branches skip across `RVA 0xe86649`: **`api.util.getLocalTime` is registered unconditionally** in every `SetupCoreInterface` Lua state (unlike `api.util.getApplicationTime` at `RVA 0xe86b16`, which is gated behind the GUI flag) `[STAT]`.
- At `RVA 0xe86675`, `SetupCoreInterface` calls `RVA 0xe595b0` (exact caller count = **1**), which registers C closure `RVA 0xe7dd20` as `"__call"`. `RVA 0xe7dd20` extracts the 1-byte upvalue and executes a single unconditional tail jump (`JMP 0x140e788c0` at `RVA 0xe7dd5c`) into the implementation body `RVA 0xe788c0` (exact caller/jump-in count = **1**) `[STAT]`.

### 2.2 Time Source, Unit, UTC vs Local, and Settings Independence (`RVA 0xe788c0`)

Control flow of `int getLocalTime_impl(lua_State* L [RCX])` (`RVA 0xe788c0`, size 385 B) `[STAT]`:

```text
getLocalTime_impl(lua_State* L [RCX]):
  // LuaBridge call-stack guard (saves top/ref if lua_checkstack(L, 1))
  int64_t ticks = MSVCP140.DLL::_Xtime_get_ticks();         // RVA 0xe78945 -> IAT thunk RVA 0x31d2a58
  int64_t seconds = ticks / 10'000'000;                     // RVA 0xe7894a..0xe78968 (signed magic mulh + shift 23)
  LuaResult err = push_int64(L, seconds);                   // RVA 0xe78973 -> RVA 0xe88330 -> lua_pushinteger (0x303d6b0)
  // restore guard; if err != 0 raise Lua error
  return 1;
```

Verified properties `[STAT]`:
1. **Exact import:** `MSVCP140.DLL::_Xtime_get_ticks` (IAT slot `RVA 0x36b6700`, single `JMP qword ptr [RIP+disp32]` thunk `RVA 0x31d2a58`, 79 total callers across the binary). This is MSVC STL's implementation of `std::chrono::system_clock::now().time_since_epoch().count()`, returning signed 64-bit **100-nanosecond ticks since `1970-01-01T00:00:00Z` (UTC)** (backed internally in `MSVCP140.DLL` by `GetSystemTimePreciseAsFileTime` / `GetSystemTimeAsFileTime`). No other time import (`_time64`, `_localtime64`, `_mktime64`, `GetLocalTime`, `GetSystemTime`, `GetTimeZoneInformation`) is called anywhere inside `RVA 0xe788c0`.
2. **Exact unit:** The compiler-emitted magic multiplication at `RVA 0xe7894a..0xe78968` (`IMUL` with `-0x29406b2a1a85bd43` / `0xd6bf94d5e57a42bd`, `ADD RDX, RCX`, `SAR RDX, 0x17`, sign-bit add) computes exact signed division by **`10,000,000` (`10^7`)**, matching `std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count()` (or `std::chrono::system_clock::to_time_t`). The unit is **whole seconds**.
3. **UTC vs local time / DST:** **UTC only.** `api.util.getLocalTime()` applies **no** timezone offset and **no** DST conversion despite its name and Teal docstring. Timezone and DST conversion occur exclusively in callers:
   - `game_time.script.tl:193` passes the returned UTC timestamp to Lua's `os.date("*t", t)` (no `"!"` prefix), which calls CRT `_localtime64` to convert UTC to local civil hour/minute/second.
   - `gui/main/pause_menu.tl:248` passes the returned UTC timestamp to `api.util.formatTime(t)` (`RVA 0xe7dd70` -> `RVA 0xe78a50` -> `RVA 0x308da00`), which formats `time_t` using a `std::ostringstream` imbued with the user's locale (`RVA 0x308dbe0`) and Boost.Locale `as::time` (`RVA 0x3090e50`).
4. **Dependency on game settings:** **None.** `RVA 0xe788c0` reads zero game globals, zero ECS components, and zero config settings.

### 2.3 Related `api.*` Wall-Clock Functions Observed During Audit

For completeness, two neighboring wall-clock functions appeared in the script scan `[STAT]`:
- **`api.util.getApplicationTime()`** (`RVA 0xe86b16` -> `RVA 0xe7e130` -> `RVA 0xe799e0`): reads application-uptime microseconds from `*(int64_t*)(app_singleton + 0xe0)` (`RVA 0x2751500`) as `double` seconds. Registered only for GUI states (66 script hits across `base/`, all in React GUI / HUD / animations; 0 simulation-state effects).
- **`api.type.Date.now()`** (`api/tealdef/api/type.d.tl:997`, registered in `RVA 0x12fc7d0` via `"now"` at `RVA 0x379e698`): called in only 2 GUI locations (`gui/main/pause_menu.tl:248` alongside `getLocalTime`, and `gui/menu/paradox_react_util.tl:148`). Zero simulation callers; its internal CRT/Win32 time source was not traced further (`undetermined`, out of scope).

---

## 3. Exhaustive Script Caller Audit and `timeOfDayMode` Lifecycle

### 3.1 Full Installation Scan (`base/`, `dlcs/`, `mods/`, `api/`)

A read-only scan of the entire GOG build-40444 installation covered **744 loose text/script files** and **1,184 `.zip` archives** (`api/`: 16 loose / 0 zips; `base/`: 611 loose / 1,092 zips; `dlcs/` [`urbangames_deluxe_upgrade_pack`, `urbangames_preorder_pack`]: 9 loose / 9 zips; `mods/` [`release`]: 96 loose / 82 zips) `[STAT]`:

| # | Location | Context / Thread | Usage | Simulation Impact |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `api/tealdef/api/util.d.tl:154` | Type definition | `getLocalTime : function() : integer` | Declaration only |
| 2 | `base/content/game_mechanics.zip::game_mechanics/game_time/game_time.script.tl:193` | **Simulation** `update` callback (`ecs::GameScriptSystem::Update`, `"Simulation Thread"` after PR 60) | `if gameTimeState.timeOfDayMode == "Local" then local date = os.date("*t", api.util.getLocalTime()); api.cmd.sendCommand(api.cmd.makeGameSetTimeOfDayCmd(60 * (60 * date.hour + date.min) + date.sec))` | **Mutates authoritative ECS `GameTime.timeOfDaySec` (`+0x38`)** via `apply_command` (`GameSetTimeOfDay`, type 18), including during pause (`dt == 0.0f`) |
| 3 | `base/content/gui.zip::gui/main/pause_menu.tl:248` | **GUI** React recipe `WallClock` (`react.onStep` on `Main Thread`) | `api.util.formatDate(api.type.Date.now(), FULL) .. " " .. api.util.formatTime(api.util.getLocalTime())` | **None** (pause-menu clock label only) |
| — | `dlcs/` and `mods/` | All files & `.zip` archives | **0 hits** | None |

### 3.2 Execution Context of `game_time.script.tl` and `GameSetTimeOfDay` Dispatch

1. **Simulation state only (no `guiUpdate`):** `base/content/game_mechanics.zip::game_mechanics/game_time/game_time.gs.lua` registers only `updateScript = "game_time.script@update"` and `handleEventScript = "game_time.script@handleEvent"`; `guiUpdateScript` and `guiHandleEventScript` are commented out `[STAT]`.
2. **Thread and cadence (incorporating PR 60 and PR 61):**
   - `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) is invoked from `GameSim::Step` (`RVA 0x159b20`) on `"Simulation Thread"` both on every active simulation step (`dt = 0.2f`) and **once per `200 ms` batch during pause (`dt = 0.0f`)** (PR 61 §1.4) `[STAT]`.
   - With PR 60's 1-worker `"GameScriptSystem Pool"` active (`docs/re_notes/thread_pools_40444.md` §2.1, §5.1), `game_time.script.tl`'s `update` runs **inline on `"Simulation Thread"`** in strict ordered-map order `[STAT]`.
   - **Pause nuance:** Unlike `"Automatic"` mode (`game_time.script.tl:198`, guarded by `if dt > 0 then`), `"Local"` mode (`game_time.script.tl:192-196`) has **no `dt > 0` guard**. In `"Local"` mode, `api.util.getLocalTime()` and `makeGameSetTimeOfDayCmd` execute at ~5 Hz **even while the game is paused** `[STAT]`.
   - Note that line 190 (`math.randomseed(entity + gameTimeComponent.gameTime)`) seeds RNG deterministically for `"Dynamic"` mode and weather, so `"Dynamic"`, `"Automatic"`, and `"Constant"` modes do not read wall-clock time `[STAT]`.
3. **Command dispatch bypasses `CommandList::Add`:**
   - Inside `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`), commands queued by `api.cmd.sendCommand(...)` are stored in the script's command vector (`entry+0xa8..+0xb0`) and flushed immediately via the `std::function<void(Command&)>` at `GameScriptSystem+0x50` (`GameState::GameState::<lambda_1>::_Do_call`, `RVA 0x269640`), which calls **`apply_command` (`RVA 0x9ea530`) directly** `[STAT]`.
   - These script-emitted commands **never pass through `CommandList::Add` (`RVA 0x9db1c0`)** (confirming the `[GAME]` finding in `docs/re_notes/command_layer_40444.md` §1) `[STAT]` / `[GAME]`.
   - In `apply_command` (`RVA 0x9ea530` -> switch `RVA 0x9dfb80` -> case 18 at `RVA 0x9e013a`), `GameSetTimeOfDay` (command type 18) calls `FUN_140bb62a0(engine, worldEntity, timeOfDaySec)`, which brackets the write `*(int32_t*)(GameTime + 0x38) = timeOfDaySec` with `ecs::Engine::NoteComponentAboutToBeChanged` (`RVA 0x2be46e0`) and `ecs::Engine::NoteComponentChanged` (`RVA 0x2be48c0`) `[STAT]`. That mutates authoritative ECS state, increments the `GameTime` component revision, and appends an ECS replication delta (and `FUN_140159da0` snapshots `timeOfDaySec` into `timeOfDaySec0` at `+0x30` at the start of every `GameSim::Step` batch, PR 61 §1.4) `[STAT]`.

### 3.3 Origin and Persistence of `timeOfDayMode`

`timeOfDayMode` is **savegame / world state**, not a local client setting `[STAT]`:

1. **New-game creation:** `base/mod.json:591-606` defines mod parameter `"gameTimeConfig.timeOfDayMode"` (`defaultIndex = 0` -> `"Dynamic"`; options: `Dynamic`, `Continuous`, `Local Time`, `Morning`, `Day`, `Evening`, `Night`). `gui/menu/new_game_or_map_settings_page.tl:628` passes it into base mod params, and `base/mod.script.tl:715-731` maps index `1 -> "Dynamic"`, `2 -> "Automatic"`, `3 -> "Local"`, `4..7 -> "Constant"` onto `::/game_mechanics/game_time/game_time_config.res` (default `"Dynamic"`).
2. **First `update()` initialization:** `game_time.script.tl:18` copies `gameTimeConfig.timeOfDayMode` into `gameTimeState.timeOfDayMode` and stores it via `state:set(gameTimeState)` in the **`ecs::component::GameScript::state`** component (offset `+0x48` in `ecs::component::GameScript`, size `0x98` B, registered in `RVA 0x1899fd0`).
3. **Savegame persistence:** `ecs::ComponentManager::Load<ecs::component::GameScript>` (`RVA 0x18eef0` -> `RVA 0x1a81a0` -> `RVA 0x19f490`) explicitly serializes and deserializes `ecs::component::GameScript::state` (`+0x48`, Lua value table via `RVA 0x1a0990`) into `.sav` files `[STAT]`. Therefore, a savegame created or saved in `"Local"` mode loads with `timeOfDayMode == "Local"` on every peer.
4. **In-game changes:** `gui/game_bar/game_bar_widgets.tl:416-495` (`CalendarEditorTimeOfDayControl`) reads `gameScript.state.timeOfDayMode` and sends `api.cmd.makeScriptingSendEventCmd("", "GameTime", "SetMode", { mode = newStateMode })` (command type 27, which goes through UI `CommandList::Add` -> lockstep -> `game_time.script.tl:273`).

---

## 4. Evaluation of Determinism Options: (a) vs (b) vs (c)

### 4.1 Comparison Matrix

| Criterion | (a) MidHook on `_Xtime_get_ticks` call inside `getLocalTime` *(Recommended)* | (b) Keep `"Local"` local & block `makeGameSetTimeOfDayCmd` | (c) Force a mode other than `"Local"` in session |
| :--- | :--- | :--- | :--- |
| **Stops `game_time.script.tl` divergence in `"Local"` mode (including pause)** | **Yes.** Both peers receive identical deterministic UTC Unix seconds derived from `updateCount` (frozen during pause). | **Broken / high complexity.** Script `sendCommand` bypasses `CommandList::Add` and calls `apply_command` directly (`RVA 0x269640`). Blocking `GameSetTimeOfDay` in `apply_command` breaks `"Dynamic"`, `"Automatic"`, UI slider, and mission scripts (`mission/tasks/utility/time_of_day.tl:43`) unless also inspecting Lua state. Leaving it local diverges authoritative ECS `GameTime.timeOfDaySec` (`+0x38`), revisions, replication deltas, and saves. | **Partial.** Requires intercepting `ScriptingSendEvent("GameTime", "SetMode", {mode="Local"})` **and** patching `ecs::component::GameScript::state` on every world load whose `.sav` was saved with `timeOfDayMode == "Local"`. |
| **Protects third-party mods calling `api.util.getLocalTime()`** | **Yes** — all simulation scripts and mods calling `api.util.getLocalTime()` are automatically deterministic. | **No.** Any mod calling `api.util.getLocalTime()` still diverges. | **No.** Any mod calling `api.util.getLocalTime()` still diverges. |
| **Preserves `pause_menu.tl:248` (`WallClock`) real wall-clock time** | **Yes.** `WallClock` runs via `react.onStep` on `Main Thread`, outside `UseFunctionAndCallScriptCreateParamFn` and outside `GameSim::Step`, so the hook passes through untouched. | Yes. | Yes. |
| **Mutates user's savegame state** | **No.** Savegame retains `"Local"` unchanged; single-player reload behaves normally. | No (if blocked), or diverges saves (if left local). | **Yes** — overwriting `GameScript.state.timeOfDayMode` persists into any save taken during the session. |
| **Invasiveness / binary surface** | **Minimal:** 1 SafetyHook MidHook inside `RVA 0xe788c0` (0 RIP-relative relocations in Option A1a), reusing PR 19 `os_hooks.cpp` infrastructure. Does not hook `MSVCP140.DLL` globally (79 callers unaffected). | High: requires hooking `apply_command` / `FUN_140bb62a0` and reading `GameScript` state from C++. | Medium-high: requires both lockstep command filtering (type 27) and Lua/ECS state mutation on world load. |
| **Critical dependency** | **Must be coupled with PR 19's `_localtime64 -> _gmtime64` hook** (see §4.2). | — | — |

### 4.2 Coupling with PR 19 (`os_hooks.cpp`), PR 60 (`thread_pools_40444.md`), and PR 61 (`loop_state_ptr_40444.md`)

1. **Mandatory atomic coupling with PR 19 `_localtime64 -> _gmtime64`:**
   - Because `api.util.getLocalTime()` returns **UTC** seconds and `game_time.script.tl:193` feeds that value to `os.date("*t", api.util.getLocalTime())`, hooking `getLocalTime` alone would still diverge across peers in different timezones or DST states unless `os.date`'s `_localtime64` call is also redirected to `_gmtime64` (UTC).
   - Therefore, the `getLocalTime` hook must live inside PR 19's `os_hooks` activation unit (all-or-nothing fail-closed: failure to resolve or enable `getLocalTime` aborts `os_time` activation and forces fail-closed, matching `AGENTS.md` §2.3 and `os_hooks.cpp`).
2. **Time formula consistency (`api.util.getLocalTime() == os.time()`):**
   - Returning `static_cast<uint64_t>(game_unix_time(counter)) * 10'000'000ULL` (where `game_unix_time(counter) = kGameEpochUnix + (counter * kGameMsPerUpdate) / 1000` from `game_bridge/include/mf3/bridge/os_time.hpp`, `kGameEpochUnix = 1704067200` = `2024-01-01T00:00:00Z`) keeps `api.util.getLocalTime()` strictly equal to `os.time()` in simulation callbacks, matches the real-world invariant that both return Unix UTC seconds, stays constant across save/reload (independent of session `world_nonce`), and stays frozen during pause (`updateCount` does not advance when `steps == 0`).
   - Overflow check: `kMaxCivilUnix = 32,535,215,999` (`3000-12-31T23:59:59Z`); `32,535,215,999 * 10,000,000 = 3.2535e17 < INT64_MAX (9.223e18)` — zero signed 64-bit overflow risk for any plausible `updateCount` `[STAT]`.
3. **Thread & callback scoping with PR 60 + PR 61:**
   - **Immediate integration (PR 19 / PR 37):** Gate the hook on `active_counter(ctx.rsp)` (the exact same thread-local callback-stack check used by `kClock`, `kTime`, `kMktime`, `kLocal`, `kStrftime` in `os_hooks.cpp`). Because `game_time.script.tl`'s `update` runs inside one of the 9 hooked `UseFunctionAndCallScriptCreateParamFn` callbacks, it is always covered; `pause_menu.tl:248` (`WallClock`, `react.onStep` on `Main Thread`) runs outside `UseFunctionAndCallScriptCreateParamFn` and therefore passes through to real wall-clock time `[STAT]` (`[TO VERIFY]` in-game).
   - **Post-PR 60 + PR 61 upgrade:** With PR 60's 1-worker `"GameScriptSystem Pool"` and PR 61's `GameSim::Step` hook (`CGameTime::GetUpdateCount(active_cgt)` + `StartGameSim`/`StopGameSim` lifecycle), **100% of simulation script callbacks execute sequentially on `"Simulation Thread"` inside `GameSim::Step`**. Scoping the hook to `"Simulation Thread"` (inside `GameSim::Step` / `active_counter`, using the exact per-step `updateCount = U + 1 .. U + steps` at `2x`/`4x` speed) eliminates any stale-counter drift across multi-step batches and guarantees that even mod `guiUpdate` callbacks on `Main Thread` can remain untouched if desired `[STAT]`.

---

## 5. Runtime Target Resolution Method (Exact `count == 1`, Fail-Closed)

Every step below uses only PE `.pdata` unwind bounds, non-executable `.rdata` exact NUL-terminated string scans, PE Import Directory lookup, and Zydis instruction decoding (matching `game_bridge/src/symbol_resolver.cpp`). Every step was verified directly on the raw PE image of build 40444 to produce **exact `count == 1`**. Any step returning `count != 1` must fail closed (`NotFound` / `Ambiguous`). No RVAs, struct offsets, or byte signatures appear in runtime code.

### Step-by-Step Chain

1. **Locate `"getLocalTime"` in non-executable sections (exact NUL-terminated match):**
   - Build 40444 count: **`1`** (`RVA 0x3791c90`) `[STAT]`.
2. **Locate `"__call"` in non-executable sections (exact NUL-terminated match):**
   - Build 40444 count: **`1`** (`RVA 0x3783ce8`) `[STAT]`.
3. **Find RIP-relative `LEA` xrefs to `"getLocalTime"` in `.text` and map to enclosing `.pdata` function:**
   - Build 40444 count: **`1`** xref (`site_lea = RVA 0xe86649`) -> **`1`** function (`F_setup_core = RVA 0xe84890`, `SetupCoreInterface`) `[STAT]`.
   - *Optional cross-check:* `F_setup_core` also contains the unique RIP-relative `LEA` xref (`RVA 0xe848d0`) to unique string `"SetupCoreInterface"` (`RVA 0x3791a18`, count = **`1`**) `[STAT]`.
4. **Locate the `getLocalTime` registration function `F_reg` from `site_lea`:**
   - Zydis-decode forward inside `F_setup_core` starting at `site_lea`, stopping at the next RIP-relative `LEA` targeting a non-executable section string (the start of the next API entry's registration block; `RVA 0xe86699` in build 40444).
   - Collect all unique direct `CALL rel32` targets in that window (5 calls, 4 unique targets in build 40444: `std::string` ctor, `F_reg`, `std::string` dtor, `std::vector` dtor) and filter to targets whose `.pdata` body contains a RIP-relative `LEA` xref to `"__call"` (Step 2).
   - Build 40444 filtered count: **`1`** -> `F_reg` (`RVA 0xe595b0`, `.pdata` `[0xe595b0, 0xe59e4d)`, exact caller count across `.text` = **`1`**) `[STAT]`.
5. **Locate the `"__call"` C closure `F_closure` inside `F_reg`:**
   - Zydis-scan `F_reg`'s `.pdata` body for all RIP-relative `LEA` instructions targeting `.text` (function entries in `.pdata`) and for the RIP-relative `LEA` targeting `"__call"`.
   - Build 40444 counts inside `F_reg`: exact **1** `LEA` to `"__call"` (`RVA 0xe5981b`) and exact **2** `LEA`s to `.text` (`RVA 0xe59787 -> 0xdb2d10` [`__gc`] and `RVA 0xe597eb -> 0xe7dd20` [`__call` closure]).
   - Select the nearest `.text`-targeting `LEA` preceding `LEA "__call"` (or verify `count == 1` for `.text`-targeting `LEA`s between `LEA "__gc"` and `LEA "__call"`).
   - Build 40444 result: **`1`** -> `F_closure` (`RVA 0xe7dd20`, `.pdata` `[0xe7dd20, 0xe7dd61)`, 65 B) `[STAT]`.
6. **Locate the implementation body `F_impl` from `F_closure`:**
   - Zydis-scan `F_closure`'s `.pdata` body for unconditional tail `JMP rel32` (`E9`) instructions targeting a `.pdata` function entry.
   - Build 40444 count: **`1`** (`RVA 0xe7dd5c`) -> `F_impl` (`RVA 0xe788c0`, `.pdata` `[0xe788c0, 0xe78a41)`, 385 B) `[STAT]`.
   - *Cross-check:* Verify `F_impl` has exact direct `CALL`/`JMP` reference count **`1`** across `.text` (from `F_closure`) `[STAT]`.
7. **Locate `MSVCP140.DLL::_Xtime_get_ticks` IAT thunk via PE Import Directory:**
   - Locate import `_Xtime_get_ticks` (from `MSVCP140.DLL`) in the PE Import Directory -> count = **`1`** (IAT slot `RVA 0x36b6700`) `[STAT]`.
   - Scan `.text` for `JMP qword ptr [RIP + disp32]` (`FF 25`) targeting that IAT slot -> count = **`1`** (`F_xtime_thunk = RVA 0x31d2a58`) `[STAT]`.
8. **Locate the unique `CALL _Xtime_get_ticks` site inside `F_impl`:**
   - Zydis-scan `F_impl`'s `.pdata` body for direct `CALL rel32` targeting `F_xtime_thunk` (or indirect `CALL qword ptr [RIP+disp32]` targeting the IAT slot directly, for future compiler robustness).
   - Build 40444 count: **`1`** (`site_xtime_call = RVA 0xe78945`, 5 B `CALL rel32`) `[STAT]`.
   - **Recommended hook address (Option A1a):** the very next instruction decoded by Zydis immediately after `site_xtime_call` (`site_post_call = RVA 0xe7894a`, `MOV RCX, RAX`). Verify via Zydis that the instructions covering the first 16 B from `site_post_call` contain zero branches and zero RIP-relative operands `[STAT]`.

---

## 6. Hook Contract

All detours must be `noexcept` (no C++ exceptions across hook boundaries) and fail-closed.

### 6.1 Option A1a: Post-Call SafetyHook MidHook at `site_post_call` (`RVA 0xe7894a`) *(Recommended)*

| Property | Specification |
| :--- | :--- |
| **Target instruction** | Immediately after `CALL MSVCP140.DLL::_Xtime_get_ticks` inside `F_impl` (`RVA 0xe7894a`: `MOV RCX, RAX`, followed by `MOV RAX, -0x29406b2a1a85bd43` and `IMUL RCX`) `[STAT]`. |
| **Hook type** | `safetyhook::MidHook` |
| **Input / ABI guarantee** | **`ctx.rax`** holds the Win64 ABI `int64_t` return value of `_Xtime_get_ticks()` (100-ns ticks since `1970-01-01T00:00:00Z`). No compiler-chosen register is assumed. |
| **Replacement contract** | Look up active simulation callback `counter` (PR 19 `active_counter(ctx.rsp)`, or PR 60/61 `"Simulation Thread"` per-step `updateCount`). If inactive (e.g. `pause_menu.tl:248` `WallClock` on `Main Thread`), do nothing (leave real `ctx.rax` intact). If active, overwrite **`ctx.rax = static_cast<std::uint64_t>(game_unix_time(counter)) * 10'000'000ULL`**. Do **not** modify `ctx.rip`. |
| **Downstream effect** | The game's own signed division at `RVA 0xe7894a..0xe78968` divides `ctx.rax` by `10,000,000` -> exact `game_unix_time(counter)` in `R8`, pushed to Lua as `number` via `lua_pushinteger`. In `game_time.script.tl:193`, PR 19's `_localtime64 -> _gmtime64` hook then converts it in UTC to identical `(hour, min, sec)` on every peer. |
| **Overwritten bytes (5 B near JMP / 14 B far JMP)** | **13 B** (`MOV RCX, RAX` [3 B] + `MOV RAX, imm64` [10 B], `RVA 0xe7894a..0xe78957`) / **16 B** (`+ IMUL RCX` [3 B], `RVA 0xe7894a..0xe7895a`) `[STAT]`. |
| **RIP-relative relocations** | **0** (5 B near JMP) / **0** (14 B far JMP). Zero branches inside overwritten region `[STAT]`. |
| **Side effects of letting `_Xtime_get_ticks` run** | Pure read-only OS clock query (~20 ns user-mode read), called at ~5 Hz only when `timeOfDayMode == "Local"` and 0 Hz in `"Dynamic"` / `"Automatic"` / `"Constant"` modes. Its return value in `RAX` is overwritten immediately before use. |
| **Thread & frequency** | `"Simulation Thread"` at ~5 Hz (active + pause) only in `"Local"` mode (after PR 60); `Main Thread` at GUI frame rate only while the pause menu is open (`WallClock`, passed through untouched). |

### 6.2 Option A1c: Pre-Call SafetyHook MidHook at `site_xtime_call` (`RVA 0xe78945`) *(PR 19 `os_hooks.cpp` Pattern — Caveat)*

| Property | Specification |
| :--- | :--- |
| **Target instruction** | `CALL 0x1431d2a58` (`RVA 0xe78945`, 5 B `CALL rel32`) `[STAT]`. |
| **Replacement contract** | When active, sets `ctx.rax = static_cast<std::uint64_t>(game_unix_time(counter)) * 10'000'000ULL` and **`ctx.rip = base + site_xtime_call + 5`** (`0x140e7894a`) to skip the `_Xtime_get_ticks` call completely (identical to `kTime` in `game_bridge/src/os_hooks.cpp`). |
| **Overwritten bytes (5 B near JMP / 14 B far JMP)** | **5 B** (`CALL rel32`, `RVA 0xe78945..0xe7894a`) / **18 B** (`CALL rel32` [5 B] + `MOV RCX, RAX` [3 B] + `MOV RAX, imm64` [10 B], `RVA 0xe78945..0xe78957`) `[STAT]`. |
| **RIP-relative relocations** | **1** (`CALL rel32` to `_Xtime_get_ticks` thunk, relocated by SafetyHook/Zydis) `[STAT]`. |
| **14 B far-JMP hazard** | Setting `ctx.rip = site + 5` is valid **only** when SafetyHook installs a **5 B near JMP** (allocated within ±2 GiB). If SafetyHook ever falls back to a **14 B far JMP**, `site + 5` falls inside the overwritten 18 B trampoline stub and redirecting `ctx.rip` there would crash. **Option A1a avoids this hazard entirely** with zero `ctx.rip` redirection and zero relocations. |

---

## 7. Undetermined Items and In-Game Verification Plan

1. **`api.type.Date.now()` internal time source:** Confirmed 0 simulation callers across `api/`, `base/`, `dlcs/`, and `mods/` (used only in `gui/main/pause_menu.tl:248` and `gui/menu/paradox_react_util.tl:148`). Its underlying C++ time import was not traced (`undetermined`). If third-party simulation mods are later found calling `api.type.Date.now()`, it can be audited in a small follow-up.
2. **External / Steam Workshop mods not installed in the GOG tree:** The scan covered all bundled/installed files in `C:\GOG Games\Transport Fever 3`. Third-party user mods calling `api.util.getLocalTime()` inside simulation callbacks are covered automatically by Option A1a; mods calling `api.util.getLocalTime()` inside `guiUpdate` would receive game time under PR 19's `active_counter(ctx.rsp)` scoping or real wall-clock time under PR 60/61's `"Simulation Thread"`-only scoping.
3. **In-game verification plan (`[TO VERIFY]` in a future disabled-by-default test build per `docs/testing/README.md`):**
   - Verify `symbol_resolver` logs `count == 1` for every step in §5 (plus synthetic-image unit test and fail-closed mismatch test).
   - Load a copy of a savegame with `timeOfDayMode == "Local"` (or switch Cycle to `"Local Time"` in the game bar) with `reseed=1` active:
     - Confirm `api.util.getLocalTime()` returns deterministic `game_unix_time(updateCount)` on `"Simulation Thread"` and increments identically on two instances (and freezes during pause).
     - Confirm `game_time.script.tl:193` emits identical `GameSetTimeOfDay` values (`GameTime.timeOfDaySec`) on two instances even when simulated with different OS timezones / wall-clock offsets.
     - Open the Pause Menu and confirm `WallClock` (`pause_menu.tl:248`) is counted under `outside` (passed through untouched) and displays real local wall-clock time.
