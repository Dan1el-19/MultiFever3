# Tick Stepping (D-160), CommandList Synchronization, Pause Path, and Timing — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 (no game execution, no binary modification, no hook code)
- **Scope:** Static verification of D-160 (`det_tick_step`, PR 130, `sync/include/mf3/sync/tick_stepper.hpp` on branch `claude/project-thread-bxu8uk`) assumptions A1–A6 and questions 1–8 on build 40444: `CommandList::Add` and `CommandList::Swap` locking and callers, `CGame::Sync` and `onSync()`, `CGame::RunGameSimLoop` batch pairing and teardown, `GameSim::Step` and `ecs::Engine::Step` step-count usage, pause path (`steps == 0`) and `tickCount` consumers, `CalcGuiFrameTime` and `GetEstimatedMaximumGameSpeed`, all 7 `CGameTime::GetSpeed` callers and direct `GameSpeed` readers, and `CommandList::Swap` prologue and runtime resolution.
- **Note on RVAs and struct offsets:** All RVAs and struct offsets in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; every hook target is resolved at runtime with exact uniqueness (`count == 1`, fail-closed otherwise).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation), `[HYPOTHESIS]`, `[TO VERIFY]`, `not established` (with what was checked).

---

## Summary Table

| # | Question | Result | Mark |
| :--- | :--- | :--- | :--- |
| 1 | `CommandList::Add` and `CommandList::Swap`: list at `CGame+0x1e8`, lock, callers/threads, Add/Swap race (A1) | `CGame+0x1e8` holds one `CommandList` (`std::unique_ptr<CommandList::Data>`) with a single `std::vector<Command>` (`+0x00..+0x17`, no second queue). **Neither `Add` (`RVA 0x9db1c0`) nor `Swap` (`RVA 0x9db520`) locks `m_data->commands`**; only `m_data->signal` (`+0x20`) uses a `CRITICAL_SECTION`. All identified callers run on `Main Thread` (45 call sites in 43 functions; engine scripts bypass `Add`; no network caller). Any off-thread `Add` racing `Swap` is an unsynchronized data race. `Swap` also fires previous-batch completion callbacks *before* swapping `m_data->commands`. | `[STAT]` |
| 2 | `CGame::Sync` and `onSync()`: subscribers, command emission, position relative to `Swap` (A2) | `CGame::Sync` (`RVA 0x11fde0`) publishes `*(CGame+0x1e0)`, flips `simIdx`, invokes `onSync()` (`CGameUI::GameStep::<lambda_1>` -> `UI::IGameStateProvider` `boost::signals2::signal<void(const UI::GameStateSwapContext&)>`, 32 subscriber lambda types in RTTI), and **then** calls `CommandList::Swap` (`RVA 0x120017`). Audited subscribers update cached state/UI only and do not call `Add`; because `onSync()` precedes `Swap`, any `Add` inside `onSync()` still enters the same batch. | `[STAT]` |
| 3 | `CGame::RunGameSimLoop`: 1:1 batch per `Sync`, commands applied when `steps == 0`, world stop (A2) | One pre-barrier `GameSim::Step` runs before the first `Sync`/`Swap`; thereafter `simDone`/`mainReady` enforce strict 1:1 pairing between `Sync`/`Swap` and `RunGameSimLoop` batches. `apply_command` (`RVA 0x9ea530`) executes unconditionally **before** `GameSim::Step`, including when `steps == 0`. On `CGame::StopGameSim` (`RVA 0x11fca0`), `RunGameSimLoop` exits before applying new commands and `StopGameSim` replaces `CGame+0x1e8` with an empty `CommandList`, discarding unswapped commands without firing callbacks. | `[STAT]` |
| 4 | `GameSim::Step`: uses of step count and `frameTimeUs`, `ecs::Engine::Step`, batch limits (A3) | `RunGameSimLoop` always passes `frameTimeUs = 200000` (`200 ms`). `steps = max(GetSpeed(), g_debugPendingSteps)` controls only the loop iteration count; `dt = 0.2f` is fixed per step. `ecs::Engine::Step` (`RVA 0x2be6780`) takes only `(engine, dt)` and no C++ ECS system reads `GameSpeed.speedup`. Counts `0..16` (and up to `64`) satisfy all asserts in `GameSim::Step`, `FUN_140159da0`, and `invokeModificationLater`. **New finding:** command type 57 (`GamePerformSimulationSteps`) adds directly to `g_debugPendingSteps` (`DAT_1440a2850`), bypassing `GetSpeed() == 0`. | `[STAT]` |
| 5 | Pause path (`steps == 0`): `tickCount` consumers, `GameScriptSystem::Update(dt = 0)`, entity movement (A4) | `TickDays` and `ecs::Engine::Step` are skipped, so vehicles, animals, and persons do not advance. However, `tickCount += 1` directly feeds **`ecs::LandVehicleMoveSystem::Update2`** (shuffles vehicles), **`ecs::AccountSystem::Update2`** (`tickCount % numAccounts`), and **`TickEpoch`** comparisons in `parcel_util::CheckAddedAndExisting` (plus UI/initial builders and horn RNG), causing direct simulation desync when peers run different pause-batch counts. Furthermore, **`ecs::GameScriptSystem::Update(0, 0.0f)` executes all scripts, commits `state:set()`, and flushes script commands**. | `[STAT]` |
| 6 | `CalcGuiFrameTime`: inputs, idle vs catch-up batches, pinning to `200 ms`, `steps_per_tick_1x` | `CalcGuiFrameTime` (`RVA 0x11d9e0`) computes the 90th percentile of `(replTime + stepTime)` over 75 batches (`200–400 ms` in `20 ms` steps; asymmetric hysteresis: jumps up immediately, steps down 1 notch per 10 fast batches). Idle batches (`steps == 0`) keep `200 ms`; catch-up bursts (`steps == 16`) can push `guiFrameTime` to `400 ms` and depress `GetEstimatedMaximumGameSpeed` (`RVA 0x11e010`). `CGame+0x298` is set by `CameraAction::Record` (`0x4fc500`); hooking `CalcGuiFrameTime` (`count == 1`) pins `200 ms` with zero offsets. At `5 Hz` (`200 ms`), `steps_per_tick_1x = 1` matches native `1x`/`2x`/`4x`. | `[STAT]` |
| 7 | Other 6 `CGameTime::GetSpeed` callers and direct `GameSpeed` reads on Simulation Thread (A5) | All 6 other `GetSpeed` callers run on `Main Thread` / render / audio. **Correction to `loop_state_ptr_40444.md` §1.5:** caller #5 (`selectEntity` `RVA 0x656a90`) gates submitting `AnimalSetState` (type 0) via `CommandList::Add` (UI-initiated). Zero C++ simulation systems read `GameSpeed.speedup` (`+0x04`) directly (other 6 `GetComponent<GameSpeed>` callers read only `+0x00` `millisPerDay`). Lua `api.engine.getComponent(..., GAME_SPEED)` reads the real component. | `[STAT]` |
| 8 | `CommandList::Swap` prologue safety and runtime resolution (A6) | Prologue (`RVA 0x9db520`, size `256` B) has clean instruction boundaries at `5` B (`MOV [RSP+0x18], RDI`) and `14` B (`+ PUSH R14; SUB RSP, 0x20; MOV R14, RCX`), `0` RIP-relative instructions and `0` branches in the first `23` B, and `0` jumps into `+0x00..+0x16`. `"CommandList::Swap"` resolves with `count == 1` and passes the `CGame::Sync` cross-check. Safe for both `MidHook` and `InlineHook`. | `[STAT]` |

