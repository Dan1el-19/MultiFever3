# Thread Pools Analysis — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 (no game execution, no binary modification, no hook code)
- **Scope:** Thread pools for `ecs::GameScriptSystem`, `ecs::AnimalMoveSystem::Update2`, and all remaining `ThreadPool::LoopImpl` / `ThreadPool::Enqueue` callers in the simulation layer.
- **Note on RVAs:** All RVAs in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; every hook target is resolved at runtime with exact uniqueness (`count == 1`, fail-closed otherwise).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation), `[GAME]` (prior in-game measurement cited from `docs/spike_40444.md` or `docs/re_notes/command_layer_40444.md`), `[HYPOTHESIS]`, `[TO VERIFY]`, `undetermined`.

---

## Summary Table

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | `GameScriptSystem` pool factory, `< 8` threshold, `max(1, n/2)` formula, source of `n`, comparison with prior art | `GetGameScriptSystemPool()` (`RVA 0xab8bd0`) calls `MSVCP140.DLL::_Thrd_hardware_concurrency` **twice**: first checks `n < 8` (`CMP EAX, 8; JGE` -> fallback to `"Sim Pool"`), then computes `max(1, n / 2)` for a dedicated `"GameScriptSystem Pool"`. Confirms prior art (`docs/re_notes/prior_art_mpfever_feverlink.md` §3.6), with the critical nuance that `_Thrd_hardware_concurrency` is queried a second time for the worker count. | `[STAT]` |
| 2 | Forcing 1 worker for scripts, bytes/relocations, creation timing, second-world persistence | Two SafetyHook-compliant options: (A) two MidHooks inside `RVA 0xab8bd0` (9 B with 1 `rel32` branch + 5 B with 0 relocations), or (B) InlineHook on `RVA 0xab8bd0` (5 B, 0 relocations) + TLS-scoped InlineHook on `MSVCP140.DLL::_Thrd_hardware_concurrency`. Pool is created lazily on **first world load** (`EntityAdded`), not process startup, and stored in a process-lifetime `static std::unique_ptr<ThreadPool>` (`atexit` teardown), so a second world load in the same process reuses the 1-worker pool. With `GetNumThreads() == 1`, both `InitLuaStatesHACK` and `GameScriptSystem::Update` execute inline on the calling thread and never dispatch tasks to the worker thread. | `[STAT]` |
| 3 | Exhaustive `ThreadPool::LoopImpl` callers and `ecs::AnimalMoveSystem` chunk size (`128`) | `174` compiled `ThreadPool::LoopImpl` functions (`178` distinct lambda RTTI entries: `58` simulation/ECS/utility, `120` non-simulation). `ecs::AnimalMoveSystem::Update2` (`RVA 0xa99ad0`) calls a dedicated `LoopImpl` (`RVA 0xa96b90`) with `blockSize = 128` (`MOV R9D, 0x80` at `RVA 0xa99bcc`). `<lambda_2>` (`RVA 0xa97d40`) seeds a chunk-local `std::mt19937` from `hash_combine(FNV1a(begin), GameTime.updateCount)`. Forcing `ctx.r9 = 0x7fffffff` at `LoopImpl` entry (`RVA 0xa96b90`, 5 B, 0 relocations) forces the single-threaded path. Notably, build 40444 caps chunks using constant `m_maxTasks = 100` (`ThreadPool+0xc4`), not `GetNumThreads()`, so chunking only diverges when one peer has `Sim Pool == 1` vs `>= 2` (or if `m_maxTasks` changes). | `[STAT]` |
| 4 | Other parallel simulation systems with state effects | `ecs::GameScriptSystem::Update` is **non-deterministic**. Three loops use **chunk-dependent RNG** (`numThreads == 1` vs `> 1`): `ecs::AnimalMoveSystem::Update2` (`mt19937`), `PathFactory::Compute` (`minstd_rand`, `blockSize = 1`), and `destination_util::GetRandomTargets` (`minstd_rand`, `blockSize = 1`). `ecs::EmissionEmitterSystem::Update2` calls `GetWorkerIndex()` but is **deterministic** because `LoopResults::IteratorProvider` sorts task results by `(iteration, originalFrom)`. All other audited ECS/sim loops are deterministic; `LandVehicleMoveSystem::Update2` loop 2 decompilation crashed (callees verified clean, full body `undetermined`). | `[STAT]` / `undetermined` |
| 5 | Creation timing vs `os.*`, `makeseed`, and reseed hooks; effect on ~14 Lua states and `Sim Pool 1`–`10` names | Hooks installed at DLL load precede the first world load and therefore precede pool creation and `GameScriptSystem` Lua state creation. `ScriptRep::UseFn` (`RVA 0x2ba1570`) maps Lua states by `_Thrd_id()` (`ThreadDataProvider<lua::Loader2>::Get`, `RVA 0x3036300`). `"Sim Pool 1"`–`"Sim Pool 10"` threads and names remain unchanged (formula `floor(n * 0.55 + 0.75 + 0.5)` = 10 on 16-thread CPU), but `GameScriptSystem` creates 0 Lua states on `Sim Pool 1`–`10` and 0 on `"GameScriptSystem Pool 1"`, collapsing ~10 worker Lua states to 1 (`Simulation Thread`). | `[STAT]` / `[GAME]` |
| 6 | Runtime target resolution (exact count = 1) and performance cost | Both targets resolve strictly via unique string/import/call-graph anchors (`count == 1` at every step, zero hardcoded RVAs/offsets/AOBs). Performance cost is limited to serializing `GameScriptSystem::Update` and `AnimalMoveSystem::Update2`; all heavy ECS systems (`LandVehicleMoveSystem`, `PersonMoveSystem`, `Emission*`, `TownSystem`, `SignalSystem`, rendering, saving) remain parallel. | `[STAT]` |
| 7 | In-game verification and measurement plan | Defined in §9 (thread/Lua state logging, second-world reuse check, `AnimalMoveSystem` single-threaded path check, 2-PC determinism check, QPC timing at 1x/4x speed). Not executed here. | `[TO VERIFY]` |

---

## 1. Global `ThreadPool` Architecture and `GameScriptSystem` Pool

### 1.1 `ThreadPool` Object and Global Singletons

The engine's `ThreadPool` class (`ThreadPool.cpp`, `ThreadPool.h`) has size `0xe0` bytes `[STAT]`:

- `+0x00`..`+0x4f`: `_Mtx_t` mutex (`0x50` B)
- `+0x50`..`+0x97`: `_Cnd_t` condition variable (`0x48` B)
- `+0x98`..`+0xbf`: `std::deque<std::function<void()>>` task queue (`0x28` B)
- `+0xc0`: `bool m_stop`
- `+0xc4`: `int m_maxTasks`, initialized to constant **`100`** in `ThreadPool::ThreadPool` (`RVA 0x30a0bd0`) and never mutated by any method in `ThreadPool.cpp` `[STAT]`
- `+0xc8`..`+0xd7`: `std::vector<std::thread> m_threads` (`sizeof(std::thread) == 16`, so `GetNumThreads()` is `(end - begin) >> 4`)

`ThreadPool::ThreadPool(this, const std::string& name, int numThreads, bool isMain)` (`RVA 0x30a0bd0`, 23 callers total) asserts `"numThreads > 0"` (`ThreadPool.cpp:0x56`, `"ThreadPool::ThreadPool"`) and spawns `numThreads` threads via `_beginthreadex(..., RVA 0x30a0b90, ...)` `[STAT]`. Each worker loop (`RVA 0x30a1140`):

- Sets its OS thread description to `name + " " + std::to_string(index + 1)` (1-based: e.g., `"Sim Pool 1"` .. `"Sim Pool 10"`, `"GameScriptSystem Pool 1"`).
- Initializes three TLS slots on the worker thread:
  - `TLS+0x63c`: `bool isMainPoolThread`
  - `TLS+0x640`: `int currentChunkFrom` (read by `RVA 0x30a1720`, written by `RVA 0x30a1ea0` inside `LoopImpl` tasks for `LoopResults`)
  - `TLS+0x644`: `int workerIndex` (`0 .. numThreads - 1`, read by `RVA 0x30a1e80`)

All pool sizes originate from `MSVCP140.DLL::_Thrd_hardware_concurrency` (IAT slot `RVA 0x36b6f68` -> IAT jump thunk `RVA 0x31d3255` -> internal jump wrapper `RVA 0x3095f70`, **12 direct call sites** across the entire binary) `[STAT]`:

