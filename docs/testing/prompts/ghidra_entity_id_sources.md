# Prompt for a local Ghidra session: what consumes entity ids, and is it deterministic

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/entity_id_sources_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md). Builds on `docs/re_notes/free_id_queue_40444.md` (PR 62) without repeating it.

## Why

Two workarounds exist because the two peers give the same replayed build different entity ids:

- **D-119:** a build that refers to an entity created during the session sends a description (position, file) instead of the id, and the receiver searches for a matching local entity. In round 3 and 4 every moved reference had a join id lower than the host id by a constant that differed per run (5, then 26).
- **D-135:** the road lanes of the world sums no longer digest entity ids, because after one replayed road the newest edge and node ids differed (host 27234 against join 27229) and every build raised a false `DESYNC`.

The planned root fix is deterministic ids: sorted free-id insertion (D-98, `det_free_id_sort`) plus per-tick stepping (D-97 and the stepping task). Whether that is enough is not known, because two explanations fit the evidence and only one of them is fixed by stepping:

1. the simulation itself allocates entities over time (vehicles, persons, cargo, town buildings, octree nodes), and two unstepped games ran a different number of steps; stepping fixes this;
2. the building player's UI allocates ids in the same engine (previews, tool helpers) that the other game never allocates (D-119 assumes this); stepping does not fix this.

`docs/re_notes/free_id_queue_40444.md` states that live `AddEntity` calls run only on the simulation thread and that the preview wrappers (`ProposalEngine.cpp`, `CachedProposalEngine.cpp`, `WrappedEngine.cpp`) do not instantiate separate `ecs::Engine` objects. It does not say whether those wrappers, or anything triggered by the GUI, consume ids from the real engine, nor which of its 32 `AddEntity` callers run without a player command.

## Anchors (strings, not addresses)

- `ecs::Engine::AddEntity`, `AddEntityNoReplicate`, `RemoveEntity`, `EndModification`, `ecs::Replicator::Apply`, and the 32 callers listed in `docs/re_notes/free_id_queue_40444.md` section 6.1.
- Source file names `ProposalEngine.cpp`, `CachedProposalEngine.cpp`, `WrappedEngine.cpp`, `UI::ProposalEntityVisitor`.
- `ecs::OctreeSystem::Get`, `EcsOctree`, and the camera or render callers of the octree (`UI::HudIconManager::PreemptiveOctreeTraversal`, `docs/re_notes/thread_pools_40444.md` section 3.3).

## Done when

Every `AddEntity` / `AddEntityNoReplicate` caller is classified by what triggers it, and the note answers one question with [STAT] marks: is the sequence of ids a game assigns a pure function of (the save, the stream of commands, the number of simulation steps), once free ids are sorted per batch? If not, it names each source that breaks it. Everything not established is written as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Reply to me in Polish, short, no preamble; write the note in English (the repository is public). Mark every fact [STAT], [HIPOTEZA], [DO WERYFIKACJI], or "nie ustalono"/"not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/re_notes/free_id_queue_40444.md (do not repeat it, extend it), docs/re_notes/loop_state_ptr_40444.md section 4 (two GameStates per world), docs/re_notes/thread_pools_40444.md section 3.3, docs/DECISIONS.md D-98, D-119, D-135. MPFever notes in docs/re_notes/prior_art_mpfever_feverlink.md sections 2.5 and 3.9 are a MAP only; take nothing from FeverLink3 or SwiftFever.
Repo rules: no hard-coded addresses, offsets or AOB in code; targets by assertion strings, RTTI names, imports and function shape, every step of a runtime method with EXACTLY ONE result. RVAs only as documentation of build 40444.
Result: one Markdown file docs/re_notes/entity_id_sources_40444.md in the style of docs/re_notes/free_id_queue_40444.md: a table "question / result / mark", a table of every AddEntity and AddEntityNoReplicate caller with columns "caller / trigger / thread / depends on (command, step count, time, RNG, camera, thread order) / mark", a section "Verdict" (is the id sequence a pure function of save + commands + steps once D-98 sorts free ids?), a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short English description. Do NOT write code.

1. For each of the 32 AddEntity callers (free_id_queue_40444.md section 6.1) and every AddEntityNoReplicate caller: what triggers the call (a command such as type 52 or LineCreate, a timed simulation system, world load, a GUI action, the renderer or camera) and on which thread.
2. Preview and tool paths: do ProposalEngine, CachedProposalEngine, WrappedEngine or UI::ProposalEntityVisitor ever call AddEntity, AddEntityNoReplicate or RemoveEntity on the real ecs::Engine (either of the two GameStates), or do they keep their own temporary ids (negative placeholders, a separate map)? Does the build tool (StreetBuilder, ConstructionBuilder, bulldozer) allocate anything in the real engine before the command is sent? This decides whether the building player consumes ids that the other peer never consumes.
3. Octree nodes (AddEntityNoReplicate under ScopedDisableReplicas): do they take ids from the same m_freeIds deque and slot counter as replicated entities? Is their creation driven by simulation state only, or also by the camera, the renderer or HUD traversal (UI::HudIconManager::PreemptiveOctreeTraversal)? If the camera can create or free octree nodes in the simulation engine, two peers with different views get different ids.
4. Timed simulation allocations: which systems create or remove entities without a player command (vehicles leaving depots, persons/sims, cargo, town growth, animals, particles or effects), and does each depend only on simulation state and step count, or also on a thread-pool order (LoopImpl results merged in index order or not), wall-clock time or an RNG seeded outside the simulation?
5. Removal timing: RemoveEntity appends to m_betweenChanges->removedEntities and EndModification inserts the batch. Is the boundary of a modification batch tied to the simulation step (one batch per step) or to something else (each command, each system)? With D-98 sorting only within a batch, can the batch boundaries differ between two peers that run the same steps?
6. Command execution: does executing the same type-52 command on two peers with equal free-id deques allocate the same ids in the same order (see also docs/re_notes/build_script_form_40444.md question 6 if it exists)?
7. Verdict: with sorted free-id batches (D-98) and per-tick stepping, is the id sequence equal on both peers? If not, list each remaining source and the smallest hook point that would remove it, with the runtime method to find it (count == 1).
```