---

## 1. `CommandList::Add` and `CommandList::Swap` (Question 1, A1)

### 1.1 Object Layout at `CGame+0x1e8`

Each `CGame` instance owns a single `CommandList` pointer at `CGame+0x1e8` (`0x8` B = `std::unique_ptr<CommandList::Data>`), constructed by `FUN_1409da810` in `CGame::CGame` (`RVA 0x118720`) and replaced/destroyed only in `CGame::StopGameSim` (`RVA 0x11fca0`) and `CGame::~CGame` (`RVA 0x11b560`, exact 3 callers of `FUN_1409da810`) `[STAT]`:

| Struct | Offset (40444) | Type / Role |
| :--- | :--- | :--- |
| `CommandList` (`0x8` B) | `+0x00` | `CommandList::Data*` |
| `CommandList::Data` (`0x28` B) | `+0x00..+0x17` | Single `std::vector<Command>` (`0x38` B per `Command`) — no second queue exists `[STAT]` |
| | `+0x18` | `bool parity` (inverted on every `CommandList::Swap`, captured by callback lambdas) `[STAT]` |
| | `+0x20` | `boost::signals2::signal<void(const std::vector<Command>&)>*` (lazily allocated by `FUN_1409daa40` on first `Add` with a non-empty callback) `[STAT]` |

### 1.2 Synchronization and Locking

- **No lock protects `m_data->commands`:** Neither `CommandList::Add` (`RVA 0x9db1c0`) nor `CommandList::Swap` (`RVA 0x9db520`) acquires any mutex, critical section, or atomic lock around `m_data->commands` (`+0x00..+0x17`) `[STAT]`.
- The only lock touched inside `CommandList` is the Win32 `CRITICAL_SECTION` (`boost::signals2::mutex`) inside `m_data->signal` (`FUN_1409db700` on slot connect in `Add`, `FUN_1409dad30` on signal emission in `Swap`), which protects only the `boost::signals2` slot list, not `m_data->commands` `[STAT]`.
- `CGame::Sync` (`RVA 0x11fde0`) holds `CGame::Data`'s handshake mutex (`m_data+0xb8`) across `CommandList::Swap`, but `CommandList::Add` never acquires `m_data+0xb8` `[STAT]`.

### 1.3 Callers and Threads of `CommandList::Add` (`RVA 0x9db1c0`)

`CommandList::Add` has **45 direct call sites across 43 functions** (`[STAT]`):

- **UI builders, tools, and game UI (`RVA 0x4ae260`..`0x78a1d0`, 37 functions):** Interactive tools (`StreetBuilder`, `Bulldozer`, `ConstructionBuilder`, `TownBuilder`, `CameraAction::StopRecording` `RVA 0x5001d0`, `CGameUI` methods `RVA 0x657ec0`, `0x65a780`, `0x662ac0`, `0x6659c0`, `0x665d70`, and `selectEntity` `RVA 0x656a90` -> `FUN_140ba6400` submitting `AnimalSetState` type 0) `[STAT]`.
- **UI Lua `api.cmd.sendCommand`:**
  - `UI::react::ScriptComponentRoot::ReloadInterfaces::<lambda_7>` (`RVA 0x27ee670`) `[STAT]`.
  - `UI::react::RegisterBuiltin` `BuiltinEntityWindow.cpp` lambdas (`RVA 0x28c6a10`, `RVA 0x28c7260`) `[STAT]`.
  - `CGame::CGame::<lambda_1>` (`RVA 0x120930`, bound for GUI-side `sendCommand`) `[STAT]`.