| Pool | Singleton / Getter RVA | Worker Count Formula | `isMain` | Notes |
| :--- | :--- | :--- | :--- | :--- |
| `"Sim Pool"` | `0x30a1d30` / `0x30a1d10` | `floor((float)n * 0.55f + 0.75f + 0.5f)` (`RVA 0x01b9c0` CRT init -> `RVA 0x40bc644`) | `false` | For `n = 16`: `floor(10.05) = 10` (`"Sim Pool 1"`–`"Sim Pool 10"`), matching spike logs `[GAME]`. For `n = 1`: `1`; for `n >= 2`: always `>= 2`. Runtime setter exists (`RVA 0x30a2040`, bound via `RVA 0x739290`). `[STAT]` |
| `"Main Pool"` | `0x30a1a10` | Same formula (`RVA 0x01b970` CRT init -> `RVA 0x40bc648`) | `true` | Rendering, UI, asset loading. Runtime setter `RVA 0x30a1ec0`. `[STAT]` |
| `"Save Pool"` | `0x30a1b80` | `max(1, n / 2)` | `true` | Savegame serialization. `[STAT]` |
| `"Main Launcher"` / `"Sim Launcher"` | `0x30a1790` | `1` each | `true` / `false` | Single-worker launchers. `[STAT]` |
| `"GameScriptSystem Pool"` | `0xab8bd0` | `max(1, n / 2)` if `n < 8`; else falls back to `"Sim Pool"` | `false` | See §1.2. `[STAT]` |

`ThreadPool::GetDefault()` (`RVA 0x30a1740`) returns `"Main Pool"` if `IsMainThread()` (`RVA 0x3095f80`) or `TLS+0x63c != 0`, and otherwise returns `"Sim Pool"` `[STAT]`.

### 1.2 `GetGameScriptSystemPool()` (`RVA 0xab8bd0`)

The function creating/returning the thread pool for `ecs::GameScriptSystem` is `RVA 0xab8bd0` (`ThreadPool* GetGameScriptSystemPool(void)`), uniquely anchored by the string `"GameScriptSystem Pool"` (`RVA 0x374fed0`, 1 reference in the entire binary at `RVA 0xab8d09`) `[STAT]`.

Control flow (`[STAT]`):

1. Guards a function-local `static std::unique_ptr<ThreadPool>` (`RVA 0x40a3f30`, thread-safe static guard `RVA 0x40a3f38` via `_Init_thread_header` / `_Init_thread_footer`, destructor registered with `atexit(RVA 0x366e5c0)`).
2. On first invocation only:
   - Calls `_Thrd_hardware_concurrency()` (`RVA 0xab8c77` -> `RVA 0x3095f70`).
   - Compares signed `EAX` against **`8`** (`CMP EAX, 0x8` at `RVA 0xab8c7c`; `JGE 0x140ab8daa` at `RVA 0xab8c7f`).
   - If `n >= 8`: leaves the static `unique_ptr` as `nullptr`.
   - If `n < 8`:
     - Stores `1` in `[RSP+0x20]` (`RVA 0xab8c85`).
     - Calls `_Thrd_hardware_concurrency()` a **second time** (`RVA 0xab8c8d` -> `RVA 0x3095f70`).
     - Computes signed `n / 2` (`CDQ; SUB EAX, EDX; SAR EAX, 1` at `RVA 0xab8c92`), stores in `[RSP+0x28]`, and selects `std::max(1, n / 2)` into `[RBX]` via `CMP EAX, 1; CMOVGE RBX, RCX`.
     - Allocates `0xe0` bytes, builds `std::string("GameScriptSystem Pool")`, sets `R9D = 0` (`isMain = false`), `R8D = *RBX` (`numThreads`), `RDX = &name`, `RCX = ptr`, and calls `ThreadPool::ThreadPool` (`RVA 0xab8d43` -> `RVA 0x30a0bd0`).
3. On every invocation: if the static `unique_ptr` is non-null, returns it; otherwise tail-calls `GetSimPool()` (`RVA 0x30a1d10`) (`"Sim Pool"`).

**Comparison with prior art (`docs/re_notes/prior_art_mpfever_feverlink.md` §3.6):**
- Threshold `< 8`: **confirmed** (`CMP EAX, 0x8; JGE`) `[STAT]`.
- Formula `max(1, n / 2)`: **confirmed** `[STAT]`.
- Source of `n`: **confirmed** (`std::thread::hardware_concurrency()` -> `MSVCP140.DLL::_Thrd_hardware_concurrency`) `[STAT]`.
- **Critical build-40444 detail:** Because `_Thrd_hardware_concurrency()` is called **twice** in `RVA 0xab8bd0`, forcing only the `< 8` comparison/jump to fall through without also overriding the second call (or `R8D`) would spawn `max(1, n / 2)` workers (e.g., 8 workers on a 16-thread CPU) rather than 1 `[STAT]`.

**Callers of `RVA 0xab8bd0` (exact count = 2) `[STAT]`:**
1. `ecs::GameScriptSystem::EntityAdded` (`RVA 0xab80e0`, call site `RVA 0xab82d0`): preloads the script, obtains the pool, reads `numWorkers = pool->GetNumThreads()`, and calls `InitLuaStatesHACK` `LoopImpl` (`RVA 0xab51a0`) with `numTotal = numWorkers, blockSize = 1`.
2. `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`, call site `RVA 0xab956a`): collects script entries from its ordered map into a vector, obtains the pool, calls `Update` `LoopImpl` (`RVA 0xab5040`) with `numTotal = numScripts, blockSize = 1` (each element calls `RVA 0xab7640` -> single-script update `RVA 0xf52370`), then sequentially commits state, flushes queued `Command` objects, and calls `game_script_util::PostUpdate` (`RVA 0xf521b0`).

---

## 2. Forcing 1 Worker for `GameScriptSystem` and Pool Lifecycle

### 2.1 Why 1 Worker Makes Both Script Loops Inline

Every `ThreadPool::LoopImpl` instantiation (`ThreadPool.h:0x10d`) gates parallel dispatch on `[STAT]`:

```text
if ((int)blockSize < (int)numTotal && pool->GetNumThreads() != 1)
    enqueue_parallel_chunks(...);
else
    run_inline_on_caller_thread(0, numTotal);
```

When `"GameScriptSystem Pool"` is constructed with `numThreads = 1`:
- `InitLuaStatesHACK` (`RVA 0xab51a0`, called with `numTotal = 1, blockSize = 1`) fails both checks and runs `RVA 0xab75d0` **inline on the calling thread** `[STAT]`.
- `GameScriptSystem::Update` (`RVA 0xab5040`, called with `numTotal = numScripts, blockSize = 1`) fails `GetNumThreads() != 1` and runs `RVA 0xab7640` for `[0, numScripts)` **inline on the calling thread (`Simulation Thread`)** in strict map order `[STAT]`.
- The spawned `"GameScriptSystem Pool 1"` OS thread remains parked in `_Cnd_wait` and never executes any Lua script or allocates a Lua state `[STAT]`.

### 2.2 Hook Options (SafetyHook-Only)

Per repository architecture (`AGENTS.md` §2.3), raw executable byte patches are not used; inline/mid hooks must use SafetyHook with runtime target resolution. Detailed byte counts and relocations are documented in §7.

- **Option A (Recommended — Two SafetyHook MidHooks inside `RVA 0xab8bd0`):**
  1. MidHook at `RVA 0xab8c7c` (`CMP EAX, 0x8` + `JGE rel32`): set `ctx.rax = 1` so the `< 8` check always takes the dedicated-pool branch.
  2. MidHook at `RVA 0xab8d3b` (`LEA RDX, [RSP+0x40]`, exact 5 B, zero RIP-relative relocations, immediately after `MOV R8D, dword ptr [RBX]` and before `CALL ThreadPool::ThreadPool`): set `ctx.r8 = 1` to force `numThreads = 1` directly. *(Equivalent alternative for hook 2: `RVA 0xab8c92`, 5 B `CDQ; SUB EAX, EDX; SAR EAX, 1`, zero relocations, setting `ctx.rax = 1`.)*
  - Stays entirely inside `TransportFever3.exe`; does not touch `MSVCP140.DLL`.

- **Option B (Alternative — InlineHook on `RVA 0xab8bd0` + TLS-Scoped InlineHook on `MSVCP140.DLL::_Thrd_hardware_concurrency`):**
  - InlineHook at `RVA 0xab8bd0` entry (first 15 bytes have zero RIP-relative operands and zero branches) sets `thread_local bool in_script_pool_init = true` around the call to original `GetGameScriptSystemPool`.
  - InlineHook on `_Thrd_hardware_concurrency` returns `1` while `in_script_pool_init == true` and forwards otherwise. Both calls inside `RVA 0xab8bd0` receive `1` (`1 < 8`, `max(1, 1/2) = 1`).
  - Requires no interior MidHook site discovery (only verifies via Zydis that `RVA 0xab8bd0` calls the `_Thrd_hardware_concurrency` thunk twice).

