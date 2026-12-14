# Build Proposal Script Form (`WorldBuildProposal`) Analysis — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`, 131,631 functions)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 on a copy of the binary (no game execution, no binary modification, no code changes).
- **Scope:** End-to-end path from Lua `api.cmd.makeWorldBuildProposalCmd` to native `CmdData::WorldBuildProposal` (variant index 52); `scripting::Convert` and `scripting::ValidateProposal` checks and ID namespaces; `map_util.h:22` on `"Main Pool"` threads; `BaseNodeConfig` (`nodeConfigsToAdd`/`nodeConfigsToRemove`) semantics; streets touching existing nodes and segment splits; placeholder-to-real `ecs::Entity` allocation order; build-shape mapping onto MF3 replay variants (D-116, D-117, D-120, D-121).
- **Note on RVAs:** All RVAs and struct offsets in this document are build-40444 documentation only. Runtime code must never hardcode RVAs, struct offsets, or byte signatures; any runtime target must be resolved uniquely (`count == 1`, fail-closed otherwise) from assertion strings, RTTI names, imports, and function shape (`AGENTS.md` §2.3).
- **Epistemic tags:** `[STAT]` (verified in disassembly/decompilation), `[GAME]` (prior in-game observation cited from `docs/DECISIONS.md`), `[HYPOTHESIS]`, `[TO VERIFY]`, `not established`.

---

## Summary Table

| # | Question | Result | Tag |
| :--- | :--- | :--- | :--- |
| 1 | Path from Lua `api.cmd.makeWorldBuildProposalCmd` to native `WorldBuildProposal`, threads, and throwing functions | Runs synchronously on the caller's thread (Main/UI Thread from `guiUpdate`): `FUN_140e2cb30` (`__call`) -> `FUN_140e2a440` -> `FUN_140e2d9a0` (arg decode; `proposal` is `std::variant<Proposal, SimpleProposal>`) -> `FUN_140e358f0` -> (if `SimpleProposal`: `FUN_140e1c030` -> `scripting::Convert` `RVA 0x10d9570` -> `scripting::ValidateProposal` `RVA 0x10daca0`) -> `PreprocessProposal` (`RVA 0xa48520`, fans out node transition work onto `"Main Pool"`) -> `make_cmd::BuildProposal` (`RVA 0x9f7180`, variant index `52`). Execution later runs on `"Simulation Thread"` (`apply_command.cpp` `WorldBuildProposal`, `RVA 0x9e9a80`, using `"Sim Pool"`). Lua sees `"Unknown exception"` because failed `assert(...)` (`AssertException`) and `ValidateProposal` (`CheckedException`) derive from `std::exception` with null `_What`; `lua_call.cpp` (`RVA 0x302e8e0`) calls `e.what()` (`RVA 0x93650` -> `"Unknown exception"`) and raises a Lua error. | `[STAT]` |
| 2 | `scripting::Convert` checks, ID ranges, and node vs. edge placeholder ID space | `SimpleStreetProposal` has **no** `frozenNodes` and **no** `new2old*`/`old2new*` street maps; `SimpleProposal::ConstructionEntity` has **no** `frozenNodes` and **no** `segmentsBefore` (all exist only on native `Proposal`). `scripting::Convert` copies `nodesToAdd`, `edgesToAdd`, `nodeConfigsToAdd`, `nodeConfigsToRemove`, `edgeObjectsToRemove`, `node2rcType`, and `old2new` verbatim; reads ECS for `nodesToRemove`/`edgesToRemove`; asserts `eo.edgeEntity < 0 && eo.edgeEntity >= -(int)addedSegments.size()` (`proposal_util.cpp:189`) and looks up `eo.edgeEntity` by exact entity ID in `addedSegments`; validates `nodesToRemove`/`edgesToRemove` in `ValidateProposal`. Node, edge, and edge-object (`-400000000 - k`) placeholders share **one disjoint negative ID space** (enforced by both `CreateShapes` `boundingVolumes` and `UpdateEngine` `old2newIds`). | `[STAT]` |
| 3 | `map_util.h:22` assertion, `"Main Pool"` caller, map, key, and both D-120 failure cases | `map_util.h:22` (`0x16`, `"Get"`) asserts `it != map.end()` on a hash-map lookup. On `"Main Pool"` (`chunkSize = 1`, 1 task per affected node from `StreetShapeFactory::PrepareTransitions` `RVA 0x260c7d0`), `GetOrMakeLanes` (`RVA 0x260a600`) builds `segEntity2Index` (incident street segments of the node) and, whenever `ProposalStreetGraph::GetBaseNodeConfig(node)` (`RVA 0xa4f030`) is non-null, looks up every `segId` in **`BaseNodeConfig::crosswalks`** (`BaseNodeConfig + 0x18`) via `map_util::Get`. D-120 case 1 (new road): `proposal.lua` copied `crosswalks` verbatim without remapping negative edge IDs, triggering 1 assertion per new node config; tracks have no `BaseNodeConfig` and pass. D-120 case 2 (road at existing node / demolition): `refs.lua` never translated `crosswalks` from sender to receiver IDs (and omitted stale-config removal would also hit `crosswalks` referencing a removed segment). | `[STAT]` |
| 4 | `BaseNodeConfig` references, automatic derivation, and validity for new nodes | `CompAndEntity<BaseNodeConfig>` (`0x80` B) references a surviving node (`entity`, negative placeholder or positive existing, never in `removedNodes`) and incident street segments in **both** `laneConnections` (`segment0`, `segment1`) and `crosswalks` (negative placeholders matching `addedSegments` or positive surviving segments). Whenever `GetBaseNodeConfig(node)` returns `nullptr` (new node not in `nodeConfigsToAdd`, existing node in `nodeConfigsToRemove` and not re-added, or node without ECS `BaseNodeConfig`), `GetOrMakeLanes` derives default lane connections and crosswalks on the fly and `UpdateEngine` stores **no** `BaseNodeConfig` in ECS. Sending a config for a new node **is valid** if `crosswalks` and `laneConnections` use valid proposal segment IDs, because `UpdateEngine` (`RVA 0x261e4a0`) remaps negative IDs before `AddComponent`; omitting it for uncustomized new nodes is simpler and safe. | `[STAT]` |
| 5 | Streets touching existing nodes and segment splits: required fields and script vs. native `Proposal` | Both **starting at an existing node** and **1-to-2 splitting an existing segment** work in `SimpleProposal`: `PreprocessProposal` (`RVA 0xa48520`) invokes `FUN_1426241b0` whenever all four replacement maps are empty, automatically populating `new2old*`/`old2new*` for 1-to-1 replacements and 1-to-2 splits (matching exact endpoint positions). Required fields: removed split segment in `edgesToRemove` (not its surviving endpoints in `nodesToRemove`), and every touched existing node with ECS `BASE_NODE_CONFIG` in `nodeConfigsToRemove` (optionally re-added in `nodeConfigsToAdd` with translated/remapped `laneConnections` and `crosswalks`). Native `api.type.Proposal` is strictly required only for: 1-to-3+ splits or merges with `cleanupStreetGraph=false`, `edgeObject` replacement maps, explicit `frozenNodes`, snapped constructions (to avoid `MakeProposalAdd` duplicating internal streets), or terrain/parcel/tag fields. | `[STAT]` |
| 6 | Placeholder-to-real ID allocation sites, order, and purity as a function of the proposal | Allocated sequentially on `"Simulation Thread"` inside `construction_builder_util::Apply` (`RVA 0xa02000`) -> `street_util::UpdateEngine` (`RVA 0x261e7b0`). Within `UpdateEngine`, `AddEntity` order is strictly **vector list order**: (1) `edgeObjectsToAdd` (`RVA 0x261b630`), (2) `addedNodes` (`RVA 0x261c760`), (3) `addedSegments` (`RVA 0x261c980`), (4) `parallelProposal.toAdd` (`RVA 0x261bc70`), (5) `railroadCrossingProposal.toAdd` (`RVA 0x261c050`) — independent of placeholder numeric values and geometry. For pure street proposals with identical `m_freeIds`, node/segment/edge-object ID order is a pure function of proposal vector order; full-build IDs also depend on constructions, parcels (`std::map`), station groups, `tpNetLink`s, `cleanupStreetGraph`, and octree `EntityAdded` listeners. | `[STAT]` |
| 7 | Canonical form per build shape and mapping to MF3 variants (D-120, D-121) | Pure street builds (new road, road from existing node, 1-to-2 split, track) work cleanly in `SimpleProposal` once `crosswalks` is remapped/translated (or when touched configs are removed and left to engine derivation); pure demolition uses `makeSegmentsRemoveProposal` (`engine_removal`); standalone constructions use `SimpleProposal` with empty `streetProposal`; snapped constructions require the dry-run conversion + native `api.type.Proposal` (`STATION_DRY`/`STATION_NATIVE`). Among current MF3 variants (which omit `crosswalks` remapping/translation), `dropnew_renum` works for isolated roads/tracks, `nonc_renum`/`native_noconf` work when configs are dropped (caveat: `native_noconf` skips `nodeConfigsToRemove`, risking stale ECS configs on splits/demolitions), and `full_native`/`dropnew_native`/`native_full` fail whenever receiver positive IDs differ from sender IDs in `crosswalks`. | `[STAT]` / `[HYPOTHESIS]` |