- **UI Lua `app.saveGame`:** `scripting::RegisterAppUsertypes::<lambda_15>` (`RVA 0xdbc1c0` <- `RVA 0xdabf30` <- `RVA 0xdb1030`) `[STAT]`.
- **Engine/simulation scripts do NOT call `CommandList::Add`:** `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) collects per-script queued commands and invokes `*(this+0x50)` directly on `"Simulation Thread"` (routing into `apply_command`), bypassing `CommandList::Add` `[STAT]`.
- **Network callers:** None exist in the unmodified binary `[STAT]`.

*(Caveat: 8 non-UI-range / boundary callers plus sampled UI callers were verified on `Main Thread`; the remaining UI-range callers in `0x4ae260..0x78a1d0` were not individually traced back to `WinMain` — see Section 11.)*

### 1.4 Race Behavior and Completion Callback Timing Inside `Swap`

- **Cross-thread race:** Because `m_data->commands` has no lock, any `CommandList::Add` executed on a thread other than `Main Thread` concurrently with `CommandList::Swap` is an unsynchronized C++ `std::vector` data race (reallocation vs 3-pointer vector swap): a racing `Add` can corrupt heap/vector state, be overwritten, or land in the next batch `[STAT]`.
- **Single-thread (`Main Thread`) ordering:** When all `Add` calls occur on `Main Thread`, every `Add` executed before `CommandList::Swap` is entered is in `m_data->commands` and is moved into `CGame::Data+0x150` by that `Swap` `[STAT]`.
- **Callback emission ordering inside `CommandList::Swap` (`RVA 0x9db520`):**
  1. Asserts `&commands != &m_data->commands`.
  2. If `m_data->signal != nullptr`, calls `FUN_1409dad30(signal, commands)` — invoking `CommandList::Add::<lambda_1>` (`RVA 0x9dabc0`) completion callbacks for the **previous** batch's commands (which now reside in `m_data+0x150`).
  3. Destroys and clears `commands` (`m_data+0x150`).
  4. Swaps the 3 vector pointers between `commands` (`m_data+0x150`) and `m_data->commands`.
  5. Toggles `m_data->parity = !m_data->parity` and asserts `m_data->commands.empty()` `[STAT]`.

Consequently, if a previous-batch completion callback invoked in step 2 calls `CommandList::Add`, that new command is appended to `m_data->commands` *before* step 4 and moves into `m_data+0x150` in the **current** `Swap`, even though an entry `MidHook` on `CommandList::Swap` already incremented `swaps_` before step 2 ran `[STAT]`.

---

## 2. `CGame::Sync` and `onSync()` (Question 2, A2)

`CGame::Sync(CGame* this [RCX], const std::function<void()>& onSync [RDX])` (`RVA 0x11fde0`) is called exclusively by `CGame::Step` (`RVA 0x11fb40`) once per accumulated `guiFrameTime` interval from `UI::CGameUI::Update` (`RVA 0x65f700`) on `Main Thread` `[STAT]`.

### 2.1 Sync Blocker and Handshake Sequence

1. **Weak-pointer guard (`CGame+0x2a0..+0x2a8`):** At entry, `CGame::Sync` attempts to lock a `std::weak_ptr` at `CGame+0x2a0..+0x2a8`; if non-expired and `*(CGame+0x2a0) != 0`, `Sync` returns `false` immediately without locking `m_data+0xb8`, running `onSync()`, or calling `CommandList::Swap` `[STAT]`. (Who populates `CGame+0x2a0..+0x2a8` is `not established`.)
2. **Non-blocking poll (`FUN_140117c70`):** Locks `m_data+0xb8` and checks `m_data->simDone` with deadline `now`. If `0`, unlocks and returns `false` `[STAT]`.
3. **When `simDone == 1` (strict order under `m_data+0xb8` mutex `[STAT]`):**
   1. Re-throws any stored simulation exception (`m_data+0x220`).
   2. Calls `speed = CGameTime::GetSpeed(gameStates[simIdx]->cgameTime)` (`RVA 0x11ffa8`).
   3. Clears `gameStates[simIdx]->engine->allowPostAndNestedChangesHack = 0`.
   4. Publishes `*(CGame+0x1e0) = gameStates[simIdx]` (UI/render buffer).
   5. Flips `m_data->simIdx = 1 - m_data->simIdx`.
   6. **Invokes `onSync()`** (before `CommandList::Swap`).
   7. **Invokes `CommandList::Swap(*(CGame+0x1e8), m_data+0x150)`** (`RVA 0x120017`, unique caller in binary).
   8. Resizes `guiFrameTimeBuckets` if needed, calls `CalcGuiFrameTime` (`RVA 0x12011c`) to update `m_data->guiFrameTime` (`+0x218`), records `singleReplTimes`/`singleStepTimes` if `speed > 0`, and updates `m_replicateTimes`/`m_commandTimes`/`m_stepTimes`.
   9. Sets `simDone = 0`, `mainReady = 1`, unlocks `m_data+0xb8`, calls `_Cnd_signal(m_data+0x108)`, and returns `true` `[STAT]`.

### 2.2 What `onSync()` Calls and Whether It Adds Commands

- `UI::CGameUI::Update` (`RVA 0x65f700`) passes `UI::CGameUI::GameStep::<lambda_1>` (`RVA 0x666f00`) as `onSync` `[STAT]`.
- `RVA 0x666f00` passes the newly published `GameState*` (`*(CGame+0x1e0)`) to `FUN_1408719c0` -> `FUN_140871570`, which emits `boost::signals2::signal<void(const UI::GameStateSwapContext&)>` on `UI::IGameStateProvider` (`CGameUI+0x6e8`) `[STAT]`.
- RTTI enumeration of `GameStateSwapContext` (`_Func_impl_no_alloc<..., void, const UI::GameStateSwapContext&>`) yields **32 subscriber lambda types** `[STAT]`:
  - Core UI/render: `UI::CGameUI`, `UI::CRendererComponent`, `UI::BuilderRenderer`, `UI::SelectionRenderer`, `UI::GameTimeUI`, `UI::TrackRenderable`, `UI::layers::CatchmentAreaHelper`, `UI::Hud::ItemCreator::ItemCreatorImpl`, `UI::GetHudItemAudioConnection`, `UI::selection_renderer_util::EntityVisitor`.
  - Audio emitters (7): `AircraftAudioEmitter`, `ConstructionAudioEmitter`, `CustomStateAudioEmitter`, `EnvironmentAudioEmitter`, `RailVehicleAudioEmitter`, `RoadVehicleAudioEmitter`, `ShipAudioEmitter`.
  - Bulldozer actions (7): `AssetBulldozerAction`, `BuildingBulldozerAction`, `ModuleBulldozerAction`, `StreetBulldozerAction`, `StreetConnectorBulldozerAction`, `StreetTerminalBulldozerAction`, `TownBulldozerAction`.
  - Interactive builders/tools (8): `Bulldozer`, `ConstructionBuilder`, `ModuleBuilder`, `ProposalAction`, `StreetBuilder`, `StreetTerminalBuilder`, `TerrainModifier`, `TrackModifier`.
- **Audited representatives:** `CGameUI::<lambda_2>` (`RVA 0x667e00` -> `0x656700`), `Bulldozer::<lambda_9>` (`RVA 0x4da240`), `StreetBuilder::<lambda_11>` (`RVA 0x58d3c0` -> `0x56e0d0`), and `TerrainModifier::<lambda_3>` (`RVA 0x5a2220`) only update cached `GameState*` pointers, check entity revisions, and refresh UI/preview/render state; none call `CommandList::Add` `[STAT]`.
- The remaining 28 subscribers were not individually decompiled (`not established`); however, because `onSync()` runs **strictly before** `CommandList::Swap` (`RVA 0x120017`) on `Main Thread`, any command added inside `onSync()` would still enter that `Swap`'s batch `[STAT]`.

---

## 3. `CGame::RunGameSimLoop` and World Stop (Question 3, A2)

`CGame::RunGameSimLoop` (`RVA 0x11e9a0`) executes on `"Simulation Thread"` `[STAT]`:

1. **Pre-barrier initial batch:** Immediately upon entry, before touching the condition variable, `RunGameSimLoop` runs `GameSim::Step(gameSims[0], 200000)` (`RVA 0x11eab6`), stores `gameTime` and `stepTime`, sets `simDone = 1`, signals `_Cnd_signal`, and enters `_Cnd_wait` until `mainReady != 0`. Because `CGame::Sync` cannot pass its `simDone == 1` check until `simDone = 1` is set, this initial batch always finishes **before** the first `CommandList::Swap` `[STAT]`.
2. **Strict 1:1 batch per `Sync`/`Swap`:** `CGame::Sync` sets `simDone = 0` and `mainReady = 1` under `m_data+0xb8` and signals `"Simulation Thread"`. `RunGameSimLoop` clears `mainReady = 0`, executes one batch, sets `simDone = 1`, and signals `Main Thread`. Neither side can run twice without the other completing a handoff, so each `CommandList::Swap` is followed by at most one simulation batch (and exactly one while the world remains alive) `[STAT]`.
3. **Command application when `steps == 0`:** When `m_data->stop == 0`, the steady-state loop body unconditionally executes:
   - `GameState::Replicate(gameStates[oldSimIdx], gameStates[simIdx], 0)` (`RVA 0x11f1ea`), asserts `IsReplicaEmpty(0)`, sets `allowPostAndNestedChangesHack = 1`.
   - `FUN_140157ff0(gameSims[simIdx])` (updates local player context).
   - Iterates `m_data+0x150..+0x158` and invokes `apply_command` (`FUN_1409ea530`, site `RVA 0x11f326`) for every swapped command.
   - Invokes `GameSim::Step(gameSims[simIdx], 200000)` (`RVA 0x11f464`).
   Because command application runs unconditionally before `GameSim::Step`, swapped commands execute before `GameSim::Step` even when `steps == 0` `[STAT]`.
4. **World stop (`CGame::StopGameSim`, `RVA 0x11fca0`):**
   - Sets `m_data->stop = 1`, waits for `simDone == 1`, sets `mainReady = 1`, signals `_Cnd_signal`, and calls `std::thread::join` on `"Simulation Thread"`.
   - `"Simulation Thread"` wakes from `_Cnd_wait`, sees `m_data->stop != 0`, and **returns immediately** (`RVA 0x11f4ff..0x11f543`) without running `Replicate`, `apply_command`, or `GameSim::Step`. Any commands already swapped into `m_data+0x150` during a final `Sync` racing teardown are not executed `[STAT]`.
   - After joining `"Simulation Thread"`, `StopGameSim` constructs a fresh empty `CommandList` (`FUN_1409da810`), installs it at `CGame+0x1e8`, and destroys/frees the old `CommandList` (`FUN_1409da9b0`). Unswapped pending commands and their `boost::signals2` callbacks are discarded without firing `[STAT]`.

---

## 4. `GameSim::Step` and Step-Count Limits (Question 4, A3)

### 4.1 Uses of `frameTimeUs` and Step Count Inside `GameSim::Step` (`RVA 0x159b20`)

1. `CGame::RunGameSimLoop` passes constant **`frameTimeUs = 200000`** (`200 ms`) at both call sites (`RVA 0x11eab6`, `RVA 0x11f464`), independent of `m_data->guiFrameTime` (`200–400 ms`) `[STAT]`.
2. `GameSim::Step` asserts `frameTimeUs >= 1000` (`GameSim.cpp:0x36a`) `[STAT]`.
3. **Previous-frame interpolation snapshot (`FUN_140159da0(gs->engine)`):** Runs unconditionally **before** `GetSpeed()`. Copies current values into previous-frame fields for `ecs::component::GameTime`, `ModelInstanceList`, `ModelPerson`, `MovePath`, and `MovePathAircraft`. It takes only `ecs::Engine*` and does not inspect `steps` or `frameTimeUs` `[STAT]`.
4. **Pending debug steps (`DAT_1440a2850`):** Atomically exchanges `pending = atomic_xchg(&DAT_1440a2850, 0)`, clamping to `64` (`0x40`) and adding any excess `pending - 64` back `[STAT]`.
   - **New finding (`[STAT]`):** `DAT_1440a2850` has **two** writers in build 40444: the internal Simulation & Thread debug panel (`RVA 0x739250`) and **command type 57 (`GamePerformSimulationSteps`)** inside `apply_command`'s dispatch table (`FUN_1409dfb80`, case 58 at `RVA 0x9e10a9`, which executes `LOCK ADD [DAT_1440a2850], cmd.speedup`). Because `steps = max(GetSpeed(), pending)`, an unblocked type-57 command overrides `GetSpeed() == 0`.
5. **Step count selection:** Calls `speed = CGameTime::GetSpeed(gs->cgameTime)` (unique call site `RVA 0x159b7e`) and sets `steps = max(speed, pending)` `[STAT]`.
6. **Branching on `steps` (`[STAT]`):**
   - `steps == 0` (pause): calls `FUN_140bb6360(engine, worldEntity, 0)` (`tickCount += 1`) and `GameScriptSystem::Update(engine, 0, 0.0f)`.
   - `steps > 0`: computes `millis = frameTimeUs / 1000` (`200`) and `dt = (float)millis * 0.001f` (`0.2f`), asserts `millis > 0 && dt > 0.0f`, and loops `i = 0 .. steps - 1`:
     1. Asserts `m_data->invokeModificationLater.empty()` (`GameSim.cpp:899`).
     2. Calls `ecs::time_util::TickDays(engine, worldEntity, millis)` (`RVA 0xbb6430`, advances `gameTime` by `200`).
     3. Executes and clears all callbacks in `m_data->invokeModificationLater`.
     4. Calls `FUN_140bb6360(engine, worldEntity, 1)` (`tickCount += 1`, `updateCount += 1`).
     5. Calls `ecs::Engine::Step(engine, dt)` (`RVA 0x2be6780`, fixed `dt = 0.2f`).

### 4.2 `ecs::Engine::Step` and Limits on `0..16` Steps per Batch

- `ecs::Engine::Step(ecs::Engine* [RCX], float dt [XMM1])` (`RVA 0x2be6780`) iterates over registered ECS systems passing only `(engine, nodeList, dt = 0.2f)`; it receives neither `steps` nor `frameTimeUs` `[STAT]`.
- Exhaustive audit of `ecs::component::GameSpeed::RTTI_Type_Descriptor` (35 xrefs, 16 functions) and `GetComponent<GameSpeed>` (`RVA 0x2a4210`, 7 callers) confirms **zero C++ ECS systems** read `GameSpeed.speedup` (`+0x04`) for time scaling, interpolation, or catch-up `[STAT]`.
- **Batch size `0..16`:** Statically, any count from `0` to `16` (and up to the engine's own `64` cap on `g_debugPendingSteps`) satisfies every invariant and assertion in `GameSim::Step`, `FUN_140159da0`, `invokeModificationLater` (drained every iteration), and `ecs::Engine::Step` `[STAT]`. Visual interpolation (`*(CGame+0x1f8)`) spans linearly from the single pre-batch `FUN_140159da0` snapshot to the post-batch state across all `steps` updates (`[STAT]`); visual smoothness for `steps > 4` is `[TO VERIFY]` in-game.

---

## 5. Pause Path (`steps == 0`), `tickCount` Consumers, and `GameScriptSystem::Update(dt = 0)` (Question 5, A4)

### 5.1 Entity Movement and `tickCount` Increment on `steps == 0`

When `steps == 0`, `TickDays` and `ecs::Engine::Step` are skipped completely: **vehicles, animals, and persons do not advance** `[STAT]`. Only `FUN_140159da0` (previous-frame snapshot), `FUN_140bb6360(engine, worldEntity, 0)` (`tickCount += 1`, `updateCount` unchanged, calls `NoteComponentChanged(GameTime)`), and `ecs::GameScriptSystem::Update(engine, 0, 0.0f)` run `[STAT]`.

### 5.2 Complete Audit of `tickCount` Readers (`[STAT]`)

Exhaustive audit of `ecs::component::GameTime::RTTI_Type_Descriptor` (`RVA 0x3d4de70`, 76 xrefs / 29 functions) and `GetComponent<GameTime>` (`RVA 0x144d10`, 18 callers) confirms **`CGameTime::GetTickCount` (`RVA 0x2a9ca0`) is the sole C++ reader of `GameTime+0x3c` (`tickCount`)** (Lua can also read `tickCount` via `api.engine.getComponent(..., ComponentType.GAME_TIME)` at `RVA 0xee28f0` / `RVA 0x1899fd0`) `[STAT]`.

All **9 callers** of `CGameTime::GetTickCount` (`RVA 0x2a9ca0`) in build 40444 `[STAT]`:

| # | Caller RVA | Function / Scope | Thread / Timing | How `tickCount` Is Used & Desync Impact |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `0xacadb0` (`0xacb943`) | `ecs::LandVehicleMoveSystem::Update2` | `"Simulation Thread"` (every active step) | Seeds `std::minstd_rand` (`max(1, tickCount)`) to shuffle vehicles before track/lane reservation. **Direct simulation desync** if peers have different `tickCount`. `[STAT]` |
| 2 | `0xa86740` (`0xa8675d`) | `ecs::AccountSystem::Update2` | `"Simulation Thread"` (every active step) | Indexes `accounts[tickCount % numAccounts]` for periodic account maintenance (`FUN_140a85f80`). **Direct simulation desync** when `numAccounts > 1`. `[STAT]` |
| 3 | `0x971c60` (`0x971e93`) | `TownDeveloper::Develop` (`0x8e51c0`) / `simulation_util::Develop` (`0x962ac0`) -> `FUN_1409700c0` -> `0x9702c0` | `"Simulation Thread"` (town growth) | Stamps `ecs::component::TickEpoch { tickCount, -1 }` on town street segments. `parcel_util::CheckAddedAndExisting` (`0x920670` -> `0x91c7e0`) **compares `TickEpoch` values** to resolve overlapping street/parcel conflicts. **Direct simulation desync.** `[STAT]` |
| 4 | `0xa3ef60` (`0xa403fa`) | `construction_builder_util::MakeStreetProposal` | `"Simulation Thread"` / `Main Thread` | Stamps `TickEpoch { tickCount, -1 }` on street segments created by constructions. `[STAT]` |
| 5 | `0x907110` (`0x907280`) | `init_streets_util` (`SpawnIndustries` `0x159440`, `0x155dc0`, `0x9e6ee0`) | Init / `"Simulation Thread"` | Stamps `TickEpoch { tickCount, -1 }` on industry/init street segments. `[STAT]` |
| 6 | `0x915bb0` (`0x915ed0`) | `init_town_util::MakeInitTownStreetProposal` | Init / map gen | Stamps `TickEpoch { tickCount, -1 }` on initial town streets. `[STAT]` |
| 7 | `0x578810` (`0x57942b`) | `UI::StreetBuilder` (from `UI::StreetBuilder::Step` `0x586780`) | `Main Thread` | Stamps `TickEpoch { tickCount, -1 }` on player street proposals. `[STAT]` |
| 8 | `0x5a65e0` (`0x5a6791`) | `UI::TownBuilder::MousePressed` | `Main Thread` | FNV-1a hashes `tickCount` into town builder seed. `[STAT]` |
| 9 | `0x26b7d00` (`0x26b8415`) | `vehicle_util::GetVehicleHornData` (callers `0x26b86a0`, `0x26b86e0` <- `0x536690`/`0x5366d0`/`0x10593c0`) | `Main Thread` / audio | FNV-1a hashes `tickCount` to seed `std::mt19937` for selecting a horn clip (audio-only). `[STAT]` |

### 5.3 `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) With `dt = 0.0f`