- **Not recommended:**
  - *Raw byte patches* (e.g., patching `JGE` + immediate): violates `AGENTS.md` §2.3 (SafetyHook-only).
  - *Replacing `RVA 0xab8bd0` to return a mod-owned `ThreadPool*`*: couples to `sizeof(ThreadPool) == 0xe0`, MSVC STL `std::string` ABI, and process-exit teardown ordering.
  - *Hooking only `Update` `LoopImpl` (`RVA 0xab5040`) with `blockSize = INT_MAX`*: serializes `Update`, but leaves `EntityAdded` (`InitLuaStatesHACK`) creating 10 unused Lua states on `"Sim Pool 1"`–`"Sim Pool 10"`.

### 2.3 Pool Creation Timing and Second-World Persistence

- **When the pool is created:** Lazily on the **first world load**, inside the first `ecs::GameScriptSystem::EntityAdded` call (`RVA 0xab80e0`), **not** during CRT static initialization or process startup `[STAT]`. (By contrast, `"Sim Pool"` and `"Main Pool"` thread-count globals `RVA 0x40bc644` and `RVA 0x40bc648` are computed in CRT static initializers `RVA 0x01b9c0` / `RVA 0x01b970` before `WinMain`, though their `ThreadPool` instances are also function-local statics.)
- **Timing relative to DLL load:** Because `mf3_bridge.dll` loads with the process before any world is loaded, installing the SafetyHook hooks at DLL activation guarantees they are active before `RVA 0xab8bd0` ever runs `[STAT]`.
- **Second world load in the same process:** `DAT_1440a3f30` (`RVA 0x40a3f30`) is a process-lifetime function-local `static std::unique_ptr<ThreadPool>`, destroyed only by `atexit` (`RVA 0x366e5c0`) at process termination `[STAT]`. Once initialized to a 1-worker `"GameScriptSystem Pool"` during the first world load, **all subsequent world loads (new game, load save, resync reload) in the same process reuse that same 1-worker pool** without re-running initialization `[STAT]`.

---

## 3. `ecs::AnimalMoveSystem` and Exhaustive `ThreadPool::LoopImpl` Inventory

### 3.1 `ThreadPool::LoopImpl` and `Enqueue` Chunker Mechanics

All `174` compiled `ThreadPool::LoopImpl` instantiations (`ThreadPool.h:0x10d`) share the same dispatch structure `[STAT]`:

1. Asserts `numTotal > 0` (`"ThreadPool::LoopImpl"`, `RVA 0x36cb508`).
2. Checks `(int)blockSize < (int)numTotal && pool->GetNumThreads() != 1`.
   - If false: invokes the loop functor directly on the calling thread for `[0, numTotal)` (no worker threads touched).
   - If true: invokes the instantiated `ThreadPool::Enqueue` chunker (`ThreadPool.h:0xc2`):
     - `numBlocks = (blockSize - 1 + numTotal) / blockSize`
     - `if (pool->m_maxTasks < numBlocks)` (`m_maxTasks == 100` at `pool+0xc4`): rescales `blockSize = (numTotal - 1 + m_maxTasks) / m_maxTasks`, then recomputes `numBlocks`.
     - Enqueues chunks `[0, blockSize)`, `[blockSize, 2*blockSize)`, ... in ascending index order, setting `TLS+0x640 = begin` on each worker.
   - Waits on futures and runs the optional reducer in strict chunk index order `0 .. numBlocks - 1`.

### 3.2 `ecs::AnimalMoveSystem::Update2` (`RVA 0xa99ad0`)

- **Virtual entry:** `ecs::AnimalMoveSystem::Update2(ecs::Engine*, int, float)` at `RVA 0xa99ad0` (vtable entry at `RVA 0x374d9b8`) `[STAT]`.
- **Pool:** `ThreadPool::GetDefault()` (`RVA 0x30a1740`) -> `"Sim Pool"` `[STAT]`.
- **Chunk size constant:** **`128` (`0x80`)**, loaded immediately before the call via `MOV R9D, 0x80` at `RVA 0xa99bcc` (6 B, zero RIP-relative operands) `[STAT]`.
- **Dedicated `LoopImpl`:** `RVA 0xa96b90` (exact caller count = **1**, called only from `RVA 0xa99bdc` in `AnimalMoveSystem::Update2`). Passes `numTotal = numAnimals` in `R8D`, `blockSize = 128` in `R9D` `[STAT]`.
- **Chunk lambda `<lambda_2>` (`RVA 0xa97d40`):**
  - Asserts `"ecs::AnimalMoveSystem::Update2::<lambda_2>::operator ()"` (`RVA 0x374dcd0`, 3 xrefs, all inside `RVA 0xa97d40`) `[STAT]`.
  - Reads `GameTime.updateCount` (`GameTime+0x40`, retrieved via `RVA 0x2a9d60` in `Update2`, passed in capture `+0x28`).
  - Seeds a **chunk-local `std::mt19937`** (`0x270` state words, multiplier `0x6c078965`) with `hash_combine(FNV1a(begin), FNV1a(GameTime.updateCount))` `[STAT]`.
  - Evaluates terrain elevation via `<lambda_1>` (`RVA 0xba4d40`, read-only height query) and writes disjoint per-animal state `[STAT]`.
  - Returns a 3-tuple per chunk: `(vector<Entity> toRemove, vector<pair<int, BoundingVolume>> bvUpdates, vector<int> changedAnimals)` `[STAT]`.
- **Post-loop reduction in `Update2` (`RVA 0xa99ad0`):**
  - `LoopImpl` merges chunk tuples in strict chunk index order `0 .. numBlocks - 1` (`RVA 0xa96b00`).
  - `Update2` applies `bvUpdates` sequentially via `ComponentAboutToBeChanged` / `ComponentChanged` (which updates `OctreeSystem` and allocates/rebalances Octree node IDs), then sorts/deduplicates `toRemove` and calls `RemoveEntity` `[STAT]`.
- **Important build-40444 `m_maxTasks` nuance:**
  - Because `ThreadPool::Enqueue` (`RVA 0xa964c0`) clamps `numBlocks` against constant `pool->m_maxTasks = 100` (not `pool->GetNumThreads()`), two peers that **both** have `Sim Pool >= 2` workers (every PC with `hardware_concurrency >= 2`) produce the **identical** chunk boundaries `[0, 128)`, `[128, 256)`, ... (or rescaled by `100` when `numAnimals > 12800`), and therefore identical `mt19937` seeds `[STAT]`.
  - Divergence occurs if one peer has `Sim Pool == 1` (e.g., `hardware_concurrency == 1` or `SetNumSimPoolThreads(1)`), because `LoopImpl` switches to a single chunk `[0, numAnimals)` with `begin = 0` instead of per-128 chunks, changing animal RNG draws and cascading into Octree node ID divergence `[STAT]`.
  - **Forcing the single-threaded path:** Installing a SafetyHook MidHook at `LoopImpl` entry `RVA 0xa96b90` (5 B `MOV qword ptr [RSP+0x8], RBX`, zero RIP-relative relocations) that sets `ctx.r9 = 0x7fffffff` forces `numTotal <= blockSize` (`CMP R8D, R9D; JLE` at `RVA 0xa96bc1`) unconditionally, guaranteeing a single `[0, numAnimals)` chunk seeded with `begin = 0` on every machine regardless of `Sim Pool` thread count or `m_maxTasks` `[STAT]`.

### 3.3 Exhaustive Inventory of All `ThreadPool::LoopImpl` Callers

Static enumeration of `"ThreadPool::LoopImpl"` (`RVA 0x36cb508`) yields **`174` distinct compiled `LoopImpl` functions**; RTTI enumeration of `ThreadPool::Enqueue<..., std::_Binder<...>>` (plus `FamilyForEachLoopParallel<TransportNetwork>`) yields **`178` distinct loop lambda types** (the difference of 4 is due to MSVC COMDAT folding / inlining) `[STAT]`.

#### A. Simulation / ECS / Simulation-Utility `LoopImpl` Callers (`58` of `178`)

