# Free Entity ID Queue (`m_freeIds`) Analysis — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 (no game execution, no binary modification, no hook code)
- **Scope:** `ecs::Engine` free entity ID queue (`m_freeIds`), entity ID and revision layout, `AddEntity` / `RemoveEntity` / `EndModification` mechanics, exhaustive writer and caller audits, save-load determinism, double-buffered replication invariants, and runtime target resolution. Builds on `docs/re_notes/thread_pools_40444.md` (PR 60) and `docs/re_notes/loop_state_ptr_40444.md` (PR 61) without repeating their findings.
- **Note on RVAs:** All RVAs and field offsets in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; every hook target must be resolved at runtime with exact uniqueness (`count == 1`, fail-closed otherwise).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation), `[GAME]` (prior in-game observation cited from repo docs), `[HYPOTHESIS]`, `[TO VERIFY]`, `undetermined`.

---

## Summary Table

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | `ecs::Engine` free-ID queue type, layout, allocation, queues per engine; entity ID & revision format | `m_freeIds` at `ecs::Engine+0xd8..+0xff` is MSVC x64 `std::deque<int32_t>` (`0x28` B, 4 B elements, block size `4` ints = `0x10` B). `ecs::Engine` (`0x200` B) is constructed only in `GameState::GameState` (`RVA 0x1ef880`); per PR 61, each `CGame` owns **two** double-buffered `GameState`s, so there is **1 queue per `ecs::Engine`** (2 per world). `ecs::Entity` is a plain signed `int32_t` index (`-1` = invalid); revision is **not** bit-packed into the ID, but stored separately in `m_entityRevisions` (`int32_t num[3]`, 12 B). | `[STAT]` |
| 2 | `AddEntity` allocation, locking, calling threads; `RemoveEntity` buffering | `AddEntity` (`RVA 0x2be15a0`) pops front of `m_freeIds` when non-empty or appends a new slot (`m_entityComponents.size()`) when empty; **no mutex/lock**. Live calls run sequentially on `"Simulation Thread"` (never UI/Main Thread); during load, `InitAllEntities` runs on two separate engines on `"Game Init Thread"` and `"Sim Pool"`. `RemoveEntity` (`RVA 0x2be5360`) does **not** push directly to `m_freeIds`; it appends the freed ID to `m_betweenChanges->removedEntities` (`std::vector<int32_t>`). | `[STAT]` |
| 3 | All `m_freeIds` writers; single bulk-insert site; buffer order and writer threads | Exhaustive audit of `ecs::Engine` finds **7** functions referencing `m_freeIds`, with **exactly one** runtime insertion site: `ecs::Engine::EndModification` (`RVA 0x2be2b00`) calling `FUN_142bdef00` (`std::deque<int32_t>::insert`, `RVA 0x2bdef00`, **binary-wide caller count = 1**) at `RVA 0x2be2d63`. It appends `m_betweenChanges->removedEntities` (in `RemoveEntity` call order) to the back of `m_freeIds`. Single writer thread per engine instance. | `[STAT]` |
| 4 | Sorting hook site, contract, bytes/relocations, MidHook feasibility, range vs full-deque sort | Primary site: `FUN_142bdef00` entry (`RVA 0x2bdef00`) via SafetyHook `InlineHook` or `MidHook` (5 B near JMP -> 5 B overwritten, 0 RIP-rel; 14 B far JMP -> 15 B overwritten, 0 RIP-rel). Alternative: `MidHook` at `CALL` `RVA 0x2be2d63` inside `EndModification` (5 B -> 5 B, 1 RIP-rel; 14 B -> 16 B, 1 RIP-rel). Sorts `[first, last)` ascending (`int32_t`) in place with **zero `std::deque` layout dependency**. Range-only sort (`O(k log k)`) is recommended over full-deque sort (which couples to STL internals and incurs `O(N log N)`/`O(N)` per `EndModification`). | `[STAT]` |
| 5 | Save-load rebuild / renumbering, determinism across peers, second world in same process | **No renumbering on save or load** in build 40444: `Save` (`RVA 0x2be59e0`) writes a copy of `m_freeIds` plus stripped transient-only IDs (e.g., `EcsOctreeNode`) in ascending ID order; `Load` (`RVA 0x2be41a0`) deserializes `m_freeIds` verbatim into an asserted-empty deque. Post-load `GameStateLegacyHandler` (`RVA 0x2972d0`) and `InitAllEntities` (`RVA 0x2be3f30`/`0x2be0eb0`) execute deterministically for identical save + mod list. Per PR 61 §4.1, a second load allocates brand-new `CGame`/`GameState[2]`/`ecs::Engine[2]` instances, so **zero** queue state carries over across worlds in the same process. | `[STAT]` |
| 6 | Entities unsafe for "fresh ID" override; `AddEntity` callers for vehicles, lines, octree, parts | All **32** unique `AddEntity` callers (36 sites) audited. Lines: `LineCreate` (`RVA 0x9e44c0`). Logical vehicles: `vehicle_util_engine::BuyVehicle` (`RVA 0x26c13b0`) -> helper `FUN_1426c0f30` (`RVA 0x26c0f30`). Physical vehicle carriages/parts: `vehicle_util::AddPhysicalVehicles` (`RVA 0x26b6c40`). Octree nodes: `ecs::OctreeSystem::Get` (`RVA 0x0aec8d0`) / `EcsOctree` (`RVA 0x0aed150`) -> `AddEntityNoReplicate` (`RVA 0x2be1550`, `ScopedDisableReplicas`). Naive caller-only fresh-ID bypasses crash immediately in `ecs::Replicator::Apply` (`RVA 0x2be2220`) `case 2` on fatal `assert(entity == c.entity)`. | `[STAT]` / `[HYPOTHESIS]` |
| 7 | Runtime target resolution (`count == 1`), risks, and open points | `AddEntity`, `RemoveEntity`, `EndModification`, `FUN_142bdef00` (and its `CALL` site), `Replicator::Apply`, `LineCreate`, `BuyVehicle`/helper, `OctreeSystem::Get`/`AddEntityNoReplicate`, and `AddPhysicalVehicles` all resolve with exact `count == 1` via string/call-graph anchors (zero hardcoded RVAs/offsets/AOBs). Hook must be thread-safe across two `ecs::Engine` instances during load (`InitAllEntities`). In-game validation remains open. | `[STAT]` / `[TO VERIFY]` |

---

## 1. `ecs::Engine` Layout, `m_freeIds`, Entity IDs, and Revisions

### 1.1 Ownership and Allocation (`[STAT]`)

`ecs::Engine` has size `0x200` bytes and is constructed exclusively by `ecs::Engine::Engine` (`RVA 0x2be0260`, 1 direct caller in the binary: `GameState::GameState`, `RVA 0x1ef880`) and destroyed by `ecs::Engine::~Engine` (`RVA 0x2be0990`). `GameState::GameState` itself has exactly 2 call sites, both inside `CGame::CGame` (`RVA 0x118720`), allocating the two double-buffered `GameState` instances (`gameStates[0]`, `gameStates[1]`; see `docs/re_notes/loop_state_ptr_40444.md` §4.1).