- `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) does **not** skip script execution when `dt == 0.0f` (`[STAT]`):
  1. Collects all scripts with active `update` flag into a vector and runs `LoopImpl` (`RVA 0xab5040`) -> `game_script_util::Update(..., dt = 0.0f)` (`RVA 0xf52370` -> `FUN_140f4d900` -> `FUN_140f4de90`) for every active script (base game and mods).
  2. Commits modified Lua `state:set()` buffers into `ecs::component::GameScript`.
  3. **Flushes and executes all commands queued by scripts (`sendCommand`)** via callback `*(this+0x50)` into `apply_command`.
  4. Invokes `game_script_util::PostUpdate(..., dt = 0.0f)` (`RVA 0xf521b0`) for every script.
- Therefore, any script or mod whose `update(dt)` or `postUpdate(dt)` callback mutates Lua/script state, increments counters, draws un-reseeded `math.random`, or calls `api.cmd.sendCommand` without guarding on `dt > 0` **can change simulated state** when two machines execute different numbers of `steps == 0` idle batches `[STAT]`. (Which specific base-game scripts in `base/` act on `dt == 0` is `not established`.)

---

## 6. `CalcGuiFrameTime`, `GetEstimatedMaximumGameSpeed`, and `steps_per_tick_1x` (Question 6)

### 6.1 Exact `CalcGuiFrameTime` Algorithm (`RVA 0x11d9e0`)

`CalcGuiFrameTime(FrameTimeInfo* bucket [RCX], int32_t sampleUs [EDX], bool forceFixed [R8B])` (`RVA 0x11d9e0`, unique caller `CGame::Sync` `RVA 0x12011c`) operates as follows `[STAT]`:

1. `CGame::Sync` indexes `bucket = m_data->guiFrameTimeBuckets[speed]` using real `CGameTime::GetSpeed()`, passes `sampleUs = replTime + stepTime` (`m_data+0x170` + `m_data+0x190`), and passes `forceFixed = *(bool*)(CGame+0x298)`.
2. Appends `sampleUs` to the bucket's circular/sliding buffer (capped at `75` = `0x4b` entries). If `size < 10`, returns `200000` (`200 ms`).
3. Scans `i = 0 .. 10` (`candidate = (i + 10) * 20000` = `200 ms .. 400 ms` in `20 ms` increments) and selects the smallest `i` where at least `floor(size * 9 / 10)` samples are `<= candidate` (90th percentile; defaults to `10` = `400 ms` if none).
4. **Asymmetric hysteresis:**
   - If `i >= current_i`: sets `current_i = i` **immediately** and resets `toWait = 10`.
   - If `i < current_i`: decrements `toWait` and lowers `current_i` by `1` (`-20 ms`) only when `toWait == 0` (10 consecutive fast batches per `20 ms` step down).
5. Returns `200000` (`200 ms`) if `forceFixed != 0`, else `(current_i + 10) * 20000` `[STAT]`.

### 6.2 Impact of Idle (`steps == 0`) vs Catch-Up (`steps == 16`) Batches

- **Long idle batches (`steps == 0`):** `stepTime` (and next batch's `replTime`) contain zero ECS steps and stay well under `200 ms`, keeping `guiFrameTime` at `200 ms` (or stepping it down by `20 ms` every 10 batches) `[STAT]`.
- **Long catch-up batches (`steps == 16`):** Both `stepTime` and the following batch's `replTime` cover `16` updates. If `>= 8` of the last `75` batches exceed `200 ms`, `guiFrameTime` jumps up immediately toward `400 ms` (`2.5 Hz`) and requires up to `100` fast batches (`20–40 s`) to step back down to `200 ms` `[STAT]`.
- **`CGame::GetEstimatedMaximumGameSpeed` (`RVA 0x11e010`) side effect:** Whenever real `speed > 0`, `CGame::Sync` pushes `replTime / (speed + 1)` into `singleReplTimes` (`m_data+0x1c8`) and `stepTime / speed` into `singleStepTimes` (`m_data+0x1f0`, window `75`). `GetEstimatedMaximumGameSpeed` returns `(350000 - avgRepl) / (avgStep + avgRepl)` `[STAT]`. Because `CGame::Sync` divides by **real `speed`** rather than granted `steps`, a `steps == 16` catch-up batch while real `speed == 1` inflates `singleStepTimes` up to `16x`, depressing the estimated maximum speed (which can force UI speed buttons to cap `2x`/`4x` down to `1x` `[HYPOTHESIS]` / `[TO VERIFY]`).

### 6.3 Pinning `guiFrameTime` to `200 ms` and `steps_per_tick_1x`

- **How `CGame+0x298` is set:** `UI::CameraAction::Record` (`RVA 0x4fc500`) writes `1` to `CGame+0x298`, and `UI::CameraAction::StopRecording` (`RVA 0x5001d0`) writes `0` `[STAT]`. Writing `CGame+0x298` directly violates the no-hardcoded-offset rule and conflicts with camera recording.
- **Runtime-resolvable zero-offset alternative (`CalcGuiFrameTime` `RVA 0x11d9e0`):**
  - Exact `.rdata` string ``"`anonymous-namespace'::CalcGuiFrameTime"`` (`RVA 0x36cd260`, **`count == 1`**) -> single RIP-relative `LEA` xref (`RVA 0x11db77`) -> unique `.pdata` function `RVA 0x11d9e0`, cross-checked as a direct callee of `CGame::Sync` (`RVA 0x12011c`, caller count `1`) `[STAT]`.
  - Prologue at `RVA 0x11d9e0`: `MOV byte ptr [RSP+0x18], R8B` (`5` B), `MOV dword ptr [RSP+0x10], EDX` (`4` B), `PUSH RBX` (`1` B), `SUB RSP, 0x50` (`4` B) — exact `5` B and `14` B boundaries, `0` RIP-relative relocations, `0` branches `[STAT]`. A SafetyHook `MidHook` setting `ctx.r8 = 1` (or `InlineHook` returning `200000`) pins `guiFrameTime = 200 ms` (`5 Hz`) with zero hardcoded offsets `[STAT]`.
