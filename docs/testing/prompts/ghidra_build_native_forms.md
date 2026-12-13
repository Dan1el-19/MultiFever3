# Prompt for a local Ghidra session: construction conversion, removal proposals and dry run versus command (type 52)

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/build_native_forms_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md). Run it after [`ghidra_build_script_form.md`](ghidra_build_script_form.md) or in the same session; the two notes share the conversion path.

## Why

Three parts of the type-52 replay rest on tricks copied in idea from MPFever, not on facts about the engine:

- **Station attached to the network (D-121, D-140, D-141):** the engine's own conversion of a construction into its street part is obtained by sending a build command with the construction twice (a guaranteed collision, so nothing is built) and reading `res.proposal` in the callback. The conversion then carries the street part twice, so D-140 drops every node at an already seen position and prunes every id-keyed member. Whether a refused command's `res.proposal` is the converted form, and whether the engine has a direct conversion, is not known.
- **Demolition (D-121):** a pure removal is replayed with `api.engine.util.proposal.makeSegmentsRemoveProposal(ids)`, with count checks and an `rmOnly` filter when the engine removes more than the tool did.
- **Dry run versus command (D-133, D-137, D-153):** `makeProposalData` can return a clean result for a build that the executed command then refuses (`Kolizja`, `Umieść na lądzie`); `makeProposalData` refuses a native `Proposal` (`SimpleProposal expected, got Proposal`), so the station is priced from two separate dry runs.

## Anchors (strings, not addresses)

- Error texts the game shows: `Kolizja`, `Umieść na lądzie`, `Za duża pochyłość`, `Budowa niemożliwa`, `duplicate base nodes`, `ProposalData error` (find their English resource keys or the strings in the exe).
- Lua names: `makeProposalData`, `makeWorldBuildProposalCmd`, `makeSegmentsRemoveProposal`, `api.type.Proposal`, `ConstructionEntity`, the `Context` fields (`checkTerrainAlignment`, `cleanupStreetGraph`, `gatherBuildings`, `gatherFields`, `player`, refundable list, refund time, cost mode, `playerInitiated`).
- Native names: `construction_builder_util::MakeTpNetLinkProposal`, `CreateConstructionData`, `construction_util::CheckTerrainAlignmentCollision` (listed in `docs/re_notes/thread_pools_40444.md` section 3.3), `UI::ConstructionBuilder`, `UI::StreetBuilder`, the bulldozer tool (callers of `CommandList::Add`, `docs/re_notes/missing_cmd_types_40444.md`).

## Done when

The note says how the engine turns a construction into its street part and whether that conversion can be called directly and deterministically, how the bulldozer tool builds a removal, which checks run only at command execution and not in `makeProposalData`, and what the command's `context` and the byte without a getter carry. Each item with [STAT] / [HIPOTEZA] marks, everything else as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Reply to me in Polish, short, no preamble; write the note in English (the repository is public). Mark every fact [STAT], [HIPOTEZA], [DO WERYFIKACJI], or "nie ustalono"/"not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/re_notes/command_layer_40444.md section 4, docs/re_notes/missing_cmd_types_40444.md (type 52 row), docs/DECISIONS.md D-121, D-137, D-140, D-141, D-153, and docs/re_notes/build_script_form_40444.md if it exists. MPFever notes in docs/re_notes/prior_art_mpfever_feverlink.md are a MAP only (other builds); take nothing from FeverLink3 or SwiftFever.
Repo rules: no hard-coded addresses, offsets or AOB in code; targets by assertion strings, RTTI names, imports and function shape, every step of a runtime method with EXACTLY ONE result. RVAs only as documentation of build 40444.
Result: one Markdown file docs/re_notes/build_native_forms_40444.md in the style of docs/re_notes/free_id_queue_40444.md: a table "question / result / mark", one section per question, a section "What the replay should send" (per build shape), a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short English description. Do NOT write code.

1. Construction to street part: when UI::ConstructionBuilder (or the command) builds a construction that snaps to the network, which function produces the construction's own nodes and segments and the stretch to the existing network (MakeTpNetLinkProposal? CreateConstructionData?), what are its inputs (construction file, params, transform, the street proposal of the tool) and is it a pure function of them (no RNG, no thread-order dependence)?
2. Is that conversion reachable from Lua without sending a command (an api.engine.util.proposal function, makeProposalData with some flag, the ProposalData result)? If not, what exactly does the callback of a REFUSED build command return in res.proposal: the converted proposal, the input, or a partial state? Why does a command with the construction twice return the street part twice (our observation: 38 nodes, 36 segments for a station whose part is 19 and 18)?
3. Frozen nodes and segmentsBefore of a construction: what they mean to the engine, who fills them in the tool, and what the replay must send so that the engine regenerates the station's entrance node instead of duplicating it (D-120 round 6: a kept stretch made the station vanish).
4. Removal: how the bulldozer tool builds its proposal (edgesToRemove, nodesToRemove, constructionsToRemove, town buildings along a street), what makeSegmentsRemoveProposal adds on top (orphan nodes, node configurations, buildings), and with which context flags. Is the engine's result a pure function of the removed ids and the world state?
5. Dry run versus command: list the checks that the executed command runs and makeProposalData does not (land/water placement, collision with buildings when gatherBuildings is set, terrain alignment, slope), and the error strings each produces. Why can makeProposalData return no message for a road that the command then refuses with Kolizja or "Umieść na lądzie"? Is there a dry-run path that runs the same checks as the command?
6. makeProposalData refuses a native Proposal ("SimpleProposal expected, got Proposal"): is there another function that evaluates a native Proposal (costs, errors) without building it?
7. The command's context (WorldBuildProposal +0x358) and the byte at +0x3d2 without a getter: every field, who sets it in the build tools, and which fields change what the command builds or charges (playerInitiated, refundable list, refund time, cost mode, gatherBuildings, gatherFields, cleanupStreetGraph, checkTerrainAlignment). Which of them must the replay copy from the builder to get the same result?
```