| # | Scope / Caller (RTTI) | Count | `LoopImpl` RVA(s) | State Effect | Determinism Verdict | Tag |
| :--- | :--- | :---: | :--- | :--- | :--- | :--- |
| 1 | `ecs::GameScriptSystem::Update` | 1 | `0xab5040` | Runs Lua script `update()` on per-thread Lua states (`mt19937`, module locals, queued commands) | **Non-deterministic** (worker count & OS scheduling determine thread/state assignment) | `[STAT]` |
| 2 | `InitLuaStatesHACK` (`ecs::GameScriptSystem::EntityAdded`) | 1 | `0xab51a0` | Initializes per-thread Lua states on pool workers (`numTotal = GetNumThreads()`) | **Non-deterministic** (number of initialized Lua states depends on worker count; eliminated when pool = 1 worker) | `[STAT]` |
| 3 | `ecs::AnimalMoveSystem::Update2` | 1 | `0xa96b90` | Chunk-local `mt19937(hash(begin, updateCount))`, sequential `BoundingVolume`/Octree & `RemoveEntity` | **Chunk-dependent RNG** (`numThreads == 1` vs `> 1`; identical across peers with `Sim Pool >= 2` and `m_maxTasks = 100`) | `[STAT]` |
| 4 | `PathFactory::Compute` | 1 | `0x8d85f0` | Chunk-local `minstd_rand(hash(updateCount, begin))` (`blockSize = 1`), passed into transit/cargo pathfinder | **Chunk-dependent RNG** (`numThreads == 1` vs `> 1`; identical across peers with `Sim Pool >= 2` and `m_maxTasks = 100`) | `[STAT]` |
| 5 | `destination_util::GetRandomTargets` | 1 | `0x8eae30` | Chunk-local `minstd_rand(hash(seed, begin))` (`blockSize = 1`), selects SimPerson destinations | **Chunk-dependent RNG** (`numThreads == 1` vs `> 1`; identical across peers with `Sim Pool >= 2` and `m_maxTasks = 100`) | `[STAT]` |
| 6 | `ecs::EmissionEmitterSystem::Update2` (loop 1: bin emitters, `bs=1024`; loop 2: 32 subgrids) | 2 | `0xaadc80`, `0xaad1b0` | Loop 1 writes `LoopResults<vector<int>>` via `GetWorkerIndex()`; `IteratorProvider` (`0xaadf10`) sorts by `(iteration, originalFrom)` (`0x2e5320`); loop 2 writes disjoint 4x4 subgrids per emission type | **Deterministic** (explicit sort restores exact ascending index order before float accumulation) | `[STAT]` |
| 7 | `ecs::EmissionGridSystem::Update` (`Diffuse`, `Wind`, `Average`) & `GetSumPolygonEmission` | 4 | `0xab18a0`, `0xab1a20`, `0xab1bd0`, `0xab1d70` | Reads immutable source grid, writes disjoint rows / row sums | **Deterministic** | `[STAT]` |
| 8 | `ecs::LandVehicleMoveSystem::Update2` (4 loops: `bs=256, 64, 256, 64`) | 4 | `0xabeec0`, `0xabf030`, `0xabf200`, `0xabf620` | Loops 1, 3, 4: disjoint per-vehicle writes / index-order reduction. Loop 2 (`0xac47e0`): decompiler crashed; all 52 callees verified free of RNG/locks/TLS | Loops 1, 3, 4: **Deterministic**; Loop 2: callees clean, full body `undetermined` (see §4) | `[STAT]` / `undetermined` |
| 9 | `ecs::PersonMoveSystem::Update2` (2 loops: `bs=128, 512`) | 2 | `0xaf2660`, `0xaf2870` | Disjoint per-person movement writes / index-order reduction | **Deterministic** | `[STAT]` |
| 10 | `ecs::CatchmentAreaSystem::EndModification` (2 loops) | 2 | `0xaa1d70`, `0xaa1f90` | Read-only Octree queries; index-order vector concatenation & disjoint updates | **Deterministic** | `[STAT]` |
| 11 | `ecs::LandmarkSystem::EndModification` | 1 | `0xad0320` | Disjoint / index-order reduction | **Deterministic** | `[STAT]` |
| 12 | `ecs::SignalSystem::Update2` (`bs=128`) | 1 | `0xb04f20` | Disjoint per-signal writes / index-order reduction | **Deterministic** | `[STAT]` |
| 13 | `ecs::SimEntityAtBuildingSystem::Update2` (`bs=256`) | 1 | `0xb0edf0` | Disjoint / index-order reduction | **Deterministic** | `[STAT]` |
| 14 | `ecs::SimEntityAtTerminalSystem::Update` | 1 | `0xb14790` | Disjoint / index-order reduction | **Deterministic** | `[STAT]` |
| 15 | `ecs::SimPersonAtVehicleSystem::Update2` (`bs=64`) | 1 | `0xb246a0` | Disjoint / index-order reduction | **Deterministic** | `[STAT]` |
| 16 | `ecs::StockListSystem::Update2` | 1 | `0xb4bc40` | Per-chunk production vectors concatenated in index order | **Deterministic** | `[STAT]` |
| 17 | `ecs::TerrainAlignmentSystem::UpdateSubterrains` | 1 | `0xb5cd20` | Disjoint subterrain tile updates | **Deterministic** | `[STAT]` |
| 18 | `ecs::TownLandmarkSystem::Update2` | 1 | `0xb68190` | Disjoint per-landmark writes | **Deterministic** | `[STAT]` |
| 19 | `ecs::TownSystem::Update2` (`bs=1`) | 1 | `0xb69a80` | Disjoint per-town updates | **Deterministic** | `[STAT]` |
| 20 | `ecs::TrafficLightSystem::Update2` (`bs=2`) | 1 | `0xb6dd00` | Per-chunk state vectors concatenated in index order | **Deterministic** | `[STAT]` |
| 21 | `ecs::TransportNetworkSystem::EntityAdded` & `Update2` (`bs=1024`) | 2 | `0xb73390`, `0xb73230` | Pure Hermite intersections (index-order concat) & disjoint edge updates | **Deterministic** | `[STAT]` |
| 22 | `ecs::TransportVehicleSystem::Update2` (`bs=128`) | 1 | `0xb7da10` | Per-chunk entity-pair vectors concatenated in index order | **Deterministic** | `[STAT]` |
| 23 | `ecs::component::GetCombinedVisualizationGrid` & `GetDecibelVisualizationGrid` | 2 | `0xba9260`, `0xba93c0` | Read-only UI overlay visualization grids (no simulation state mutation) | **Deterministic** (no sim side effect) | `[STAT]` |
| 24 | `ecs::Engine::Clone` & `ecs::MakeBitsets<128>` | 2 | `0x2bde3a0`, `0x2bde500` | Disjoint component/bitset slot copies (save/snapshot replication) | **Deterministic** | `[STAT]` |
| 25 | `town_util::ComputeTownsTrafficSpeedMap` (`FamilyForEachLoopParallel<TransportNetwork>`) | 1 | `0x97d2a0` (lambda) | Disjoint per-edge speed calculation, index-order merge | **Deterministic** | `[STAT]` |
| 26 | `destination_util::GetTargetsByLandUse` | 1 | `0x8eafa0` (lambda) | Disjoint / index-order reduction | **Deterministic** | `[STAT]` |
| 27 | `town_connection_util::CheckOrUpdate` | 1 | `0x975110` (lambda) | Read-only reachability check / index-order reduction | **Deterministic** | `[STAT]` |
| 28 | `construction_builder_util::MakeTpNetLinkProposal` & `CreateConstructionData` | 2 | `0xa0ba60`, `0xa1a990` | Index-order proposal concat; zero RNG/locks/TLS in `CreateConstructionData` (`0xa20ed0`) | **Deterministic** | `[STAT]` |
| 29 | `CutSimEntityPaths`, `MakeTransportNetworkData`, `FindPathToStation`, `vehicle_util::UpdatePaths` | 4 | `0x258a740`, `0x258a8a0`, `0x25a32c0`, `0x267fec0` | Path recomputation / deferred entity-update closures merged in strict index order | **Deterministic** | `[STAT]` |
| 30 | `construction_util::CalcTerrainAlignmentPreview` & `CheckTerrainAlignmentCollision` | 2 | `0x25b2650`, `0x25b2870` | Read-only geometry/collision queries, index-order reduction | **Deterministic** | `[STAT]` |
| 31 | `line_util::GetLinesIssues` | 1 | `0x25c5020` | Read-only UI line diagnostics | **Deterministic** (no sim side effect) | `[STAT]` |
| 32 | `StreetShapeFactory` (`PrepareTransitions`, `CreateSegmentShapes`, `CreateNodeShapes`) & `street_util` (`DetectParallelRanges`, `MakeParallelStripShapeLists`, `PrepareParallelStrips` x2, `CheckCollision`) | 8 | `0x25fccc0`–`0x2655000` | Street construction geometry/collision; audited `PrepareTransitions` & `CheckCollision` use index-order reduction; remaining 6 shapes not individually decompiled | **Deterministic** (audited); remaining 6 `undetermined` (geometry-only `[HYPOTHESIS]`) | `[STAT]` / `[HYPOTHESIS]` |
| 33 | `track_builder::FindSections` (2 loops) | 2 | `0x84..` (track builder) | Track builder proposal geometry (UI/command construction) | `undetermined` (not decompiled; geometry search `[HYPOTHESIS]`) | `[HYPOTHESIS]` |