- **`steps_per_tick_1x`:** Native `1x` executes `1` update (`200 ms` game time) per `200 ms` batch (`5 Hz`) when `guiFrameTime == 200 ms`. With a `5 Hz` network tick, **`steps_per_tick_1x = 1`** matches native `1x` (`1` update/tick), `2x` (`2` updates/tick), and `4x` (`4` updates/tick) `[STAT]`.

---

## 7. Other Six `CGameTime::GetSpeed` Callers and Direct `GameSpeed` Reads (Question 7, A5)

### 7.1 All 7 Callers of `CGameTime::GetSpeed` (`RVA 0x2a9c80`)

| # | Caller RVA | Function | Thread | Role / Simulation Interaction | Mark |
| :--- | :--- | :--- | :--- | :--- | :--- |
| 1 | `0x159b20` (`0x159b7e`) | `GameSim::Step` | `"Simulation Thread"` | Simulation step count (`StepsForBatch`). Only simulation-step caller. | `[STAT]` |
| 2 | `0x11fde0` (`0x11ffa8`) | `CGame::Sync` | `Main Thread` | `CalcGuiFrameTime` speed bucketing and `singleReplTimes`/`singleStepTimes` divisor. Does not mutate simulation state; affects batch cadence and speed estimate. | `[STAT]` |
| 3 | `0x65f700` | `UI::CGameUI::Update` | `Main Thread` | Passes `0 < GetSpeed()` to audio/UI update (`FUN_142bebcb0`). | `[STAT]` |
| 4 | `0x4fc500` | `UI::CameraAction::Record` | `Main Thread` | Diagnostic log `" - speedup: "`. | `[STAT]` |
| 5 | `0x656a90` | `"selectEntity"` handler | `Main Thread` | **Correction to `docs/re_notes/loop_state_ptr_40444.md` §1.5:** on selecting an `Animal` entity when `GetSpeed() > 0`, calls `FUN_140ba6400`, which builds `AnimalSetState` (type 0 via `FUN_1409f1d40`) and submits it through `CommandList::Add` (`RVA 0x9db1c0`). Remains `Main Thread` UI-initiated and intercepted by `sync_hook`. | `[STAT]` |
| 6 | `0x9b5c60` | `FUN_1409b5c60` (unique caller `RailVehicleAudioEmitter::Update` `0x9b6020`) | `Main Thread` / render audio | Gates vehicle audio `clacks`/`horn` updates. | `[STAT]` |
| 7 | `0x1298450` | `FUN_141298450` (callers `RailVehicleAudioEmitter::Update` `0x9b6020`, `RailVehicleTransformator::CalcUserTransfs` `0xc97470`, `RailVehicleTransformator::UpdateParticleSystem` `0xc983b0`) | `Main Thread` / render | Stores `(float)GetSpeed()` in audio/transformator/particle parameter struct. | `[STAT]` |

