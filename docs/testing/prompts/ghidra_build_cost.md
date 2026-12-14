# Prompt for a local Ghidra session: how a build is priced and when a demolition is refunded

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/build_cost_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md).

## Why

The two peers charge a different amount for the same replayed build, so the balances diverge (round 7 of the tree mode: host -1.00 million, join -2.11 million after demolitions and a road through buildings; D-121). [HYPOTHESIS, from MPFever's documentation] the builder's game refunds the demolition of something its player has just built and the replaying game pays the full removal. The current fix is a correction, not a cause:

- **D-123:** the builder's cost travels with the build and the replaying game books the difference with `api.cmd.makeJournalBookAssetCmd`; the booking command, its sign and the journal category are unverified on build 40444.
- **D-126:** the entry follows MPFever's journal form, and nothing is booked when the engine priced a build but the balance did not move (a mod that makes building free); that test assumes the balance read in the command's callback already includes the charge.
- **D-153:** the scripted station is priced as the sum of two separate dry runs [HYPOTHESIS: the engine prices the tool form as that sum].

If the price is a function of the command's own data (for example the `Context` refundable list and refund time that the builder's tool fills), the replay can send that data and both games charge the same amount with no booking. That needs the pricing path.

## Anchors (strings, not addresses)

- Fields: `ProposalData.costs`, `WorldBuildProposal.withCostRep`, `resultProposalData`, the `Context` fields refundable list, refund time and cost mode (`docs/re_notes/prior_art_mpfever_feverlink.md` section 2), `CostRep` (`docs/re_notes/command_layer_40444.md` section 3).
- Lua names: `api.cmd.makeJournalBookAssetCmd`, `api.type.JournalEntry`, `JournalEntry.Type.CONSTRUCTION`, `JournalEntry.Construction`.
- Mods that make building free (for example `urbangames_no_costs`): find which game setting or multiplier they change.

## Done when

The note describes how the engine computes the cost of a build and of a removal, what makes a removal cheaper on one game than on another, which command data carries it, and how a journal booking changes the balance. Each item with [STAT] / [HIPOTEZA] marks, everything else as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Reply to me in Polish, short, no preamble; write the note in English (the repository is public). Mark every fact [STAT], [HIPOTEZA], [DO WERYFIKACJI], or "nie ustalono"/"not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/re_notes/command_layer_40444.md sections 3 and 4, docs/DECISIONS.md D-121 (round 7 balances), D-123, D-126, D-153, and docs/re_notes/build_native_forms_40444.md question 7 if it exists. MPFever notes in docs/re_notes/prior_art_mpfever_feverlink.md are a MAP only; take nothing from FeverLink3 or SwiftFever.
Repo rules: no hard-coded addresses, offsets or AOB in code; targets by assertion strings, RTTI names, imports and function shape, every step of a runtime method with EXACTLY ONE result. RVAs only as documentation of build 40444.
Result: one Markdown file docs/re_notes/build_cost_40444.md in the style of docs/re_notes/free_id_queue_40444.md: a table "question / result / mark", one section per question, a section "What the replay must send to be charged the same", a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short English description. Do NOT write code.

1. Where is ProposalData.costs computed for a type-52 build (in makeProposalData and when the command executes), from which parts (new segments by type and length, constructions from their .con cost, terrain, removed buildings and fields, removals), and what does withCostRep change?
2. Removal refund: what decides how much a removal costs or returns (age of the entity, who built it, the Context refundable list and refund time, the game time, a per-player record)? Where is that record kept (entity component, player, CGameUI) and is it in the save? Is the refund a pure function of the world state and the command, or does it depend on something only the builder's game has (UI state, the tool's history)?
3. Who fills the Context refundable list and refund time in the build tools (StreetBuilder, bulldozer, ConstructionBuilder), and what happens when a Lua-made command (api.cmd.makeWorldBuildProposalCmd) leaves them empty? If the replay copies them from the builder, is the charge equal on both games?
4. Town buildings and fields removed by gatherBuildings/gatherFields: are they priced (compensation) and does the set the engine gathers depend on anything other than the proposal geometry and the world state?
5. When is the cost charged to the account (during command execution on the simulation thread, through a journal entry), and is the balance read in the command's callback already reduced by it (D-126 assumes yes)?
6. api.cmd.makeJournalBookAssetCmd: the command type, what it does with the entry (amount sign, category type and construction kind, time = -1), whether it changes the balance and the journal identically to an engine charge, and on which thread it runs.
7. Free building: which setting or multiplier makes builds free (what mods like urbangames_no_costs change), whether the engine then still computes ProposalData.costs, and how a script can read that setting directly instead of inferring it from an unchanged balance.
8. A native Proposal with a construction and its street part (the station form of D-140): is its price the sum of the construction priced alone and the stretch priced alone (D-153 assumes so), or are shared nodes or terrain counted once?
```