#### B. Non-Simulation `LoopImpl` Callers (`120` of `178`) `[STAT]`

None of these mutate authoritative ECS simulation state during simulation ticks:

| Category | Lambda RTTI Count | Examples (RTTI) | Simulation State Effect |
| :--- | :---: | :--- | :--- |
| Terrain / Map Generator & Noise | 63 | `map_util::MakeMap` (x2), `*MapLayerGeneratorNode::Apply` (x17), `terrain::{Mix,MixThree,Op,Feature}::*` (x39), `terrain::generation_util::{ComputeDistanceMap,Blit}` (x3), `terrain::PlaceAssets` (x2) | None during simulation (map generation only; clients load host save) |
| UI / HUD / Editor Tools | 19 | `UI::HudIconManager::{UpdateHudIconsInternal,PrepareStep,PreemptiveOctreeTraversal}`, `UI::ModuleBuilder::RecheckCollisions`, `UI::TerrainSmoother`/`CalcHeightMod` (`ForEachThreaded`), `UI::LineViewer::CheckLineSnapParallel`, `UI::ParticleManager::Step`, `UI::ProposalEntityVisitor::End`, `UI::react::UpdateHudForRC`, crash/entity panels | None (client-local UI/preview/particles) |
| Renderer / Water / Shaders | 15 | `CRenderer::{NewUpdate,Prepare2}` (including `LoopResults::LoopParallel`), `ShipFoamRenderer::End`, `UpdateWaterWaveRenderer`, `terrain::RenderVegetation` (x2), `MeshVBOManager::EnsureAdded`, `StaticBuffer::Finish`, `VulkanRenderContext::SetDefaultNumSamplesMSAA`, `render_util::CollectUserTransfs`, `CreateTextureData` | None (rendering only, `"Main Pool"`) |
| Assets / Mod Validation / Importer / Cooker | 12 | `ValidateGameRes`, `ValidateModFiles`, `CreateModSizes`, `UpdateBaseFileSystemMods`, `ImportAllModelAssetsV2`, `Importer::SearchAndImportAllModels` (x4), `ConstructionRep`, `MetaConstructionRep`, `cooking::Cooker::CookFolder` | None during simulation (startup / mod indexing on `"Main Pool"`) |
| Terrain Render & Material Cache | 11 | `terrain::MaterialIndexManager::{UploadMaterialTex,FinishBox,UpdateBoxAsync,BeginBox}`, `terrain::RenderDataManager::{ValidateAmbient,ValidateLod,UpdateLodAndInvalidateRenderdata,UpdateTessVertexBuffer,Update,ctor}`, `terrain::ComputePatches` | None (render data / LOD only) |
| **Subtotal (non-simulation)** | **120** | | |
| **Grand total** | **178** | (`174` compiled `LoopImpl` functions) | |

#### C. Non-Binder `ThreadPool::Enqueue` / `EnqueueDetached` / `EnqueueChecked` Lambdas (`64` entries) `[STAT]`

Checked for simulation-relevant entries among the 64 non-`LoopImpl` `ThreadPool` tasks:
- `destination_util::GetRandomTargets` (`<lambda_2>`, `<lambda_3>`, `<lambda_4>`): enqueues 3 independent transport-mode weight map tasks returning `phmap::flat_hash_map<ecs::Entity, float>`, joined sequentially before the `LoopImpl` (`RVA 0x8eae30`).
- `line_util::CalcSectionPathsParallel` (`RVA 0x25d0a10`): enqueues per-section path calculations into disjoint output slots; scanned clean of RNG and `GetWorkerIndex()`.
- `CGame::RunGameSimLoop` (`RVA 0x11e9a0`): double-buffered simulation step coordination (`simIdx == 1 - oldSimIdx`).
- `ecs::ComponentManager::Copy`, `ecs::Engine::Replicate`, `ecs::Engine::Clone`: snapshot/replica copying between render and sim engines.
- `lua::StateProvider::ForceCollectLuaGarbage`: triggers Lua GC across pool threads (no simulation logic).
- Remaining ~55 entries: UI builders (`ConstructionBuilder`, `StreetBuilder`, `TrackModifier`, `TerrainEditor`), `CMenuUI` save/load/preload, `CRenderer`, `VulkanRenderContext` async pipeline/texture creation, `audio::OggStream`, `modhub`, `GlobalSettings::Save`, `CrashDBHelper`, `RandomLocationFactory::Run` (map gen).

---

## 4. Other Parallel Systems Affecting Simulation State