### 7.2 Direct Reads of `ecs::component::GameSpeed` on `"Simulation Thread"`

Exhaustive audit of `ecs::component::GameSpeed::RTTI_Type_Descriptor` (`RVA 0x3d4e088`, 35 xrefs / 16 functions) and `GetComponent<GameSpeed>` (`RVA 0x2a4210`, 7 callers) confirms **zero C++ simulation systems read `GameSpeed.speedup` (`+0x04`) directly** `[STAT]`:

- The other 6 callers of `GetComponent<GameSpeed>` (`RVA 0x2a4210`) read only `+0x00` (`millisPerDay`): `CGameTime::GetMillisPerDay` (`RVA 0x2a9c60`), `ecs::time_util::TickDays` (`RVA 0xbb6430`), `CGameTime::GetDate` (`RVA 0x2a9810`), `FUN_1402a99e0`, `CGameTime::GetDayNumber` (`RVA 0x2a9b10`), and `SetMillisPerDay` (`RVA 0xbb6100`) `[STAT]`.
- Remaining RTTI xrefs are `SetSpeed` (`RVA 0xbb61e0`, writes `+0x04`), ECS storage/replication/save/load (`RVA 0x142190`, `0x143640`, `0x1459b0`, `0x1546c0`, `0x154ac0`, `0x15a600`, `0x18f250`, `0x1b2e40`), and Lua component reflection/bindings (`RVA 0xee27a0`, `0xf48c80`, `0x17a2880`, `0x17a2ba0`, `0x18bedc0`) `[STAT]`.
- Lua scripts calling `api.engine.getComponent(worldEntity, ComponentType.GAME_SPEED)` (`RVA 0xee27a0`) observe the real `GameSpeed` component (unaffected by overriding `CGameTime::GetSpeed` inside `GameSim::Step`) `[STAT]`.

