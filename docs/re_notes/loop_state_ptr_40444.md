# Simulation Loop, Game State Pointer, and World Lifecycle — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 (no game execution, no binary modification, no hook code)
- **Scope:** Simulation loop (`CGame::RunGameSimLoop`, `CGame::Sync`, `GameSim::Step` / `StepsForBatch`), state pointer path (`GameSim -> GameState -> CGameTime / ecs::Engine`), double-buffered `CGameTime` reconciliation with Probe B, world load and state replication (`GameState::Replicate`, `CGame::StartGameSim`), and world teardown (`UI::CMenuUI::StopGame`, `CGame::StopGameSim`, `CGame::~CGame`). Incorporates thread-pool findings from `docs/re_notes/thread_pools_40444.md` (PR 60) without repeating that analysis.
- **Note on RVAs and struct offsets:** All RVAs and struct offsets in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; every hook target and helper getter is resolved at runtime with exact uniqueness (`count == 1`, fail-closed otherwise).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation), `[GAME]` (prior in-game measurements cited from `docs/spike_40444.md`, `docs/re_notes/probes_alloc_gametime_40444.md`, or `docs/re_notes/session_lifecycle_40444.md`), `[HYPOTHESIS]`, `[TO VERIFY]`, `undetermined`.

---

## Summary Table

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | Simulation loop (`Game.cpp`): signature, thread, frequency, relation to `CGame::Sync` and `StepsForBatch` | Two distinct functions on two threads: `CGame::RunGameSimLoop(CGame* [RCX])` (`RVA 0x11e9a0`) runs on `"Simulation Thread"` and drives the barrier/replicate/commands/step loop; `CGame::Step` (`RVA 0x11fb40`) -> `CGame::Sync` (`RVA 0x11fde0`) runs on `Main Thread` at an adaptive `guiFrameTime` of `200–400 ms` (`2.5–5 Hz`, initialized to `200 ms`). `GameSim::Step(GameSim* [RCX], uint64_t frameTimeUs [RDX])` (`RVA 0x159b20`) is **not** the same function as `RunGameSimLoop` or `Sync`: it is called exclusively by `CGame::RunGameSimLoop` (2 call sites: initial pre-barrier batch and main loop) on `"Simulation Thread"`, and **is** the `StepsForBatch` function (unique `CALL CGameTime::GetSpeed` at `RVA 0x159b7e`). Corrects the prior-art note in `docs/re_notes/prior_art_mpfever_feverlink.md` §3.3 that placed `GameSim::Step` on the main thread inside `CGame::Sync`. | `[STAT]` |
| 2 | Pointer path from state arg to `CGameTime` and `ecs::Engine`; MPFever `+0x28` / `+0x18` hypothesis; zero-offset getters | Build-40444 layout confirms the MPFever hypothesis: inside `GameSim::Step`, `gs = *(GameSim* + 0x08)` is `GameState*`, `*(gs + 0x18)` is `ecs::Engine*`, and `*(gs + 0x28)` is `CGameTime*` (which also holds `ecs::Engine*` at `+0x08`). All struct offsets are version-dependent and **do not need to be hardcoded**: at the unique `CALL CGameTime::GetSpeed` inside `GameSim::Step` (`RVA 0x159b7e`), `RCX` already holds the authoritative live `CGameTime*`, which can be passed directly to the game's own thin getters `CGameTime::GetUpdateCount` (`RVA 0x2a9d60`), `CGameTime::GetGameTime` (`RVA 0x2a9cf0`), and `CGameTime::GetSpeed` (`RVA 0x2a9c80`). | `[STAT]` |
| 3 | Two `CGameTime` objects (Probe B): roles, threads, and identifying the simulation object without addresses | `CGame::Data` owns **two full `GameState` copies** (`gameStates[0]` and `gameStates[1]`), each with its own `ecs::Engine` and `CGameTime`. Neither is permanently "sim" or "UI": `CGame::Sync` ping-pong flips `simIdx = 1 - simIdx` every batch (`CGame+0x1e0` exposes `gameStates[1 - simIdx]` to UI/render while `"Simulation Thread"` steps `gameStates[simIdx]`). **Both** fire `CGameTime::GameTimeChanged` on `"Simulation Thread"`: the active buffer during `GameSim::Step` -> `TickDays`, and the newly flipped buffer during `CGame::RunGameSimLoop` -> `GameState::Replicate` replaying the prior batch's deltas. Fully reconciles every Probe B `[GAME]` count (`403`, `504`, `1814`, `0/673`, `1245/1245`). The active simulation `CGameTime*` for the current batch is always `RCX` at `CALL CGameTime::GetSpeed` in `GameSim::Step`. | `[STAT]` / `[GAME]` |
| 4 | World load: state creation, pointer change, and replication (`ReplDetour` equivalent) | Every world load or new game heap-allocates a **brand-new** `CGame` (`LoadGame` `RVA 0x32c460` or `StartNewGame::<lambda_2>` `RVA 0x69dc70`), constructing a new `CGame::Data`, two new `GameState`s, two new `GameSim`s, and a new `"Simulation Thread"` (never rebuilt in-place; heap ABA address reuse across asynchronous frees remains theoretically possible). `GameState::Replicate(src, dst, replIdx)` (`RVA 0x256550`) exists in build 40444 with exact caller count **2**: `CGame::StartGameSim` (`RVA 0x11f7e0`, once per world load on `"Game Init Thread"`, before spawning `"Simulation Thread"`) and `CGame::RunGameSimLoop` (`RVA 0x11e9a0`, once per batch on `"Simulation Thread"`). | `[STAT]` |
| 5 | World teardown signal: exact once-per-world function and Method A vs Method B comparison | **Method A (teardown lifecycle event) is recommended.** `CGame::StopGameSim(CGame* [RCX])` (`RVA 0x11fca0`, unique caller `UI::CMenuUI::StopGame` `RVA 0x6a8f70`) is called **once per live world** synchronously on `Main Thread` on exit to menu, save reload, resync reload, and quit; it joins `"Simulation Thread"` before returning and pairs 1:1 with `CGame::StartGameSim`. **`CGame::~CGame` (`RVA 0x11b560`) is unsafe as a primary teardown signal** because `StopGame` runs it on a detached background thread that can race past the next world's load. `GameSave` (type 13) executes synchronously inside `RunGameSimLoop` on `"Simulation Thread"`, silencing ticks for 12–16 s without triggering `StopGameSim`, which causes false kills under Method B timeouts. | `[STAT]` / `[GAME]` |
| 6 | Runtime target resolution (`count == 1`, zero hardcoded RVAs/offsets/AOBs) | Exact `count == 1` chains verified for every target using `.rdata` strings, `.pdata` bounds, PE IAT, and Zydis decoding: `CGame::RunGameSimLoop`, `CGame::Sync`, `GameSim::Step`, `CGameTime::GetSpeed` + its unique call site in `GameSim::Step`, `CGameTime::GetUpdateCount` (reusing PR 60's `AnimalMoveSystem::Update2` anchor), `CGameTime::GetGameTime`, `GameState::Replicate`, `CGame::StartGameSim`, `UI::CMenuUI::StopGame`, `CGame::~CGame`, and `CGame::StopGameSim`. | `[STAT]` |
| 7 | Risks, threading relative to existing hooks, and replacing `Update` getter reads | Skipping `RunGameSimLoop` deadlocks `CGame::Sync` and `CGame::StopGameSim`. Skipping `GameSim::Step` skips the previous-frame interpolation snapshot (`RVA 0x159da0`), `tickCount++`, and pause `GameScriptSystem::Update(0, 0.0f)`, risking `UI::particle_manager_util::UpdateParticleSystemInstance` (`RVA 0x8679c0`) `emitCount` assertions; taking the game's `steps == 0` path via the single `GetSpeed` site is safe. With PR 60's 1-worker script pool active, `RunGameSimLoop`, `GameSim::Step`, `GameState::Replicate`, `GameTimeChanged`, and `GameScriptSystem::Update` all execute on `"Simulation Thread"`. Because `2x`/`4x` batches execute multiple steps inside one `GameSim::Step` call, a batch-only hook cannot simply cache one static `updateCount` for all steps, but passing the live `active_cgt` (or maintaining a `Simulation Thread`-only counter synced at `GameSim::Step` entry and advanced per step) eliminates both multi-thread `0xc0000005` crashes and Probe B replication noise. | `[STAT]` / `[HYPOTHESIS]` |

---

## 1. Simulation Loop (`CGame::RunGameSimLoop`), `CGame::Sync`, and `GameSim::Step`

### 1.1 Thread Split and Signatures

Simulation stepping in `Game.cpp` is split across two functions executing on two threads synchronized via a condition-variable handshake (`_Mtx_t` + `_Cnd_t` in `CGame::Data`) `[STAT]`:

| Function | Build 40444 RVA | Win64 ABI Signature | Thread | Callers |
| :--- | :--- | :--- | :--- | :--- |
| `CGame::RunGameSimLoop` | `0x11e9a0` | `void RunGameSimLoop(CGame* this [RCX])` | `"Simulation Thread"` | 1 (`0x116640` thunk <- thread entry `0x117530` <- `_beginthreadex` in `CGame::StartGameSim` `0x11f7e0`) |
| `CGame::Step` | `0x11fb40` | `void Step(CGame* this [RCX], int64_t dt_us [RDX], std::function<void()> const& onSync [R8])` | `Main Thread` | 1 (`UI::CGameUI::Update` `0x65f700`) |
| `CGame::Sync` | `0x11fde0` | `bool Sync(CGame* this [RCX], std::function<void()> const& onSync [RDX])` | `Main Thread` | 1 (`CGame::Step` `0x11fb40`) |
| `GameSim::Step` (`StepsForBatch`) | `0x159b20` | `void Step(GameSim* this [RCX], uint64_t frameTimeUs [RDX])` *(note: caller also loads `*(CGame+0x164)` into `R8D`, unused in body)* | `"Simulation Thread"` | 2 (both inside `CGame::RunGameSimLoop`: `0x11eab6` initial pre-barrier batch, `0x11f464` main loop) |

**Correction to prior art:** `docs/re_notes/prior_art_mpfever_feverlink.md` §3.3 described `GameSim::Step` as being called on the main thread by `CGame::Sync`. In build 40444, `CGame::Sync` runs on `Main Thread` and performs only buffer publication, `CommandList::Swap`, and condition-variable signaling; `GameSim::Step` is invoked **exclusively** by `CGame::RunGameSimLoop` on `"Simulation Thread"` `[STAT]`.

### 1.2 Frequency and Batch Cadence

- `CGame::Step` accumulates `m_data->totalTime += dt_us` and calls `CGame::Sync` whenever `totalTime >= lastSyncTime + guiFrameTime` `[STAT]`.
- `guiFrameTime` (`m_data+0x218`) is initialized to **`200,000 us` (200 ms = 5 Hz)** in `CGame::Data::Data` (`RVA 0x119550`) and dynamically adjusted by `CalcGuiFrameTime` (`RVA 0x11d9e0`) in `20 ms` increments between **`200 ms` and `400 ms`** (`(i + 10) * 20000`, `i` in `0..10`) based on the 90th percentile of `(stepTime + replTime)` over the last 75 batches (fixed at `200 ms` when camera recording sets `CGame+0x298 = 1`) `[STAT]`.
- `CGame::RunGameSimLoop` always passes constant **`200,000 us` (`200 ms`)** as `frameTimeUs` to `GameSim::Step` (`RVA 0x11eab6` and `RVA 0x11f464`), regardless of `guiFrameTime` `[STAT]`.

### 1.3 Exact Batch Execution Order (Handshake Between Both Threads)

1. **Pre-barrier initial batch (`"Simulation Thread"`):** Immediately upon entering `CGame::RunGameSimLoop` (`RVA 0x11e9a0`), before waiting on the condition variable, the thread executes one initial `GameSim::Step(gameSims[simIdx], 200000)` (`RVA 0x11eab6`), reads `CGameTime::GetGameTime` (`RVA 0x11eaf8`), sets `m_data->simDone = 1`, signals `_Cnd_signal`, and enters `_Cnd_wait` until `m_data->mainReady != 0` `[STAT]`.
   - This directly explains the `[GAME]` observation in `docs/re_notes/session_lifecycle_40444.md` §2: `ecs::GameScriptSystem::Update` fires once during world load (`n=1`) and then pauses for ~11.4 s until `Main Thread` finishes `UI::CMenuUI::StartGame` (`RVA 0x6a5790`, building `CGameUI`/materials/Vulkan pipelines) and executes its first `CGame::Sync`.
2. **Sync handshake (`Main Thread`, `CGame::Sync` `RVA 0x11fde0`):**
   - Performs a non-blocking poll (`FUN_140117c70` with `deadline = now`) on `m_data->simDone` under `m_data+0xb8` mutex. If `simDone == 0`, returns `false` without blocking rendering.
   - When `simDone == 1`:
     1. Calls `CGameTime::GetSpeed` (`RVA 0x11ffa8`) on `gameStates[simIdx]->cgameTime` for `CalcGuiFrameTime` speed bucketing.
     2. Clears `gameStates[simIdx]->engine->allowPostAndNestedChangesHack` (`+0x1f8 = 0`).
     3. Publishes `*(CGame + 0x1e0) = gameStates[simIdx]` (UI/renderer now reads the just-simulated buffer).
     4. Flips **`m_data->simIdx = 1 - m_data->simIdx`**.
     5. Runs the `onSync()` callback and invokes **`CommandList::Swap(*(CGame + 0x1e8), m_data + 0x150)`** (`RVA 0x9db520`, unique caller in binary) to move queued UI/network commands into `m_data`'s simulation command vector (`0x38` B per command).
     6. Sets `simDone = 0`, `mainReady = 1`, unlocks mutex, and calls `_Cnd_signal` to wake `"Simulation Thread"` `[STAT]`.
3. **Steady-state loop body (`"Simulation Thread"`, `CGame::RunGameSimLoop`):**
   1. Wakes from `_Cnd_wait`, clears `mainReady = 0`.
   2. Checks `if (m_data->stop != 0)` -> cleans up and **returns** (unique exit path `RVA 0x11f4ff`..`0x11f543`).
   3. Asserts `simIdx == 1 - oldSimIdx` and `!gameStates[simIdx]->engine->allowPostAndNestedChangesHack`.
   4. Calls **`GameState::Replicate(gameStates[oldSimIdx], gameStates[simIdx], 0)`** (`RVA 0x256550`, call site `RVA 0x11f1ea`) to replay all ECS deltas produced during the prior batch onto the newly active buffer.
   5. Asserts `IsReplicaEmpty(0)` and sets `gameStates[simIdx]->engine->allowPostAndNestedChangesHack = 1`.
   6. Calls `FUN_140157ff0(gameSims[simIdx])`, then iterates over all swapped commands in `m_data+0x150..+0x158` and invokes the command dispatcher (`FUN_1409ea530`, `apply_command.cpp`, call site `RVA 0x11f326`) on `gameStates[simIdx]`.
   7. Calls **`GameSim::Step(gameSims[simIdx], 200000)`** (`RVA 0x159b20`, call site `RVA 0x11f464`).
   8. Calls `CGameTime::GetGameTime` (`RVA 0x11f48b`), sets `simDone = 1`, signals `_Cnd_signal`, and loops back to `_Cnd_wait` `[STAT]`.

### 1.4 Inside `GameSim::Step` (`StepsForBatch`, `RVA 0x159b20`)

`GameSim::Step` is the exact function corresponding to `StepsForBatch` in prior art `[STAT]`:

```text
GameSim::Step(GameSim* this [RCX], uint64_t frameTimeUs [RDX]):
  assert(frameTimeUs >= 1000)                           // passed 200000 us
  gs = this->gameState                                  // +0x08
  FUN_140159da0(gs->engine)                             // snapshot previous-frame interpolation states
  pending = atomic_xchg(&g_debugPendingSteps, 0)        // DAT_1440a2850, cap = 0x40 (64); excess added back
  speed = CGameTime::GetSpeed(gs->gameTime)             // UNIQUE call site RVA 0x159b7e -> RVA 0x2a9c80
  steps = max(speed, pending)                           // R12D = max(EAX, EBX)
  if (steps == 0):                                      // pause path
      FUN_140bb6360(gs->engine, gs->worldEntity, 0)     // tickCount += 1; updateCount unchanged
      gs->gameScriptSystem->Update(gs->engine, 0, 0.0f) // virtual slot +0x58
  else:                                                 // active simulation path
      millis = frameTimeUs / 1000                       // 200 ms
      dt = millis * 0.001f                              // 0.2f
      assert(millis > 0 && dt > 0.0f)
      for i in 0 .. steps - 1:
          assert(this->data->invokeModificationLater.empty())
          FUN_140bb6430(gs->engine, gs->worldEntity, millis) // ecs::time_util::TickDays -> advances gameTime, fires GameTimeChanged
          run_and_clear(invokeModificationLater)
          FUN_140bb6360(gs->engine, gs->worldEntity, 1)      // tickCount += 1; updateCount += 1
          ecs::Engine::Step(gs->engine, dt)                  // RVA 0x2be6780 (includes ecs::GameScriptSystem::Update)
```

Key properties verified `[STAT]`:
- `DAT_1440a2850` (`g_debugPendingSteps`) is written only by the internal debug panel (`CreateSimulationAndTheadPanel` `RVA 0x735530` -> `RVA 0x739250`); in normal gameplay it is always `0`.
- `FUN_140159da0` (previous-frame snapshot for `GameTime`, `ModelInstanceList`, `ModelPerson`, `MovePath`, `MovePathAircraft`) runs unconditionally **before** `GetSpeed` on every batch, including pause.
- In pause (`steps == 0`), `tickCount` still increments and `ecs::GameScriptSystem::Update` still executes once per batch with `dt = 0.0f`, while `TickDays`, `updateCount++`, and `ecs::Engine::Step` are skipped.

### 1.5 All 7 Callers of `CGameTime::GetSpeed` (`RVA 0x2a9c80`)

| # | Caller RVA | Role | Thread | Notes |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `0x159b20` (`GameSim::Step`, site `0x159b7e`) | Simulation step count (`StepsForBatch`) | `"Simulation Thread"` | **Only simulation-logic caller** `[STAT]` |
| 2 | `0x11fde0` (`CGame::Sync`, site `0x11ffa8`) | Speed bucketing for `CalcGuiFrameTime` | `Main Thread` | Used for `count == 1` resolution of `GetSpeed` `[STAT]` |
| 3 | `0x65f700` (`UI::CGameUI::Update`) | UI particle/animation/sound `dt` scaling | `Main Thread` | Must see true game speed `[STAT]` |
| 4 | `0x4fc500` (`UI::CameraAction::Record`) | Logs `" - speedup: "` when recording video | `Main Thread` | Diagnostic log only `[STAT]` |
| 5 | `0x656a90` (`"selectEntity"` handler) | Plays animal selection audio only if `speed > 0` | `Main Thread` | UI audio `[STAT]` |
| 6 | `0x9b5c60` (vehicle audio update) | Vehicle sound clacks/horn pitch | `Main Thread` / render audio | Must see true game speed `[STAT]` |
| 7 | `0x1298450` (sound parameter builder) | Stores `(float)GetSpeed()` into audio param struct (called by `0x9b6020`, `0xc97470`, `0xc983b0`) | `Main Thread` / render audio | Must see true game speed `[STAT]` |

---

## 2. Game State Pointer Path and Zero-Offset Getters

### 2.1 Build-40444 Object Layout (Documentation Only — Do Not Hardcode)

The object graph verified from constructors (`CGame::CGame` `0x118720`, `CGame::Data::Data` `0x119550`, `GameSim::GameSim` `0x14bf60`, `GameState::GameState` `0x1ef880`, `CGameTime::CGameTime` `0x2a7160`) is `[STAT]`:

| Struct (Size) | Field Offset (40444) | Type / Role |
| :--- | :--- | :--- |
| `CGame` (`0x2b0` B) | `+0x164` | `int32_t initVersion` |
| | `+0x1e0` | `GameState*` (currently published UI/render buffer) |
| | `+0x1e8` | `CommandList*` (pending UI/network commands; swapped in `CGame::Sync`, replaced in `CGame::StopGameSim`) |
| | `+0x1f0` | `CGame::Data* m_data` |
| | `+0x298` | `bool forceFixedGuiFrameTime` (set by `CameraAction::Record`) |
| `CGame::Data` (`0x230` B) | `+0x78`, `+0x80` | `GameState* gameStates[2]` (double-buffered simulation/UI states) |
| | `+0x88`, `+0x90` | `GameSim* gameSims[2]` (paired 1:1 with `gameStates[0..1]`) |
| | `+0x98` | `int32_t simIdx` (`0` or `1`; flipped on every `CGame::Sync`) |
| | `+0xa0..+0xaf` | `std::thread simThread` (`+0xa8` = thread ID, `0` when not joinable) |
| | `+0xb0` | `std::atomic<bool> stop` |
| | `+0xb8` / `+0x108` | `_Mtx_t` (`0x50` B) / `_Cnd_t` (`0x48` B) handshake pair |
| | `+0x150..+0x160` | `std::vector<Command>` (commands swapped from `CGame+0x1e8`) |
| | `+0x198` / `+0x199` | `bool simDone` / `bool mainReady` |
| | `+0x1a0` / `+0x1a8` / `+0x218` | `int64_t totalTime` / `int64_t lastSyncTime` / `int32_t guiFrameTime` |
| `GameSim` (`0x18` B) | `+0x00` | `GameRes*` |
| | **`+0x08`** | **`GameState* gameState`** |
| | `+0x10` | `GameSim::Data*` |
| `GameState` (`0x218` B) | **`+0x18`** | **`ecs::Engine*`** (`std::unique_ptr<ecs::Engine>`, size `0x200` B) |
| | **`+0x28`** | **`CGameTime*`** |
| | `+0x1d8` | `ecs::GameScriptSystem*` |
| | `+0x208` / `+0x20c` | `ecs::Entity worldEntity` / `ecs::Entity localPlayerEntity` |
| `CGameTime` (`0x50` B) | `+0x00` | `vftable` |
| | **`+0x08`** | **`ecs::Engine*`** (identical pointer to `*(GameState* + 0x18)`) |
| | `+0x10` | `std::shared_ptr<CGameTimeData>` (`*(+0x10)` holds `int32_t worldEntity` at `+0x00`) |
| `ecs::component::GameTime` | `+0x00` / `+0x3c` / `+0x40` | `int64_t gameTime` / `int32_t tickCount` / `int32_t updateCount` |
| `ecs::component::GameSpeed` | `+0x04` | `int32_t speedup` (`0` / `1` / `2` / `4`) |

**Verification of MPFever hypothesis (`"time = state + 0x28, +0x18 readable"`):** **Confirmed `[STAT]`** on build 40444. From `GameSim*` (`RCX` of `GameSim::Step`), `gs = *(GameSim* + 0x08)` is `GameState*`, `*(gs + 0x18)` is `ecs::Engine*`, and `*(gs + 0x28)` is `CGameTime*`.

### 2.2 Eliminating All Hardcoded Struct Offsets in Runtime Code

Every offset in §2.1 (`+0x08`, `+0x18`, `+0x28`, `+0x3c`, `+0x40`, `+0x1f0`) is compiler- and version-dependent and **must not** be hardcoded in `game_bridge/`. Runtime code avoids all of them completely `[STAT]`:

1. **Obtaining the live `CGameTime*` with zero offsets:**
   - Inside `GameSim::Step` at the unique `CALL CGameTime::GetSpeed` site (`RVA 0x159b7e`), the game's own code has already dereferenced `GameSim -> GameState -> CGameTime` and placed `CGameTime*` in **`RCX`**.
   - Equivalently, if using a TLS-gated InlineHook on `CGameTime::GetSpeed` active only during `GameSim::Step` (§7.2 Option 1), `CGameTime*` arrives directly as parameter 1 (`this`).
2. **Reading `updateCount`, `gameTime`, and `speed` via the game's own thin getters:**
   Every `CGameTime` getter is an 8-instruction (`27` B) wrapper that reads `CGameTime+0x08` (`ecs::Engine*`) and `CGameTime+0x10` (`worldEntity`), calls `ecs::Engine::GetComponent<T>`, and returns the typed field directly `[STAT]`:

| Getter | Build 40444 RVA | Win64 ABI Signature | Component Field (40444) | Runtime Resolution (§6) |
| :--- | :--- | :--- | :--- | :--- |
| `CGameTime::GetSpeed` | `0x2a9c80` | `int32_t GetSpeed(const CGameTime* [RCX])` | `GameSpeed+0x04` (`speedup`) | Verified `count == 1` (§6.2) |
| `CGameTime::GetUpdateCount` | `0x2a9d60` | `int32_t GetUpdateCount(const CGameTime* [RCX])` | `GameTime+0x40` (`updateCount`) | Verified `count == 1` (§6.3) |
| `CGameTime::GetGameTime` | `0x2a9cf0` | `int64_t GetGameTime(const CGameTime* [RCX])` | `GameTime+0x00` (`gameTime`) | Verified `count == 1` (§6.4) |
| `CGameTime::GetTickCount` | `0x2a9ca0` | `int32_t GetTickCount(const CGameTime* [RCX])` | `GameTime+0x3c` (`tickCount`) | Documented only (not required for lockstep) |

Passing the captured `CGameTime*` into resolved `GetUpdateCount` / `GetGameTime` / `GetSpeed` reads every needed field without encoding a single struct offset.

---

## 3. Two `CGameTime` Objects and Probe B Reconciliation

### 3.1 Ping-Pong Double Buffering (Not Static "Sim" vs "UI")

Every `CGame` instance allocates **two symmetric `GameState` copies** (`gameStates[0]` and `gameStates[1]`), each owning its own `ecs::Engine` and `CGameTime` (`gameStates[0]->cgameTime` and `gameStates[1]->cgameTime`) `[STAT]`.

- **Neither `CGameTime` object is permanently "sim" or "UI".**
- On every `CGame::Sync`, `simIdx` flips (`0 -> 1 -> 0`):
  - The buffer that just finished `GameSim::Step` is published to `CGame+0x1e0` as the read-only **UI/render buffer** for the next `200–400 ms` frame interval.
  - The other buffer becomes the active **simulation buffer** (`gameStates[simIdx]`) for `"Simulation Thread"`.

### 3.2 Why Both Objects Fire `CGameTime::GameTimeChanged` on `"Simulation Thread"`

`CGameTime::ComponentChanged` (`RVA 0x2a9130`) invokes `CGameTime::GameTimeChanged` (`RVA 0x2a94b0`) **if and only if `GameTime.gameTime` (`+0x00`) changed** `[STAT]`. Both buffers change `gameTime` on **`"Simulation Thread"`** in every non-pause batch:

1. **During `GameSim::Step(gameSims[simIdx])` (live simulation):** For each step `i` in `0 .. steps - 1`:
   - `TickDays` (`RVA 0xbb6430`) advances `gameTime += 200` and calls `ecs::Engine::NoteComponentChanged` (`RVA 0x2be48c0`), which fires **`CGameTime[simIdx]::GameTimeChanged`** **before** `FUN_140bb6360` increments `updateCount` by `+1`.
   - `NoteComponentChanged` simultaneously appends a replication delta record (`type 0xb`) to `gameStates[simIdx]->engine`'s replicator queue.
   - `FUN_140bb6360` then increments `tickCount` and `updateCount` and calls `NoteComponentChanged` again (`gameTime` unchanged -> does **not** fire `GameTimeChanged`).
   - `ecs::Engine::Step` runs `ecs::GameScriptSystem::Update` observing `updateCount = U + i + 1` `[STAT]`.
2. **During `CGame::RunGameSimLoop` -> `GameState::Replicate(old, new, 0)` (start of the next batch, after `simIdx` flips):**
   - `GameState::Replicate` -> `ecs::Engine::Replicate` (`RVA 0x2be5660`) -> `ecs::ComponentManager::Replicate` (`RVA 0x2bdbb90`) -> `ecs::Replicator::Apply` (`RVA 0x2be2220`) replays all `steps` deltas from the previous batch onto **`gameStates[newSimIdx]->engine`** — on **`"Simulation Thread"`**.
   - Each replayed `TickDays` delta fires **`CGameTime[newSimIdx]::GameTimeChanged`** with the previous batch's pre-increment `updateCount` values (`U, U+1, ..., U+steps-1`), **before** any new step runs `[STAT]`.

### 3.3 Exact Mathematical Reconciliation of Probe B `[GAME]`

This mechanism explains **every single number** observed in Probe B (`docs/re_notes/probes_alloc_gametime_40444.md`, `docs/re_notes/session_lifecycle_40444.md` §7) `[STAT]` + `[GAME]`:

| Probe B Observation (`[GAME]`) | Exact Mechanism (`[STAT]`) |
| :--- | :--- |
| World 1: `1814` `GameTimeChanged` calls = `2 * 907` non-pause steps (`504` non-pause batches); all on `"Simulation Thread"` | Each non-pause step triggers `GameTimeChanged` **twice** on `"Simulation Thread"`: once in `GameSim::Step` on `gameStates[oldSimIdx]` and once in `GameState::Replicate` at the start of the next batch on `gameStates[newSimIdx]`. |
| World 1: `engine changes = 504` | Exact count of non-pause batches (one buffer flip per batch at `GameState::Replicate`). |
| World 1: `diff <= -2: 403`, `diff == -1: 504`, `diff == 0: 906` | In a batch of `s` steps (`s ∈ {1, 2, 4}`) ending at `last_Update = U + s`: `Replicate` replays `U .. U + s - 1`, giving `(s - 1)` diffs `<= -2` and `1` diff `== -1`. Summing across `504` batches: `sum(s - 1) = 907 - 504 = 403` and `sum(1) = 504`. Then `GameSim::Step` fires `s` calls with `diff == 0` (`907` total; `-1` for the very first call before the first `Update` = `906`). |
| World 1: `same_engine == true: 403 / 1814`; World 2 (1x only): `0 / 673` | In `GameSim::Step`, step `0` fires before `Update` records `newEngine` (`same_engine = false`); steps `1 .. s - 1` fire after step `0`'s `Update` (`same_engine = true`, total `sum(s - 1) = 403`). At `1x` speed (`s = 1`), `s - 1 = 0`, so `same_engine` is `0` on every call. |
| "Last hook before `Update` minus `Update`" = `-1` in `1245/1245` and `1271/1271` | `TickDays` fires `GameTimeChanged` **before** `FUN_140bb6360` increments `updateCount` and **before** `ecs::Engine::Step` invokes `GameScriptSystem::Update`. |
| Pause (`s = 0`): `0` `GameTimeChanged` calls while `Update` fires `~50 / 10 s` | Pause branch in `GameSim::Step` skips `TickDays` (`0` `GameTimeChanged`) and invokes `GameScriptSystem::Update(0, 0.0f)` once per `200 ms` batch. |

### 3.4 Identifying the Authoritative Simulation `CGameTime*` Without Addresses

Do **not** attempt to classify `gameStates[0]->cgameTime` vs `gameStates[1]->cgameTime` as static "sim" vs "UI" — they swap roles 2.5–5 times per second. Instead `[STAT]`:

- The authoritative `CGameTime*` for the active simulation batch is **always `RCX` at the single `CALL CGameTime::GetSpeed` inside `GameSim::Step` (`RVA 0x159b7e`)** (and likewise `RCX` at `CALL CGameTime::GetGameTime` in `CGame::RunGameSimLoop` at `RVA 0x11eaf8` / `0x11f48b`).
- Because `GameState::Replicate` runs outside `GameSim::Step`, guarding on an `"in GameSim::Step"` thread-local flag on `"Simulation Thread"` cleanly separates live simulation `GameTimeChanged` callbacks (if still hooked at all) from replication replays with zero pointer comparison.

---

## 4. World Load, Object Allocation, and State Replication (`ReplDetour`)

### 4.1 Who Creates the World State and Whether the Pointer Changes

Every world load (savegame, map, or resync reload) and every new game constructs a **completely new object hierarchy on the heap** `[STAT]`:

- `CGame::CGame` (`RVA 0x118720`, `0x2b0` B) has **exact caller count = 2**:
  1. `LoadGame` (`RVA 0x32c460`) — savegame / map load (called via `UI::CMenuUI::StartSavegame::<lambda_1>` `RVA 0x69af00` -> `UI::CMenuUI::EnterGameAsynchronously` `RVA 0x6a3190`, running on `"Game Init Thread"`).
  2. `UI::CMenuUI::StartNewGame::<lambda_2>` (`RVA 0x69dc70`) — new game creation (called via `UI::CMenuUI::StartNewGame` `RVA 0x6a7a50` -> `EnterGameAsynchronously`, running on `"Game Init Thread"`).
- Each call allocates a new `CGame`, which constructs a new `CGame::Data`, two new `GameState`s (`0x218` B each), two new `ecs::Engine`s (`0x200` B each), two new `CGameTime`s (`0x50` B each), two new `GameSim`s (`0x18` B each), and spawns a fresh `"Simulation Thread"`. **Nothing is rebuilt in-place** `[STAT]`.
- **Heap ABA caveat:** Because `UI::CMenuUI::StopGame` frees the previous `CGame` on a **detached background thread** (`FUN_140691e00`, §5.1) concurrently with `"Game Init Thread"` allocating the next world, Windows LFH can theoretically return a previously freed `CGame*` or `GameState*` address for a subsequent world load (`[HYPOTHESIS]`). Pointer inequality alone is therefore weaker than an explicit lifecycle event.

*(Note regarding `docs/re_notes/thread_pools_40444.md` §8 point 3: `CGame::Load` / `CGame::InitGame` execute on `"Game Init Thread"` spawned by `EnterGameAsynchronously`, which explains the thread on which `ecs::GameScriptSystem::EntityAdded` runs during initial world load `[STAT]`.)*

### 4.2 State Replication at Load (`ReplDetour` Equivalent)

`GameState::Replicate` **exists in build 40444** (`RVA 0x256550`, uniquely anchored by `"GameState::Replicate"`) with signature `void GameState::Replicate(const GameState* src [RCX], GameState* dst [RDX], int replIdx [R8D])` `[STAT]`.

- Internal chain (each step unique `1:1` caller): `GameState::Replicate` (`0x256550`) -> `ecs::Engine::Replicate` (`0x2be5660`) -> `ecs::ComponentManager::Replicate` (`0x2bdbb90`) `[STAT]`.
- **Exact caller count of `GameState::Replicate` = 2:**
  1. **`CGame::StartGameSim` (`RVA 0x11f7e0`, call site `RVA 0x11f811`)** — called **exact count = 1 per world load/creation** (unique callers of `StartGameSim`: `CGame::Load` `RVA 0x11e3b0` and `CGame::InitGame` `RVA 0x11e1c0`). Replicates the newly loaded `gameStates[0]` into `gameStates[1]` on `"Game Init Thread"` **before** spawning `"Simulation Thread"`.
  2. **`CGame::RunGameSimLoop` (`RVA 0x11e9a0`, call site `RVA 0x11f1ea`)** — called once per simulation batch on `"Simulation Thread"` to sync the newly flipped simulation buffer.

Therefore, **`CGame::StartGameSim` (`RVA 0x11f7e0`)** is the exact, once-per-world-load equivalent of MPFever's load-time `ReplDetour` — without firing 2.5–5 times per second during gameplay `[STAT]`. (Hooking `GameState::Replicate` directly is only needed if inspecting individual per-batch replications; otherwise `StartGameSim` gives the exact once-per-load boundary.)

---

## 5. World Teardown and Session-End Signal: Method A vs Method B

### 5.1 Complete World Teardown Call Graph

All in-game world exits funnel through **`UI::CMenuUI::StopGame`** (`RVA 0x6a8f70`) on `Main Thread` (5 callers: `StartSavegame::<lambda_1>` `0x69af00` [load save / resync reload], `QuitGame` `0x6a4300` [exit to menu / desktop], `app.quit` `0xdd4790`, `app.stopGame` `0xdd4870`, and Lua exit `0x27ee0a0`) `[STAT]`:

1. Note: `StartSavegame::<lambda_1>` calls `StopGame` even when loading from the main menu (`m_game == nullptr`). When `m_game == nullptr`, `StopGame` skips teardown completely.
2. When a live world exists (`m_game != nullptr`), `StopGame` executes on `Main Thread`:
   1. Calls **`CGame::StopGameSim(CGame* [RCX])`** (`RVA 0x11fca0`, **unique caller = `UI::CMenuUI::StopGame`**).
      - Checks `m_data->simThread.id != 0` (no-op if never started).
      - Atomically sets `m_data->stop = 1`, locks `m_data+0xb8`, waits on `_Cnd_wait` until `m_data->simDone == 1`, sets `m_data->mainReady = 1`, unlocks, calls `_Cnd_signal`, and calls `std::thread::join` (`FUN_140122640`) on `"Simulation Thread"`.
      - Replaces `CGame+0x1e8` (`CommandList*`) with a freshly constructed empty `CommandList` (`0x9da810`) and destroys/frees the old `CommandList` (`0x9da9b0`).
      - **Guarantee on return:** `"Simulation Thread"` has strictly exited (`CGame::RunGameSimLoop` has returned); zero further ticks, `GameSim::Step`, `GameScriptSystem::Update`, `GameState::Replicate`, or `GameTimeChanged` callbacks can arrive from this world `[STAT]`.
   2. Destroys `CGameUI`.
   3. Spawns and **detaches** a background thread (`_beginthreadex(..., FUN_140691e00, ...)` + `_Thrd_detach`) to run **`CGame::~CGame(m_game)`** (`RVA 0x11b560`) and `free(m_game)` asynchronously `[STAT]`.

**Critical trap — why `CGame::~CGame` (`RVA 0x11b560`) must NOT be used as the world-end reset signal `[STAT]`:**
1. Because `StopGame` destroys the old `CGame` on a **detached background thread**, during a save reload (`StartSavegame`) or resync reload, `CGame::~CGame(old_game)` runs concurrently with `CGame::CGame(new_game)` / `CGame::Load` / `CGame::StartGameSim` and can fire **after** the new world has already started, spuriously resetting the new session.
2. `CGame::~CGame` is also called during failed-load rollback in `EnterGameAsynchronously` (`RVA 0x69df50`) when no live simulation ever started.

**Edge case (`UI::CMenuUI::~CMenuUI` `RVA 0x696cf0`):** On abrupt UI shutdown without `StopGame`, `CGame::~CGame` runs the same inline stop-and-join block (`simThread.join()`), so `CGame::RunGameSimLoop` still exits deterministically before `CGame` is freed `[STAT]`.

### 5.2 Behavior During `GameSave` (Type 13) and Pause

- **`GameSave` (command type 13, handler `RVA 0x9e3b80`):** Dispatched via the command handler table (`RVA 0x41cfb50`) from `apply_command` (`RVA 0x9ea530`) inside `CGame::RunGameSimLoop` (`RVA 0x11f326`) on **`"Simulation Thread"`**. `FUN_1409e3b80` calls `SaveGame` (`RVA 0x32ff20`) **synchronously** before returning `[STAT]`. During a 12–16 s save on a large map, `"Simulation Thread"` is blocked inside `apply_command`: zero calls to `GameSim::Step`, `GameScriptSystem::Update`, `GameTimeChanged`, or `CGame::Sync` occur for 12–16 s, while neither `CGame::StopGameSim` nor `CGame::RunGameSimLoop` return fires `[STAT]`.
- **Pause (`speed == 0`):** `CGame::RunGameSimLoop`, `CGame::Sync`, `GameSim::Step`, and `ecs::GameScriptSystem::Update` continue executing at ~5 Hz (`200 ms`), while `CGameTime::GameTimeChanged` does not fire `[STAT]` / `[GAME]`.

### 5.3 Method A vs Method B Comparison

- **Method A (Teardown & Start Lifecycle Events):** Pair **`CGame::StartGameSim`** (world start, once per live world on `"Game Init Thread"`) with **`CGame::StopGameSim` post-call** (world end, once per live world synchronously on `Main Thread` after `"Simulation Thread"` is joined), backed by **`CGame::RunGameSimLoop` return** as an unconditional guard on `"Simulation Thread"` exit, tracking active world identity via `(CGame* ptr, uint64_t world_generation)` incremented on each `StartGameSim`.
- **Method B (State Pointer Change + Loop Silence Timeout > N ms):** Detect new world when `GameSim*`/`GameState*` changes in `GameSim::Step`, and infer exit-to-menu when no loop call occurs for `> N ms` (e.g., current 3 s timeout in `WorldLifecycleMonitor`).

| Criterion | Method A (Lifecycle Events) | Method B (Pointer Change + Silence Timeout) |
| :--- | :--- | :--- |
| **Ordering vs next world load** | **Strict, deterministic:** `StopGameSim` completes synchronously on `Main Thread` *before* `StartSavegame` starts loading the next world, and *after* `"Simulation Thread"` has joined `[STAT]`. | **Racy:** exit-to-menu is delayed by `N` ms; a reload faster than `N` ms can blend worlds unless pointer changes; pointer comparison alone is theoretically vulnerable to LFH ABA reuse. |
| **Thread of teardown event** | **`Main Thread`** (exact same thread as `CommandList::Add` and `sync_runtime` UI commands), with `"Simulation Thread"` already dead -> zero race with simulation ticks `[STAT]`. | Worker/timer thread or `Main Thread` polling asynchronously while `"Simulation Thread"` may still be mid-batch or saving. |
| **False alarms during pause** | **Zero** (`StopGameSim` never fires) `[STAT]`. | **Zero** for `GameSim::Step`/`Update` timeout (~5 Hz), **broken** if timeout watches `GameTimeChanged` (silent in pause) `[STAT]`/`[GAME]`. |
| **False alarms during 12–16 s `GameSave`** | **Zero** (`StopGameSim` never fires; `"Simulation Thread"` is simply blocked inside `apply_command`) `[STAT]`. | **Guaranteed false session kill** for any timeout `< 16 s` (including 3 s) unless explicitly masked with a save-in-progress flag `[STAT]`. |
| **False alarms during ~11.4 s load gap (`n=1` -> `n=2`)** | **Zero** (world is active from `StartGameSim` until `StopGameSim`) `[STAT]`. | **Caused the PR 37 bug** (`docs/re_notes/session_lifecycle_40444.md` §1) `[GAME]`. |
| **Detects exit-to-menu without loading another world** | **Immediate (0 ms)** on `StopGameSim` `[STAT]`. | Pointer change never fires; relies entirely on silence timeout. |
| **Failed-load rollback (`EnterGameAsynchronously`)** | **Clean:** `StartGameSim` and `StopGameSim` are neither called on failed load before sim starts `[STAT]`. | Clean if `GameSim::Step` never ran. |

**Recommendation:** Adopt **Method A** (`CGame::StopGameSim` post-call + `CGame::StartGameSim`, with `CGame::RunGameSimLoop` exit as secondary guard) to drive session end, lockstep teardown, and RNG reseed reset.

---

## 6. Runtime Target Resolution (Exact `count == 1`, Fail-Closed)

Every chain below uses only PE `.pdata` function bounds, `.rdata` exact NUL-terminated string scans, PE Import Address Table (IAT) lookups, and Zydis instruction decoding (matching `game_bridge/include/mf3/bridge/symbol_resolver.hpp`). Every step was verified on build 40444 to produce **exact `count == 1`**; any `count != 1` must fail closed (`NotFound` / `Ambiguous`). No RVA, struct offset, or byte signature is hardcoded in runtime code.

### 6.1 Simulation Loop Functions (`CGame::RunGameSimLoop`, `CGame::Sync`, `GameSim::Step`)

1. **`CGame::RunGameSimLoop` (`RVA 0x11e9a0`):**
   - Scan `.rdata` for exact NUL-terminated string `"CGame::RunGameSimLoop"` -> `count == 1` (`RVA 0x36cd688`) `[STAT]`.
   - Find RIP-relative `LEA` xrefs in `.text` and map to unique enclosing `.pdata` functions -> 3 xrefs (`0x11f5bf`, `0x11f5e0`, `0x11f601`), **1** unique function (`F_sim_loop`, `RVA 0x11e9a0`) `[STAT]`.
2. **`CGame::Sync` (`RVA 0x11fde0`):**
   - Scan `.rdata` for `"CGame::Sync"` -> `count == 1` (`RVA 0x36cd7a0`) `[STAT]`.
   - Map RIP-relative `LEA` xrefs to unique `.pdata` functions -> 2 xrefs (`0x1202e2`, `0x120303`), **1** unique function (`F_sync`, `RVA 0x11fde0`) `[STAT]`.
   - Cross-check: `F_sync` contains a direct `CALL` to `CommandList::Swap` (already resolved via unique string `"CommandList::Swap"` in `symbol_resolver.cpp`, `RVA 0x9db520`, call site `0x120017`) `[STAT]`.
3. **`GameSim::Step` (`RVA 0x159b20`):**
   - Scan `.rdata` for `"GameSim::Step"` -> `count == 1` (`RVA 0x36cef40`) `[STAT]`.
   - Map RIP-relative `LEA` xrefs to unique `.pdata` functions -> 3 xrefs (`0x159d29`, `0x159d4a`, `0x159d71`), **1** unique function (`F_sim_step`, `RVA 0x159b20`) `[STAT]`.
   - Cross-check: `F_sim_loop` directly calls `F_sim_step` (exact 2 call sites: `0x11eab6` and `0x11f464`) `[STAT]`.

### 6.2 `CGameTime::GetSpeed` (`RVA 0x2a9c80`) and Unique Call Site Inside `GameSim::Step`

1. Identify the assertion-failure handler `F_assert` (`RVA 0x30885e0`) as the direct `CALL` immediately following the `"GameSim::Step"` string `LEA` inside `F_sim_step` (`count == 1`) `[STAT]`.
2. Collect the set of non-import, non-`F_assert` direct internal `CALL` targets of `F_sim_step` (`{0x159da0, 0x2a9c80, 0xbb6360, 0xbb6430, 0x2be6780}`) and intersect with the direct internal `CALL` targets of `F_sync` (`RVA 0x11fde0`).
   - Exact intersection count: **`1`** -> `F_get_speed` (`CGameTime::GetSpeed`, `RVA 0x2a9c80`) `[STAT]`.
   - Structural cross-check: Zydis-decoding `F_get_speed` verifies it makes exact **1** direct `CALL` (`0x2a4210`, `GetComponent<GameSpeed>`) and returns via `RET` `[STAT]`.
3. Scan `F_sim_step` for direct `CALL F_get_speed`:
   - Exact call-site count: **`1`** (`site_get_speed`, `RVA 0x159b7e`, 5 B `CALL rel32`) `[STAT]`.
   - Post-call instruction address (if using Option 2 MidHook pair): next instruction decoded by Zydis immediately after `site_get_speed` (`RVA 0x159b83`, `CMP EAX, reg; MOV r32, EAX; CMOVL ...`) `[STAT]`.

### 6.3 `CGameTime::GetUpdateCount` (`RVA 0x2a9d60`) — Reusing PR 60

1. Resolve `ecs::Engine::GetComponent<GameTime>` (`F_get_gt_comp`, `RVA 0x144d10`) via the existing `GameTimeTargets::getter_rva` chain in `game_bridge/src/symbol_resolver.cpp` (`CGameTime::GameTimeChanged` -> unique `CALL`, `count == 1`) `[STAT]`.
2. Resolve `ecs::AnimalMoveSystem::Update2` (`F_animal_update2`, `RVA 0xa99ad0`) via the `count == 1` chain already established in `docs/re_notes/thread_pools_40444.md` §6.2 (`"ecs::AnimalMoveSystem::Update2::<lambda_2>::operator ()"` -> `LoopImpl` -> unique caller `Update2`) `[STAT]`.
3. Inspect each unique direct non-import, non-CRT callee of `F_animal_update2` (11 functions) and keep those whose `.pdata` body contains a direct `CALL F_get_gt_comp`:
   - Exact filtered count: **`1`** -> `F_get_update_count` (`CGameTime::GetUpdateCount`, `RVA 0x2a9d60`, called at `RVA 0xa99b1b`) `[STAT]`.

### 6.4 `CGameTime::GetGameTime` (`RVA 0x2a9cf0`)

1. Reuse `F_sim_loop` (`CGame::RunGameSimLoop`, §6.1) and `F_get_gt_comp` (`RVA 0x144d10`, §6.3).
2. Inspect each unique direct non-import callee of `F_sim_loop` and keep those whose `.pdata` body contains a direct `CALL F_get_gt_comp`:
   - Exact filtered count: **`1`** -> `F_get_game_time` (`CGameTime::GetGameTime`, `RVA 0x2a9cf0`, called at 4 sites in `F_sim_loop`: `0x11eaf8`, `0x11f36f`, `0x11f3ab`, `0x11f48b`) `[STAT]`.

### 6.5 State Replication and World Start (`GameState::Replicate`, `CGame::StartGameSim`)

1. **`GameState::Replicate` (`RVA 0x256550`):**
   - Scan `.rdata` for `"GameState::Replicate"` -> `count == 1` (`RVA 0x36d1560`) -> 2 xrefs (`0x2565ea`, `0x25660b`), **1** unique function (`F_gs_replicate`, `RVA 0x256550`) `[STAT]`.
   - Cross-check: `F_gs_replicate` directly calls `ecs::Engine::Replicate` (unique string `"ecs::Engine::Replicate"`, `RVA 0x37f6878` -> `RVA 0x2be5660`), which directly calls `ecs::ComponentManager::Replicate` (unique string `"ecs::ComponentManager::Replicate"`, `RVA 0x37f5f60` -> `RVA 0x2bdbb90`) `[STAT]`.
2. **`CGame::StartGameSim` (`RVA 0x11f7e0`):**
   - Scan `.rdata` for `"CGame::StartGameSim"` -> `count == 1` (`RVA 0x36cd510`) -> 5 xrefs, **1** unique function (`F_start_sim`, `RVA 0x11f7e0`) `[STAT]`.
   - Cross-check: `F_start_sim` directly calls `F_gs_replicate` (`count == 1`, `RVA 0x11f811`), and `F_gs_replicate` has exact caller count **2** (`F_start_sim` and `F_sim_loop`) `[STAT]`.

### 6.6 World Teardown (`UI::CMenuUI::StopGame`, `CGame::~CGame`, `CGame::StopGameSim`)

1. **`CGame::~CGame` (`RVA 0x11b560`):**
   - Scan `.rdata` for `"CGame::~CGame"` -> `count == 1` (`RVA 0x36cd398`) -> 1 xref (`0x11b8a7`), **1** unique function (`F_cgame_dtor`, `RVA 0x11b560`) `[STAT]`.
2. **`std::thread::join` helper (`FUN_140122640`):**
   - Locate `MSVCP140.DLL::_Thrd_join` IAT slot and its single `JMP qword ptr [RIP+disp32]` thunk (`RVA 0x31d2a6a`) `[STAT]`.
   - Inspect each direct non-import callee of `F_cgame_dtor` and keep those whose `.pdata` body directly calls `_Thrd_join` thunk:
     - Exact filtered count: **`1`** -> `F_thread_join` (`RVA 0x122640`, called at `RVA 0x11b60f`) `[STAT]`.
3. **`UI::CMenuUI::StopGame` (`RVA 0x6a8f70`):**
   - Scan `.rdata` for `"UI::CMenuUI::StopGame"` -> `count == 1` (`RVA 0x371b348`) -> 1 xref (`0x6a98ab`), **1** unique function (`F_menu_stop_game`, `RVA 0x6a8f70`) `[STAT]`.
4. **`CGame::StopGameSim` (`RVA 0x11fca0`):**
   - Inspect each unique direct non-import, non-CRT callee of `F_menu_stop_game` (30 functions) and keep those whose `.pdata` body directly calls `F_thread_join` (`RVA 0x122640`):
     - Exact filtered count: **`1`** -> `F_stop_sim` (`CGame::StopGameSim`, `RVA 0x11fca0`, called at `RVA 0x6a9103`) `[STAT]`.
   - Structural cross-check: `F_stop_sim` also directly calls `MSVCP140.DLL::_Mtx_lock`, `_Cnd_wait`, `_Mtx_unlock`, `_Cnd_signal`, and has caller count **1** (`F_menu_stop_game`) `[STAT]`.

---

## 7. Hook Contracts

All hooks must be `noexcept` (no C++ exceptions across hook boundaries) and fail-closed: if any resolution step yields `count != 1` or any SafetyHook `create()`/`enable()` fails, all hooks in the group are rolled back and Host/Join is blocked.

### 7.1 Lifecycle and Loop Hook Contracts

| Target | Build 40444 RVA | Type / Signature | Thread & Frequency | Action / Contract | Overwritten Bytes (5 B near JMP / 14 B far JMP) | RIP-Relative Relocations |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`CGame::StartGameSim`** | `0x11f7e0` | InlineHook: `void(CGame* [RCX])` | `"Game Init Thread"`, **1x per live world load** | Pre- or post-call: increment `world_generation`, record active `CGame*`, reset RNG reseed & session tick latches before `"Simulation Thread"` starts. Must always call original. | **5 B** (`MOV [RSP+0x10], RBX`) / **14 B** (`MOV; MOV; PUSH RSI; PUSH RDI; PUSH R12`) | **0** / **0** |
| **`CGame::StopGameSim`** | `0x11fca0` | InlineHook: `void(CGame* [RCX])` | `Main Thread`, **1x per live world teardown** | Call original first (joins `"Simulation Thread"`), then **post-call** emit world-end signal for `CGame*` (stop lockstep session, clear active `CGameTime*`, reset reseed state). | **5 B** (`MOV [RSP+0x10], RBX`) / **15 B** (`MOV; MOV; MOV`) | **0** / **0** |
| **`CGame::RunGameSimLoop`** *(secondary guard)* | `0x11e9a0` | InlineHook: `void(CGame* [RCX])` | `"Simulation Thread"`, **1x entry + 1x exit per live world** | Always call original (never skip!). On entry: record sim thread ID & active `CGame*`. On return: idempotent teardown fallback if `CGame::~CGame` stopped sim without `StopGameSim`. | **7 B** (`MOV RAX, RSP; MOV [RAX+0x10], RBX`) / **15 B** (`MOV; MOV; MOV; MOV`) | **0** / **0** |
| **`GameState::Replicate`** *(optional)* | `0x256550` | InlineHook: `void(const GameState* [RCX], GameState* [RDX], int [R8D])` | `"Game Init Thread"` (1x load) & `"Simulation Thread"` (1x/batch) | Only needed if observing replication boundaries directly; `StartGameSim` already isolates the load-time replication cleanly. | **5 B** (`MOV [RSP+0x8], RBX`) / **15 B** (`MOV; MOV; MOV`) | **0** / **0** |
| **`CGame::Sync`** *(reference only)* | `0x11fde0` | InlineHook: `bool(CGame* [RCX], const std::function<void()>& [RDX])` | `Main Thread`, 2.5–5 Hz | Not required for state capture or teardown; listed for completeness. | **5 B** (`MOV [RSP+0x10], RBX`) / **14 B** (`MOV; PUSH RBP..R14`) | **0** / **0** |

### 7.2 Simulation Batch & Stepping Hook Contracts (`GameSim::Step` + `CGameTime::GetSpeed`)

Two SafetyHook-compliant designs satisfy both zero-offset `CGameTime*` capture and future lockstep stepping (`StepsForBatch`):

#### Option 1: InlineHook on `GameSim::Step` + TLS-Scoped InlineHook on `CGameTime::GetSpeed` *(Recommended for compiler-register independence)*

| Parameter | InlineHook 1A (`GameSim::Step`, `RVA 0x159b20`) | InlineHook 1B (`CGameTime::GetSpeed`, `RVA 0x2a9c80`) |
| :--- | :--- | :--- |
| **Signature (Win64 ABI)** | `void detour(GameSim* self [RCX], uint64_t frameTimeUs [RDX])` | `int32_t detour(const CGameTime* cgt [RCX])` |
| **Thread & frequency** | `"Simulation Thread"`, 2.5–5 Hz (1x per batch, including pause) | All 7 callers; TLS flag is `true` **only** during the single call site `RVA 0x159b7e` inside `GameSim::Step` |
| **Contract** | Sets `thread_local bool in_sim_step = true`, calls original, clears flag, and post-call reads post-batch `GetUpdateCount(tls_active_cgt)` / `GetGameTime(tls_active_cgt)` if needed. Never skips original. | If `!in_sim_step`: immediately returns `orig(cgt)` (all 6 UI/audio/sync callers see true speed). If `in_sim_step`: captures `cgt` as active sim `CGameTime*`, reads `GetUpdateCount(cgt)` / `GetGameTime(cgt)` as needed, and returns either `orig(cgt)` (observe-only) or desired step count `k >= 0` (`0` = safe pause path). |
| **Overwritten bytes (5 B / 14 B)** | **8 B** (`PUSH RBP; PUSH R14; SUB RSP, 0x48`) / **14 B** (`+ MOV R14, RDX; MOV RBP, RCX`) | **8 B** (`SUB RSP, 0x28; MOV RAX, [RCX+0x10]`) / **14 B** (`+ MOV RCX, [RCX+0x8]; MOV EDX, [RAX]`; total function size `27 B`) |
| **RIP-relative relocations** | **0** / **0** | **0** / **0** (`CALL GetComponent<GameSpeed>` begins at `+0x0e`) |
| **Edge case** | None | `GameSim::Step` computes `steps = max(GetSpeed(), g_debugPendingSteps)`. In normal play `g_debugPendingSteps == 0`; only manual clicks in the hidden debug Simulation & Thread panel make it non-zero `[STAT]`. |

#### Option 2: MidHook Pair Inside `GameSim::Step` (Leaves `CGameTime::GetSpeed` Unhooked)

| Parameter | MidHook 2A (Pre-`CALL GetSpeed`, `RVA 0x159b7e`) | MidHook 2B (Post-`CALL GetSpeed`, `RVA 0x159b83`) |
| :--- | :--- | :--- |
| **Context / contract** | **`ctx.rcx`** is the live active `CGameTime*` (zero offsets; `ctx.rbp` is `GameSim*`). Captures `CGameTime*` and calls resolved `GetUpdateCount` / `GetGameTime`. | **`ctx.rax`** (`EAX`) is `speed`, **`ctx.rbx`** (`EBX`) is `g_debugPendingSteps` (`ctx.rcx` was clobbered by `GetSpeed`). Overwriting `ctx.rax = k` (and `ctx.rbx = 0`) forces `steps = k` directly, even if debug steps were queued. |
| **Overwritten bytes (5 B / 14 B)** | **5 B** (`CALL rel32`) / **14 B** (`CALL; CMP EAX, EBX; MOV R12D, EAX; CMOVL R12D, EBX`) | **5 B** (`CMP EAX, EBX; MOV R12D, EAX`) / **14 B** (`+ CMOVL R12D, EBX; TEST R12D, R12D; JNZ rel8`) |
| **RIP-relative relocations** | **1** (`CALL rel32` to `GetSpeed`, relocated by SafetyHook/Zydis) / **1** | **0** / **1** (`JNZ rel8` at `RVA 0x159b8f` if 14 B far JMP) |
| **Trade-off** | Does not hook `CGameTime::GetSpeed`, but Option 2B relies on post-call register assignment (`EBX`) and still needs an InlineHook on `GameSim::Step` if post-batch notification is required. | Same. |

---

## 8. Risks, Threading Interaction, and Replacing `Update` Getter Reads

### 8.1 Assertions and Failure Modes if Loop or Step Calls Are Skipped

1. **Skipping or blocking `CGame::RunGameSimLoop`:** **Hard deadlock** `[STAT]`. `CGame::StopGameSim` (`RVA 0x11fca0`) blocks `Main Thread` indefinitely in `while (!m_data->simDone) _Cnd_wait(...)`, and `CGame::Sync` never receives new batches. `RunGameSimLoop` must always run to completion.
2. **Skipping `GameSim::Step` (early return at prologue):** **Unsafe** `[STAT]` / `[HYPOTHESIS]`:
   - Skips `FUN_140159da0(engine)` (updating previous-frame interpolation components for `GameTime`, `ModelInstanceList`, `ModelPerson`, `MovePath`, `MovePathAircraft`).
   - Skips `FUN_140bb6360(..., 0)` (`tickCount++`) and `ecs::GameScriptSystem::Update(0, 0.0f)`, breaking Lua UI/mod pause updates and leaving `g_debugPendingSteps` undrained.
   - `UI::particle_manager_util::UpdateParticleSystemInstance` (`RVA 0x8679c0`, `particle_manager_util.cpp`) enforces two fatal assertions on rendered particle `dt`: `"(totalEmitCount)>=(0.0f)"` (line `0xd2`) and `"0.0f <= data.emitCount && data.emitCount < 1.0f"` (line `0xfe`) `[STAT]`. Prior art (`docs/re_notes/prior_art_mpfever_feverlink.md` §3.3) reports that skipping `GameSim::Step` or globally zeroing `CGameTime::GetSpeed` across all 7 callers triggers the `emitCount` assertion within seconds (`[HYPOTHESIS]` / `[TO VERIFY]` on build 40444).
3. **Zeroing `steps` via the single `GetSpeed` site inside `GameSim::Step`:** **Safe** `[STAT]`. Executes `FUN_140159da0`, increments `tickCount`, runs `GameScriptSystem::Update(0, 0.0f)`, leaves `updateCount` and `gameTime` frozen, and leaves all 6 UI/audio/particle callers of `GetSpeed` seeing the true speed.

### 8.2 Threading Relative to `on_game_time_changed` and `GameScriptSystem::Update`

Incorporating `docs/re_notes/thread_pools_40444.md` (PR 60):

- **Before PR 60 (baseline):** `RunGameSimLoop`, `GameSim::Step`, `GameState::Replicate`, `GameTimeChanged`, and `GameScriptSystem::Update` outer entry all run on `"Simulation Thread"`, **but** `GameScriptSystem::Update` fans out individual script `update()` calls across `"Sim Pool 1"`–`"Sim Pool 10"`, causing concurrent multi-thread reads of `GameTime` and races against a stale `engine` pointer (`0xc0000005` crash when switching worlds or crossing replication).
- **After PR 60 (1-worker `"GameScriptSystem Pool"`):** `GameScriptSystem::Update` executes every Lua script inline on **`"Simulation Thread"`** (`docs/re_notes/thread_pools_40444.md` §2.2, §5.2) `[STAT]`. Consequently:
  - `CGame::RunGameSimLoop`, `GameState::Replicate` (per-batch), `GameSim::Step`, `CGameTime::GameTimeChanged`, and `ecs::GameScriptSystem::Update` (outer and inner Lua callbacks) **all run strictly sequentially on `"Simulation Thread"`** `[STAT]`.
  - `CGame::StartGameSim` runs on `"Game Init Thread"` strictly *before* `"Simulation Thread"` is spawned `[STAT]`.
  - `CGame::StopGameSim` post-call runs on `Main Thread` strictly *after* `"Simulation Thread"` has joined `[STAT]`.
  - There is **zero concurrent overlap** between lifecycle teardown/start and any simulation-thread hook.

### 8.3 Can the Loop / `GameSim::Step` Hook Replace Reading the Getter in `GameScriptSystem::Update`?

**Yes — with an explicit multi-step nuance at `2x` / `4x` speed `[STAT]`:**

- Inside a single `GameSim::Step` call, when `steps > 1` (at `2x`, `4x`, or catch-up bursts), the step loop executes `steps` iterations and calls `FUN_140bb6360` (`updateCount++`) **between** consecutive `ecs::Engine::Step` -> `GameScriptSystem::Update` calls:
  - Batch entry (`CALL GetSpeed` at `RVA 0x159b7e`) sees pre-batch `U`.
  - Iteration `0` runs `GameScriptSystem::Update` with `updateCount = U + 1`.
  - Iteration `1` runs `GameScriptSystem::Update` with `updateCount = U + 2`.
  - ...
  - Iteration `steps - 1` runs `GameScriptSystem::Update` with `updateCount = U + steps`.
  - Batch exit sees post-batch `U + steps`.
- Therefore, caching a single batch-entry value `U` without advancing per step would give stale values on steps `1 .. steps - 1` of a `2x`/`4x` batch.
- Two clean, crash-free patterns solve this completely (and eliminate the need for `on_game_time_changed` as a tick source):
  1. **Direct call to `CGameTime::GetUpdateCount(active_cgt)` on `"Simulation Thread"`:** `GameSim::Step` captures the current batch's live `active_cgt` (`CGameTime*`) at `CALL GetSpeed` and clears it at `GameSim::Step` exit (and `StopGameSim`). Inside `GameScriptSystem::Update` (running synchronously on `"Simulation Thread"` inside `GameSim::Step` after PR 60), calling resolved `CGameTime::GetUpdateCount(active_cgt)` always reads the exact live buffer's `updateCount` (`U + 1 .. U + steps`, or `U` in pause) with zero hardcoded offsets, zero stale-`engine` risk, and zero `GameState::Replicate` double-firing.
  2. **Pure in-memory counter without calling the getter from `Update` at all:** At `GameSim::Step` entry (`CALL GetSpeed`), synchronize `sim_update_count = GetUpdateCount(active_cgt)` once per batch; on each `GameScriptSystem::Update` call whose `dt > 0.0f` (`XMM3 > 0`), increment `sim_update_count += 1` (matching `FUN_140bb6360` 1:1) and verify `sim_update_count == GetUpdateCount(active_cgt)` at `GameSim::Step` exit in diagnostics.

---

## 9. Undetermined and Open Points

1. **Exact particle `emitCount` trigger time on build 40444:** The two assertions in `UI::particle_manager_util::UpdateParticleSystemInstance` (`RVA 0x8679c0`) and `FUN_140159da0`'s position before `GetSpeed` are `[STAT]`, but the exact reproduction cadence ("within a few seconds" when skipping `GameSim::Step`) is cited from prior art (`[HYPOTHESIS]` / `[TO VERIFY]`, and avoided by using the `steps == 0` path instead of skipping `GameSim::Step`).
2. **All non-`StopGame` shutdown paths on process exit:** `UI::CMenuUI::StopGame` covers all 5 normal world-exit/reload/quit paths (`[STAT]`), and `CGame::~CGame` joins `"Simulation Thread"` inline (`[STAT]`). Whether any crash/abnormal termination handler bypasses both `StopGame` and `CGame::~CGame` is `undetermined` (process exit requires no reseed).
3. **`GameSim::Step` override with `steps > 4` (catch-up burst):** Statically, `GameSim::Step` clamps `g_debugPendingSteps` at `64` (`0x40`) and executes the same `for (i = 0; i < steps; ++i)` loop with fixed `dt = 0.2f` for any `steps > 0` (`[STAT]`). In-game frame stability and `CalcGuiFrameTime` behavior when returning `k > 4` from `GetSpeed` (for lockstep catch-up) is `[TO VERIFY]`.
4. **In-game verification plan (`[TO VERIFY]` in a future disabled-by-default test build per `docs/testing/README.md`):**
   - Verify `symbol_resolver` logs `count == 1` for every target in §6 (plus intentional mismatch fail-closed test).
   - Log `(event, thread_id, CGame*, CGameTime*, updateCount, gameTime)` across: (a) world 1 load, (b) 1x / 2x / 4x / pause, (c) manual `GameSave` (confirming 12–16 s silence emits **0** `StopGameSim` events), (d) exit to menu (confirming immediate `StopGameSim` on `Main Thread` *after* `RunGameSimLoop` exit and *before* detached `CGame::~CGame`), and (e) reload of world 2 (confirming strict `StopGameSim(old)` -> `StartGameSim(new)` ordering with zero stale `CGameTime*` reads and `GetUpdateCount(active_cgt)` matching `GameScriptSystem::Update` 100% at 1x/2x/4x/pause).
