# Native Build, Removal, Dry-Run, and Context Analysis — Build 40444 (GOG)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64 Windows, `image_base = 0x140000000`)
- **SHA-256:** `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`
- **Method:** Static, read-only reverse engineering in Ghidra 12.2 (no game execution, no binary modification, no runtime code in this branch).
- **Context:** [`docs/re_notes/command_layer_40444.md`](command_layer_40444.md) §4, [`docs/re_notes/missing_cmd_types_40444.md`](missing_cmd_types_40444.md) (type 52 `WorldBuildProposal`), [`docs/DECISIONS.md`](../DECISIONS.md) (D-121, D-137, D-140, D-141, D-153), [`docs/re_notes/prior_art_mpfever_feverlink.md`](prior_art_mpfever_feverlink.md) (map only), and `docs/re_notes/build_script_form_40444.md` (PR #132; not present on `main` at the time of writing).
- **Note on RVAs:** All RVAs and byte offsets below are documentation of build 40444 only. Runtime code must never hardcode addresses, offsets, or AOB patterns; runtime resolution targets must resolve by assertion/log strings, RTTI descriptors, imports, and function shape with `count == 1`.
- **Epistemic markers:** `[STAT]` (verified directly in disassembly/decompilation), `[HYPOTHESIS]` (inferred without complete static proof), `[TO VERIFY]` (requires in-game check), `not established` (checked locations listed explicitly).

---

## Summary Table

| # | Question | Result | Mark |
| :--- | :--- | :--- | :--- |
| 1 | Function producing construction street part + stretch, inputs, purity/determinism | `construction_builder_util::MakeProposalAdd` (`RVA 0xa3dc80`) -> `MakeStreetProposal` (`RVA 0xa3ef60`) (+ `CutStreetProposalForIntersect` `RVA 0xa3a450`). Pure function of toolkit/world graph, `ConstructionDesc`, `ConstructionResult`, `transf`, `snapNodes`, incoming `Proposal`, and `autoConnect`; zero RNG, zero thread-pool dispatches. Snapping aligns `transf` + populates `snapNodes` instead of generating an extra stretch segment; `CreateConstructionData` and `MakeTpNetLinkProposal` run later in `CreateProposalDataImpl`. | `[STAT]` |
| 2 | Lua reachability without sending a command; refused command `res.proposal`; why doubling returns 38/36 | **No** `api.engine.util.proposal` function converts an arbitrary new construction into a returned `Proposal`, `makeProposalData` destroys its local `Proposal`, and `api.type.Command` exposes no getters. `api.cmd.makeWorldBuildProposalCmd` stores the full converted + preprocessed native `Proposal` at `WorldBuildProposal + 0x00`; when refused (`ApplyProposal` skipped), `res.proposal` returns that complete native `Proposal`. Placing the same construction twice loops `MakeProposalAdd` twice on the same accumulating `Proposal`, appending its 19 nodes and 18 segments twice (38/36). | `[STAT]` |
| 3 | `frozenNodes` & `segmentsBefore` meaning, writers, and replay requirements vs D-120 round 6 | `MakeStreetProposal` pushes the 0-based `addedNodes` index of every non-free construction node to both `ConstructionProposal.frozenNodes` (`toAdd[k] + 0xce0`) and `StreetProposal.frozenNodes` (`+0x1d0`), preventing `CleanupStreetGraph` from merging/deleting construction nodes. `MakeProposalAdd` sets `segmentsBefore = (int)proposal.addedSegments.size()` before appending construction segments; `CalcNodeId` indexes `addedSegments` from `segmentsBefore`. Passing both the scripted stretch endpoint and `constructionsToAdd` with empty `snapNodes` regenerates the entrance node at the same position (`Can not build due to duplicate base nodes`). Replay must send `addedNodes` with the entrance node once and `toAdd[k]` with aligned `segmentsBefore`/`frozenNodes`. | `[STAT]` |
| 4 | `UI::Bulldozer` vs `makeSegmentsRemoveProposal` / `createProposalRemove`; context flags & purity | `StreetBulldozerAction` calls the **exact same** `RemoveEdge` loop + `street_util::FinishProposal` (`RVA 0x2613a10`) as `makeSegmentsRemoveProposal` (`RVA 0x2614b30`), plus `cleanupStreetGraph = true`. `BuildingBulldozerAction` calls the **exact same** `MakeProposalRemove` (`RVA 0xa3e960`) as `createProposalRemove` (`RVA 0x2533fc0`) with `terrainCostFactor = 0.0f` and `cleanupStreetGraph = false`. `FinishProposal` deterministically removes orphaned nodes, updates `nodeConfigs`, and appends roadside town buildings/parcels to `toRemove`; zero RNG, single-threaded. | `[STAT]` |
| 5 | Dry run (`makeProposalData`) vs command (`WorldBuildProposal`); cause of D-137 & D-133 | `makeProposalData` runs BOTH `PreprocessProposal` (preserving errors) and `CreateProposalData` — every check the command runs plus `"Too Much Incline"` and `"Place on Water"`. **`ErrorState` (`0x50` B) has three vectors: `messages` (`+0x08`), `infos` (`+0x20`), and `warnings` (`+0x38`).** `"Place on Land"` / `"Place on Shoreline"` / `"Place on Water"` are emitted into **`errorState.infos`**, NOT `errorState.messages`; `WorldBuildProposal::Apply` refuses if `messages` OR `infos` is non-empty. `mf3_auto_agent.lua` ignored `errorState.infos`. `makeProposalData(sp, ctx)` with matching `Context` and checking `critical`, `messages`, and `infos` IS the command-matching dry run. | `[STAT]` |
| 6 | Lua dry run for a native `Proposal` | **None exists.** `makeProposalData` strictly rejects native `Proposal` (`"SimpleProposal expected, got Proposal"`), and no other `api.engine.util.proposal` export returns `ProposalData` for an arbitrary native `Proposal`. | `[STAT]` |
| 7 | `Context` (`+0x358`, `0x78` B) and command byte `+0x3d2` (`playerInitiated`) | Complete `0x78`-byte `Context` layout mapped. Geometry/removal/error-changing fields: `gatherBuildings`, `gatherFields`, `cleanupStreetGraph`, `extendProposalRedoPillars`, `historicBuildingError`, `checkMainConnection` (cleared to `0` by `MakeWorldBuildProposalCmd`). Cost-changing fields: `player`, `refundableEntities`, `terrainCostFactor` (no Lua binding), `refundTimeout` (no Lua binding), `refundFactor` (no Lua binding), `noEdgeObjectReplacementCredit` (no Lua binding), `withCostRep`. `+0x3d2` is `playerInitiated` (no Lua getter; forwarded only to `onPreBuildProposal`/`onPostBuildProposal` events; zero effect on C++ geometry or costs). Read site for `+0x08` (`checkTerrainAlignment`) `not established`. | `[STAT]` / `not established` |

---

## 1. Question 1: Construction to Street Part

### 1.1 Construction Script Evaluation and Tool Snapping
- `[STAT]` `UI::ConstructionBuilder::UpdateConstruction` (`RVA 0x51fb10`, `ConstructionBuilder.cpp`) evaluates the `.con`/`.metacon` script via `RVA 0x516ac0` using the template parameters, `seed = *param_5 % 0x7fffffff`, `sizeFactor`, and resolved slot modules (`RVA 0x2c5b310` / `RVA 0x8f5f20`), outputting a `ConstructionResult`.
- `[STAT]` Tool proposal construction runs in `UI::ConstructionBuilder::Step` (`RVA 0x51d7d0`) -> `Step::<lambda_3>` (`RVA 0x515970`) -> `UI::`anonymous-namespace`::CreateProposalAddConstruction` (`RVA 0x518ef0`).
- `[STAT]` When snapping a construction whose snap node has `edgeCount == 1`, `CreateProposalAddConstruction` calls `RVA 0x514b70` / `RVA 0xa3c720` to snap the endpoint onto an existing world node or edge, adjusting `transf` and populating `snapNodes` (`std::unordered_map<int, std::pair<ecs::Entity, float>>`), then calls `RVA 0xa383d0` -> `construction_builder_util::MakeProposalAdd` (`RVA 0xa3dc80`).
- `[STAT]` `UI::ConstructionBuilder` does **not** synthesize an extra "stretch" edge between an existing network node and the station. The "stretch" used in automated tests (`mod/mf3_bridge/content/mf3_auto_agent.lua`) is a scripted track segment created separately in `SimpleStreetProposal` in front of the placed construction (`segmentsBefore = 1`).

### 1.2 `MakeProposalAdd` and `MakeStreetProposal`
- `[STAT]` **`construction_builder_util::MakeProposalAdd`** (`RVA 0xa3dc80`, `make_proposal.cpp`) produces a construction's street geometry and registers its `ConstructionProposal`:
  - **Inputs:** `(stk, desc, ConstructionResult, transf, snapNodes, name, playerEntity, Proposal& result, bool autoConnect)`.
  - Sets `segmentsBefore = (int)result.addedSegments.size()` before appending the construction's segments.
  - Calls **`construction_builder_util::`anonymous-namespace`::MakeStreetProposal`** (`RVA 0xa3ef60`, `make_proposal.cpp`):
    1. Transforms construction `edgeLists` nodes and tangents by `transf`.
    2. Replaces snapped endpoints using `snapNodes` (`RVA 0x610260`).
    3. Merges the transformed segments and nodes into `result.streetProposal` via `RVA 0x264e960` (the core shared with `street_util::MakeProposal` `RVA 0x264de10`).
    4. When `autoConnect == true` and the proposal has no removals, edge objects, or frozen nodes, runs **`CutStreetProposalForIntersect`** (`RVA 0xa3a450`), splitting intersected existing world edges via `std::map` of split parameters (`t`) and using `std::unordered_map` strictly for lookup.
    5. Populates `ConstructionProposal.frozenNodes` and `StreetProposal.frozenNodes` (§3).
  - Appends construction `edgeObjects` referencing `segmentsBefore + eo.edge` with placeholder entities `-400000000 - idx`, then appends the completed `ConstructionProposal` to `result.toAdd`.

### 1.3 Roles of `CreateConstructionData` and `MakeTpNetLinkProposal`
- `[STAT]` Neither `CreateConstructionData` nor `MakeTpNetLinkProposal` generates the construction's street/track `addedNodes` or `addedSegments`. Both execute later inside `CreateProposalDataImpl` (`RVA 0xa28980`) after the `Proposal` is already formed:
  - `construction_builder_util::CreateConstructionData` (`RVA 0xa25da0`) constructs subconstruction models, colliders, terrain alignments, and bounding volumes (dispatching parallel jobs through `ThreadPool::Enqueue` `RVA 0xa1a990`).
  - `construction_builder_util::MakeTpNetLinkProposal` (`RVA 0xa11bf0`, `con_builder_util_network.cpp`) builds transport-network lane/terminal links (`TpNetLinkProposal`).

### 1.4 Script Conversion (`scripting::Convert`) and Purity
- `[STAT]` `scripting::Convert` (`RVA 0x10d9570`, `proposal_util.cpp`) initializes `Proposal.streetProposal` from `SimpleProposal.streetProposal` and iterates `SimpleProposal.constructionsToAdd`, calling `MakeProposalAdd` (`RVA 0xa3dc80`) with an empty `snapNodes` map and `autoConnect = true`, followed by `scripting::ValidateProposal` (`RVA 0x10daca0`).
- `[STAT]` **RNG in `scripting::Convert`:** A local `std::minstd_rand` is seeded from `RVA 0x2a9cf0(stk + 0x18)` (world time/tick) **only** inside the auto-module branch (`*(char*)(conEntity + 0xbd) != 0`).
- `[STAT]` **Purity / determinism of `MakeProposalAdd` and `MakeStreetProposal`:** Exhaustive callee inspection of `MakeProposalAdd` (85 direct call sites) and `MakeStreetProposal` (99 direct call sites) shows single-threaded execution, zero RNG calls, and zero thread-pool dispatches. Both functions are pure functions of their inputs (`StreetToolkit`/world street graph, `ConstructionDesc`, `ConstructionResult`, `transf`, `snapNodes`, incoming `Proposal`, `autoConnect`).
- `[STAT]` **Runtime resolution anchors:**
  - `"construction_builder_util::MakeProposalAdd"` in `.rdata` (`RVA 0x3748118`) -> 1 xref -> `RVA 0xa3dc80` (`count == 1`).
  - `MakeProposalAdd`'s unique call to the street builder at `RVA 0xa3de1c` -> `MakeStreetProposal` (`RVA 0xa3ef60`, `count == 1`).

---

## 2. Question 2: Lua Reachability and Refused Build Command Callback

### 2.1 `api.engine.util.proposal` Exports and `makeProposalData`
- `[STAT]` The Lua table `api.engine.util.proposal` (`RVA 0x2559600`, strings `RVA 0x37b3420..0x37b36b0`) binds exactly 23 functions: `makeProposalData`, `makeRailroadCrossingProposal`, `makeSignalTypeProposal`, `makeIndustrySpawnProposal`, `makeSegmentsRemoveProposal`, `createProposalRemove`, `createIndustryProposal`, `createBridgeOrTunnelProposal`, `createTrafficLightProposal`, `createDoubleSlipSwitchProposal`, `getBridgeOrTunnelRelatedRevisions`, `didBridgeOrTunnelRelatedRevisionsChange`, `createProposalReplaceConstruction`, `makeReforestationProposal`, `refreshConstruction`, `replaceSegment`, `checkProposalConnectsNodes`, `makeIndustryExtendProposal`, `createSubconstructionLotList`, `getConstructionArea`, `getStripInfo`, `isBridge`, `isTunnel`.
- `[STAT]` None of these exports accepts a new `SimpleProposal` or `ConstructionEntity` and returns a native `Proposal`:
  - `makeProposalData` (`RVA 0x25083a0` -> `RVA 0x2533280`) takes `(SimpleProposal, Context?)`, converts on the stack via `scripting::Convert` -> `PreprocessProposal` -> `CreateProposalData`, returns `std::optional<ProposalData>`, and destroys the local native `Proposal` upon return.
  - `ProposalData` (`RVA 0x37afd90..0x37aff10`) exposes no `proposal` field (`costs`, `errorState`, `entities`, `collisionInfo`, `warnings`/`terrainPreview*`, etc.).
  - `createProposalReplaceConstruction` (`RVA 0x2535090` -> `RVA 0x24dd6f0` -> `RVA 0xa39bd0`) requires an existing `ecs::component::Construction` entity.
  - `createIndustryProposal`, `makeIndustrySpawnProposal`, `makeIndustryExtendProposal`, and `refreshConstruction` are restricted to industry generation/extension or construction file refresh.
- `[STAT]` `api.type.Command` (`RVA 0x13dbab0`) binds only `.new`; no field getters exist to read `WorldBuildProposal.proposal` from Lua after calling `api.cmd.makeWorldBuildProposalCmd`.

### 2.2 What `res.proposal` Returns on a Refused Command
- `[STAT]` `api.cmd.makeWorldBuildProposalCmd` (`RVA 0xe358f0`) runs `scripting::Convert` (`SimpleProposal -> Proposal`), immediately runs `PreprocessProposal` (`RVA 0xa48520`) in place on that `Proposal` (discarding `PreprocessProposal`'s `ErrorState`), and stores the resulting complete converted and preprocessed native `Proposal` in `WorldBuildProposal + 0x00` (`MakeWorldBuildProposalCmd` `RVA 0x9f7180`).
- `[STAT]` During command execution (`RVA 0x9e9a80`), `CreateProposalData` (`RVA 0xa287f0`) evaluates `WorldBuildProposal + 0x00` without mutating it. If `ErrorState` is non-blocking failure (`critical != 0` or `!ErrorState::Empty()`, and not cleared by `ignoreErrors && !critical`), `ApplyProposal` (`RVA 0xa02000`) is skipped, the command callback receives `(res, false)`, and `res.proposal` exposes the **complete converted and preprocessed native `Proposal`** built by `makeWorldBuildProposalCmd` (neither the raw `SimpleProposal` input nor a partial state).

### 2.3 Why Sending the Construction Twice Doubles Nodes and Segments
- `[STAT]` When `SimpleProposal.constructionsToAdd` contains the same construction twice, `scripting::Convert` loops over the vector in order and calls `MakeProposalAdd` (`RVA 0xa3dc80`) twice on the same accumulating `Proposal`. Each pass appends all 19 nodes, all 18 segments, `segmentTags`, `nodeConfigsToAdd`, `frozenNodes`, and one `ConstructionProposal` entry in `toAdd` (`segmentsBefore = 0` on pass 1; `segmentsBefore = 18` on pass 2), yielding 38 added nodes and 36 added segments. Both copies collide in `CreateProposalData`, guaranteeing command refusal while returning the converted street and construction structures in `res.proposal`.

---

## 3. Question 3: `frozenNodes` and `segmentsBefore`

### 3.1 Engine Semantics and Populating Functions
- `[STAT]` `MakeStreetProposal` (`RVA 0xa3ef60`) records `idx = (int)streetProposal.addedNodes.size()` prior to appending the construction's nodes. For each node in the construction's `edgeLists` that is not marked as a free/non-frozen node, it appends the 0-based index `idx` to **both** `ConstructionProposal.frozenNodes` (`toAdd[k] + 0xce0`) and `StreetProposal.frozenNodes` (`+0x1d0`), advancing `idx` per node.
- `[STAT]` `MakeProposalAdd` (`RVA 0xa3dc80`) writes `toAdd[k].segmentsBefore = (int)proposal.addedSegments.size()` before appending the construction's segments.
- `[STAT]` Downstream engine usage:
  - `PreprocessProposal` (`RVA 0xa48520`) gathers all `toAdd[*].frozenNodes` into a flat hash set and passes it to `CleanupStreetGraph` (`RVA 0x2625d90`) so frozen construction nodes are protected from merging or removal during graph cleanup.
  - `CreateProposalDataImpl` (`RVA 0xa28980`) translates `toAdd[k].frozenNodes` 0-based indices into entity IDs via `addedNodes[idx].entity`.
  - `CalcNodeId` (`RVA 0xa24d80`) and `RVA 0xa24d00` index into `addedSegments` starting at `toAdd[k].segmentsBefore` and assert that resolved terminal nodes appear in `frozenNodes`.

### 3.2 Duplicate Base Nodes and Why a Kept Stretch Broke the Station (D-120 Round 6)
- `[STAT]` `RVA 0x265aee0` (`"Can not build due to duplicate base nodes: addedNodes {} and {} are both at position {}"`) rejects a proposal whenever either (1) two entries in `addedNodes` occupy the same position or (2) an entry in `addedNodes` coincides (within `DAT_1436c9c0c` tolerance) with an existing unremoved `BaseNode` in the world octree.
- `[STAT]` When replay sent a `SimpleProposal` containing both the scripted stretch (ending at the station's entrance coordinate) and `constructionsToAdd`, `scripting::Convert` invoked `MakeProposalAdd` with empty `snapNodes`. That regenerated the station's entrance node at the stretch endpoint's position, triggering duplicate base nodes (and making the station vanish or fail depending on pruning in D-120 round 6).
- `[STAT]` **What replay must send (`STATION_NATIVE`):** In a native `Proposal`, replay must place:
  1. `StreetProposal.addedNodes` and `StreetProposal.addedSegments` with the connecting entrance node appearing **once** (shared by both the stretch segment and the station's entrance segment).
  2. Each converted `toAdd[k]` entry once (dropping the collision duplicate), with `segmentsBefore` equal to the number of `addedSegments` before construction `k`'s segments and `frozenNodes` listing the 0-based indices in `addedNodes` of construction `k`'s frozen nodes (matching `StreetProposal.frozenNodes`).

---

## 4. Question 4: Demolition (`UI::Bulldozer` vs Lua Removal Helpers)

### 4.1 `UI::Bulldozer` Dispatch and Action Types
- `[STAT]` `UI::Bulldozer` (`Bulldozer.cpp`, `RVA 0x4d2fb0`; `UI::Bulldozer::Apply` `RVA 0x4d4b30`; context setup `RVA 0x4c8420`) dispatches to seven `UI::BulldozerAction` subclasses. The core gameplay actions operate as follows:
  1. **`StreetBulldozerAction`** (`RVA 0x5f3620` -> `RVA 0x2613820`, `construction_util_bulldozer.cpp`):
     - Collects edge IDs in the UI action first (single hovered edge, BFS chain up to 20 edges when shift/precision mode is off, or all incident edges of a clicked `BaseNode` via `RVA 0x2614960`).
     - Calls `RVA 0x2613820`: loops `RemoveEdge` (`RVA 0xa53620` -> `RVA 0xa53660(stk, graph, edgeId, prop, /*removeEdgeObjects=*/1, /*markEndpointForCheck=*/1)`), runs `street_util::FinishProposal` (`RVA 0x2613a10`), sets `context.cleanupStreetGraph = true` (`+0x0a = 1`), and runs `PreprocessProposal` + `CreateProposalData`.
  2. **`BuildingBulldozerAction`** (`RVA 0x5ebf90` -> `RVA 0x5ebd50`):
     - Resolves the owning `ecs::component::Construction` entity (`RVA 0xb57600`).
     - Calls `RVA 0xa38990` -> **`construction_builder_util::MakeProposalRemove`** (`RVA 0xa3e960`, `make_proposal.cpp`), which removes every edge in `construction.frozenEdges` (`RVA 0xa53620`), moves orphaned endpoint `BaseNode`s to `removedNodes` (tracking non-orphaned endpoints in a secondary vector), and appends the construction entity to `proposal.toRemove`.
     - Sets `context + 0x04 = 0.0f` (`terrainCostFactor = 0`) and leaves `cleanupStreetGraph = false`, then runs `PreprocessProposal` + `CreateProposalData`.
  3. **`StreetTerminalBulldozerAction`** (`RVA 0x5f5110`):
     - Calls `street_util::MakeRemoveEdgeObjectsProposal` (`RVA 0x266c0b0`), then `PreprocessProposal` + `CreateProposalData`.
  4. **`AssetBulldozerAction`** (`RVA 0x5eab30`):
     - Rebuilds remaining non-removed models of the `AssetGroup` (`RVA 0xa38550`), sets `ignoreErrors = true` (`result + 0x10 = 1`), then runs `PreprocessProposal` + `CreateProposalData`.
  5. **`TownBulldozerAction`** (`RVA 0x5f5e40` -> `RVA 0x5f73b0` -> `RVA 0x5f7cd0`):
     - Calls `RVA 0x2614b30` (`makeSegmentsRemoveProposal`) on the town's street edges, appends town building constructions and asset groups to `toRemove`, sets `context + 0x04 = 0.0f`, and runs `PreprocessProposal` + `CreateProposalData`.

### 4.2 Exact Equivalence With `makeSegmentsRemoveProposal` and `createProposalRemove`
- `[STAT]` **`api.engine.util.proposal.makeSegmentsRemoveProposal(edgesToRemove)` (`RVA 0x2614b30`) executes the exact same `RemoveEdge` (`RVA 0xa53620`) loop + `street_util::FinishProposal` (`RVA 0x2613a10`) sequence as `UI::StreetBulldozerAction` (`RVA 0x2613820`).** The only differences are:
  - Chain expansion (up to 20 edges) is performed inside `UI::StreetBulldozerAction` before calling `RVA 0x2613820`, so `makeSegmentsRemoveProposal` operates only on the exact `edgeIds` passed to it.
  - `makeSegmentsRemoveProposal` does not run `PreprocessProposal` (because `api.cmd.makeWorldBuildProposalCmd` runs `PreprocessProposal` automatically) and takes no `Context`.
- `[STAT]` **`api.engine.util.proposal.createProposalRemove(entity, ctx)` (`RVA 0x2509170` -> `RVA 0x2533fc0`) executes the exact same `construction_builder_util::MakeProposalRemove` (`RVA 0xa38990` -> `RVA 0xa3e960`) + `PreprocessProposal` path as `UI::BuildingBulldozerAction` (`RVA 0x5ebd50`).**

### 4.3 What `RemoveEdge` and `FinishProposal` Add on Top of `edgesToRemove`
- `[STAT]` **`RemoveEdge` (`RVA 0xa53660`)**: Adds **exactly one** `SegmentAndEntity` per existing edge via `street_util::MakeSegmentAndEntity` (`RVA 0x2665350`, copying `BaseEdge`, `BaseEdgeStreet` if street, `PlayerOwned`, `TickEpoch`, and bridge/tunnel metadata), copies `BaseEdge.objects` into `removedEdgeObjects` (`param_6 = 1`), and updates node adjacency checks (`RVA 0xa51030` / `RVA 0xa53870`) on both endpoints (`param_7 = 1`). It never adds extra edges to `removedSegments`.
- `[STAT]` **`street_util::FinishProposal` (`RVA 0x2613a10`)**:
  1. Builds a `std::map<ecs::Entity, int>` counting how many incident edges of each touched endpoint node are removed.
  2. For each endpoint where `removedCount == totalIncidentEdges`, fetches the `BaseNode` and adds a `NodeAndEntity` to `removedNodes`.
  3. For each surviving endpoint with remaining `incidentEdges > 1`, inspects `BaseParallelStrip` references (`RVA 0xa9d2a0`) and updates/removes `nodeConfigs` (`RVA 0xa554d0`).
  4. Queries parcels (`RVA 0xaf0ea0`) and town buildings (`RVA 0x935d20`) adjacent to every removed edge and appends owning construction entities (`RVA 0xb57600`) to `proposal.toRemove`.

### 4.4 `UI::Bulldozer` Context Flags and Purity
- `[STAT]` `UI::Bulldozer` constructs its `Context` (`RVA 0x4c8420`) with: `gatherBuildings = false`, `gatherFields = true`, `checkTerrainAlignment = false`, `checkMainConnection = true` (cleared to `false` by `MakeWorldBuildProposalCmd`), `cleanupStreetGraph = false` (overridden to `true` in `StreetBulldozerAction`), `player`, `refundTimeout` (`bulldozeRefundTimeOut`), `refundFactor` (`bulldozeRefundFactor`), and `refundableEntities`. Commands are sent with `withCostRep = true`, `ignoreErrors = result+0x10` (`false` except `AssetBulldozerAction`), `playerInitiated = true`, and `doDust = false` (`RVA 0x4d4b30`).
- `[STAT]` **Purity / determinism:** Both `makeSegmentsRemoveProposal` (`RemoveEdge` + `FinishProposal`) and `createProposalRemove` (`MakeProposalRemove`) are single-threaded and use zero RNG. `FinishProposal` iterates `std::map<ecs::Entity, int>` (sorted by ID) for `removedNodes`/`nodeConfigs`, and hashes integer `ecs::Entity` keys deterministically in `std::unordered_set`/`phmap::flat_hash_map`; given identical removed IDs and world state across peers, both produce identical removals.
- `[STAT]` **Runtime resolution anchors:**
  - `"street_util::`anonymous-namespace'::FinishProposal"` (`RVA 0x37bd2a8`) -> 2 xrefs -> `RVA 0x2613a10` (`count == 1`).
  - `"construction_builder_util::MakeProposalRemove"` (`RVA 0x37481d8`) -> 1 xref -> `RVA 0xa3e960` (`count == 1`).

---

## 5. Question 5: Dry Run (`makeProposalData`) vs Command (`WorldBuildProposal`)

### 5.1 Three Error String Vectors in `ErrorState`
- `[STAT]` `construction_builder_util::ErrorState` (`0x50` bytes at `ProposalData + 0x570` / `WorldBuildProposal + 0x948`) binds four Lua properties (`RVA 0x22de450`, `RVA 0x22e16a0..0x22e171f`):
  - `+0x00` **`critical`** (`bool`)
  - `+0x08` **`messages`** (`std::vector<std::string>`, pushed by `RVA 0x4d4a50`):
    - `"Collision"` (`ProcessTerrainAlignment` `RVA 0xa304b0` / `RVA 0xa23110`)
    - `"Too Much Incline"` (`PopulateFieldsAndBuildingsRemovedByCollision` `RVA 0xa45af0`)
    - `"Bridge Pillar Collision"` (`CreateParallelProposalAndShapes` `RVA 0xa277f0`)
    - `"Construction Not Possible"` (`CreateAndCheckStreetGraphAndShapes` `RVA 0xa44cd0`, `CreateParallelProposalAndShapes` `RVA 0xa277f0`)
    - `"Empty Construction"`, `"Empty Subconstruction"` (`CreateProposalDataImpl` `RVA 0xa28980`)
    - `"Depot Contains Vehicles"`, `"Incoming Vehicle"`/`"Incoming Vehicles"`, `"Vehicle in the Way"` (`CreateProposalDataImpl` `RVA 0xa28980`)
    - `"Historic Building Will Be Removed"` when `ctx + 0x02 != 0` (`CreateProposalDataImpl` `RVA 0xa28980`)
    - `"Unexpected parcel on a segment"`, `"Unexpected building on a parcel"`
  - `+0x20` **`infos`** (`std::vector<std::string>`, pushed by `RVA 0xa0f1f0`):
    - **`"Place on Land"`** (`ProcessTerrainAlignment` `RVA 0xa304b0` / `RVA 0xa23110`, when `RVA 0xa22640` detects overlap with an `ecs::component::WaterMesh` entity)
    - **`"Place on Shoreline"`** (`ProcessTerrainAlignment` `RVA 0xa304b0` / `RVA 0xa23110` and `CreateProposalDataImpl` `WaterCollisionGridWrapper` `RVA 0xa28980`)
    - **`"Place on Water"`** (`PopulateFieldsAndBuildingsRemovedByCollision` `RVA 0xa45af0`)
  - `+0x38` **`warnings`** (`std::vector<std::string>`, pushed by `RVA 0x5bebe0`):
    - `"{number} Building Will Be Removed"`, `"{number} Field Will Be Removed"`, `"{number} Module Will Be Removed"`, `"{number} Building Will Be Moved"`, `"Main Connection Will Be Interrupted"`, `"Replacing Existing"`, `"Historic Building Will Be Removed"` (when `ctx + 0x02 == 0`).

### 5.2 Pipeline Comparison and Why `makeProposalData` Missed `"Umieść na lądzie"` / `Kolizja`
- `[STAT]` **`WorldBuildProposal::Apply` (`RVA 0x9e9a80`):** Runs `CreateProposalData` (`RVA 0xa287f0`) with an empty initial `ErrorState` (`PreprocessProposal`'s `ErrorState` was discarded in `makeWorldBuildProposalCmd`). Before execution, if `ignoreErrors && !critical`, `RVA 0x4d57c0` clears `ErrorState`. Otherwise it logs every string in **both** `messages` (`+0x08`) **and** `infos` (`+0x20`) via `"ProposalData error: {}"` and refuses if `critical != 0` or `!ErrorState::Empty()` (`RVA 0x4d59b0`, returning `messages.empty() && infos.empty()`). `warnings` never refuses.
- `[STAT]` **`makeProposalData` (`RVA 0x2533280`):** Runs `scripting::Convert` -> `PreprocessProposal` (preserving its `ErrorState`) -> `CreateProposalData` (merging `PreprocessProposal`'s `ErrorState`). Thus `makeProposalData` runs **every** check executed by `WorldBuildProposal` plus `PreprocessProposal`'s `"Too Much Incline"` and `"Place on Water"` checks.
- `[STAT]` **Why D-137 saw `check_messages=0` and the command refused with `"Umieść na lądzie"` (`"Place on Land"`):**
  - `"Place on Land"` (and `"Place on Shoreline"`, `"Place on Water"`) IS emitted by `makeProposalData`, but into **`errorState.infos` (`+0x20`)**, not `errorState.messages` (`+0x08`).
  - `mf3_auto_agent.lua`'s `engine_check` only inspected `errorState.critical` and `errorState.messages`, so `es.infos` went completely unread.
- `[STAT]` **Why `Kolizja` (`"Collision"`) occurred after a dry run (D-133):**
  - Prior to D-133, `engine_check` only gated on `es.critical` while `"Collision"` sets `critical = false` and populates `es.messages`. In addition, if `Context` differs between dry run and command (for example `gatherBuildings = true` moves town buildings into `toRemove` as a warning instead of emitting `"Collision"`), or if world state changes between check and execution, results can differ.
- `[STAT]` **Command-matching dry-run path:** For `SimpleProposal`, `api.engine.util.proposal.makeProposalData(sp, ctx)` with the command's exact `Context` and checking **`es.critical`, `es.messages`, and `es.infos`** matches every refusal condition of `WorldBuildProposal`.

---

## 6. Question 6: Evaluating a Native `Proposal` Without Building

- `[STAT]` `makeProposalData` (`RVA 0x25083a0` -> `RVA 0x2520230`) decodes its first argument via `RVA 0x20241c0`, which accepts only `SimpleProposal` and throws `"SimpleProposal expected, got Proposal"` on a native `Proposal`.
- `[STAT]` Audit of all 38 callers of `CreateProposalData` (`RVA 0xa287f0`) shows only three functions in `api.engine.util.proposal` (`RVA 0x253....`):
  1. `RVA 0x2533280` (`makeProposalData`, `SimpleProposal` only).
  2. `RVA 0x25344e0` (modifies one segment's bridge/tunnel state, returns `Proposal`, discards `ProposalData`).
  3. `RVA 0x2534850` -> `RVA 0x25bdd00` (signal / traffic-light / railroad-crossing helper, returns `Proposal`, discards `ProposalData`).
- `[STAT]` **Result:** No Lua function evaluates costs or `ErrorState` for an arbitrary native `Proposal` without sending a `WorldBuildProposal` command.

---

## 7. Question 7: `WorldBuildProposal` Context (`+0x358`) and Command Flags (`+0x3d0..+0x3d2`, `+0x9b0`)

### 7.1 `construction_builder_util::Context` Layout (`0x78` Bytes)
- `[STAT]` Layout verified from `RVA 0x22de450` (Lua bindings at `RVA 0x22e0727..0x22e07fa`), `MakeWorldBuildProposalCmd` (`RVA 0x9f7180`), `PreprocessProposal` (`RVA 0xa48520`), `CreateProposalDataImpl` (`RVA 0xa28980`), `CalcCosts` (`RVA 0xa17330`), and `RVA 0xa18b40`:

| Offset | Type | Lua field / Name | Default | Effect on build / error / cost | Mark |
| :--- | :--- | :--- | :--- | :--- | :--- |
| `+0x00` | `bool` | `gatherBuildings` | `false` | Moves colliding town buildings into `toRemove` (+ warning) instead of `"Collision"`. **Changes geometry/removals.** | `[STAT]` |
| `+0x01` | `bool` | `gatherFields` | `true` | Moves colliding farm fields into `toRemove` (+ warning) instead of `"Collision"`. **Changes geometry/removals.** | `[STAT]` |
| `+0x02` | `bool` | (no Lua binding) | `false` | Promotes `"Historic Building Will Be Removed"` from `warnings` to blocking `messages`. | `[STAT]` |
| `+0x04` | `float` | `terrainCostFactor` (unnamed) | `1.0f` | Scales terrain raise/lower cost in `CalcCosts`; set to `0.0f` by `BuildingBulldozerAction` and `TownBulldozerAction`. **Changes cost.** | `[STAT]` |
| `+0x08` | `bool` | `checkTerrainAlignment` | `false` | Set `true` by street/construction builders, `false` by bulldozer. No read site found in audited proposal pipeline (§9). | `[STAT]` / `not established` |
| `+0x09` | `bool` | `checkMainConnection` (unnamed) | `true` | Emits `"Main Connection Will Be Interrupted"` warning; **cleared to `false` by `MakeWorldBuildProposalCmd`**. | `[STAT]` |
| `+0x0a` | `bool` | `cleanupStreetGraph` | `false` | Runs `CleanupStreetGraph` (`RVA 0x2625d90`) in `PreprocessProposal`, protecting `toAdd[*].frozenNodes`. **Changes street graph.** | `[STAT]` |
| `+0x0c` | `float` | `refundTimeout` (unnamed) | `0.0f` | `bulldozeRefundTimeOut` seconds (`RVA 0xa18b40` checks `now - buildTime < round(refundTimeout * 5.0f)`). **Changes refund & demolition terrain cost.** | `[STAT]` |
| `+0x10` | `float` | `refundFactor` (unnamed) | `0.75f` | `bulldozeRefundFactor` for refundable removals and `old2newSegments` replacement credits. **Changes cost/refund.** | `[STAT]` |
| `+0x14` | `ecs::Entity` | `player` | `-1` | Company charged/credited in `journalEntries` (skipped if `< 0`). **Changes balance.** | `[STAT]` |
| `+0x18..+0x57` | `std::unordered_map` | `refundableEntities` | empty | `(Entity, int) -> (Revision, int)` map of recently built entities eligible for refund within `refundTimeout`. **Changes cost/refund.** | `[STAT]` |
| `+0x58` | `bool` | (no Lua binding) | `false` | Early exit on first error during validation (`abortOnError`). | `[STAT]` |
| `+0x59` | `bool` | (no Lua binding) | `false` | Disables edge-object replacement cost credit in `CalcCosts`. | `[STAT]` |
| `+0x5a` | `bool` | `extendProposalRedoPillars` | `false` | In `CreateAndCheckStreetGraphAndShapes`, pulls colliding parallel-strip segments and re-runs shapes; set `true` by `UI::StreetBuilder`. **Changes geometry.** | `[STAT]` |
| `+0x60` | `ProposalCache*` | (no Lua binding) | `nullptr` | **Cleared to `nullptr` by `MakeWorldBuildProposalCmd`.** | `[STAT]` |
| `+0x68..+0x77` | `shared_ptr<atomic<bool>>` | (no Lua binding) | empty | Async UI cancellation token checked via `RVA 0xa20e70`. | `[STAT]` |

### 7.2 Command-Level Flags on `WorldBuildProposal` (`RVA 0x9f7180` / `RVA 0x9e9a80`)
- `[STAT]` `+0x3d0` `withCostRep` (`bool`): when `false`, passes null `CostRep*` to `CreateProposalData` (terrain and street build costs become 0).
- `[STAT]` `+0x3d1` `ignoreErrors` (`bool`): when `true` and `!errorState.critical`, clears `messages`, `infos`, and `warnings` (`RVA 0x4d57c0`) before checking refusal.
- `[STAT]` **`+0x3d2` `playerInitiated` (`bool`, no Lua getter):** set from the 4th argument of `api.cmd.makeWorldBuildProposalCmd(proposal, ctx, ignoreErrors, playerInitiated)`. Only passed to `onPreBuildProposal` and `onPostBuildProposal` script events (`RVA 0x9e9a80`); it has zero effect on C++ geometry, validation, or costs.
- `[STAT]` `+0x9b0` `doDust` (`bool`): visual dust effect only on apply.

### 7.3 Builder Defaults and Fields Replay Must Copy
- `[STAT]` Builder defaults:
  - `UI::ConstructionBuilder` (`RVA 0x51c4b0`): `gatherBuildings = gatherFields = !skipCollision`, `checkTerrainAlignment = true`, `cleanupStreetGraph = true`, `extendProposalRedoPillars = false`, `player = company`.
  - `UI::StreetBuilder` (`RVA 0x57f3e0`): `gatherBuildings = true`, `gatherFields = true`, `checkTerrainAlignment = true`, `cleanupStreetGraph = true`, `extendProposalRedoPillars = true`, `player = company`.
  - `UI::Bulldozer` (`RVA 0x4c8420`): `gatherBuildings = false`, `gatherFields = true`, `checkTerrainAlignment = false`, `cleanupStreetGraph = false` (`true` in `StreetBulldozerAction`), `extendProposalRedoPillars = false`, `terrainCostFactor = 0.0f` (in `BuildingBulldozerAction` and `TownBulldozerAction`).
- `[STAT]` **Required replay copies:** Replay must copy `player`, `gatherBuildings`, `gatherFields`, `cleanupStreetGraph`, `extendProposalRedoPillars` (plus `ignoreErrors` and `playerInitiated` for script events). Note that `terrainCostFactor`, `refundTimeout`, and `refundFactor` are not Lua-writable, so exact money matching across peers relies on separate cost-difference booking (D-153).

---

## 8. What the Replay Should Send (Per Build Shape)

1. **Standalone street or track (no removals):** Either `SimpleProposal` or native `Proposal`, copying `player`, `gatherBuildings`, `gatherFields`, `cleanupStreetGraph`, `extendProposalRedoPillars`.
2. **Street replacement / split / upgrade (`edgesToRemove` non-empty, no constructions added):** Native `Proposal` with `removedSegments` generated from `makeSegmentsRemoveProposal(edgesToRemove)` (1:1 `SegmentAndEntity` entries for each requested edge), `removedNodes` built directly from captured `nodesToRemove` via `api.engine.getComponent(e, BASE_NODE)`, `nodeConfigs` (with `crosswalks` handled per PR #132), and builder's context (`cleanupStreetGraph = false` for MPFever native street builds, or builder's context).
3. **Construction snapped to network (`STATION_NATIVE`):** Native `Proposal` with `toAdd[k]` taken from the refused two-construction command's `res.proposal.toAdd` (`MakeProposalAdd` is not reachable from Lua directly without a command), `addedNodes` / `addedSegments` containing the entrance node **once** (shared by stretch and station), `segmentsBefore` equal to the number of preceding `addedSegments`, and `frozenNodes` matching the construction's 0-based `addedNodes` indices in both `toAdd[k].frozenNodes` and `StreetProposal.frozenNodes`.
4. **Street demolition (`UI::StreetBulldozerAction`):** Native `Proposal` returned by `api.engine.util.proposal.makeSegmentsRemoveProposal(edgesToRemove)` (exact same engine path as the tool), with any additional captured `constructionsToRemove` merged without duplicates into `toRemove`, and bulldozer context (`cleanupStreetGraph = true`, `gatherBuildings = false`, `gatherFields = true`, `checkTerrainAlignment = false`, `player`).
5. **Construction demolition (`UI::BuildingBulldozerAction`, station / depot / building):** Native `Proposal` returned by `api.engine.util.proposal.createProposalRemove(entity, ctx)` (exact same engine path as the tool), with bulldozer context (`cleanupStreetGraph = false`, `gatherBuildings = false`, `gatherFields = true`, `checkTerrainAlignment = false`, `player`).
6. **Edge-object / asset / town demolition:** `StreetTerminalBulldozerAction` (`MakeRemoveEdgeObjectsProposal`, not exported to `api.engine.util.proposal`), `AssetBulldozerAction` (`ignoreErrors = true`), and `TownBulldozerAction` (`makeSegmentsRemoveProposal` + town `toRemove`) have no dedicated replay builders yet and keep their fallback/current paths.
7. **Planner dry runs (`mf3_auto_agent.lua`):** `api.engine.util.proposal.makeProposalData(sp, ctx)` checking `errorState.critical`, `errorState.messages`, **and `errorState.infos`** (catches `"Place on Land"`, `"Place on Shoreline"`, `"Place on Water"` before sending).

---

## 9. Not Established

- **Read site for `Context::checkTerrainAlignment` (`Context + 0x08`):** `not established`. Checked every access to the `Context*` parameter in `PreprocessProposal` (`RVA 0xa48520`), `PopulateFieldsAndBuildingsRemovedByCollision` (`RVA 0xa45af0`), `CreateProposalDataImpl` (`RVA 0xa28980`), `ProcessTerrainAlignment` (`RVA 0xa304b0`), `CreateAndCheckStreetGraphAndShapes` (`RVA 0xa44cd0`), `CreateParallelProposalAndShapes` (`RVA 0xa277f0`), `CreateConstructionData` (`RVA 0xa25da0`), and `FUN_140a326f0` (`RVA 0xa326f0`); none of them reads `+0x08`. Whether a helper outside those functions (or only Lua/UI logic) reads `checkTerrainAlignment` was not established.
- **Full sub-helper internals of `UI::AssetBulldozerAction` and `UI::TownBulldozerAction`:** `not established` beyond their top-level dispatch, `makeSegmentsRemoveProposal`/`RVA 0xa38550` calls, `toRemove` appends, `ignoreErrors`/`terrainCostFactor` flags, and `PreprocessProposal` + `CreateProposalData` invocations.
- **Exact cost delta from non-Lua-writable `Context` fields (`terrainCostFactor`, `refundTimeout`, `refundFactor`):** Tracked separately under build pricing (D-153).
- **Live game confirmation of `createProposalRemove` replay and `errorState.infos` on build 40444:** `[TO VERIFY]` in game.