---

## 1. Lua `api.cmd.makeWorldBuildProposalCmd` to Native `WorldBuildProposal`

### 1.1 Registration and Signature (`[STAT]`)

`FUN_140e43cd0` (`RVA 0xe43cd0`, called once from `FUN_141099c80`) registers `"makeWorldBuildProposalCmd"` into the Lua `api.cmd` namespace via `FUN_140dfaf10` (`RVA 0xdfaf10`), creating a callable table whose `__call` metamethod is bound (`FUN_140e21580`, `RVA 0xe21580`) to C closure `FUN_140e2cb30` (`RVA 0xe2cb30`). Its documented parameter names in registration are `proposal`, `context`, `ignoreErrors`, `playerInitiated`; the argument decoder also accepts an optional 5th boolean argument (`doDust`, Lua stack index 6).

### 1.2 Call Order and Threading (`[STAT]`)

When Lua invokes `api.cmd.makeWorldBuildProposalCmd(proposal, context, ignoreErrors[, playerInitiated[, doDust]])`, the factory executes **synchronously on the calling Lua thread** (Main/UI Thread when called from `guiUpdate`, per D-116):

1. **`FUN_140e2cb30` (`RVA 0xe2cb30`):** Reads the bound `std::function` upvalue and calls `FUN_140e2a440`.
2. **`FUN_140e2a440` (`RVA 0xe2a440`):** Invokes `FUN_140e2d9a0` (`RVA 0xe2d9a0`) to decode Lua arguments:
   - `proposal` (Lua arg 1, stack index 2, decoded by `FUN_140e319f0` `RVA 0xe319f0`): `std::variant<Proposal, SimpleProposal>` (tag at offset `+0x358`: `0` = native `api.type.Proposal`, `1` = `api.type.SimpleProposal`).
   - `context` (Lua arg 2, stack index 3, decoded by `FUN_140e4b740`): `std::optional<Context>`.
   - `ignoreErrors` (Lua arg 3, stack index 4), `playerInitiated` (Lua arg 4, stack index 5): `lua_toboolean`.
   - `doDust` (Lua arg 5, stack index 6): `std::optional<bool>` (defaults to unset/`false`).
3. **`FUN_140e358f0` (`RVA 0xe358f0`):** Command factory body:
   - Obtains the active `GameState` from the captured functor and constructs a `StreetToolkit` (`FUN_140246060`).
   - If `context` is empty/nil, constructs a default `Context` with `player = -1` (`0xffffffff`); otherwise copies the supplied `Context`.
   - **Variant dispatch on `proposal` tag (`+0x358`):**
     - `tag == 0` (**native `Proposal`**): copies `Proposal` directly (`FUN_1404d02d0`). **`scripting::Convert` and `scripting::ValidateProposal` do NOT run.**
     - `tag == 1` (**`SimpleProposal`**): installs `EnableCheckedCallback<CheckedException, 0>` (`FUN_143084f20`), calls `FUN_140e1c030` (`RVA 0xe1c030`) -> **`scripting::Convert`** (`FUN_1410d9570`, `RVA 0x10d9570`), which ends by calling **`scripting::ValidateProposal`** (`FUN_1410daca0`, `RVA 0x10daca0`). If `scripting::Convert` returns an empty `std::optional<Proposal>` (e.g., missing edge-object model or a caught `CheckedException` inside a construction/edge-object `updateFn`), the local `Proposal` remains default-empty without throwing.
   - **Common preprocessing (runs for BOTH `Proposal` and `SimpleProposal`):** calls **`construction_builder_util::PreprocessProposal`** (`FUN_140a48520`, `RVA 0xa48520`), which in order:
     1. Checks every `proposal.toRemove` entity has XOR(`ecs::component::Construction`, `ecs::component::AssetGroup`).
     2. Handles empty constructions (`"Empty Construction"`).
     3. Collects all construction `frozenNodes`.
     4. If `context.cleanupStreetGraph` is set, runs `FUN_142625d90` (`RVA 0x2625d90`): calculates replacement maps (`FUN_1426241b0`), merges degree-2 nodes, and validates maps via `street_util::UpdateProposalMaps` (`FUN_14262b4b0`).
     5. Else if `new2oldNodes.empty() && new2oldSegments.empty()`, asserts `old2newNodes.empty()` and `old2newSegments.empty()`, and runs `FUN_1426241b0` (`RVA 0x26241b0`) to auto-derive the four replacement maps.
     6. Runs `FUN_140a43ef0` (`RVA 0xa43ef0`) to filter/compact `edgeObjectsToAdd` (removing stops on sidewalk-less segments) and remap `-400000000 - i` IDs.
     7. Runs `FUN_140a44cd0` (`RVA 0xa44cd0`) -> `FUN_142611b50` (`RVA 0x2611b50`) -> **`street_util::CreateShapes`** (`FUN_14265f4a0`, `RVA 0x265f4a0`) -> **`StreetShapeFactory::PrepareTransitions`** (`FUN_14260c7d0`, `RVA 0x260c7d0`), which dispatches per-node shape computation via `ThreadPool::LoopImpl` (`FUN_1425fccc0`) onto the pool returned by `FUN_1430a1740()` (**`"Main Pool"`** `FUN_1430a1a10` on the Main/UI Thread, or **`"Sim Pool"`** `FUN_1430a1d30` on the Simulation Thread).
     8. Runs `FUN_140a431b0` -> `FUN_140a45af0` (`PopulateFieldsAndBuildingsRemovedByCollision` + slope/water/collision checks, inside `EnableCheckedCallback`).
   - **Command construction:** calls `FUN_1409f7180` (`RVA 0x9f7180`, `make_cmd::BuildProposal`), which collects referenced positive entity IDs (`FUN_140a3cdc0` -> `FUN_140a3d140`, asserting `entity.GetId() >= 0`), wraps the proposal into `CmdData::WorldBuildProposal` (variant index `0x34` = 52), and snapshots `ecs::EntityRev` revisions (`FUN_1409f4c10`).
4. **`FUN_140e2a440` epilogue:** pushes the resulting `Command` userdata onto the Lua stack (`FUN_140e4d660`).

**Later execution (after `api.cmd.sendCommand`):** Commands submitted from GUI/Main Thread pass through `CommandList::Add` (`RVA 0x9db1c0`) -> `CommandList::Swap` (`RVA 0x9db520`) -> command dispatcher (`RVA 0x9ea530`) on **`"Simulation Thread"`** -> `apply_command.cpp` `WorldBuildProposal` handler (`FUN_1409e9a80`, `RVA 0x9e9a80`), which re-runs `MakeProposalData` (`FUN_140a287f0` -> `FUN_140a28980` -> `FUN_140a44cd0` -> `CreateShapes` on `"Sim Pool"`), emits `onPreBuildProposal`, calls `construction_builder_util::Apply` (`FUN_140a02000`, `RVA 0xa02000`) -> `street_util::UpdateEngine` (`FUN_14261e7b0`, `RVA 0x261e7b0`), and emits `onPostBuildProposal`.

### 1.3 Throwing Functions and Why Lua Sees `"Unknown exception"` (`[STAT]`)