Consequently:
- Each `ecs::Engine` owns **exactly one** free-ID queue (`m_freeIds`).
- Each loaded world (`CGame`) owns **two** `ecs::Engine` instances (simulation buffer and render/UI buffer), hence **two** `m_freeIds` deques that are kept in lockstep by `Clone` at load time and `GameState::Replicate` -> `ecs::Replicator::Apply` after every simulation step.
- UI preview wrappers (`ProposalEngine.cpp`, `CachedProposalEngine.cpp`, `WrappedEngine.cpp`) do not instantiate separate `ecs::Engine` objects.

### 1.2 Relevant `ecs::Engine` Fields (Build-40444 Documentation Only, `[STAT]`)

| Offset | Size | Field / Type | Notes |
| :--- | :--- | :--- | :--- |
| `+0x90..+0xa7` | `0x18` | `m_entityComponents` (`std::vector<std::vector<std::pair<int32_t, int32_t>>>`) | Stride `0x18` per entity ID. A removed slot holds a 1-element sentinel `{-1, -1}` (`detail::IsEntityRemoved`: `(end - begin) >> 3 == 1 && *begin < 0`). |
| `+0xa8..+0xbf` | `0x18` | `m_entityRevisions` (`std::vector<ecs::Revision>`) | Stride `0x0c` (12 B = `int32_t num[3]`) per entity ID. |
| `+0xc0..+0xd7` | `0x18` | `m_entityBitsets` (`std::vector<std::bitset<128>>`) | Stride `0x10` (16 B) per entity ID. |
| **`+0xd8..+0xff`** | **`0x28`** | **`m_freeIds` (`std::deque<int32_t>`)** | MSVC x64 `std::deque<int32_t>`, element size **4 B**, block size **`4` ints (`0x10` B)**. |
| `+0x100..+0x117` | `0x18` | `m_replicas` (`std::vector<Replica>`) | Stride `0x28`; `+0x18` = `ecs::Replicator*`, `+0x20` = `bool enabled`. |
| `+0x1f0` | `0x08` | `m_betweenChanges` (`std::unique_ptr<BetweenChanges>`) | Non-null only inside `BeginModification`..`EndModification`. Struct size `0x58` B. |
| `+0x1f8` | `0x01` | `m_allowPostAndNestedChangesHack` (`bool`) | Controls whether `Post()` and nested mutations during notifications are allowed. |
| `+0x1f9` | `0x01` | `m_disableVersionChanges` (`bool`) | Suppresses `IncRev1` / `IncRev2` when set (`DisableVersionChanges` / `EnableVersionChanges`). |

**MSVC x64 `std::deque<int32_t>` internal layout at `ecs::Engine+0xd8` (`0x28` B) `[STAT]`:**
- `+0x00` (`engine+0xd8`): `_Myproxy` (`_Container_proxy*`, `0x10` B heap-allocated in ctor, freed in dtor)
- `+0x08` (`engine+0xe0`): `_Map` (`int32_t**`, circular array of block pointers)
- `+0x10` (`engine+0xe8`): `_Mapsize` (`size_t`, power of 2)
- `+0x18` (`engine+0xf0`): `_Myoff` (`size_t`, logical offset of front element; block index = `(_Myoff >> 2) & (_Mapsize - 1)`, in-block slot = `(_Myoff & 3) * 4`)
- `+0x20` (`engine+0xf8`): `_Mysize` (`size_t`, current number of queued free IDs)

**`BetweenChanges` struct (`0x58` B, allocated in `BeginModification` `RVA 0x2be2430`, deleted in `EndModification` `RVA 0x2be2b00` via `FUN_142be1340`) `[STAT]`:**
- `+0x00..+0x17`: `std::vector<int32_t> removedEntities` (`_Myfirst`, `_Mylast`, `_Myend`)
- `+0x18..+0x37`: dirty-system bitset (`std::vector<uint32_t>` + `size_t count`)
- `+0x38..+0x4f`: `std::vector<std::function<void(ecs::Engine&)>> postedFunctions` (`0x40` B per element)
- `+0x50`: `bool notificationInProcessDEBUG`

### 1.3 Entity ID Representation and Revision Lifecycle (`[STAT]`)

