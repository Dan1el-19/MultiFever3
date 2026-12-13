# Prompt for a local Ghidra session: the script form of a type-52 build (`scripting::Convert`, `map_util.h:22`)

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/build_script_form_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md).

## Why

The replay of a type-52 build (`WorldBuildProposal`) on the other peer is rebuilt in Lua with `api.cmd.makeWorldBuildProposalCmd` from a `SimpleProposal`. Which form the engine accepts was never read from the binary; it was found by trial in the game:

- D-116 and D-117 found two rules from the binary (lane configurations must not be empty; nodes and edges share one `boundingVolumes` map in `street_util::CreateShapes`, so their negative ids must be disjoint).
- D-120 and D-121 then made the receiver try up to eight variants in order (`dropnew_renum`, `full_native`, `dropnew_native`, the native forms, `nonc_renum`) because roads failed in the join's factory call with one `map_util.h:22` assertion on a `Main Pool` thread per entry of `nodeConfigsToAdd`, and roads that start at an existing node failed in every script variant. The first variant the factory accepts is sent.

Trying variants is a workaround: it depends on the factory throwing without side effects, it hides which assumption is true, and a variant accepted by the factory can still be refused or built differently by the engine. The root fix is one script form derived from the rules the engine applies. That needs the validation and conversion path from the Lua factory to the native `Proposal`.

## Anchors (strings, not addresses)

- Assertion texts with file names: `map_util.h` (line 22), `proposal_util.cpp` (line 189: `eo.edgeEntity.GetId() < 0 && eo.edgeEntity.GetId() >= -(int)addedSegments.size()`), `construction_util_street.cpp` (lines 1496 and 1502, `pr.second`), `lane_config_util.cpp` (line 157, `!laneConfigs.empty()`).
- Names: `scripting::Convert`, `street_util::CreateShapes`, `makeWorldBuildProposalCmd`, the Lua usertype names `SimpleProposal`, `SimpleStreetProposal`, `NodeConfig`, `BaseEdge` (registered in `RegisterUsertypesTransport`, see D-116).
- Known facts to build on: `docs/re_notes/command_layer_40444.md` section 4, `docs/DECISIONS.md` D-116, D-117, D-120, D-121.

## Done when

The note states, with [STAT] / [HIPOTEZA] marks, the complete set of rules a `SimpleProposal` must satisfy to be converted and built (ids, node configurations, frozen nodes, references to existing entities), names the function and the map behind `map_util.h:22`, and says which of the D-120/D-121 variants (if any) is the form the engine expects for each build shape. Everything not established is written as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Reply to me in Polish, short, no preamble; write the note in English (the repository is public). Mark every fact [STAT] (from decompilation/disassembly), [HIPOTEZA], [DO WERYFIKACJI], or "nie ustalono"/"not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/spike_40444.md sections 7-9 (how targets were found), docs/re_notes/command_layer_40444.md section 4, docs/DECISIONS.md D-116, D-117, D-120, D-121, docs/re_notes/prior_art_mpfever_feverlink.md section 2 (MPFever as a MAP of what to look for; its addresses belong to other builds; take nothing from FeverLink3 or SwiftFever).
Repo rules: no hard-coded addresses, offsets or AOB in code; any target is described by assertion strings, RTTI names, imports and function shape, and every step of a runtime method must give EXACTLY ONE result in the exe. Give RVAs only as documentation of build 40444.
Result: one Markdown file docs/re_notes/build_script_form_40444.md in the style of docs/re_notes/free_id_queue_40444.md: a table "question / result / mark", one section per question, a section "Rules for a valid script form" (a checklist a Lua encoder can follow), a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short English description. Do NOT write code.

1. The path from Lua api.cmd.makeWorldBuildProposalCmd(SimpleProposal, context, ignoreErrors) to the native WorldBuildProposal command: which functions run in order (factory, scripting::Convert, any validation), on which thread, and which of them can throw (the Lua side sees "Unknown exception" or a factory failure).
2. scripting::Convert (proposal_util.cpp): every assertion and check it makes on streetProposal (nodesToAdd, edgesToAdd, edgeObjectsToAdd, nodesToRemove, edgesToRemove, edgeObjectsToRemove, nodeConfigsToAdd, nodeConfigsToRemove, frozenNodes, the new2old/old2new maps) and on constructionsToAdd/ToRemove (segmentsBefore, frozenNodes). For each id field: must it be negative (placeholder), positive (existing entity), an index (0-based into which list), and in which range. Are node and edge placeholders one id space or two (D-117 says CreateShapes needs them disjoint)?
3. map_util.h:22: what the assertion checks (a map lookup that must find a key? an emplace that must succeed?), which function asserts it on the "Main Pool" threads during a build, which map is looked up and with which key. Our evidence (D-120): one assertion per entry of nodeConfigsToAdd when the configurations of NEW nodes are sent; a track with no node configurations passes; a road that starts at an existing node fails even with no configuration of new nodes. Explain both cases from the code.
4. Node configurations: what a NodeConfig entry must refer to (a node id, existing or placeholder; segment ids inside its lane connections, existing or placeholder), when the engine derives a configuration itself (for a new node, for an existing node whose configuration is in nodeConfigsToRemove), and whether sending a configuration for a new node is ever valid.
5. A street that touches existing nodes (starts at a node of an earlier road, splits an existing segment): which fields the engine requires (the removed segment, the old2new/new2old maps, nodeConfigsToRemove for the touched node) and in which form; is there a script form that works, or does it need the native api.type.Proposal (D-121 sends that)?
6. Placeholder to real id: when the command executes, where are the real entity ids for the placeholder nodes and segments allocated (ecs::Engine::AddEntity callers, see docs/re_notes/free_id_queue_40444.md section 6.1), and in which order (by placeholder id, by list order, by geometry)? Is the order a pure function of the proposal?
7. For each build shape (new road, road from an existing node, split of a segment, demolition of segments, track, construction with its own streets), name the single form the engine expects, or say which of our variants matches it: dropnew_renum, full_native, dropnew_native, native_full, native_noconf, native_nomaps, nonc_renum (definitions in D-120 and D-121).
```