| Stage / Function | Exception / Failure Mode | What Lua Sees |
| :--- | :--- | :--- |
| `FUN_140e2d9a0` / `FUN_140e319f0` (arg decode) | Calls `FUN_140dd8490` (`luaL_error`, `"Error decoding argument #%d: %s"`) and throws `luabridge::BadExpectedAccess<std::error_code>` (`ThrowInfo 0x143cfc6a0`). | Lua error string `"Error decoding argument #..."` (factory failure before `FUN_140e358f0`). |
| Any engine `assert(...)` (`FUN_1430885e0` -> `FUN_143088640` -> `FUN_143087c50`) | Logs `"{}:{}: {}{} Assertion '{}' failed"`, invokes crash-dump handler (`FUN_143085b50`), and throws **`AssertException`** (`ThrowInfo 0x143cff078`), derived from `std::exception` with `_What == nullptr`. | **`"Unknown exception"`** (via `FUN_14302e8e0`). |
| `scripting::ValidateProposal` (`FUN_1410daca0` -> `FUN_1403fae80`) | Logs validation error and throws **`CheckedException`** (`ThrowInfo 0x143cfc5f8`), derived from `std::exception` with `_What == nullptr`. | **`"Unknown exception"`** (via `FUN_14302e8e0`), unless caught by an active `EnableCheckedCallback` (note: `FUN_140e358f0` installs `EnableCheckedCallback` around `scripting::Convert`, which suppresses `CheckedException` in `MakeProposalAdd` / edge-object `updateFn` via `FUN_1410d8750`/`FUN_1410d8790`, whereas `ValidateProposal`'s `FUN_1403fae80` throws `CheckedException` directly after those guards). |
| `scripting::ValidateProposal` `node2seg` lookup (`FUN_1410daca0`, line 297) | Calls `std::_Xout_of_range("invalid map<K, T> key")` if a `nodesToRemove` entity is not in `streetSystem`'s `node2seg` map. | Lua error `"invalid map<K, T> key"`. |
| `scripting::Convert` missing edge-object resource or construction/edge-object `updateFn` `CheckedException` | Does **not** throw; returns empty `std::optional<Proposal>` (factory silently builds an empty `WorldBuildProposal`). | Factory succeeds with an empty `Proposal` (no Lua error). |
| `"Main Pool"` worker `assert(...)` (`PrepareTransitions` -> `GetOrMakeLanes`) | Worker throws `AssertException`; `std::future::get` (`FUN_1402fe070` in `ThreadPool::LoopImpl` `FUN_1425fccc0`) rethrows the first worker's `AssertException` on the calling thread. | **`"Unknown exception"`** (while all parallel tasks that hit the assertion each log and write a minidump). |

**Translator mechanism (`[STAT]`):** `FUN_14302e8e0` (`RVA 0x302e8e0`, `lua_call.cpp`, caller of `ParkException` `FUN_14302f3a0`) catches `std::exception` escaping a Lua C call, calls virtual `e.what()` (`FUN_140093650`, `RVA 0x93650`), and pushes the returned string into `lua_error` (`FUN_140dd0b20`). Because `FUN_140093650` returns `"Unknown exception"` whenever `this->_What == nullptr`, every `AssertException` and `CheckedException` surfaces to Lua `pcall` as `"Unknown exception"`.

---

## 2. `scripting::Convert` (`proposal_util.cpp`) Audit and ID Spaces

### 2.1 `SimpleProposal` vs. Native `Proposal` Field Surface (`[STAT]`)

From `RegisterUsertypesScripting` (`FUN_142032dc0`, `RVA 0x2032dc0`):

- **`SimpleProposal`** exposes only 4 fields: `streetProposal` (`+0x00`), `constructionsToAdd` (`+0xf0`), `constructionsToRemove` (`+0x108`), `old2new` (`+0x120`, `std::unordered_map<ecs::Entity, int>`).
- **`SimpleStreetProposal`** exposes 9 fields: `nodesToAdd` (`+0x00`), `edgesToAdd` (`+0x18`), `nodesToRemove` (`+0x30`), `edgesToRemove` (`+0x48`), `nodeConfigsToAdd` (`+0x60`), `nodeConfigsToRemove` (`+0x78`), `edgeObjectsToAdd` (`+0x90`), `edgeObjectsToRemove` (`+0xa8`), `node2rcType` (`+0xc0`).
  - **Absent from `SimpleStreetProposal`:** `frozenNodes`, `new2oldNodes`, `old2newNodes`, `new2oldSegments`, `old2newSegments`, `new2oldEdgeObjects`, `old2newEdgeObjects`. These exist only on native `StreetProposal` (`FUN_1422de450`).
- **`SimpleProposal::ConstructionEntity`** (`0xc0` B) exposes 7 fields: `fileName` (`+0x00`), `params` (`+0x40`), `transf` (`+0x58`), `name` (`+0x98`), `playerEntity` (`+0xb8`), `headquarters` (`+0xbc`), `autoFillSlots` (`+0xbd`).
  - **Absent from `SimpleProposal::ConstructionEntity`:** `frozenNodes` and `segmentsBefore`. These exist only on native `Proposal::ConstructionEntity` (`0xe48` B, registered in `FUN_1422de450`) and are computed internally by `MakeProposalAdd` (`FUN_140a3dc80`).

### 2.2 Per-Field Checks, Assertions, and ID Rules (`[STAT]`)

| Field | Exists on `SimpleProposal`? | Checks in `scripting::Convert` (`RVA 0x10d9570`) / `ValidateProposal` (`RVA 0x10daca0`) | Downstream Checks (`PreprocessProposal` / `CreateShapes` / `UpdateEngine`) | Required ID Kind & Range |
| :--- | :--- | :--- | :--- | :--- |
| `nodesToAdd` (`addedNodes`) | Yes | Copied verbatim; **none**. | `CreateShapes` (`RVA 0x265f4a0`) asserts `pr.second` in shared `boundingVolumes` map; `UpdateEngine` (`RVA 0x261c760`) asserts `oldEntity < 0` and `pr.second` in shared `old2newIds` map. | Negative placeholder (`< 0`), unique across all added nodes, edges, and edge objects (`-(M+1)..-(M+N)` recommended). |
| `edgesToAdd` (`addedSegments`) | Yes | Copied verbatim; **none** on `edgesToAdd` itself. | `CreateShapes` asserts `segment.type != 0 \|\| !laneConfigs.empty()` (`construction_util_street.cpp:1312`) and `pr.second` in shared `boundingVolumes`; `UpdateEngine` (`RVA 0x261c980`) asserts `oldEntity < 0`, `node0 >= 0 && node1 >= 0` (after node remap), `type in {0, 1}`, and `pr.second` in shared `old2newIds`; `GetStreetProposalReferencedEntities` (`RVA 0xa3d140`) takes `node0`/`node1` `>= 0` as world entity revisions. | Segment `.entity`: negative placeholder (`-1..-M` required if `edgeObjectsToAdd` is non-empty). `comp.node0`/`node1`: negative placeholder in `nodesToAdd` OR positive existing `BaseNode` entity ID. |
| `edgeObjectsToAdd` | Yes (different struct from native) | Processed **after** `constructionsToAdd`. Asserts **`eo.edgeEntity.GetId() < 0 && eo.edgeEntity.GetId() >= -(int)result.proposal.addedSegments.size()`** (`proposal_util.cpp:189`). Looks up `eo.edgeEntity` in `ProposalStreetGraph::GetSegment` (`RVA 0xa4f980`) by **exact `.entity` match** (not index!). Looks up `eo.model` in `ModelRep` (missing -> logs `"Couldn't find resource for edge object"`, returns empty `optional`). Inserts `params.seed = 0.0` if missing; asserts numeric if present. Runs `updateFn` under `EnableCheckedCallback`. | `FUN_140a43ef0` drops `STOP_LEFT`/`STOP_RIGHT` on segments without sidewalks, assigns internal placeholders `-400000000 - k`, asserts `0 <= k < 100000000` (`con_util_entity_index.h:57`), and asserts `map_util::Get` (`map_util.h:22`) if `segment.comp.objects` holds an unmapped negative ID. `UpdateEngine` asserts `-500000000 < id <= -400000000` (`con_util_entity_index.h:62`) and `idx < edgeObjectEntities.size()`. | `eo.edgeEntity`: negative placeholder in `[-(int)addedSegments.size(), -1]` that **equals** a segment's `.entity` in `addedSegments`. In `segment.comp.objects`, new object references use `-400000000 - k` (`0 <= k < K`, 0-based index into `edgeObjectsToAdd`); existing objects use positive entity IDs. |
| `nodesToRemove` | Yes (`vector<Entity>`) | `Convert` calls `MakeNodeAndEntity` (`RVA 0x2664ba0`) to read `BaseNode` from ECS (asserts entity valid & has `BaseNode`). `ValidateProposal` asserts `id >= 0` (`Engine.h:346`), checks `EntityExists` + `HasComponent<BaseNode>` (throws `CheckedException`), checks not a frozen node of a construction not in `toRemove` (throws `CheckedException`), looks up `node2seg[id]` (throws `std::out_of_range` if absent), and asserts **all connected segments are in `removedSegments`** (throws `CheckedException`). | `UpdateEngine` asserts `ce.entity >= 0` (`construction_util_engine.cpp:58`) and `pr.second` in `old2newIds`. | Positive existing `BaseNode` entity ID (`>= 0`). Must also remove every connected segment. |
| `edgesToRemove` | Yes (`vector<Entity>`) | `Convert` calls `MakeSegmentAndEntity` (`RVA 0x2665350`): reads `BaseEdge`, `BaseEdgeStreet` (asserts non-null when `roadType == 1`), `PlayerOwned`, `TickEpoch`. `ValidateProposal` asserts `id >= 0` (`Engine.h:346`), checks `EntityExists` + `HasComponent<BaseEdge>` (throws `CheckedException`). | `UpdateEngine` asserts `ce.entity >= 0` and `pr.second` in `old2newIds`. | Positive existing `BaseEdge` entity ID (`>= 0`). |
| `edgeObjectsToRemove` | Yes (`vector<Entity>`) | Copied verbatim; **none**. | `GetStreetProposalReferencedEntities` asserts `id >= 0` (`make_proposal.cpp:1187`). `UpdateEngine` calls `RemoveEntity(id)`. | Positive existing edge-object entity ID (`>= 0`). |
| `nodeConfigsToAdd` | Yes | Copied verbatim; **none**. | `ProposalStreetGraph::GetBaseNodeConfig` (`RVA 0xa4f030`) asserts `!ContainsEntity(removedNodes, entity)`. `GetOrMakeLanes` (`RVA 0x260a600`) asserts `map_util.h:22` on every `crosswalks` entry and `StreetShapeFactory.cpp:191/195` on every `laneConnections` `segment0`/`segment1`. `UpdateEngine` (`RVA 0x261e4a0`/`0x261c4a0`) remaps negative IDs, asserts `entity >= 0` post-remap, and asserts node does not already have `BaseNodeConfig` (`Engine.h:202`). | `.entity`: negative placeholder in `nodesToAdd` OR positive surviving `BaseNode` ID. Inside `.comp`: `laneConnections.segment0/1` and `crosswalks[]` must be incident street segment IDs (negative in `edgesToAdd` or positive surviving). |
| `nodeConfigsToRemove` | Yes (`vector<Entity>`) | Copied verbatim; **none**. | `UpdateEngine` (`RVA 0x261e7b0`) asserts `ent >= 0` (`construction_util_engine.cpp:176`) and calls `PostRemoveComponent<BaseNodeConfig>`, which asserts `it != components.end()` (`Engine.cpp:693`). | Positive existing `BaseNode` entity ID (`>= 0`) that currently **has** `BASE_NODE_CONFIG` in ECS. |
| `node2rcType` | Yes | Copied verbatim into `Proposal.streetProposal.node2rcType`; **none**. | Consumed by railroad-crossing creation (`CreateShapes` / `AddRailroadCrossings`). | Node entity ID (negative placeholder or positive existing) -> `int` crossing type. |
| `frozenNodes` (street & construction) | **No** (native `Proposal` only) | Not on `SimpleProposal`. In `MakeProposalAdd` (`RVA 0xa3ef60`), engine populates **0-based indices into `addedNodes`**. | `Apply` (`RVA 0xa02000`, line 1365) indexes `addedNodes[idx]` directly (`idx * 0x40 + addedNodes.data()`). | 0-based index into `addedNodes`: `[0, addedNodes.size())`. |
| `new2old*` / `old2new*` (street) | **No** (native `Proposal` only) | Not on `SimpleStreetProposal`; left empty by `Convert`. | `PreprocessProposal` asserts `old2newNodes.empty()` & `old2newSegments.empty()` when `new2oldNodes.empty() && new2oldSegments.empty()`, then auto-populates via `FUN_1426241b0`. If `cleanupStreetGraph == true`, `UpdateProposalMaps` (`RVA 0x262b4b0`) asserts `checkMap` and `checkBi` on all 4 node/segment maps. | Keys/values: `new*` = negative placeholder in `added*`; `old*` = positive existing ID in `removed*`. |
| `constructionsToAdd` | Yes (`SimpleProposal::ConstructionEntity`) | Looks up `fileName` in `ConstructionRep`; calls `AppendConstructionEntity` (`RVA 0x10d8e40`) -> `MakeProposalAdd` (`RVA 0xa3dc80`) under `EnableCheckedCallback`. Regenerates internal street geometry and appends to `addedNodes`/`addedSegments`. Sets `segmentsBefore = addedSegments.size()` before appending; asserts construction edge objects have `0 <= eo.edge < addedSegments.size()` (`make_proposal.cpp:882`) and `0 <= index < 100000000`. | `Apply` creates/reuses construction and subconstruction entities and reads `frozenNodes` as 0-based indices into `addedNodes`. | `playerEntity`: positive player entity ID (or `-1`). On native `Proposal::ConstructionEntity`: `segmentsBefore` is 0-based count `[0, addedSegments.size()]`, `frozenNodes` are 0-based indices into `addedNodes`. |
| `constructionsToRemove` | Yes (`vector<Entity>`) | Calls `MakeProposalRemove` (`RVA 0xa3e960`): appends construction's segments to `removedSegments`, removes nodes whose remaining degree becomes 0, asserts `it != node2seg.end()` (`make_proposal.cpp:961`), appends entity to `proposal.toRemove`. | `PreprocessProposal` asserts XOR(`Construction`, `AssetGroup`) (`preprocess_proposal.cpp:389`). `GetReferencedEntities` asserts `entity >= 0` (`make_proposal.cpp:1230`). | Positive existing `Construction` or `AssetGroup` entity ID (`>= 0`). |
| `old2new` (constructions) | Yes (`unordered_map<Entity, int>`) | Copied verbatim to `Proposal.old2new`; **none**. | Used by `Apply` to transfer station groups / references from removed construction to `toAdd[newIndex]`. | Key: positive removed construction entity ID; Value: 0-based index into `constructionsToAdd` (`toAdd`). |

### 2.3 One Placeholder ID Space or Two? (`[STAT]`)

**One single disjoint negative ID space** across nodes, segments, and edge objects. Two independent hard assertions enforce disjointness:

1. **`street_util::CreateShapes` (`FUN_14265f4a0`, `construction_util_street.cpp:1496 (0x5d8)` & `1502 (0x5de)`):** Emplaces every node in `nodeShapes` and then every segment in `edgeShapes` into the **same** `std::unordered_map<ecs::Entity, BoundingVolume>` and asserts `pr.second`.
2. **`street_util::UpdateEngine` (`FUN_14261e7b0`, `construction_util_engine.cpp:84 (0x54)` & `134 (0x86)`):** Inserts edge-object placeholders (`-400000000 - k`), added node placeholders (`FUN_14261c760`), and added segment placeholders (`FUN_14261c980`) into the **same** `old2newIds` (`absl::flat_hash_map<ecs::Entity, ecs::Entity>`) and asserts `pr.second`.

Combined with `scripting::Convert`'s range assertion on `edgeObjectsToAdd` (`-addedSegments.size() <= eo.edgeEntity <= -1`) and `ProposalStreetGraph::GetSegment`'s exact-ID lookup in `addedSegments`, the canonical disjoint negative assignment is:
- **Segments (`edgesToAdd`):** `-1, -2, ..., -M`
- **Nodes (`nodesToAdd`):** `-(M+1), -(M+2), ..., -(M+N)`
- **Edge objects (`edgeObjectsToAdd`):** `-400000000 - k` for `k = 0 .. K-1` (reserved band `(-500000000, -400000000]`).

---

## 3. `map_util.h:22` Assertion on `"Main Pool"` Threads

### 3.1 What `map_util.h:22` Checks (`[STAT]`)

All build-path xrefs to `"...\framework/core/map_util.h"` at line `22` (`0x16`) with function string `"Get"` (`RVA 0x36ca21c`) are inlined instantiations of `map_util::Get(map, key)`: a **map lookup that asserts `it != map.end()`** (i.e., the key MUST exist in the map; it is not an `emplace`).

### 3.2 Exact `"Main Pool"` Call Chain, Map, and Key (`[STAT]`)

During `makeWorldBuildProposalCmd` on the Main/UI Thread:

```text
makeWorldBuildProposalCmd (FUN_140e358f0, RVA 0xe358f0)
  -> construction_builder_util::PreprocessProposal (FUN_140a48520, RVA 0xa48520)
    -> FUN_140a44cd0 (RVA 0xa44cd0)
      -> FUN_142611b50 (RVA 0x2611b50)
        -> street_util::CreateShapes (FUN_14265f4a0, RVA 0x265f4a0)
          -> StreetShapeFactory::PrepareTransitions (FUN_14260c7d0, RVA 0x260c7d0)
            -> ThreadPool::LoopImpl (FUN_1425fccc0, RVA 0x25fccc0; pool = "Main Pool" via FUN_1430a1740 -> FUN_1430a1a10; chunkSize = 1)
              -> StreetShapeFactory::PrepareTransitions::<lambda_1> (FUN_1426038b0, RVA 0x26038b0)
                -> FUN_14260b700 (RVA 0x260b700)
                  -> FUN_142609650 (RVA 0x2609650)
                    -> `anonymous-namespace'::GetOrMakeLanes (FUN_14260a600, RVA 0x260a600, StreetShapeFactory.cpp)
                      -> map_util::Get (map_util.h:22, assert "it != map.end()")
```

Inside **`GetOrMakeLanes` (`FUN_14260a600`)** for a single node `nodeEntity`:

1. Filters the node's incident connectors (`param_8`, built by `FUN_1426064d0`) to those with `connector.type == 0` (street connectors; tracks are excluded) and collects their segment entity IDs into `local_1a8`.
2. Builds **`local_148` (`absl::flat_hash_map<ecs::Entity, int> segEntity2Index`)**, mapping each incident street segment entity ID -> its `0..k-1` local connector index.
3. Queries `ProposalStreetGraph::GetBaseNodeConfig(nodeEntity)` (`FUN_140a4f030`, `RVA 0xa4f030`):
   - If `nullptr`: derives lane connections (`FUN_14260ba40`) and crosswalks from street templates; **never executes `map_util.h:22`**.
   - If non-null (`BaseNodeConfig* cfg`):
     - Copies `cfg->laneConnections` (`+0x00`).
     - Iterates **`cfg->crosswalks`** (`BaseNodeConfig + 0x18`, `absl::flat_hash_set<ecs::Entity>`).
     - For **each `segEntity` in `cfg->crosswalks`**, looks up `segEntity` in **`segEntity2Index` (`local_148`)** via `FUN_140b5a400` and asserts **`it != map.end()` at `map_util.h:22`** (`RVA 0x260a600` body).
     - Subsequently iterates `cfg->laneConnections` and looks up `lc.segment0` and `lc.segment1` in the same `segEntity2Index`, asserting `false && "lc.segment0 not found"` (`StreetShapeFactory.cpp:191`) or `false && "lc.segment1 not found"` (`StreetShapeFactory.cpp:195`).

*(Other `map_util.h:22` sites in the build path — NOT on `"Main Pool"`: `FUN_140a43ef0` (`RVA 0xa43ef0`) in `PreprocessProposal` when a negative edge-object placeholder in `segment.comp.objects` is missing from the compacted `-400000000 - i` map; `FUN_14261a780` called by `AddTransportNetwork` `FUN_14261d470` during `UpdateEngine` on `"Simulation Thread"`.)*

### 3.3 Explanation of Both D-120 Failure Cases (`[STAT]` + `[GAME]` cited)

Because `PrepareTransitions` passes `chunkSize = 1` (`param_4 = 1`) to `ThreadPool::LoopImpl`, **every affected node runs as an independent `"Main Pool"` job**.

1. **Case 1 (D-120 Round 5: 5, 6, 8, 5 assertions for `nc = 5, 6, 8, 5` on plain new roads; tracks pass):**
   - Native street builders populate `BaseNodeConfig::crosswalks` with the negative placeholder IDs of every newly added street segment that has sidewalks and crosswalks (`FUN_140a50b30`, `RVA 0xa50b30`).
   - In `mod/mf3_codec/proposal.lua`, `rebuild_node_configs` remapped `nc.entity` and `lc.segment0`/`lc.segment1` through `node_map`/`edge_map`, **but copied `mc.crosswalks` verbatim (`copy_plain(mc.crosswalks)`) without remapping through `edge_map`**.
   - When edges were renumbered (`-1..-M`), every new road node's `crosswalks` still contained the host tool's unremapped negative segment IDs (e.g., colliding or shifted IDs absent from `segEntity2Index`), so every single node job in `nodeConfigsToAdd` asserted once at `map_util.h:22` (`5, 6, 8, 5` assertions for `nc = 5, 6, 8, 5`).
   - **Tracks pass** because track builds emit no `BaseNodeConfig` (`nodeConfigsToAdd` is empty and track nodes have no ECS `BaseNodeConfig`), so `GetBaseNodeConfig` returns `nullptr` and `GetOrMakeLanes` never enters the `crosswalks` loop.

2. **Case 2 (D-120 Round 6: road starting at an existing node AND demolition fail with 1 assertion each even with new-node configs dropped):**
   - `mod/mf3_codec/refs.lua` registered reference slots for `nc.entity` and `lc.segment0`/`lc.segment1`, **but never registered or translated `nc.comp.crosswalks`**.
   - When a road starts at an existing node `E` (or when a segment incident to `E` is demolished), the native tool re-adds an updated `BaseNodeConfig` for `E` whose `crosswalks` contains positive existing segment IDs from the **sender's** ECS (and, for a new road branch, negative segment IDs).
   - Even when new-node configs were dropped (`dropnew_renum`, `dropnew_native`) or native negative IDs were kept (`full_native`, `dropnew_native`), the receiver's entity IDs for earlier session-built roads differed from the sender's (shifted by 5 or 26 in D-119). `E`'s untranslated `crosswalks` therefore contained a sender segment ID absent from the receiver's `segEntity2Index` for `E`, causing **exactly one `map_util.h:22` assertion** (on the single touched existing node `E`).
   - **Secondary trigger for the same assertion:** If an existing segment `S_old` incident to `E` is removed (demolition or split) and `E` is omitted from **both** `nodeConfigsToRemove` and `nodeConfigsToAdd`, `ProposalStreetGraph::GetBaseNodeConfig(E)` falls through to `E`'s **existing ECS `BaseNodeConfig`**, whose `crosswalks` still contains `S_old` — which is no longer in `segEntity2Index` -> `map_util.h:22`.

---

## 4. Node Configurations (`BaseNodeConfig`)

### 4.1 Layout and Required References (`[STAT]`)

From `FUN_14177f330` (`RVA 0x177f330`) and `FUN_140a4f030` (`RVA 0xa4f030`), `ecs::component::BaseNodeConfig` (`0x78` B) wrapped in `CompAndEntity<BaseNodeConfig>` (`0x80` B) has:

| Offset | Field | Type | ID / Validity Contract |
| :--- | :--- | :--- | :--- |
| `+0x00` | `comp.laneConnections` | `std::vector<LaneConnection>` (`0x14` B/elem) | `segment0` and `segment1` must each be an incident street segment ID of `entity` in the post-proposal `ProposalStreetGraph` (negative placeholder in `addedSegments`, or positive surviving segment). Checked in `GetOrMakeLanes` (`StreetShapeFactory.cpp:191,195`). |
| `+0x18` | `comp.crosswalks` | `absl::flat_hash_set<ecs::Entity>` (`0x30` B) | Every element must be an incident street segment ID of `entity` in the post-proposal `ProposalStreetGraph` (negative placeholder in `addedSegments`, or positive surviving segment). Checked in `GetOrMakeLanes` (`map_util.h:22`). |
| `+0x48` | `comp.doubleSlipSwitch` | `bool` | Used for track switches. |
| `+0x4c` | `comp.trafficLightPreference` | `TrafficLightPreference` (`int32`) | `YES = 0, NO = 1, AUTO = 2`. |
| `+0x50` | `comp.trafficLightConfig` | `TrafficLightConfig` (`0x20` B) | Cleared in `FUN_140a51ad0` when `userModifiedTrafficLightStates == false`. |
| `+0x70` | `comp.userModifiedTrafficLightStates` | `bool` | Preserves custom traffic-light states across ID remap when `true`. |
| `+0x78` | `entity` | `ecs::Entity` (`int32`) | Negative placeholder in `addedNodes` OR positive existing surviving `BaseNode` ID. Must **not** be in `removedNodes` (`ProposalStreetGraph::GetBaseNodeConfig` asserts `!ContainsEntity(removedNodes, entity)`). |

### 4.2 Lookup Precedence and Engine Derivation (`[STAT]`)

`ProposalStreetGraph::GetBaseNodeConfig(entity)` (`FUN_140a4f030`, `RVA 0xa4f030`) resolves in strict order:
1. Asserts `entity` is not in `removedNodes` (`ProposalStreetGraph.cpp:152`).
2. Scans `nodeConfigsToAdd` (`+0x60`) for `entry.entity == entity` -> returns `&entry.comp`.
3. Scans `nodeConfigsToRemove` (`+0x78`) for `id == entity` -> returns `nullptr`.
4. If `entity < 0` -> returns `nullptr`.
5. Otherwise (`entity >= 0`), returns existing ECS `ecs::component::BaseNodeConfig*` if present, else `nullptr`.

Whenever `GetBaseNodeConfig` returns **`nullptr`**:
- For a **new node** not listed in `nodeConfigsToAdd`,
- For an **existing node** listed in `nodeConfigsToRemove` and not re-added in `nodeConfigsToAdd`, or
- For an existing node lacking `BaseNodeConfig` in ECS,

`GetOrMakeLanes` (`FUN_14260a600`) **derives** default lane connections (`FUN_14260ba40`) and default crosswalks (from each incident street template's crosswalk flag and sidewalk bit) on the fly, and `FUN_14260b700` defaults `trafficLightPreference` to `AUTO (2)` with no custom `trafficLightConfig`. **`street_util::UpdateEngine` (`FUN_14261e7b0`) never writes a derived `BaseNodeConfig` into ECS**: the node simply stays without a `BaseNodeConfig` component and continues to derive dynamically on future rebuilds.

### 4.3 ECS Mutation Assertions and New-Node Validity (`[STAT]`)

In `street_util::UpdateEngine` (`FUN_14261e7b0`):
1. `nodeConfigsToRemove` (`lines 289–301`): asserts `ent.GetId() >= 0` (`construction_util_engine.cpp:176`) and calls `ecs::Engine::PostRemoveComponent<BaseNodeConfig>` (`FUN_142be5090` -> `FUN_142be4ca0`), which asserts **`it != components.end()`** (`Engine.cpp:693`). Listing a node without `BaseNodeConfig` crashes.
2. `nodeConfigsToAdd` (`lines 330–331`):
   - `FUN_14261e4a0` (`RVA 0x261e4a0`) remaps `entry.entity` through `old2newIds` (converting negative node placeholders to newly allocated real IDs), then calls `FUN_140a51ad0` (`RVA 0xa51ad0`), which remaps `laneConnections` (`segment0`, `segment1`, deduplicating entries) and rebuilds `crosswalks` with remapped segment IDs.
   - `FUN_14261c4a0` (`RVA 0x261c4a0`) asserts `entity >= 0` (`construction_util_engine.cpp:196`) and calls `ecs::Engine::AddComponent<BaseNodeConfig>`, which asserts **`Find(components, compTypeIndex) == components.end()`** (`Engine.h:202`). Re-adding a config to an existing node that already has `BaseNodeConfig` without listing it in `nodeConfigsToRemove` crashes.

**Is sending a configuration for a new node ever valid?** **Yes** `[STAT]`. Native street tools always populate `nodeConfigsToAdd` for new street nodes (`FUN_140a50b30`), and both `GetOrMakeLanes` and `UpdateEngine` fully support `entity < 0` with negative segment references — **provided every segment ID in `crosswalks` and `laneConnections` matches `addedSegments` (and surviving incident segments)**. When no custom user edits (traffic lights, lane restrictions, crosswalk toggles) need to be preserved, omitting new-node configs is equally valid and avoids carrying placeholder segment references.

---

## 5. Streets Touching Existing Nodes and Segment Splits

### 5.1 Automatic Replacement-Map Computation (`[STAT]`)

In `PreprocessProposal` (`FUN_140a48520`, lines 511–532):
- If `new2oldNodes.empty() && new2oldSegments.empty()` (always true after `scripting::Convert`, since `SimpleStreetProposal` has no map fields), the engine asserts `old2newNodes.empty()` and `old2newSegments.empty()` (`preprocess_proposal.cpp:428,429`) and calls **`FUN_1426241b0` (`RVA 0x26241b0`)**.
- `FUN_1426241b0` automatically computes:
  - **Node maps (`new2oldNodes`, `old2newNodes`):** matches each `addedNode` against `removedNodes` at the same quantized 3D position.
  - **1-to-1 segment replacements (`new2oldSegments`, `old2newSegments`):** matches each `removedSegment` against an `addedSegment` with identical `(position0, position1)` (either orientation) passing `GetDefaultIsValidReplaceSegment`.
  - **1-to-2 segment splits (`FUN_1426241b0`, lines 384–760):** for each `removedSegment` with endpoints `(p0, p1)`, searches for two `addedSegments` `A` (at `p0` -> `M`) and `B` (at `p1` -> `M`) sharing exact floating-point midpoint `M` and both passing `IsValidReplaceSegment`, and inserts `old2newSegments[old] = {A, B}` and `new2oldSegments[A] = new2oldSegments[B] = {old}`.
- If `context.cleanupStreetGraph == true`, `FUN_142625d90` runs `FUN_1426241b0` first, merges eligible degree-2 nodes (`FUN_1426288c0`), and validates map bijectivity via `UpdateProposalMaps` (`FUN_14262b4b0`).

### 5.2 Required Fields for Each Touching Topology (`[STAT]`)

1. **Road starting at an existing node `E` (no existing segment removed):**
   - `nodesToAdd`: new nodes only (do **not** duplicate `E`).
   - `edgesToAdd`: new segment(s) with `comp.node0 = E` (or `node1 = E`), positive existing entity ID.
   - `edgesToRemove`, `nodesToRemove`: empty.
   - `nodeConfigsToRemove` / `nodeConfigsToAdd`:
     - If `E` has `BASE_NODE_CONFIG` in ECS: **must** either (a) put `E` in `nodeConfigsToRemove` and omit `E` from `nodeConfigsToAdd` (engine derives fresh intersection lanes & crosswalks including the new branch), **or** (b) put `E` in `nodeConfigsToRemove` AND provide an updated config for `E` in `nodeConfigsToAdd` with receiver-translated existing segment IDs and proposal-numbered new segment IDs in **both** `laneConnections` and `crosswalks`.
     - *(Caveat if `E` is left out of both `nodeConfigsToRemove` and `nodeConfigsToAdd` while `E` has an existing `BaseNodeConfig`: `GetOrMakeLanes` does not assert because all old `crosswalks`/`laneConnections` still exist, **but** the new branch gets no lane connections at `E` `[STAT]`.)*
   - **Script form (`SimpleProposal`) works:** Yes `[STAT]`.

2. **Splitting an existing segment `S_old (E0 -> E1)` at a new node `M` (1-to-2 split):**
   - `edgesToRemove`: `{ S_old }` (positive existing entity ID).
   - `nodesToRemove`: empty (`E0` and `E1` survive; `ValidateProposal` rejects removing a node if any connected segment is not also removed).
   - `nodesToAdd`: `{ M }` (+ any new branch nodes).
   - `edgesToAdd`: `{ S1 (E0 -> M), S2 (M -> E1) }` (+ any new branch edges), with `position0`/`position1` matching `S_old`'s endpoints and `M`'s exact coordinates so `FUN_1426241b0` derives `old2newSegments[S_old] = { S1, S2 }`.
   - `nodeConfigsToRemove`: every touched surviving endpoint (`E0`, `E1`) that currently has `BASE_NODE_CONFIG` in ECS (**mandatory** — otherwise `E0`/`E1`'s stale ECS `crosswalks` still references removed `S_old`, triggering `map_util.h:22`!).
   - `nodeConfigsToAdd`: optional; if supplied for `E0`/`E1`, must reference `S1`/`S2` (not `S_old`) and receiver-translated surviving segment IDs in both `laneConnections` and `crosswalks`.
   - **Script form (`SimpleProposal`) works:** Yes `[STAT]`.

### 5.3 When Native `api.type.Proposal` Is Strictly Needed (`[STAT]`)

`SimpleProposal` cannot represent — and therefore requires native `api.type.Proposal` (D-121) for:
- **1-to-3+ splits** or **multi-segment merges** with `cleanupStreetGraph = false` (`FUN_1426241b0` only auto-derives 1-to-1 and 1-to-2 segment maps).
- Preserving existing edge-object identities across replaced segments (`new2oldEdgeObjects`, `old2newEdgeObjects`).
- Explicit `streetProposal.frozenNodes` or pre-converted `Proposal::ConstructionEntity` (`frozenNodes`, `segmentsBefore`) for **constructions snapped to existing streets** (because `SimpleProposal`'s `constructionsToAdd` always invokes `MakeProposalAdd`, regenerating the construction's internal streets and causing duplicate base nodes if combined with a snapped street part).
- Fields absent from `SimpleProposal`: `terrain`, `parcelsToRemove`, `segmentTags`, `terrainAlignSkipEdges`.

---

## 6. Placeholder-to-Real Entity ID Allocation (`AddEntity` Order)

### 6.1 Execution Sequence on `"Simulation Thread"` (`[STAT]`)

During `WorldBuildProposal` execution (`FUN_1409e9a80`, `RVA 0x9e9a80`), all ECS mutations execute sequentially on `"Simulation Thread"` inside a single `ScopedModification` (`FUN_142be99c0` .. `FUN_142be9e80`), calling **`construction_builder_util::Apply`** (`FUN_140a02000`, `RVA 0xa02000`). Because `ecs::Engine::RemoveEntity` buffers freed IDs into `m_betweenChanges->removedEntities` until `EndModification` (`docs/re_notes/free_id_queue_40444.md` §2.2), entities removed during the build are **never** popped by `AddEntity` within the same build.

Exact `ecs::Engine::AddEntity` (`RVA 0x2be15a0`) allocation order in `Apply`:

| Phase | Caller (`RVA`) | Entities Allocated | Order Key |
| :--- | :--- | :--- | :--- |
| 1 | `Apply` (`0xa02000`, line 863) | Construction entities (`toAdd.size() - reuseDeque.size()` deficit, if positive) | Count deficit (reuses removed construction IDs from `toRemove` first). |
| 2 | `Apply` (`0xa02000`, line 952 -> `FUN_140a01f60` `0xa01f60`) | Subconstruction / building entities (only when per-kind local reuse deque is empty) | Nested vector order `(constructionIdx, subconstructionIdx)`. |
| 3a | `street_util::UpdateEngine` (`0x261e7b0`) -> **`AddEdgeObjectsToEngine`** (`0x261b630`) | Street/track edge objects (stops, signals, waypoints) | **Strict vector order `edgeObjectsToAdd[0 .. K-1]`** (allocated **before** nodes and segments!). |
| 3b | `UpdateEngine` -> **`AddToEngine` nodes** (`0x261c760`) | Street/track `BaseNode`s | **Strict vector order `addedNodes[0 .. N-1]`**. |
| 3c | `UpdateEngine` -> **`AddToEngine` segments** (`0x261c980`) | Street/track `BaseEdge`s | **Strict vector order `addedSegments[0 .. M-1]`** (after `FUN_14261e200` rewrites negative `node0`/`node1` via `old2newIds`). |
| 3d | `UpdateEngine` -> **`AddParallelStripsToEngine`** (`0x261bc70`) | Parallel strips (`BaseParallelStrip`) | Vector order `parallelProposal.toAdd[0 .. P-1]` (derived by `MakeProposalData`). |
| 3e | `UpdateEngine` -> **`AddRailroadCrossings`** (`0x261c050`) | Railroad crossings | Vector order `railroadCrossingProposal.toAdd[0 .. R-1]` (derived by `MakeProposalData`). |
| 4 | `Apply` (`0xa02000`, line 1280) | New parcels (`parcelsToAdd`) | `std::map` ascending key order. |
| 5 | `Apply` (`0xa02000`, line 1403) | Fallback construction entity (if reuse deque empty) | Vector order `toAdd[0 .. C-1]`. |
| 6 | `Apply` (`0xa02000`, lines 2136, 2402, 2447 -> `FUN_1425f4090`) | `StationGroup` entities | Loop order over affected stations/terminals. |
| 7 | `Apply` (`0xa02000`, line 2248 -> **`ApplyTpNetLinkProposalAdd`** `0xa0f2d0`) | Transport network link entities | Vector order `tpNetLinkProposal.toAdd[0 .. L-1]`. |
| 8 | `EndModification` (`0x2be2b00`) notifications | `OctreeSystem` spatial nodes (`AddEntityNoReplicate` `0x2be1550`) | Dirty-system notification order. |

### 6.2 Is Allocation Order a Pure Function of the Proposal? (`[STAT]`)

- **Placeholder nodes, segments, and edge objects (Phases 3a–3c):** **Yes** — strictly **vector list order** (`edgeObjectsToAdd`, then `addedNodes`, then `addedSegments`). The numeric values of the negative placeholder IDs (e.g., `-1..-M` vs. `-10, -20`) and node/edge geometry have **zero** effect on allocation order; only the array ordering in the proposal matters.
- **Full-build entity IDs:** Determinism of the actual numeric IDs returned by `AddEntity` also requires identical `m_freeIds` state (`docs/re_notes/free_id_queue_40444.md`), identical `cleanupStreetGraph` behavior (which mutates `addedNodes`/`addedSegments` before `Apply`), and deterministic `MakeProposalData`-derived lists (`parallelProposal`, `railroadCrossingProposal`, `parcelsToAdd`, `tpNetLinkProposal`).

---

## 7. Build Shapes and MF3 Variant Mapping

### 7.1 Expected Form per Build Shape (`[STAT]`)

| Build Shape | Single Canonical Form Expected by Engine | Best Matching MF3 Variant (D-120 / D-121) | Notes / Caveats |
| :--- | :--- | :--- | :--- |
| **New road (isolated)** | `SimpleProposal` with disjoint negative IDs (`edges -1..-M`, `nodes -(M+1)..-(M+N)`), valid `laneConfigs` on every street segment, and either (a) no `nodeConfigsToAdd` (engine derives defaults) or (b) `nodeConfigsToAdd` with remapped `laneConnections` **and** `crosswalks`. | **`dropnew_renum`** (or `nonc_renum`) | Matches D-120 Round 6: `dropnew_renum` succeeded on isolated roads because dropping new-node configs bypassed unremapped `crosswalks`. |
| **Road from an existing node `E`** | `SimpleProposal` (or native `Proposal`): `edgesToAdd` referencing positive `E`, `E` in `nodeConfigsToRemove` (iff `E` has ECS `BASE_NODE_CONFIG`), and either (a) omit `E` from `nodeConfigsToAdd` (engine derives fresh intersection) or (b) re-add `E` in `nodeConfigsToAdd` with receiver-translated + remapped `laneConnections` **and** `crosswalks`. | **`nonc_renum`** (current code); **`dropnew_renum`** / **`full_native`** once `crosswalks` is remapped & translated | In D-121 Round 7, `native_noconf` passed because `E` had no removed segment, **but** `native_noconf` skips `nodeConfigsToRemove` when `variant.nc == "none"` (`proposal.lua`), leaving `E`'s old ECS `BaseNodeConfig` without lane connections to the new branch `[STAT]`. `nonc_renum` applies `apply_node_config_guard` (`nodeConfigsToRemove` populated) and lets the engine derive full intersection lanes `[STAT]`. |
| **Split of an existing segment `S_old`** | `SimpleProposal` (1-to-2 split; native `Proposal` only if 1-to-3+ split with `cleanupStreetGraph=false`): `S_old` in `edgesToRemove`, midpoint in `nodesToAdd`, both halves in `edgesToAdd` matching exact endpoint coords (so `FUN_1426241b0` derives `old2newSegments`), surviving endpoints with ECS `BASE_NODE_CONFIG` in `nodeConfigsToRemove`, and either omit their configs (derive) or re-add with updated `laneConnections` + `crosswalks`. | **`nonc_renum`** (current code); **`dropnew_renum`** / **`native_full`** once `crosswalks` is remapped & translated | `native_noconf` / `native_nomaps` are unsafe on splits because omitting `nodeConfigsToRemove` leaves the endpoints' stale ECS `crosswalks` pointing at removed `S_old` -> `map_util.h:22` `[STAT]`. |
| **Demolition of segments** | `api.engine.util.proposal.makeSegmentsRemoveProposal(ids)` (+ `constructionsToRemove` if any). Equivalent `SimpleProposal` is also valid if all connected segments of every removed node are removed and every surviving touched node with ECS `BASE_NODE_CONFIG` is in `nodeConfigsToRemove` (without stale `crosswalks`). | **`engine_removal`** (D-121) | `engine_removal` matches the game's own bulldozer merge logic and avoids carrying any tool `nodeConfigsToAdd` with untranslated `crosswalks`. |
| **Track (new, extending, or split)** | `SimpleProposal` with `roadType = 0` (`TRACK`), disjoint negative IDs, `edgesToRemove` for splits, and empty `nodeConfigsToAdd`/`nodeConfigsToRemove` (except double-slip-switch `BaseNodeConfig` if customized). | **`dropnew_renum`** (or `nonc_renum`) | Tracks have no `BaseNodeConfig` crosswalks, so `GetOrMakeLanes` never hits `map_util.h:22`. |
| **Construction with its own streets (standalone)** | `SimpleProposal` with `constructionsToAdd` only and **empty `streetProposal`** (`MakeProposalAdd` generates all internal nodes, segments, `frozenNodes`, and `segmentsBefore`). | **`dropnew_renum`** (with `filter_construction_street` omitting `streetProposal`) | Sending internal streets alongside `constructionsToAdd` duplicates base nodes because `MakeProposalAdd` regenerates them. |
| **Construction with its own streets (snapped to world)** | **Native `api.type.Proposal`** built from the engine's dry-run conversion (`Proposal.toAdd` = single converted construction with its `frozenNodes`/`segmentsBefore`, `Proposal.streetProposal` = complete snapped street part without duplicate copy). Cannot use `SimpleProposal` because `Convert` calls `MakeProposalAdd` and duplicates the internal streets. | **`STATION_DRY` + `STATION_NATIVE`** (D-121 / D-140) | Must prune the second collision copy from every conversion member (`addedNodes`, `addedSegments`, `nodeConfigsToAdd`, `segmentTags`, `frozenNodes`) and translate/remap `crosswalks` on any kept `nodeConfigsToAdd`. |

### 7.2 Evaluation of MF3 Variants (`[STAT]`)

- **`dropnew_renum`:** Correct disjoint numbering (`edges -1..-M`, `nodes -(M+1)..`), drops new-node configs, keeps existing-node configs. Fails with `map_util.h:22` on existing nodes **solely** because `proposal.lua`/`refs.lua` neither remaps negative IDs nor translates positive IDs in `BaseNodeConfig.crosswalks`.
- **`full_native` / `dropnew_native` / `native_full`:** Preserve the tool's original disjoint negative IDs (avoiding negative-ID drift in `crosswalks`), which is why `full_native` passed on a road touching only save-loaded entities (same IDs on host and join) in D-120 Round 6; they still fail with `map_util.h:22` whenever `crosswalks` contains a positive ID of a session-built segment whose receiver ID differs from the sender's.
- **`native_noconf` / `native_nomaps`:** Skip `nodeConfigsToAdd` **and** `nodeConfigsToRemove` (`if variant.nc ~= "none"` in `proposal.lua`). Safe only when no removed segment is referenced by an existing node's ECS `BaseNodeConfig.crosswalks`; otherwise triggers `map_util.h:22` on the stale ECS config, and when branching from an existing node leaves the new branch disconnected in `laneConnections`.
- **`nonc_renum`:** Sends no `nodeConfigsToAdd` while **still** running `apply_node_config_guard` to populate `nodeConfigsToRemove` for existing nodes with ECS `BASE_NODE_CONFIG`, causing `GetOrMakeLanes` to derive clean lane connections and crosswalks for every touched node. Works for all plain street builds (isolated, branching, 1-to-2 split) at the cost of resetting custom traffic-light/lane settings on touched nodes.

---

## Rules for a Valid Script Form (Lua Encoder Checklist)

Every item below is verified `[STAT]` on build 40444:

1. **Single disjoint negative ID space:**
   - Assign `edgesToAdd` `.entity` sequentially `-1, -2, ..., -M`.
   - Assign `nodesToAdd` `.entity` sequentially `-(M+1), -(M+2), ..., -(M+N)`.
   - Never reuse a negative ID between `nodesToAdd`, `edgesToAdd`, and `edgeObjectsToAdd` (`-400000000 - k`).
   - Preserve exact vector ordering of `edgeObjectsToAdd`, `nodesToAdd`, and `edgesToAdd` across peers so `AddEntity` allocates real IDs in identical order.
2. **Segment completeness:**
   - Set `roadType = 0` (`TRACK`) or `1` (`STREET`).
   - For every street segment (`roadType == 1`), populate non-empty `comp.laneConfigs` (`CreateShapes` asserts `segment.type != 0 || !laneConfigs.empty()`).
   - Set `comp.node0`/`comp.node1` to either a negative placeholder in `nodesToAdd` or a surviving positive `BaseNode` ID.
   - For 1-to-1 replacements and 1-to-2 splits, keep exact `position0`/`position1` matching the removed segment's endpoints and midpoint so `FUN_1426241b0` derives `new2oldSegments`/`old2newSegments`.
3. **Edge objects (`edgeObjectsToAdd`):**
   - Set `eo.edgeEntity` to the exact negative `.entity` of its target segment in `edgesToAdd`, which MUST lie in `[-M, -1]`.
   - In `segment.comp.objects`, reference newly added edge objects as `-400000000 - k` (`0 <= k < #edgeObjectsToAdd`, 0-based) and surviving existing objects by positive ID.
   - Ensure `eo.model` resolves in `ModelRep` and `eo.params.seed` is a number (or omitted so `Convert` inserts `0.0`).
4. **Removals (`nodesToRemove`, `edgesToRemove`, `edgeObjectsToRemove`, `constructionsToRemove`):**
   - Every ID must be a positive existing entity ID (`>= 0`) of the expected component type (`BaseNode`, `BaseEdge`, edge object, `Construction`/`AssetGroup`).
   - For every node in `nodesToRemove`, **all** segments connected to it in `streetSystem.getNode2SegmentMap()` must also be in `edgesToRemove`, and it must not be a frozen node of a surviving construction.
5. **Node configurations (`nodeConfigsToAdd`, `nodeConfigsToRemove`):**
   - Never put a negative ID or a node lacking ECS `BASE_NODE_CONFIG` in `nodeConfigsToRemove`.
   - For every surviving existing node whose incident segments change (segment added, removed, or split) and that has ECS `BASE_NODE_CONFIG`: **always** include it in `nodeConfigsToRemove`.
   - For every entry kept in `nodeConfigsToAdd`:
     - `entity` must be a valid negative ID in `nodesToAdd` or a surviving positive `BaseNode` ID (never in `nodesToRemove`, and if existing with `BASE_NODE_CONFIG`, also listed in `nodeConfigsToRemove`).
     - Translate **all positive** segment IDs (sender -> receiver) AND remap **all negative** segment IDs (through `edge_map`) inside **both** `comp.laneConnections` (`segment0`, `segment1`) **and** `comp.crosswalks`.
     - Every segment ID in `crosswalks` and `laneConnections` must be an incident street segment of `entity` in the post-proposal graph; drop any removed segment ID.
   - Alternatively, omit `nodeConfigsToAdd` for uncustomized nodes (while keeping `nodeConfigsToRemove` for touched existing nodes with `BASE_NODE_CONFIG`) so `GetOrMakeLanes` derives default lanes and crosswalks automatically.
6. **Constructions (`constructionsToAdd`):**
   - For standalone new constructions in `SimpleProposal`, leave `streetProposal` empty so `MakeProposalAdd` does not collide with duplicate street nodes.
   - For constructions snapped to existing world streets, do **not** use `SimpleProposal` with both `constructionsToAdd` and `streetProposal`; use the dry-run conversion + native `api.type.Proposal` route.
7. **Context & threading:**
   - Always supply an explicit `api.type.Context` with valid `player` (omitting `context` defaults `player = -1`).
   - Invoke `makeWorldBuildProposalCmd` on the Main/UI Thread (`guiUpdate`) rather than off-thread `Sim Pool` workers (D-116).

---

## Runtime Target Resolution Notes (Build-40444 Documentation Only)

Per `AGENTS.md` §2.3, no code is modified here and RVAs above are build-40444 documentation only. If any function analyzed here is ever needed as a diagnostic or runtime hook target, the following string/call-graph anchors resolve with exact `count == 1` in build 40444 (`[STAT]`):

- `scripting::Convert` (`RVA 0x10d9570`): exact string `"eo.edgeEntity.GetId() < 0 && eo.edgeEntity.GetId() >= -(int)result.proposal.addedSegments.size()"` -> 1 xref -> 1 enclosing `.pdata` function.
- `scripting::ValidateProposal` (`RVA 0x10daca0`): exact string `"Entity {} (nodesToRemove) must also remove all connected segments ({})"` -> 2 xrefs, both in 1 unique enclosing `.pdata` function.
- `construction_builder_util::PreprocessProposal` (`RVA 0xa48520`): exact string `"streetProposal.old2newNodes.empty()"` -> 1 xref -> 1 enclosing function.
- `street_util::CreateShapes` (`RVA 0x265f4a0`): exact string `"segment.type != 0 || !segment.comp.laneConfigs.empty()"` -> 1 xref -> 1 enclosing function.
- `StreetShapeFactory::PrepareTransitions` (`RVA 0x260c7d0`): exact string `"nodes.size() == node2TransitionAndEdges.size()"` -> 1 xref -> 1 enclosing function.
- `` `anonymous-namespace'::GetOrMakeLanes`` (`RVA 0x260a600`): exact string `"false && \"lc.segment0 not found\""` -> 1 xref -> 1 enclosing function.
- `street_util::ProposalStreetGraph::GetBaseNodeConfig` (`RVA 0xa4f030`): exact string `"street_util::ProposalStreetGraph::GetBaseNodeConfig"` -> 1 xref -> 1 enclosing function.
- `street_util::UpdateEngine` (`RVA 0x261e7b0`): exact string `"parallelShapesResult.modelInstanceLists.size() == parallelProposal.toAdd.size()"` -> 1 xref -> 1 enclosing function.
- `construction_builder_util::Apply` (`RVA 0xa02000`): exact string `"constructionEntitiesToReuse.size() >= proposal.toAdd.size()"` -> 1 xref -> 1 enclosing function.

---

## Not Established

- **Exact `GetDefaultIsValidReplaceSegment` predicate criteria (`not established`):** Checked `FUN_1426241b0` and `FUN_142625d90` (which constructs the `std::function` wrapper for `GetDefaultIsValidReplaceSegment`), confirming both 1-to-1 and 1-to-2 segment matching call it; the body of the inner lambda (`<lambda_3>`) was not decompiled to enumerate every geometric/type tolerance it checks (e.g., whether changing `roadType` or `streetType` rejects a 1-to-2 split).
- **Exact floating-point tolerance in `FUN_1426241b0` endpoint matching (`not established`):** Checked `FUN_1426241b0` lines 127–155 and 215–393: node matching quantizes positions by `DAT_1436c8a68` (value not read from `.rdata`), and segment endpoint matching uses exact `float` equality (`==`) on `position0`/`position1` in the `local_bb8` hash map. Whether `segment.comp.position0`/`position1` are recomputed from `node0`/`node1` before `FUN_1426241b0` or read verbatim from the proposal was not checked.
- **`StreetShapeFactory::CreateSegmentShape` (`FUN_142607700`) direct calls to `GetOrMakeLanes` (`not established` for D-120 count):** Verified `[STAT]` that `CreateSegmentShape` also calls `GetOrMakeLanes` twice (for `node0` and `node1` of a segment), after `PrepareTransitions`. Because `PrepareTransitions` already fails and throws on the first `"Main Pool"` pass when `crosswalks` is stale, `CreateSegmentShape` is not reached in those D-120 failures; whether any case bypasses `PrepareTransitions` and fails inside `CreateSegmentShape` was not tested in-game `[TO VERIFY]`.
- **In-game verification of `crosswalks` remapping & translation (`[TO VERIFY]`):** Static analysis proves `GetOrMakeLanes` asserts `map_util.h:22` on stale `BaseNodeConfig.crosswalks` and that `proposal.lua`/`refs.lua` omit `crosswalks` remapping/translation. Confirming in-game that remapping/translating `crosswalks` eliminates all `map_util.h:22` assertions on roads, branching roads, splits, and demolitions without introducing secondary assertions remains `[TO VERIFY]`.
- **Determinism of `OctreeSystem::EntityAdded` and `MakeProposalData`-derived lists across peers (`[TO VERIFY]`):** Verified `[STAT]` that `UpdateEngine` allocates edge objects, nodes, and segments in strict proposal vector order, and `Apply` allocates parcels in `std::map` order and `tpNetLink`s in vector order. Whether any `MakeProposalData` helper populates `parallelProposal.toAdd` or `railroadCrossingProposal.toAdd` from an unordered hash container (whose iteration order could vary across runs) was not audited exhaustively.