- **`ecs::Entity`** is a plain signed 32-bit integer (`int32_t`), where `-1` denotes an invalid/null entity. **Revision is NOT bit-packed into the entity ID** (refuting the prompt's `[HYPOTHESIS]`).
- **`ecs::Revision`** lives in the parallel vector `m_entityRevisions[id]` (`12` B = `int32_t num[3]`, read via `ecs::Engine::GetEntityRevision`, `RVA 0x0a5520`). Its three counters advance as follows:

| Event | Function | Effect on `m_entityRevisions[id]` | Guard |
| :--- | :--- | :--- | :--- |
| Fresh entity creation (`m_freeIds` empty) | `ecs::Engine::AddEntity` (`RVA 0x2be15a0`) | Pushes `{0, 0, 0}`, then sets `num[0] = 1, num[1] = 0, num[2] = 0` | Always |
| Reused entity creation (`m_freeIds` non-empty) | `ecs::Engine::AddEntity` (`RVA 0x2be15a0`) | Asserts `num[0] > 0`; `num[0]++`, `num[1] = 0, num[2] = 0` | Always |
| Entity removal | `ecs::Engine::RemoveEntity` (`RVA 0x2be5360`) | `num[0]++`, `num[1] = 0, num[2] = 0` | Always |
| Component added | `ecs::Engine::AddComponent<T>` (instantiations e.g. `RVA 0x17b930`, `0x174d70`) | `ecs::IncRev1` (`Revision.h:0x2a`): asserts `num[0] > 0`; `num[1]++`, `num[2] = 0` | `!m_disableVersionChanges` |
| Component removed | `ecs::Engine::PostRemoveComponent` (`RVA 0x2be4ca0`) | `ecs::IncRev1`: asserts `num[0] > 0`; `num[1]++`, `num[2] = 0` | `!m_disableVersionChanges` |
| Component modified | `ecs::Engine::NoteComponentChanged` (`RVA 0x2be48c0`) | `ecs::IncRev2`: asserts `num[0] > 0 && num[1] > 0`; `num[2]++` | `!m_disableVersionChanges` |

- **Command revision validation (`EntityRev.cpp`):** Commands carry an array of 16-byte `ecs::EntityRev` records (`{ int32_t entity; ecs::Revision rev; }`, constructed by `ecs::MakeEntityRev`, `RVA 0x2be7540`). Before dispatching a command in `"Simulation Thread: Apply Command"` (`FUN_1409ea530`), `ecs::Validate` (`RVA 0x2be79a0`, `EntityRev.cpp:0x18`) queries `FUN_142be3af0` -> `GetEntityRevision` and compares the first **8 bytes** (`num[0]` and `num[1]`, ignoring `num[2]`). Any mismatch returns `-1`, logs `"Apply: invalid entity: {}"`, and rejects the command.

---

## 2. `AddEntity`, `RemoveEntity`, Locking, and Threading

### 2.1 `ecs::Engine::AddEntity` (`RVA 0x2be15a0`, `[STAT]`)

- **Signature (Windows x64):** `ecs::Entity* AddEntity(ecs::Engine* this [RCX], ecs::Entity* out [RDX])`.
- **Preconditions:** Asserts `m_betweenChanges != nullptr` and `!m_betweenChanges->notificationInProcessDEBUG || m_allowPostAndNestedChangesHack`.
- **Locking:** **None.** No mutex, SRW lock, or atomic operation protects `m_freeIds`, `m_entityComponents`, `m_entityRevisions`, or `m_entityBitsets`.
- **Allocation logic:** Checks `m_freeIds._Mysize` (`[RDI+0xf8]`):
  - **Empty (`_Mysize == 0`):** Computes `id = (int32_t)m_entityComponents.size()`, appends an empty component vector to `m_entityComponents`, `{1, 0, 0}` to `m_entityRevisions`, and zeroed `bitset<128>` to `m_entityBitsets`.
  - **Non-empty (`_Mysize != 0`):** Reads front element `id = _Map[(_Myoff >> 2) & (_Mapsize - 1)][_Myoff & 3]`, decrements `_Mysize`, resets `_Myoff = 0` if `_Mysize == 0` else `_Myoff++` (standard MSVC `std::deque::pop_front`). Asserts `detail::IsEntityRemoved(m_entityComponents[id])`, `m_entityRevisions[id].num[0] > 0`, and `m_entityBitsets[id].none()`. Clears the `{-1, -1}` sentinel, increments `num[0]`, and zeroes `num[1]`/`num[2]`.
- **Replication:** For each entry in `m_replicas` with `enabled != 0`, appends a 20-byte `Replicator` record `{ op = 2 (AddEntity), entity = id, -1, -1, -1 }`.

### 2.2 `ecs::Engine::RemoveEntity` (`RVA 0x2be5360`, `[STAT]`)

- **Signature (Windows x64):** `void RemoveEntity(ecs::Engine* this [RCX], ecs::Entity id [EDX], bool notify [R8B])`.
- **Preconditions:** Same `m_betweenChanges` / notification checks as `AddEntity`.
- **Locking:** **None.**
- **Immediate behavior:** Does **NOT** push `id` into `m_freeIds`. Instead:
  1. If `notify != 0`, notifies systems/families (`EntityRemoved`).
  2. Destroys/frees all component slots for `id` into each `ComponentData`'s per-component free deque (`FUN_140097ce0`).
  3. Writes the 1-element `{-1, -1}` sentinel into `m_entityComponents[id]`.
  4. Increments `m_entityRevisions[id].num[0]` and zeroes `num[1]`/`num[2]`.
  5. Clears `m_entityBitsets[id]` to zero.
  6. **Buffers the freed ID:** Appends `id` via `std::vector<int32_t>::push_back` to **`m_betweenChanges->removedEntities`** (`[RBX+0x1f0] + 0x00`).
  7. Logs `{ op = (notify ? 3 : 4), entity = id, -1, -1, -1 }` to every enabled entry in `m_replicas`.

Because `RemoveEntity` defers free-list insertion until `EndModification`, an entity ID freed inside a `ScopedModification` block **cannot be reused by `AddEntity` within that same modification block**.

### 2.3 Calling Threads (`[STAT]`)

Connecting directly to `docs/re_notes/loop_state_ptr_40444.md` (§1–2) and `docs/re_notes/thread_pools_40444.md` (§1–4):

- **Live simulation:** `CGame::RunGameSimLoop` (`RVA 0x11e9a0`) executes sequentially on **`"Simulation Thread"`**:
  1. Steps `gameSims[simIdx]` on `gameStates[simIdx]`.
  2. Synchronizes with the Main Thread, which flips `simIdx = 1 - oldSimIdx`.
  3. Calls `GameState::Replicate` (`RVA 0x256550`) -> `ecs::Engine::Replicate` (`RVA 0x2be5660`) -> `ecs::Replicator::Apply` (`RVA 0x2be2220`) to replay the previous tick's mutations onto the newly active `gameStates[simIdx]`.
  4. Applies queued player/script commands (`FUN_1409ea530`) to `gameStates[simIdx]`.
  - Under PR 60's 1-worker `GameScriptSystem` pool and single-threaded `AnimalMoveSystem::Update2`, simulation mutations (`AddEntity`, `RemoveEntity`, `EndModification`) execute **strictly sequentially on `"Simulation Thread"`** with zero concurrent writers to a given `ecs::Engine`.
- **UI / Main Thread:** Never mutates `ecs::Engine` directly; reads the opposite render buffer `gameStates[1 - simIdx]` while `"Simulation Thread"` writes to `gameStates[simIdx]`, and submits commands via the command queue.
- **World load (`CGame::Load::<lambda_1>`, `RVA 0x11c800`):** After `GameState::Load` and `Clone` run on `"Game Init Thread"`, `InitAllEntities` runs concurrently on **two separate `ecs::Engine` instances**: `FUN_142be3f30` on `gameStates[0]` (`"Game Init Thread"`) and `FUN_142be0eb0` on `gameStates[1]` (1 async task on `"Sim Pool"`). Neither thread touches the other's `ecs::Engine`, but any hook on `AddEntity`/`EndModification`/`FUN_142bdef00` **can be invoked concurrently on two threads for different `ecs::Engine*` instances during load** and must therefore avoid unsynchronized global mutable state.

---

## 3. Exhaustive Audit of All `m_freeIds` Writers and `EndModification`

An exhaustive audit of all 47 `Engine.cpp` cross-references and all `ecs::Engine` member functions shows **exactly 7 functions** referencing `ecs::Engine::m_freeIds` (`+0xd8..+0xff`) `[STAT]`:

| # | Function | RVA | Operation on `m_freeIds` | Callers / Context |
| :--- | :--- | :--- | :--- | :--- |
| 1 | `ecs::Engine::Engine` | `0x2be0260` | Default-construct empty deque | `GameState::GameState` (1 caller) |
| 2 | `ecs::Engine::~Engine` | `0x2be0990` | Destroy deque | `GameState::~GameState` |
| 3 | `ecs::Engine::AddEntity` | `0x2be15a0` | `pop_front` (consumer only) | 32 unique callers (36 sites; see §6) |
| 4 | **`ecs::Engine::EndModification`** | **`0x2be2b00`** | **ONLY runtime push/insert:** calls `FUN_142bdef00` (`std::deque<int32_t>::insert`) at `RVA 0x2be2d63` to append `m_betweenChanges->removedEntities` to back | Exactly 2 callers: `ScopedModification::~ScopedModification` (`RVA 0x2be9e80`) and `ecs::Replicator::Apply` (`RVA 0x2be2220`, `case 1`) |
| 5 | `ecs::Engine::Load` | `0x2be41a0` | Asserts `m_freeIds.empty()`, then deserializes stream directly into `m_freeIds` (`FUN_1401a3140`) | `GameState::Load` (`RVA 0x2453a0`) |
| 6 | `ecs::Engine::Clone` | `0x2be2720` | Verbatim `std::deque<int32_t>::assign` (`FUN_140097910`) from `src` to `dst` | `CGame::Load::<lambda_1>` (`RVA 0x11c800`) |
| 7 | `ecs::Engine::Save` | `0x2be59e0` | Copies `m_freeIds` to a **local** deque (`FUN_1401182e0`), appends transient-only entity IDs in ascending order `0..N-1` to the local copy, serializes it; **does not mutate live `m_freeIds`** | Savegame serialization |

### Bulk-Insert Site in `ecs::Engine::EndModification` (`RVA 0x2be2b00`, `[STAT]`)

After draining `m_betweenChanges->postedFunctions` and notifying dirty systems, `EndModification` executes the following sequence at `RVA 0x2be2d41..0x2be2d7c`:

```text
LEA  RCX, [R13 + 0xd8]      ; arg1 = &engine->m_freeIds
MOV  R9,  [R12]             ; m_betweenChanges
MOV  RAX, [R9 + 0x08]       ; removedEntities._Mylast (end)
MOV  [RSP + 0x20], RAX      ; arg5 = last
MOV  R9,  [R9]              ; arg4 = removedEntities._Myfirst (first)
MOV  R8,  [R13 + 0xf8]      ; arg3 = m_freeIds._Mysize (append offset)
LEA  RDX, [RBP - 0x79]      ; arg2 = hidden sret iterator buffer
CALL 0x142bdef00            ; std::deque<int32_t>::insert(end, first, last)  [RVA 0x2be2d63]
MOV  RDX, [R12]             ; old m_betweenChanges
MOV  [R12], R15             ; m_betweenChanges = nullptr (R15 == 0)
TEST RDX, RDX
JZ   skip_delete
MOV  RCX, R12
CALL 0x142be1340            ; delete BetweenChanges (frees removedEntities buffer)
```

Key properties verified statically `[STAT]`:
1. **Unique caller:** `FUN_142bdef00` (`RVA 0x2bdef00`) has **caller count = 1** across the entire binary (`RVA 0x2be2d63` inside `EndModification`).
2. **Unconditional call:** `EndModification` calls `FUN_142bdef00` even when `removedEntities` is empty (`first == last`). `FUN_142bdef00` checks `CMP R9, RSI` (`first == last`) internally at `RVA 0x2bdef30`.
3. **Buffer ownership and order:** `[first, last)` points to the contiguous mutable `int32_t` array of `m_betweenChanges->removedEntities`, populated strictly in `RemoveEntity` call order. Immediately after `FUN_142bdef00` returns, `m_betweenChanges` is nulled and deleted via `FUN_142be1340` — no code reads `removedEntities` again.
4. **Automatic double-buffer parity:** Because `ecs::Replicator::Apply` (`RVA 0x2be2220`) calls `EndModification` on `case 1` (`RVA 0x2be2279`), any deterministic transformation applied at `FUN_142bdef00` / `RVA 0x2be2d63` runs identically on **both** `gameStates[0]` and `gameStates[1]`, preserving exact `m_freeIds` equality between buffers.

---

## 4. Sorting Placement, Range vs. Full-Deque Sort, and Hook Contracts

### 4.1 Range-Only Sort vs. Full-Deque Sort

| Criterion | Range-Only Sort (`std::sort(first, last)`) | Full-Deque Sort (sort entire `m_freeIds` after insert) |
| :--- | :--- | :--- |
| **Algorithmic cost per `EndModification`** | `O(k log k)` where `k = last - first`; `O(1)` no-op when `k <= 1` (covers empty batches and single-entity removals). `[STAT]` | `O(N log N)` (or `O(N)` merge) over total free-list size `N` whenever `k >= 1`; on large late-game maps (`N` in the tens/hundreds of thousands), single cargo/person removals occur every tick and would cause severe frame-time overhead. `[HYPOTHESIS]` |
| **STL layout coupling** | **Zero.** Operates strictly on raw `int32_t* [first, last)` from register/stack ABI arguments; independent of `std::deque` internals. `[STAT]` | **High.** Must read/write MSVC `std::deque` private fields (`_Map`, `_Mapsize`, `_Myoff`, `_Mysize`, block size `4`), which violates layout-independence if MSVC STL changes. `[STAT]` |
| **FIFO aging vs. min-ID reuse** | Preserves FIFO ordering across batches (newly freed IDs append to back). `[STAT]` | Turns `m_freeIds` into a min-ID priority queue (immediately reuses lowest freed ID). `[STAT]` |
| **Determinism guarantees** | Canonicalizes removal order within every `ScopedModification` batch (eliminates unordered-container / iteration-order divergence when the same batch removes the same entity set). Matches MPFever (`docs/re_notes/prior_art_mpfever_feverlink.md` §2.5). `[STAT]` | Additionally tolerates removals split across *different* batches before the next `AddEntity`, and normalizes any pre-existing permutation difference in `m_freeIds`. `[HYPOTHESIS]` |
| **Save-load consistency** | Since `Load` reads `m_freeIds` verbatim from the same save file on both peers (§5), both games already start with identical `m_freeIds` order without needing a full-deque sort. `[STAT]` | Only adds value if two peers somehow loaded different permutations of the same free-ID set (not the case when loading the same save). `[STAT]` |
| **Double-buffer `Replicator::Apply` safety** | Safe: runs identically in live `EndModification` and `Replicator::Apply` `case 1`. `[STAT]` | Safe in principle (also runs in both), provided it is deterministic and does not corrupt deque invariants. `[HYPOTHESIS]` |

**Recommendation:** Use **range-only ascending `int32_t` sort** (`std::sort(first, last)` when `first != nullptr && last != nullptr && last - first > 1`). It requires zero `std::deque` layout assumptions, adds negligible overhead, works cleanly via either `SafetyHookInline` or `SafetyHookMid`, and preserves `Replicator::Apply` parity.

### 4.2 Hook Contracts (`[STAT]`)

SafetyHook-only (no raw byte patches; see `AGENTS.md` §2.3). "5 B near JMP" applies when SafetyHook allocates a trampoline within ±2 GiB; "14 B far JMP" is the worst-case fallback.

#### Primary Target — Option A: `FUN_142bdef00` Entry (`RVA 0x2bdef00`, `std::deque<int32_t>::insert`)

- **Hook type:** `SafetyHookInline` (preferred — typed C++ arguments) or `SafetyHookMid`.
- **ABI arguments at entry:**
  - `RCX` (arg 1): `void* deque_this` (`&engine->m_freeIds`)
  - `RDX` (arg 2): `void* sret_iter`
  - `R8` (arg 3): `size_t where_off` (`m_freeIds._Mysize`)
  - `R9` (arg 4): `int32_t* first` (`removedEntities.data()`)
  - `[RSP + 0x28]` (arg 5): `int32_t* last` (`removedEntities.data() + removedEntities.size()`)
- **Return value:** `RDX` (`sret_iter`, unmodified).
- **Hook action (pre-call):** If `first != nullptr && last != nullptr && first < last && (last - first) > 1`, sort `[first, last)` ascending (`std::sort(first, last)`), then invoke the original function unchanged. Must be `noexcept` and use no unsynchronized shared global state (callable from 2 threads during load `InitAllEntities`).
- **Overwritten bytes at `RVA 0x2bdef00`:**
  - `0x2bdef00`: `MOV [RSP+0x08], RBX` (5 B)
  - `0x2bdef05`: `MOV [RSP+0x10], RBP` (5 B)
  - `0x2bdef0a`: `MOV [RSP+0x18], RSI` (5 B)
  - **5 B near JMP:** overwrites **5 B** (1 instruction), **0 RIP-relative relocations**.
  - **14 B far JMP:** overwrites **15 B** (3 instructions), **0 RIP-relative relocations**.
- **Precondition:** Runtime resolver verifies binary-wide caller count of `FUN_142bdef00` is `== 1` (fail-closed otherwise, or select Option B).

#### Alternative Target — Option B: MidHook at `CALL` Site inside `ecs::Engine::EndModification` (`RVA 0x2be2d63`)

- **Hook type:** `SafetyHookMid` at `RVA 0x2be2d63` (`CALL 0x142bdef00`).
- **Registers / stack at hook point (pre-`CALL`):**
  - `R9` = `int32_t* first`
  - `*(int32_t**)(ctx.rsp + 0x20)` = `int32_t* last` *(note `+0x20` before `CALL`, vs `+0x28` at callee entry)*
  - `RCX` = `&engine->m_freeIds`, `R8` = `m_freeIds._Mysize`
- **Hook action:** Same in-place ascending sort of `[first, last)` when `last - first > 1`. Does not depend on `FUN_142bdef00` remaining single-caller in future builds.
- **Overwritten bytes at `RVA 0x2be2d63`:**
  - `0x2be2d63`: `CALL 0x142bdef00` (5 B, **1 RIP-relative relocation**)
  - `0x2be2d68`: `MOV RDX, [R12]` (4 B)
  - `0x2be2d6c`: `MOV [R12], R15` (4 B)
  - `0x2be2d70`: `TEST RDX, RDX` (3 B) — stops cleanly before `JZ 0x142be2d7d` at `0x2be2d73`.
  - **5 B near JMP:** overwrites **5 B** (1 instruction), **1 RIP-relative relocation** (`CALL rel32`).
  - **14 B far JMP:** overwrites **16 B** (4 instructions), **1 RIP-relative relocation**.

#### Reference Hook Contracts for Diagnostic / Auxiliary Targets (Build 40444, `[STAT]`)

| Target | RVA | 5 B Near JMP | 14 B Far JMP | Notes |
| :--- | :--- | :--- | :--- | :--- |
| `ecs::Engine::AddEntity` entry | `0x2be15a0` | 5 B (1 instr, 0 RIP-rel) | 15 B (3 instrs, 0 RIP-rel) | `RCX = engine`, `RDX = out_entity*`; returns `RDX`. |
| `ecs::Engine::AddEntity` empty check | `0x2be15ee` | 7 B (1 instr `MOV R8,[RDI+0xf8]`, 0 RIP-rel) | 18 B (4 instrs through `JNZ`, 1 RIP-rel) | `RDI = engine`; forcing `R8 = 0` after `MOV` (at `0x2be15f5`: 5 B -> 5 B `XOR; TEST`, 0 RIP-rel; 14 B -> 18 B, 1 RIP-rel) takes fresh-ID branch. |
| `ecs::Engine::RemoveEntity` entry | `0x2be5360` | 5 B (1 instr, 0 RIP-rel) | 15 B (6 instrs, 0 RIP-rel) | `RCX = engine`, `EDX = id`, `R8B = notify`. |
| `ecs::Engine::EndModification` entry | `0x2be2b00` | 5 B (1 instr, 0 RIP-rel) | 15 B (3 instrs, 0 RIP-rel) | `RCX = engine`. |
| `ecs::Replicator::Apply` `case 2` `CALL AddEntity` | `0x2be228b` | 5 B (1 instr, 1 RIP-rel) | 18 B (4 instrs through `JNZ`, 2 RIP-rel) | `RCX/RDI = dst_engine`, `RBX = Change*` (`[RBX+4] = c.entity`). |
| `LineCreate` handler entry | `0x09e44c0` | 5 B (1 instr, 0 RIP-rel) | 14 B (5 instrs, 0 RIP-rel) | `apply_command.cpp` visitor method. |
| `vehicle_util_engine::BuyVehicle` entry | `0x26c13b0` | 5 B (4 instrs, 0 RIP-rel) | 21 B (9 instrs, 0 RIP-rel) | Calls unique helper `FUN_1426c0f30`. |
| `BuyVehicle` entity helper (`FUN_1426c0f30`) entry | `0x26c0f30` | 5 B (1 instr, 0 RIP-rel) | 14 B (7 instrs, 0 RIP-rel) | Direct caller of `AddEntity` for logical `TransportVehicle`. |

---

## 5. Save-Load Determinism and Second World in the Same Process

### 5.1 No Renumbering on Save or Load (`[STAT]`)

Contrary to the prior-art note (`MPFever`, `RESEARCH:443`) suggesting that loading a save renumbers the free-ID queue, build 40444 performs **no entity renumbering** on save or load:

1. **On save (`ecs::Engine::Save`, `RVA 0x2be59e0`):**
   - Copies live `engine->m_freeIds` verbatim into a local `std::deque<int32_t>` (`FUN_1401182e0`).
   - Scans entities `0 .. N-1` in ascending ID order. Any entity whose components are all non-serializable (notably `computed::EcsOctreeNode<OctreeSystemData>`) is excluded from the saved entity table and its ID is appended to the **local** `freeIds` copy in ascending order.
   - Serializes the local `freeIds` deque to the save stream. Live `engine->m_freeIds` is untouched.
2. **On load (`LoadGame` `RVA 0x32c460` -> `CGame::Load` `RVA 0x11e3b0` -> `GameState::Load` `RVA 0x2453a0` -> `ecs::Engine::Load` `RVA 0x2be41a0`):**
   - Asserts `m_freeIds.empty()` (`Engine.cpp`), then deserializes the saved `freeIds` stream verbatim into `gameStates[0]->engine->m_freeIds` via `FUN_1401a3140`.
   - `GameStateLegacyHandler` pre-proc callback (`FUN_1402a1290` -> `FUN_1402972d0`) runs single-threaded on `"Game Init Thread"`:
     - Scans entities `0 .. N-1` in ascending ID order (may call `RemoveEntity` for legacy save cleanup only on older save versions).
     - Scans `GameScript`s `0 .. M-1` in ascending index order; calls `FUN_140298510` (`AddEntity`) only when a mod adds a new `GameScript` absent from the save.
     - If `saveVersion < 0x245`, calls `FUN_140bd7200` -> `AddShuffleComponentsEntities` (`RVA 0xbc5ed0`).
     - Closes its `ScopedModification` (`EndModification`), flushing any legacy removals deterministically.
   - `GameStateLegacyHandler::Part2` (`RVA 0x29dd20`) and `FUN_140bdb860` (duplicate curve-param cleanup, only if duplicates exist) also run single-threaded on `"Game Init Thread"`.
3. **Buffer cloning and system init (`CGame::Load::<lambda_1>`, `RVA 0x11c800`):**
   - Calls `ecs::Engine::Clone` (`RVA 0x2be2720` -> `FUN_140097910`, verbatim `std::deque<int32_t>::assign`) to copy `gameStates[0]->engine->m_freeIds` to `gameStates[1]->engine->m_freeIds`.
   - Runs `InitAllEntities` on both engines: `FUN_142be3f30` on `gameStates[0]` (`"Game Init Thread"`) and `FUN_142be0eb0` on `gameStates[1]` (1 task on `"Sim Pool"`). Both call `FUN_142be62a0`, which sorts component types deterministically (`std::map` + Boost Graph topological sort + `std::stable_sort`), and invoke `FireEntityAdded` in identical order.
   - `OctreeSystem::EntityAdded` rebuilds all `EcsOctreeNode` entities via `AddEntityNoReplicate` (`RVA 0x2be1550`), popping the stripped octree IDs from `m_freeIds` in deterministic order on both engines and on both peers.

**Conclusion `[STAT]`:** Loading the same save file with the same mod list produces an **identical `m_freeIds` deque** in both games (subject to in-game verification `[TO VERIFY]` that no `EntityAdded` listener iterates an unordered container when triggering `OctreeSystem` insertion).

### 5.2 Second World Load in the Same Process (`[STAT]`)

Per `docs/re_notes/loop_state_ptr_40444.md` §4.1, every world load (initial load, reload, or resync reload) destroys the previous `CGame` and allocates fresh `CGame` -> `GameState[2]` -> `ecs::Engine[2]` objects. `ecs::Engine::m_freeIds` is a non-static member with no global/process-lifetime cache, so **a second world load in the same process carries zero `m_freeIds` state from any prior world**.

---

## 6. Entities Unsafe for "Fresh ID" Override and Exhaustive `AddEntity` Caller Audit

### 6.1 Exhaustive `ecs::Engine::AddEntity` Callers (32 Functions, 36 Direct Call Sites, `[STAT]`)

| Category | Caller RVA | Sites | Identified Name / Source Anchor | Entity Kind Created |
| :--- | :--- | :--- | :--- | :--- |
| **Vehicles & Lines** | `0x09e44c0` | 1 | `apply_command.cpp` (`"LineCreate"`) | **Line** (`ecs::component::Line`) |
| | `0x26c0f30` | 1 | Unique callee of `vehicle_util_engine::BuyVehicle` (`RVA 0x26c13b0`, `vehicle_util_engine.cpp:0x5c`) | **Logical vehicle** (`TransportVehicle`) |
| | `0x26b6c40` | 1 | `vehicle_util::AddPhysicalVehicles` (`vehicle_util_2.cpp:0x103`; called by `CustomVehicleCreateOrUpdate`, `ReplaceVehicles` `RVA 0x2681f60`, `SetLine` `RVA 0x26825f0`) | **Physical vehicle carriages/parts** (`CarriageList`) |
| | `0x09e2a30` | 1 | `apply_command.cpp` (`"CustomVehicleCreateOrUpdate"`) | Scripted custom air/water vehicle (also calls `AddPhysicalVehicles`) |
| **Replication & Octree** | `0x2be2220` | 1 | `ecs::Replicator::Apply` (`Engine.cpp:0x8a`, `case 2`) | Mirror of any replicated `AddEntity` onto `gameStates[1]` |
| | `0x2be1550` | 1 | `AddEntityNoReplicate` (uses `ScopedDisableReplicas`; called only by `ecs::OctreeSystem::Get` `RVA 0x0aec8d0` and `EcsOctree` child insert `RVA 0x0aed150`) | **Octree spatial nodes** (`computed::EcsOctreeNode<OctreeSystemData>`) |
| **Construction & Street Network** | `0x0a02000` | 3 | Construction proposal applier (called by `WorldBuildProposal` `RVA 0x09e9a80` + 16 town/street/industry builders) | Constructions, buildings, street/track assets |
| | `0x0a01f60` | 1 | Local reuse-deque helper for `FUN_140a02000` (pops local `std::deque<int>` before calling `AddEntity`) | Reused/new proposal entities |
| | `0x0a0f2d0` | 1 | `construction_builder_util::ApplyTpNetLinkProposalAdd` (`con_builder_util_network.cpp:0x3da`) | Transport network link entities |
| | `0x261b630` | 1 | `street_util::AddEdgeObjectsToEngine` (`construction_util_engine.cpp:0xf3`) | Street/track edge objects (signals, stops, etc.) |
| | `0x261bc70` | 1 | `street_util::AddParallelStripsToEngine` (`construction_util_engine.cpp:0xe2`) | Parallel strip entities |
| | `0x261c050` | 1 | `street_util::AddRailroadCrossings` (`construction_util_engine.cpp:0x186`) | Railroad crossing entities |
| | `0x261c760` | 1 | `street_util::AddToEngine` (`construction_util_engine.cpp:0x49`) | Street/track base nodes |
| | `0x261c980` | 1 | `street_util::AddToEngine` (`construction_util_engine.cpp:0x6c`) | Street/track base edges |
| | `0x25a69a0` | 1 | `TransportNetwork` creator (adds `ecs::component::TransportNetwork`) | Transport network entities |
| | `0x25f4090` | 1 | `StationGroup` creator (adds `ecs::component::StationGroup`) | Station groups |
| **UrbanSim, Cargo & Wildlife** | `0x0913d40` | 1 | Town creator (adds `ecs::component::Town`) | Towns |
| | `0x092f3e0` | 1 | `parcel_util::AddSimPersons` (`parcel_util.cpp:0x4ad`) | Simulated persons (`SimPerson`) |
| | `0x09693a0` | 1 | `stock_list_util::CreateSimCargo` (`stock_list_util.cpp:0x2ee`) | Simulated cargo items (`SimCargo`) |
| | `0x09752e0` | 1 | Town connection builder (adds `ecs::component::TownConnection`) | Town connections |
| | `0x0976c60` | 1 | Town connection builder (adds `ecs::component::TownConnection`) | Town connections |
| | `0x0ba67d0` | 1 | `animal_util::SpawnAnimal` (`animal_util.cpp:0x1ca`) | Animals |
| **Commands & Scripts** | `0x09e22c0` | 1 | `apply_command.cpp` (`"CustomEntityCreate"`) | Mod/script custom entities |
| | `0x09e5ee0` | 1 | `apply_command.cpp` (`CmdData::Debug::StockSetCargoAmount`) | Debug cargo entities |
| | `0x0151260` | 1 | `"Creating entity for GameScript {}"` (called by `InitNewGame`) | `GameScript` entities |
| | `0x0298510` | 1 | `"Creating entity for newly added GameScript {}"` (called by `GameStateLegacyHandler` `RVA 0x02972d0`) | Newly added mod `GameScript` entities on save load |
| **World Gen, Terrain & Legacy** | `0x0155dc0` | 3 | `InitNewGame` (`GameSim.cpp:0x7b`) | Initial terrain/world entities |
| | `0x0bb54c0` | 1 | `ecs::terrain_util::MakeTiles` (`terrain_ecs_util.cpp:0xa2`) | Terrain tiles |
| | `0x04815c0` | 1 | Terrain/collision entity generator (`collision_util::BoundingVolumeVisitor`) | Terrain/collision entities |
| | `0x0481800` | 1 | `terrain_gen_util::ApplyProposalWater` (`terrain_gen_util.cpp:0x46f`) | Water mesh entities |
| | `0x0cd9900` | 1 | Player/company creator (adds `ecs::component::Player`) | Player/company entities |
| | `0x0bc5ed0` | 1 | `game_legacy_util::AddShuffleComponentsEntities` (`game_legacy_util.cpp:0x1161`) | Legacy save migration (`saveVersion < 0x245`) |

*Note on `VehicleBuy` command dispatch:* `vehicle_util_engine::BuyVehicle` (`RVA 0x26c13b0`) is the sole caller of `FUN_1426c0f30` (`RVA 0x26c0f30`). Its `apply_command.cpp` switch case lives inside the `std::variant` jump-table dispatcher `FUN_1409dfb80` (`RVA 0x9dfb80`, where Ghidra hit its jump-table branch recovery limit at `RVA 0x9dfbd2`; see §8).

### 6.2 Why Auxiliary / Octree / Part Entities Fail Under Naive "Fresh ID" Overrides

1. **Fatal double-buffer replication assertion (`ecs::Replicator::Apply`, `RVA 0x2be2220`, `[STAT]`):**
   - `ecs::Replicator::Apply` `case 2` replays `AddEntity` on the second buffer (`gameStates[1]`) and immediately checks `if (entity != c.entity)` -> fatal assertion **`"entity == c.entity"`** (`Engine.cpp:0x8a`).
   - If an `AddEntity` hook bypasses `m_freeIds` only when called from `LineCreate` or `BuyVehicle` (e.g., via a TLS flag), `gameStates[0]` allocates fresh ID `N` and logs `{op=2, entity=N}`. When `Replicator::Apply` replays `case 2` on `gameStates[1]`, the caller is `Replicator::Apply` (not `LineCreate`/`BuyVehicle`), so `gameStates[1]` pops a recycled ID from `m_freeIds` and **crashes immediately on `assert(entity == c.entity)`**.
   - Any fresh-ID override MUST therefore also mirror the bypass inside `Replicator::Apply` `case 2` (forcing fresh allocation on `dst` whenever `c.entity == dst.m_entityComponents.size()`).
2. **Octree nodes are non-replicated (`ScopedDisableReplicas`, `[STAT]`):**
   - All **6** callers of `ScopedDisableReplicas` (`FUN_142be0150` / `FUN_142be08a0`) belong exclusively to `ecs::OctreeSystem` / `EcsOctree`.
   - `OctreeSystem::Get` (`RVA 0x0aec8d0`) and `EcsOctree` child insert (`RVA 0x0aed150`) call `AddEntityNoReplicate` (`RVA 0x2be1550`), and `EcsOctreeIterator::RemoveNodeFromParent` (`RVA 0x0aee3a0`) calls `RemoveEntityNoReplicate` (`RVA 0x2be5320`).
   - Because replicas are disabled, octree allocations are **never** recorded as `case 2` in `Replicator`; instead, `gameStates[1]` allocates its own octree nodes locally when `BoundingVolume` components are replicated. Any fresh-ID policy that treats `gameStates[0]` and `gameStates[1]` differently during octree allocation — or omits octree nodes from `m_freeIds` reuse while `Save` appends all octree IDs back into `m_freeIds` — desynchronizes `m_freeIds` between the two buffers and trips `assert(entity == c.entity)` on the next replicated `AddEntity`.
3. **Physical vehicle carriages (`vehicle_util::AddPhysicalVehicles`, `RVA 0x26b6c40`, `[STAT]` / `[HYPOTHESIS]`):**
   - Logical vehicle purchase (`BuyVehicle` -> `FUN_1426c0f30`) creates only the logical `TransportVehicle` entity in the depot. Physical carriage entities (`CarriageList`) are created later by `AddPhysicalVehicles` (when leaving the depot via `SetLine` `RVA 0x26825f0`, replacing via `ReplaceVehicles` `RVA 0x2681f60`, or `CustomVehicleCreateOrUpdate` `RVA 0x9e2a30`) and destroyed when entering a depot or selling (`FUN_1426b8a00`).
   - Because carriages, octree nodes, cargo (`CreateSimCargo`), and persons (`AddSimPersons`) are high-churn entities, forcing fresh IDs on them causes unbounded growth of the dense entity-indexed vectors (`m_entityComponents`, `m_entityRevisions`, `m_entityBitsets`). Whether build 40444 also hits any additional non-replication assertion on fresh carriage/octree IDs (as reported by MPFever on older builds) is `[HYPOTHESIS]` / `[TO VERIFY]`.
4. **Distinguishing callers cleanly (`[STAT]`):**
   - With `EndModification` range sorting (§4) + PR 60 thread-pool determinism + lockstep command execution, `m_freeIds` remains identical across peers, so **a fresh-ID override for vehicles/lines is not required for determinism** `[HYPOTHESIS]`.
   - If a fresh-ID policy is ever implemented for vehicles/lines specifically, distinguish them strictly by scoping a TLS flag around **`LineCreate`** (`RVA 0x9e44c0`) and **`FUN_1426c0f30`** (unique `AddEntity` callee of `vehicle_util_engine::BuyVehicle`, `RVA 0x26c13b0`) — explicitly excluding `AddPhysicalVehicles` and `AddEntityNoReplicate` — and mirroring fresh allocation in `ecs::Replicator::Apply` `case 2` (`RVA 0x2be2220`).

---

## 7. Runtime Target Resolution (Zero Hardcoded RVAs / Offsets / AOBs)

Every step below yields exact **`count == 1`** in build 40444 (`TransportFever3.exe`). Any count `!= 1` must trigger fail-closed (`AGENTS.md` §2.3). All string lookups match exact null-terminated strings in `.rdata`; all code xrefs are RIP-relative `LEA` instructions in `.text` mapped to their enclosing `.pdata` `RUNTIME_FUNCTION` entry.

### 7.1 Required Targets (Core Free-ID Determinism)

1. **`ecs::Engine::AddEntity`** (`RVA 0x2be15a0`) `[STAT]`:
   - Find exact string `"ecs::Engine::AddEntity"` in `.rdata` -> `count == 1` (`RVA 0x37f6570`).
   - Find all `.text` RIP-relative xrefs (`count == 5`) and take the unique set of enclosing `.pdata` functions -> **`count == 1`** (`RVA 0x2be15a0`).

2. **`ecs::Engine::RemoveEntity`** (`RVA 0x2be5360`) `[STAT]`:
   - Find exact string `"ecs::Engine::RemoveEntity"` in `.rdata` -> `count == 1` (`RVA 0x37f6700`).
   - Find all `.text` RIP-relative xrefs (`count == 2`) and take the unique set of enclosing `.pdata` functions -> **`count == 1`** (`RVA 0x2be5360`).

3. **`ecs::Engine::EndModification`** (`RVA 0x2be2b00`) `[STAT]`:
   - Find exact string `"ecs::Engine::EndModification"` in `.rdata` -> `count == 1` (`RVA 0x37f67d8`).
   - Find all `.text` RIP-relative xrefs (`count == 3`) and take the unique set of enclosing `.pdata` functions -> **`count == 1`** (`RVA 0x2be2b00`).

4. **Bulk-insert callee `FUN_142bdef00` (`std::deque<int32_t>::insert`, `RVA 0x2bdef00`) and its `CALL` site (`RVA 0x2be2d63`)** `[STAT]`:
   - Disassemble `ecs::Engine::EndModification` (`RVA 0x2be2b00`) with Zydis and collect all direct internal `CALL rel32` targets inside `.text` (excluding IAT/CRT stubs). In build 40444 there are 6 distinct internal targets (`0x008be50`, `0x2bdef00`, `0x2be1340`, `0x00981d0`, `0x31d0240`, `0x30885e0`).
   - Count binary-wide direct `CALL rel32` references in `.text` for each of those 6 targets:
     - `0x008be50`: 416 callers
     - **`0x2bdef00`: 1 caller (`RVA 0x2be2d63`)**
     - `0x2be1340` (`BetweenChanges` deleter): 3 callers (`~Engine`, `BeginModification`, `EndModification`)
     - `0x00981d0`, `0x31d0240`, `0x30885e0`: dozens–thousands of callers
   - Filter to targets with `binary_caller_count == 1` (and optionally cross-check that its call site is immediately preceded by `MOV [RSP+0x20], reg` / `LEA RCX, [reg+disp]` and followed by the `caller_count == 3` deleter call `BetweenChanges`) -> **`count == 1`** target (`RVA 0x2bdef00`) and **`count == 1`** call site (`RVA 0x2be2d63`).
   - *Fail-closed check:* Verify prologue at `FUN_142bdef00` has no unsupported/unrelocatable branch before installing Option A (`InlineHook`/`MidHook`), or hook `RVA 0x2be2d63` via Option B (`MidHook`).

### 7.2 Optional Targets (Diagnostics / Replication Guard / Fresh-ID Policy)

5. **`ecs::Replicator::Apply`** (`RVA 0x2be2220`) `[STAT]`:
   - Find exact string `"ecs::Replicator::Apply"` in `.rdata` -> `count == 1` (`RVA 0x37f61c8`).
   - Enclosing `.pdata` function of its `.text` xrefs (`1` xref) -> **`count == 1`** (`RVA 0x2be2220`).
   - Inside `ecs::Replicator::Apply`, find direct `CALL rel32` targeting `ecs::Engine::AddEntity` -> **`count == 1`** (`RVA 0x2be228b`, `case 2`).

6. **`LineCreate` handler** (`RVA 0x09e44c0`) `[STAT]`:
   - Find exact string `"LineCreate"` in `.rdata` -> `count == 1` (`RVA 0x3744540`).
   - Enclosing `.pdata` functions of its `.text` xrefs (`2` functions: `0x09e44c0` and registration `0x1457e80`); filter to those containing a direct `CALL rel32` to `ecs::Engine::AddEntity` -> **`count == 1`** (`RVA 0x09e44c0`).

7. **`vehicle_util_engine::BuyVehicle` (`RVA 0x26c13b0`) and its entity helper (`RVA 0x26c0f30`)** `[STAT]`:
   - Find exact string `"vehicle_util_engine::BuyVehicle"` in `.rdata` -> `count == 1` (`RVA 0x37c5740`).
   - Enclosing `.pdata` function of its `.text` xrefs (`3` xrefs) -> **`count == 1`** (`RVA 0x26c13b0`).
   - Among direct internal `CALL rel32` targets of `BuyVehicle`, filter to those containing a direct `CALL rel32` to `ecs::Engine::AddEntity` -> **`count == 1`** (`RVA 0x26c0f30`).

8. **`AddEntityNoReplicate` (`RVA 0x2be1550`)** `[STAT]`:
   - Find exact string `"ecs::OctreeSystem::Get"` in `.rdata` -> `count == 1` (`RVA 0x3752de8`) -> 1 xref -> 1 enclosing function (`RVA 0x0aec8d0`).
   - Among direct internal callees of `ecs::OctreeSystem::Get`, filter to those calling `ecs::Engine::AddEntity` -> **`count == 1`** (`RVA 0x2be1550`).

9. **`vehicle_util::AddPhysicalVehicles` (`RVA 0x26b6c40`)** `[STAT]`:
   - Find exact string `"vehicle_util::AddPhysicalVehicles"` in `.rdata` -> `count == 1` (`RVA 0x37c4ea0`) -> 2 xrefs -> **`count == 1`** enclosing function (`RVA 0x26b6c40`).

---

## 8. Risks, Undetermined Points, and Verification Plan

### 8.1 Key Risks

1. **Concurrent load-time invocation across two `ecs::Engine` instances `[STAT]`:** During `CGame::Load::<lambda_1>`, `InitAllEntities` executes on `gameStates[0]` (`"Game Init Thread"`) and `gameStates[1]` (`"Sim Pool"`) in parallel. The sorting hook on `FUN_142bdef00` / `RVA 0x2be2d63` operates strictly on the caller's `[first, last)` buffer and **must not use unsynchronized global mutable state** (diagnostic counters must be atomic or thread-local).
2. **Order assertions `[STAT]`:** No assertion in `Engine.cpp` inspects the ordering of `m_freeIds`. The only order-sensitive invariant is **buffer parity** (`assert(entity == c.entity)` in `ecs::Replicator::Apply` `case 2`), which is automatically preserved when sorting runs inside `EndModification` / `FUN_142bdef00` because both buffers execute the identical `EndModification` path.
3. **Unordered removal sources in simulation systems `[HYPOTHESIS]`:** Several callers of `RemoveEntity` (e.g., `VehicleSell` `RVA 0x9e8aa0`, `StockSetCargoAmount` `RVA 0x9e5ee0`) iterate Swiss-table / open-addressed hash sets (`absl::flat_hash_set`-style SIMD probe loops) before calling `RemoveEntity`. Sorting `[first, last)` in `EndModification` neutralizes within-batch hash-iteration order differences, but does **not** eliminate divergence if two peers remove different *sets* of entities or split removals across different ticks (which requires PR 60's thread-pool determinism and RNG/time determinism).
4. **Empty / single-element hot path `[STAT]`:** Because `EndModification` invokes `FUN_142bdef00` unconditionally on every modification block, the hook must fast-path `if (first == nullptr || last == nullptr || last - first <= 1) return;` to avoid unnecessary overhead.

### 8.2 Undetermined Points

- **`VehicleBuy` command-handler entry RVA inside `apply_command.cpp` (`undetermined`):** Verified that `vehicle_util_engine::BuyVehicle` (`RVA 0x26c13b0`) is the sole caller of `FUN_1426c0f30` (`RVA 0x26c0f30`), and that `"VehicleBuy"` (`RVA 0x3744650`) and `"cmd.depotEntity != ecs::Entity()"` (`RVA 0x3744660`) sit in `.rdata` next to `VehicleSell` / `VehicleReplace`. However, `FUN_1409dfb80` (`apply_command` `std::variant` switch) exceeded Ghidra's automatic jump-table branch recovery limit at `RVA 0x9dfbd2`, so Ghidra did not auto-disassemble the switch arm that calls `BuyVehicle`. This does **not** affect runtime resolution because `vehicle_util_engine::BuyVehicle` and `FUN_1426c0f30` resolve directly with `count == 1` (§7.2).
- **Inlined `m_freeIds` accesses outside `Engine.cpp` (`[HYPOTHESIS]` — none observed):** Checked all 29 `ecs::Engine::*` strings, all 47 `Engine.cpp` xrefs, all 32 `AddEntity` callers, all 68 `RemoveEntity` call sites, and `Engine.h` inline methods (`AddComponent`, `GetEntityRevision`, `EntityExists`). No header-inlined code accesses `m_freeIds` (`+0xd8..+0xff`); `FUN_140a01f60` operates on its own local proposal reuse deque, not `engine->m_freeIds`.
- **Fresh-ID crash mechanism beyond `Replicator::Apply` (`[TO VERIFY]`):** Static analysis confirms that a naive caller-scoped fresh-ID hook crashes on `ecs::Replicator::Apply` `assert(entity == c.entity)` and that octree/carriage entities are high-churn or non-replicated. Whether any additional downstream subsystem crashes when a carriage or octree entity receives a fresh ID was not tested in-game.

### 8.3 In-Game Verification Plan (`[TO VERIFY]`)

1. **Resolver uniqueness check:** Run the §7.1 resolver in `mf3_bridge.dll` against build 40444 and confirm `count == 1` for `AddEntity`, `RemoveEntity`, `EndModification`, and `FUN_142bdef00` / `RVA 0x2be2d63`.
2. **Load & second-world determinism probe:** Load the same save twice in one process and across two instances (with PR 60 hooks active); log a hash of `m_freeIds` (or the first `N` popped IDs from `AddEntity` + sorted batches in `FUN_142bdef00`) immediately after load and confirm bit-for-bit identity across both instances and across first vs. second load.
3. **Sorting hook smoke test:** Enable the `FUN_142bdef00` range-sort hook, perform repeated road/track builds, demolitions, vehicle purchases/sales, and line creations across two instances, and verify (a) zero `Replicator::Apply` assertion crashes, (b) identical entity IDs assigned to newly built constructions, vehicles, and lines, and (c) negligible timing overhead on `EndModification`.