| System / Function | Mechanism | State Effect | Verdict | Tag |
| :--- | :--- | :--- | :--- | :--- |
| `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) | `LoopImpl` (`RVA 0xab5040`, `bs=1`) on `"Sim Pool"` (when `n >= 8`) | Assigns scripts to arbitrary `Sim Pool` workers; each worker has its own `lua::State` (`std::mt19937` + Lua module locals). | **Non-deterministic** | `[STAT]` |
| `ecs::AnimalMoveSystem::Update2` (`RVA 0xa99ad0`) | `LoopImpl` (`RVA 0xa96b90`, `bs=128`) on `"Sim Pool"` | Chunk-local `std::mt19937` seeded with `hash_combine(FNV1a(begin), GameTime.updateCount)`. Changes animal positions -> `BoundingVolume` -> Octree node IDs. | **Chunk-dependent RNG** (diverges if `Sim Pool == 1` vs `>= 2` or `m_maxTasks` differs; identical for `Sim Pool >= 2` with `m_maxTasks = 100`) | `[STAT]` |
| `PathFactory::Compute` (`RVA 0x8da280`) | `LoopImpl` (`RVA 0x8d85f0`, `bs=1`) on `"Sim Pool"` | Chunk-local `std::minstd_rand` seeded with `hash_combine(FNV1a(GameTime.updateCount), FNV1a(begin))`, passed to transit/cargo pathfinder (`RVA 0x94eaf0`). | **Chunk-dependent RNG** (same `Sim Pool == 1` vs `>= 2` / `m_maxTasks = 100` boundary condition as `AnimalMoveSystem`) | `[STAT]` |
| `destination_util::GetRandomTargets` (`RVA 0x8ebd10`, called by `ecs::SimPersonSystem::AssignPersonDestination`) | `LoopImpl` (`RVA 0x8eae30`, `bs=1`) on `"Sim Pool"` + 3 `Enqueue` tasks | Chunk-local `std::minstd_rand` seeded with `hash_combine(seedParam, FNV1a(begin))`, selects SimPerson destination entities. | **Chunk-dependent RNG** (same `Sim Pool == 1` vs `>= 2` / `m_maxTasks = 100` boundary condition as `AnimalMoveSystem`) | `[STAT]` |
| `ecs::EmissionEmitterSystem::Update2` (`RVA 0xaaf0f0`) | `LoopImpl` (`bs=1024`) writing `LoopResults<vector<int>>` via `GetWorkerIndex()` (`RVA 0x30a1e80`, the **only** simulation caller among 17 total call sites), followed by 32-subgrid `LoopImpl` | Writes float emission contributions into `EmissionGrid` (read by `TownSystem` and `AnimalMoveSystem`). However, `LoopResults::IteratorProvider` (`RVA 0xaadf10`) sorts all non-empty `TaskResult` ranges by `(iteration, originalFrom)` via `RVA 0x2e5320` before iteration, and loop 2 writes disjoint 4x4 subgrids. | **Deterministic** | `[STAT]` |
| `ecs::LandVehicleMoveSystem::Update2` (`RVA 0xacadb0`) | 4 `LoopImpl`s (`bs=256, 64, 256, 64`) on `"Sim Pool"` | Loops 1, 3, 4: disjoint writes & index-order reduction. Loop 2 (`RVA 0xac47e0`): decompiler process crashed; all 52 direct callees contain zero RNG, zero mutex/atomic ops, and zero `GetWorkerIndex()` calls. *(Non-thread-pool note: before loop 1, `Update2` sequentially shuffles vehicles using `std::minstd_rand` seeded from `GameTime.tickCount` (`+0x3c`, `RVA 0x2a9ca0`), which advances during pause `[GAME]`.)* | Loops 1, 3, 4: **Deterministic**; Loop 2: `undetermined` (callees clean) | `[STAT]` / `undetermined` |
| Remaining audited ECS & sim-utility loops (rows 7, 9–31 in §3.3A) | `LoopImpl` on `"Sim Pool"` | Disjoint entity/grid writes or strict index-order reduction (`0 .. numBlocks - 1`), zero `GetWorkerIndex()` calls. | **Deterministic** | `[STAT]` |
| 6 unaudited `StreetShapeFactory`/`street_util` loops & 2 `track_builder::FindSections` loops | `LoopImpl` during construction proposals/commands | Geometry/collision computation (`PrepareTransitions` and `CheckCollision` verified index-order deterministic). | `undetermined` (likely deterministic `[HYPOTHESIS]`) | `[HYPOTHESIS]` |

**Key takeaway for `SetNumSimPoolThreads`:** Do **not** blindly set `"Sim Pool"` to 1 thread on only one peer (or assume `m_maxTasks` is irrelevant) — `AnimalMoveSystem::Update2`, `PathFactory::Compute`, and `destination_util::GetRandomTargets` all change their RNG stream between `numThreads == 1` and `numThreads >= 2` `[STAT]`. If strict single-threaded RNG invariance is desired across all hardware including 1-core VMs, the same `LoopImpl` entry MidHook (`ctx.r9 = 0x7fffffff`) applies cleanly to `AnimalMoveSystem` (`RVA 0xa96b90`), and optionally to `PathFactory::Compute` (`RVA 0x8d85f0`) and `destination_util::GetRandomTargets` (`RVA 0x8eae30`) `[STAT]`.

---

## 5. Pool Creation Thread, Timing, and Interaction with `os.*`, `makeseed`, and Reseed

### 5.1 Lifecycle Order Relative to Existing Hooks

1. **Process startup / DLL load:**
   - CRT static initializers compute `"Sim Pool"` and `"Main Pool"` target thread counts (`RVA 0x01b9c0`, `RVA 0x01b970`), but do **not** construct `"GameScriptSystem Pool"`.
   - `mf3_bridge.dll` initializes and installs SafetyHook hooks (`makeseed`, `os.*`, reseed callbacks, `CommandList::Add`, and the thread-pool hooks) before any game world is loaded `[STAT]`.
2. **Menu / Resource load (`Main Thread` + `Main Pool`):**
   - `makeseed` fires for every `lua_newstate` created during startup/UI/mod loading (`Main Thread` and `Main Pool` states) `[STAT]`.
   - `"GameScriptSystem Pool"` still does not exist (`DAT_1440a3f30 == nullptr`) `[STAT]`.
3. **First world load (`ecs::GameScriptSystem::EntityAdded`, `RVA 0xab80e0`):**
   - Calls `GetGameScriptSystemPool()` (`RVA 0xab8bd0`) for the first time -> hooks force creation of `"GameScriptSystem Pool"` with `numThreads = 1` (`"GameScriptSystem Pool 1"` thread spawned) `[STAT]`.
   - `InitLuaStatesHACK` (`RVA 0xab51a0`) sees `GetNumThreads() == 1` and executes **inline on the calling (world-loading) thread**, never dispatching to `"GameScriptSystem Pool 1"` or `"Sim Pool 1"`–`"Sim Pool 10"` `[STAT]`.
4. **Simulation loop (`CGame::RunGameSimLoop` on `Simulation Thread`):**
   - `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`) receives the 1-worker `"GameScriptSystem Pool"`, sees `GetNumThreads() == 1`, and executes all game scripts sequentially **inline on `Simulation Thread`** `[STAT]`.
   - On the first `Update` (or `PostUpdate`) on `Simulation Thread`, `ScriptRep::UseFn` (`RVA 0x2ba1570`) -> `ThreadDataProvider<lua::Loader2>::Get` (`RVA 0x3036300`) looks up `_Thrd_id()` in its thread-keyed map, lazily creates **one** `lua::Loader2` (`lua_newstate` -> `makeseed` + `math.random` `mt19937` installer) for `Simulation Thread`, and reuses that single Lua state for every script on every tick `[STAT]`.
5. **Second world load / resync reload in the same process:**
   - `GetGameScriptSystemPool()` returns the already-initialized process-lifetime 1-worker `"GameScriptSystem Pool"` (`RVA 0x40a3f30`) `[STAT]`.

### 5.2 Effect on Lua State Count (~14) and `"Sim Pool 1"`–`"Sim Pool 10"` Names

- **Thread names (`"Sim Pool 1"`–`"Sim Pool 10"`):** **Unchanged.** `"Sim Pool"` itself is not resized or renamed; its 10 workers (on a 16-thread CPU) remain active for all non-script simulation systems `[STAT]`. One additional idle OS thread named `"GameScriptSystem Pool 1"` is created on first world load `[STAT]`.
- **Lua state count (~14 observed in `docs/spike_40444.md` `[GAME]`):**
  - Previously, `InitLuaStatesHACK` and `GameScriptSystem::Update` ran on `"Sim Pool"`, causing `ThreadDataProvider<lua::Loader2>::Get` to allocate **10 separate `GameScript` Lua states** (one per `"Sim Pool 1"`–`"Sim Pool 10"` thread ID), plus states on `Simulation Thread`, `Main Thread`, and `Main Pool` (~14 total) `[STAT]` / `[GAME]`.
  - With `"GameScriptSystem Pool"` forced to 1 worker: **0 `GameScript` Lua states** are created on `"Sim Pool 1"`–`"Sim Pool 10"`, and **0** on `"GameScriptSystem Pool 1"` (never woken). The ~10 `Sim Pool` Lua states collapse to **1** (`Simulation Thread`, plus at most 1 if `EntityAdded` runs on a distinct load thread — `[TO VERIFY]`), reducing total process Lua states from ~14 to ~4–5 `[STAT]` / `[TO VERIFY]`.
- **Interaction with `makeseed`, `os.*`, and experimental reseed (`docs/re_notes/command_layer_40444.md` §5–§7):**
  - `makeseed` continues to intercept every remaining `lua_newstate` (fewer calls, same hook).
  - `os.*` hooks remain process-wide and unaffected.
  - Experimental `mt19937` reseed (`reseed=1`) becomes **stronger and cleaner**: because every `GameScriptSystem::Update` script now runs in deterministic order on a single `Simulation Thread` Lua state, cross-thread `mt19937` interleaving disappears, and even scripts that preserve Lua-side module state across ticks execute on the same single state on every peer. Reseed still remains useful to guarantee identical initial `mt19937` seeds across peers/sessions when a script calls `math.random` without `math.randomseed` `[STAT]` / `[HYPOTHESIS]`.

---

## 6. Runtime Target Resolution and Performance Cost

Every resolution step below uses PE `.pdata` function bounds, `.rdata` string scans, PE IAT lookup, and Zydis instruction decoding (matching `game_bridge/include/mf3/bridge/symbol_resolver.hpp`). Every step was verified on build 40444 to produce **exact count = 1**; any count `!= 1` triggers fail-closed (`NotFound` / `Ambiguous`).

### 6.1 Target 1: `GetGameScriptSystemPool` (`RVA 0xab8bd0`)

1. **Locate string `"GameScriptSystem Pool"`** in `.rdata` (NUL-terminated exact match).
   - Build 40444 count: **1** (`RVA 0x374fed0`) `[STAT]`.
2. **Find RIP-relative `LEA` xrefs to that string** in `.text` and map to enclosing `.pdata` function.
   - Build 40444 count: **1** xref (`RVA 0xab8d09`) -> **1** function (`F_pool`, `RVA 0xab8bd0`) `[STAT]`.
3. **Cross-validate against `GameScriptSystem::Update`** (already resolved by `resolve_script_targets` via `"ResTypeRep<struct GameScriptDesc,int>::FindExisting"` -> `LoopImpl` -> `Update` `RVA 0xab93a0`): verify `F_pool` has exact direct caller count **2** (`EntityAdded` `RVA 0xab80e0` and `Update` `RVA 0xab93a0`) and that `Update` is one of them `[STAT]`.
4. **Locate `_Thrd_hardware_concurrency` wrapper thunk** via PE Import Directory:
   - Find IAT entry for `MSVCP140.DLL` / `_Thrd_hardware_concurrency` (`count == 1`, `RVA 0x36b6f68`).
   - Find the single `JMP qword ptr [RIP + disp32]` targeting that IAT slot (`count == 1`, `RVA 0x31d3255`).
   - Find the single `JMP rel32` targeting `RVA 0x31d3255` (`count == 1`, `RVA 0x3095f70` = `F_hwc_thunk`) `[STAT]`.
5. **Locate `ThreadPool::ThreadPool`** (needed for Option A step 6b):
   - Locate string `"ThreadPool::ThreadPool"` in `.rdata` (`count == 1`, `RVA 0x38bd3b0`).
   - Find its single RIP-relative `LEA` xref (`count == 1`, `RVA 0x30a0f30`) -> enclosing function `F_tp_ctor` (`RVA 0x30a0bd0`) `[STAT]`.
6. **Zydis scan inside `F_pool` (`RVA 0xab8bd0`)**:
   - Verify exact count of direct `CALL F_hwc_thunk` instructions == **2** (`RVA 0xab8c77` and `RVA 0xab8c8d`) `[STAT]`.
   - Verify exact count of direct `CALL F_tp_ctor` instructions == **1** (`RVA 0xab8d43`) `[STAT]`.
   - **For Option A (two MidHooks):**
     - **Site A1:** Immediately following the 1st `CALL F_hwc_thunk`, verify `CMP EAX, 8` followed by `JGE rel32` (`count == 1`, `RVA 0xab8c7c`).
     - **Site A2:** Immediately preceding `CALL F_tp_ctor`, walk backward over the argument-setup instructions (`MOV RCX, ...`, `LEA RDX, ...`, `MOV R8D, [reg]`) and select the instruction immediately after `MOV R8D, ...` (`LEA RDX, [RSP+0x40]`, `RVA 0xab8d3b`, length `>= 5` B, zero RIP-relative operands, zero branches, `count == 1`). *(Or alternative Site A2': immediately following the 2nd `CALL F_hwc_thunk`, verify `CDQ; SUB EAX, EDX; SAR EAX, 1` at `RVA 0xab8c92`, total 5 B, zero relocations.)*
   - **For Option B (InlineHook + TLS-scoped `_Thrd_hardware_concurrency`):**
     - Hook `F_pool` entry (`RVA 0xab8bd0`) and `GetProcAddress(GetModuleHandleW(L"MSVCP140.dll"), "_Thrd_hardware_concurrency")` (after verifying step 6 found `2` calls to `F_hwc_thunk` and `1` call to `F_tp_ctor` inside `F_pool`).

### 6.2 Target 2: `ecs::AnimalMoveSystem::Update2` `LoopImpl` (`RVA 0xa96b90`)

1. **Locate string `"ecs::AnimalMoveSystem::Update2::<lambda_2>::operator ()"`** in `.rdata` (exact match).
   - Build 40444 count: **1** (`RVA 0x374dcd0`) `[STAT]`.
2. **Find RIP-relative `LEA` xrefs to that string** and collect unique enclosing `.pdata` functions.
   - Build 40444 count: 3 xrefs (`RVA 0xa98f52`, `0xa98f73`, `0xa98f94`) -> **1** unique function (`F_animal_lambda`, `RVA 0xa97d40`) `[STAT]`.
3. **Locate string `"ThreadPool::LoopImpl"`** in `.rdata` (`count == 1`, `RVA 0x36cb508`) `[STAT]`.
4. **Find all direct callers of `F_animal_lambda` in `.text`:**
   - Build 40444 count: **2** (`RVA 0xa96b90` = `LoopImpl`, `RVA 0xa9b3f0` = `std::_Func_impl_no_alloc::_Do_call`) `[STAT]`.
   - Filter to callers that contain a RIP-relative `LEA` xref to `"ThreadPool::LoopImpl"` (`RVA 0x36cb508`).
   - Build 40444 filtered count: **1** (`F_animal_loop`, `RVA 0xa96b90`) `[STAT]`.
5. **Cross-validate caller (`ecs::AnimalMoveSystem::Update2`) and `blockSize` shape:**
   - Find all direct callers of `F_animal_loop` -> **1** function (`F_animal_update2`, `RVA 0xa99ad0`, call site `RVA 0xa99bdc`) `[STAT]`.
   - Zydis-decode the window immediately before the call site `RVA 0xa99bdc` and verify a single `MOV R9D, 0x80` (`128`) loading the 4th integer parameter (`RVA 0xa99bcc`) `[STAT]`.
   - **Option 1 (Recommended):** MidHook `F_animal_loop` entry (`RVA 0xa96b90`).
   - **Option 2 (Alternative):** MidHook `F_animal_update2` at the instruction immediately after `MOV R9D, 0x80` (`RVA 0xa99bd2`).

*(Note: If `PathFactory::Compute` or `destination_util::GetRandomTargets` is ever added later, `PathFactory::Compute` resolves by the exact same 5-step chain from `"PathFactory::Compute::<lambda_2>::operator ()"` (`RVA 0x37398d0`, count = 1) -> `RVA 0x8d8f90` -> `LoopImpl` `RVA 0x8d85f0` (unique caller `RVA 0x8da280`) `[STAT]`.)*

### 6.3 Performance Cost Analysis

| Workload | After Applying Both Targets | Notes |
| :--- | :--- | :--- |
| `ecs::GameScriptSystem::Update` | **Serial** (inline on `Simulation Thread`) | Runs game-level Lua scripts (town growth, industry, loans, subventions, mod `update()`). Typically lightweight per tick compared to C++ physics/pathfinding; exact ms/tick `[TO VERIFY]` in-game. |
| `ecs::AnimalMoveSystem::Update2` | **Serial** (inline on `Simulation Thread`) | Wildlife movement & terrain height queries. Prior art reports ~8% throughput impact at 4x speed on dense maps `[HYPOTHESIS]` / `[TO VERIFY]`. |
| `LandVehicleMoveSystem`, `PersonMoveSystem`, `TransportVehicleSystem`, `EmissionEmitterSystem`, `EmissionGridSystem`, `TownSystem`, `SignalSystem`, `TrafficLightSystem`, `TransportNetworkSystem`, `StockListSystem`, `PathFactory`, `destination_util` | **Remains parallel** on `"Sim Pool 1"`–`"Sim Pool N"` | All heavy vehicle, person, emission, and pathing loops keep full multi-core parallelism `[STAT]`. |
| Rendering (`CRenderer`, vegetation, terrain LOD), UI/HUD, asset loading, savegame compression | **Remains parallel** on `"Main Pool"` and `"Save Pool"` | Completely unaffected `[STAT]`. |

---

## 7. Contract

All hooks are `noexcept` (no exceptions across hook boundaries) and fail-closed: if any resolution step returns `count != 1` or any SafetyHook `create()`/`enable()` fails, all hooks in the group are rolled back and Host/Join is blocked.

### 7.1 Target 1 Contract — `GetGameScriptSystemPool` (`RVA 0xab8bd0`)

- **Function signature (Win64 ABI):** `ThreadPool* GetGameScriptSystemPool(void)` — no arguments; returns non-null `ThreadPool*` in `RAX`.

#### Option A (Recommended): Two SafetyHook MidHooks inside `RVA 0xab8bd0`

| Parameter | MidHook A1 (`< 8` branch override) | MidHook A2 (`numThreads` argument override) |
| :--- | :--- | :--- |
| **Target address (40444)** | `RVA 0xab8c7c` (`CMP EAX, 0x8`) | `RVA 0xab8d3b` (`LEA RDX, [RSP+0x40]`) |
| **Context / action** | Sets `ctx.rax = 1` (forces `1 < 8`, preventing `JGE` fallback to `"Sim Pool"`) | Sets `ctx.r8 = 1` (overrides `numThreads` loaded into `R8D` before `CALL ThreadPool::ThreadPool`) |
| **Input / output preserved** | All other registers and stack untouched | All other registers and stack untouched |
| **Overwritten bytes (5 B near JMP)** | **9 B**: `CMP EAX, 0x8` (3 B) + `JGE rel32` (6 B) | **5 B**: `LEA RDX, [RSP+0x40]` (5 B) |
| **Overwritten bytes (14 B far JMP fallback)** | **17 B**: adds `MOV dword ptr [RSP+0x20], 0x1` (8 B) | **16 B**: adds `MOV RCX, RDI` (3 B) + `CALL rel32` (5 B) + `MOV RDI, RAX` (3 B) |
| **RIP-relative relocations** | **1** (`JGE 0x140ab8daa` `rel32` at `RVA 0xab8c7f`, relocated by SafetyHook/Zydis) | **0** for 5 B near JMP (**1** `CALL rel32` at `RVA 0xab8d43` if 14 B far JMP is required) |
| **Invocation frequency** | Once per process (first world load only) | Once per process (first world load only) |

*(Alternative for MidHook A2: `RVA 0xab8c92`, overwriting **5 B** = `CDQ` (1 B) + `SUB EAX, EDX` (2 B) + `SAR EAX, 1` (2 B), **0** RIP-relative relocations, setting `ctx.rax = 1`.)*

#### Option B (Alternative): InlineHook on `RVA 0xab8bd0` + TLS-Scoped InlineHook on `_Thrd_hardware_concurrency`

| Parameter | InlineHook B1 (`GetGameScriptSystemPool`) | InlineHook B2 (`MSVCP140.DLL::_Thrd_hardware_concurrency`) |
| :--- | :--- | :--- |
| **Target address (40444)** | `RVA 0xab8bd0` (function entry) | Exported `_Thrd_hardware_concurrency` in `MSVCP140.DLL` |
| **Signature / action** | `ThreadPool* detour()`: sets `thread_local bool` flag, calls original, clears flag, returns original `ThreadPool*` | `unsigned int detour()`: if TLS flag set, returns `1u`; else calls original |
| **Overwritten bytes (5 B / 14 B)** | **5 B** (`MOV [RSP+0x8], RBX`) / **15 B** (`MOV [RSP+0x8], RBX` 5 B + `MOV [RSP+0x10], RSI` 5 B + `PUSH RDI` 1 B + `SUB RSP, 0x70` 4 B) | Depends on installed VC++ runtime `MSVCP140.DLL` (handled by SafetyHook/Zydis) |
| **RIP-relative relocations** | **0** (both 5 B and 15 B windows are pure stack/register prologue instructions) | Runtime-dependent (handled by SafetyHook) |

### 7.2 Target 2 Contract — `ecs::AnimalMoveSystem::Update2` `LoopImpl` (`RVA 0xa96b90`)

- **Function signature (Win64 ABI):** `void LoopImpl(ThreadPool* pool [RCX], Lambda* fn [RDX], int numTotal [R8D], int blockSize [R9D], ResultTuple* out [RSP+0x28], Reducer* reduce [RSP+0x30], bool highPrio [RSP+0x38])`.

| Parameter | Option 1 (Recommended): MidHook at `LoopImpl` entry | Option 2 (Alternative): MidHook in `Update2` |
| :--- | :--- | :--- |
| **Target address (40444)** | `RVA 0xa96b90` (`LoopImpl` entry) | `RVA 0xa99bd2` (`MOV R8D, EDI`, immediately after `MOV R9D, 0x80`) |
| **Context / action** | Sets `ctx.r9 = 0x7fffffff` (forces `numTotal <= blockSize` -> single-threaded path). Does not inspect or depend on stack parameters `[RSP+0x28..0x38]`. | Sets `ctx.r9 = 0x7fffffff` before `CALL 0x140a96b90`. |
| **Overwritten bytes (5 B near JMP)** | **5 B**: `MOV qword ptr [RSP+0x8], RBX` (5 B) | **7 B**: `MOV R8D, EDI` (3 B) + `LEA RDX, [RBP-0x10]` (4 B) |
| **Overwritten bytes (14 B far JMP fallback)** | **17 B**: `MOV [RSP+0x8], RBX` (5 B) + `MOV [RSP+0x10], RSI` (5 B) + 5 `PUSH`es (7 B) | **15 B**: adds `VZEROUPPER` (3 B) + `CALL rel32` (5 B) |
| **RIP-relative relocations** | **0** (both 5 B and 17 B windows contain zero RIP-relative operands and zero branches) | **0** for 5 B near JMP (**1** `CALL rel32` at `RVA 0xa99bdc` if 14 B far JMP) |
| **Invocation frequency** | Once per simulation tick (when `numAnimals > 0`) | Once per simulation tick (when `numAnimals > 0`) |

---

## 8. Undetermined and Open Points

1. **`ecs::LandVehicleMoveSystem::Update2` loop 2 (`RVA 0xac47e0`):** Ghidra's decompiler terminated on this function due to function size. All 52 direct callees were inspected via `get_function_calls` and contain zero RNG calls, zero locks/atomics, and zero `GetWorkerIndex()` calls, but the full inlined loop body remains `undetermined`.
2. **Six unaudited `StreetShapeFactory` / `street_util` loops and two `track_builder::FindSections` loops:** `PrepareTransitions` (`RVA 0x25fccc0`) and `CheckCollision` (`RVA 0x2655000`) were verified deterministic (index-order reduction); the remaining 8 construction-geometry loops were not individually decompiled (`[HYPOTHESIS]` deterministic geometry queries).
3. **Exact thread executing `ecs::GameScriptSystem::EntityAdded` during world load:** Whether `EntityAdded` runs on `Simulation Thread` or a distinct loading thread (`Main Pool` / `Sim Launcher`) was not traced through the full `CMenuUI::LoadGame` call chain. This determines whether total process Lua states drop to ~4 or ~5, without affecting gameplay determinism (`[TO VERIFY]` in-game).
4. **In-game performance impact:** Actual wall-clock delta (ms/tick and % throughput at 4x speed) for serializing `GameScriptSystem::Update` and `AnimalMoveSystem::Update2` on a large late-game save is `[TO VERIFY]` in-game.
5. **`PathFactory::Compute` and `destination_util::GetRandomTargets` chunk-RNG impact in real multiplayer:** Statically proven to use chunk-local `minstd_rand(hash(..., begin))` with `m_maxTasks = 100`. Under build 40444 defaults, two peers both having `hardware_concurrency >= 2` produce identical chunks; divergence only occurs if one peer runs with `Sim Pool == 1` (`[TO VERIFY]` whether hooking these two `LoopImpl`s is needed for single-core / debug parity).
6. **Third-party mods:** Whether arbitrary Lua mods spawn work or mutate shared C++ state outside `GameScriptSystem` is `undetermined` statically.

---

## 9. In-Game Verification and Measurement Plan

*(Descriptive plan for a future in-game test session; do not execute during static analysis. Follow `docs/testing/README.md`: gated behind a disabled-by-default flag in `mf3\config.txt`, run on a copy of a test save, exit without saving.)*

### 9.1 Functional Verification (`GameScriptSystem` 1-Worker Hook)

1. **Resolution & activation log:** Confirm `symbol_resolver` logs `count == 1` for every step of Target 1 and Target 2, and that hooks activate cleanly before the first world load (fail-closed test: verify intentional mismatch aborts activation cleanly).
2. **Thread inventory & names:** Enumerate process threads (`CreateToolhelp32Snapshot` + `GetThreadDescription`) before and after loading a save:
   - Baseline (flag `0`, 16-thread CPU): `"Sim Pool 1"`–`"Sim Pool 10"` present; `"GameScriptSystem Pool 1"` absent.
   - Patched (flag `1`): `"Sim Pool 1"`–`"Sim Pool 10"` **still present** with unchanged names; `"GameScriptSystem Pool 1"` created **once** on first world load (never `"GameScriptSystem Pool 2"`).
3. **Lua state & script execution thread count:** Using existing `log_scripts` / `makeseed` diagnostics, record `(thread_id, thread_name)` on every `lua_newstate` and every `script_update` (`RVA 0xf52370`) invocation:
   - Baseline (flag `0`): `script_update` executes across all 10 `"Sim Pool 1"`–`"Sim Pool 10"` threads; ~14 Lua states total.
   - Patched (flag `1`): **100% of `script_update` calls execute on 1 single thread ID (`Simulation Thread`)**; 0 `script_update` calls on `"Sim Pool 1"`–`"Sim Pool 10"` or `"GameScriptSystem Pool 1"`; total Lua state count drops by ~10 (from ~14 to ~4–5).
4. **Second world load persistence:** Without restarting the process, return to main menu and load a second save (or reload the same save). Verify:
   - `GetGameScriptSystemPool` initialization path does **not** run a second time (no new `"GameScriptSystem Pool"` thread spawned).
   - `script_update` still runs 100% on `Simulation Thread` in the second world.

### 9.2 Functional Verification (`AnimalMoveSystem` Single-Threaded Hook)

1. **Path verification:** In a diagnostic counter inside the `RVA 0xa96b90` MidHook (when `numAnimals > 128`), verify `R8D` (`numAnimals`) > `128`, `R9D` enters as `128` (`0x80`) and is rewritten to `0x7fffffff`, and zero `"Sim Pool"` workers execute `<lambda_2>` (`RVA 0xa97d40` thread ID equals `Simulation Thread` for all invocations).
2. **Determinism check:** Compare animal entity IDs, positions, and subsequent newly created entity / Octree IDs after `N` ticks (e.g., 500–2000 ticks at 4x) between two runs/machines with different core counts (or comparing default `Sim Pool` vs `SetNumSimPoolThreads(1)`).

### 9.3 Performance Measurement

On a medium-to-large savegame (many towns, industries, vehicles, and wildlife):
1. Record high-resolution (`QueryPerformanceCounter`) per-tick duration of:
   - `ecs::GameScriptSystem::Update` (`RVA 0xab93a0`)
   - `ecs::AnimalMoveSystem::Update2` (`RVA 0xa99ad0`)
   - Overall simulation tick interval (`GameTime.updateCount` delta per wall-clock second at 1x and 4x speed).
2. Compare three configurations over the same 2–3 minute save replay window (baseline `0`, scripts-only `1`, scripts + animals `1`):
   - Report median / p95 / p99 ms per tick for both systems and % simulation speed change at 4x.