---

## 8. `CommandList::Swap` Prologue and Runtime Resolution (Question 8, A6)

### 8.1 Prologue Disassembly (`RVA 0x9db520`, Total Size `256` B)

| Offset | Length | Instruction | Notes |
| :--- | :---: | :--- | :--- |
| `+0x00` | `5` B | `MOV qword ptr [RSP + 0x18], RDI` | Exact `5` B boundary (near JMP safe) `[STAT]` |
| `+0x05` | `2` B | `PUSH R14` | |
| `+0x07` | `4` B | `SUB RSP, 0x20` | |
| `+0x0b` | `3` B | `MOV R14, RCX` | Exact `14` B boundary (`+0x00..+0x0d`, far JMP safe) `[STAT]` |
| `+0x0e` | `3` B | `MOV RDI, RDX` | |
| `+0x11` | `3` B | `MOV RCX, qword ptr [RCX]` | |
| `+0x14` | `3` B | `CMP RDX, RCX` | |
| `+0x17` | `6` B | `JZ +0xa0` | First branch starts at `+0x17` (`23` B from entry) `[STAT]` |

- **RIP-relative instructions in first 23 B (`+0x00..+0x16`):** `0` `[STAT]`.
- **Branches inside or jumping into `+0x00..+0x16`:** `0` (internal branch targets are `+0x39`, `+0x45`, `+0x5d`, `+0x93`, `+0xbd`, `+0xde`; unique external code xref is direct `CALL` at `RVA 0x120017` in `CGame::Sync`) `[STAT]`.
- `CommandList::Swap` entry is safe for both a SafetyHook `MidHook` and an `InlineHook` `[STAT]`.

### 8.2 Runtime Resolution (`count == 1`)

1. Scan `.rdata` for exact NUL-terminated `"CommandList::Swap"` (`RVA 0x3743fe8`) -> **`count == 1`** `[STAT]`.
2. Collect RIP-relative `LEA` xrefs in `.text` (`RVA 0x9db5dd`, `RVA 0x9db5fe`) and map to enclosing `.pdata` functions -> **`1`** unique function (`RVA 0x9db520`) `[STAT]`.
3. Cross-check against `CGame::Sync` (`RVA 0x11fde0`, resolved via `"CGame::Sync"` `count == 1`): `CGame::Sync` contains a direct `CALL` to `RVA 0x9db520` (`RVA 0x120017`, exact caller count `1`) `[STAT]`.

---

## 9. Assumptions A1–A6

| Assumption | Verdict | Mark | Key Evidence |
| :--- | :--- | :--- | :--- |
| **A1** | **Does not hold across arbitrary threads; holds on `Main Thread` only** | `[STAT]` | Single `std::vector<Command>` at `CGame+0x1e8`, but **no lock** protects `m_data->commands` in `Add` or `Swap`. Serialization relies strictly on all `Add` callers running on `Main Thread`. Also, `Swap` invokes previous-batch completion callbacks (`m_data->signal`) *before* swapping `m_data->commands`, so an entry `MidHook` increments `swaps_` before those callbacks run. |
| **A2** | **Holds** | `[STAT]` | One pre-barrier batch runs before the first `Sync`/`Swap`; thereafter `simDone`/`mainReady` enforce strict 1:1 pairing between `CommandList::Swap` and `RunGameSimLoop` batches. `apply_command` executes before `GameSim::Step` even when `steps == 0`. `onSync()` runs before `Swap`. `StopGameSim` exits cleanly and discards unexecuted commands on world stop. |
| **A3** | **Holds** *(with type-57 caveat)* | `[STAT]` | `GetSpeed()` in `GameSim::Step` sets only the loop count (`max(speed, g_debugPendingSteps)`), `dt = 0.2f` is fixed, no ECS system reads speed or batch count, and `0..16` (up to `64`) passes all assertions. Caveat: command type 57 (`GamePerformSimulationSteps`) writes `DAT_1440a2850` directly, bypassing `GetSpeed() == 0`. |
| **A4** | **Does not hold** | `[STAT]` | Entities do not move on `steps == 0`, **but** `tickCount += 1` directly feeds `LandVehicleMoveSystem::Update2`, `AccountSystem::Update2`, and `TickEpoch` (`parcel_util::CheckAddedAndExisting`), **and** `ecs::GameScriptSystem::Update(0, 0.0f)` runs all scripts, commits `state:set()`, and flushes script commands. Differing idle-batch counts on two peers diverge simulated state. |
| **A5** | **Holds** | `[STAT]` | All 6 other `GetSpeed` callers are `Main Thread` / render / audio; zero C++ simulation systems read `GameSpeed.speedup` directly. (`CGame::Sync` uses real speed for `CalcGuiFrameTime`/`GetEstimatedMaximumGameSpeed`; `selectEntity` gates `AnimalSetState` via `CommandList::Add`, intercepted by `sync_hook`.) |
| **A6** | **Holds** | `[STAT]` | Clean `5` B / `14` B prologue boundaries, `0` RIP-relative relocations and `0` jumps in the first `23` B, and `"CommandList::Swap"` resolves with `count == 1` alongside the `CGame::Sync` cross-check. |

---

## 10. What D-160 Must Change

1. **Blocker (A4 — `tickCount` determinism):** Override `CGameTime::GetTickCount` (`RVA 0x2a9ca0`) on `"Simulation Thread"` (returning `GetUpdateCount(cgt)`) whenever `det_tick_step` is active; otherwise differing counts of `steps == 0` idle batches diverge `LandVehicleMoveSystem::Update2`, `AccountSystem::Update2`, and `TickEpoch` comparisons immediately (`[STAT]`).
2. **High (A4 — `dt == 0` script updates):** Audit vanilla scripts for state mutations or `sendCommand` calls on `dt == 0.0f`, and suppress or gate non-MF3 script `update`/`postUpdate` execution during `steps == 0` idle batches (or treat unguarded script mods as incompatible) (`[STAT]`).
3. **High (A1 — `Main Thread` discipline & post-call `Swap` hook):** Keep every MF3 `CommandList::Add` call (both local deferred releases and GUI replays) strictly on `Main Thread`, since `CommandList` has no vector lock. Replace the entry `MidHook` on `CommandList::Swap` with a **post-call `InlineHook`** (same clean `5` B / `14` B prologue; also aligns with `tick_stepper.hpp`'s `post-call` comment) so `note_swap()` fires only after `m_data->commands` has swapped into `m_data+0x150` and previous-batch completion callbacks have finished (`[STAT]`).
4. **Medium (Q6 — `steps_per_tick_1x` and `CalcGuiFrameTime` pinning):** Set `steps_per_tick_1x = 1` for `5 Hz` native parity (`1x = 1`, `2x = 2`, `4x = 4`). Consider pinning `guiFrameTime` to `200 ms` via a zero-offset SafetyHook on `CalcGuiFrameTime` (`RVA 0x11d9e0`, `count == 1`) instead of `CGame+0x298`, and keep `tick_step_max_per_batch` conservative so catch-up bursts do not depress `CGame::GetEstimatedMaximumGameSpeed` (`RVA 0x11e010`) (`[STAT]` / `[HYPOTHESIS]`).
5. **Low / Defense-in-depth (Q4 — command type 57):** Ensure `sync_hook` blocks `GamePerformSimulationSteps` (type 57) in multiplayer sessions so it cannot increment `DAT_1440a2850` and bypass `GetSpeed() == 0` (`[STAT]`).

---

## 11. Not Established

1. **Exhaustive call-graph-to-`WinMain` thread proof for all 37 UI-range `CommandList::Add` callers (`RVA 0x4ae260`..`0x78a1d0`):** Only the 8 non-UI-range / boundary callers (`0x120930`, `0x656a90 -> 0xba6400`, `0xdbc1c0`, `0x27ee670`, `0x28c6a10`, `0x28c7260`) plus sampled `CGameUI`/`CameraAction` callers were traced directly `[STAT]`; the remaining UI callers were classified by their `UI::*` address range and prior `[GAME]` observations (`docs/re_notes/command_layer_40444.md`).
2. **Remaining 28 of 32 `UI::GameStateSwapContext` (`onSync`) subscribers:** Only 4 representative subscribers (`CGameUI`, `Bulldozer`, `StreetBuilder`, `TerrainModifier`) were decompiled `[STAT]`. Whether any of the other 28 calls `CommandList::Add` is `not established`, though `onSync()` runs before `CommandList::Swap` regardless.
3. **Writer of the `CGame+0x2a0..+0x2a8` sync blocker:** Checked at `CGame::Sync` entry (`std::weak_ptr`), not traced back to its setter; skipped syncs also skip `CommandList::Swap`.
4. **Specific vanilla Lua scripts in `base/` reacting to `dt == 0.0f`:** Individual `.lua`/`.tl` files in `base/` were not audited in this binary-only pass; statically, `ecs::GameScriptSystem::Update` invokes all active scripts on `dt = 0.0f`.
5. **Runtime/in-game verification items (`[TO VERIFY]`):** Visual interpolation smoothness when `steps > 4`, whether catch-up bursts (`steps == 16`) actually trigger UI speed clamping through `GetEstimatedMaximumGameSpeed`, and two-instance determinism with `det_tick_step=1` plus the `tickCount` fix.
