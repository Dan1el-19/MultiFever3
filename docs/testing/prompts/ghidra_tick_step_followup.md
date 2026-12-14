# Prompt for a local Ghidra session: follow-up on per-tick stepping (D-161, round 2)

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25 with its MCP server, a COPY of `TransportFever3.exe` build 40444, read only). The result is a section appended to the note tick_step_40444.md under docs/re_notes/ (PR 135) and a short comment on PR 130 (branch `claude/project-thread-bxu8uk`). Common rules: [`README.md`](README.md). The first round is [`ghidra_tick_step.md`](ghidra_tick_step.md).

## Why

After the first note, D-161 changed (see `docs/DECISIONS.md` D-161): a pause step per tick instead of per batch, batches without a tick skip `GameSim::Step`, an inline hook on `CGameTime::GetTickCount` returns a tickCount derived from `updateCount`, `CalcGuiFrameTime` is called with `forceFixed`, a post-call hook on `CommandList::Swap` counts swaps, and type 57 is refused in a session. The resolver finds `GetTickCount` through two anchor strings and the hooks rely on calling conventions that the first note did not cover. Each point below is marked [HYPOTHESIS] in the code.

## Done when

Questions 1 to 7 are answered with [STAT] / [HYPOTHESIS] marks, each with "holds / does not hold / not established" and, where it does not hold, what the code must change.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2 (through its MCP server), read only. Do not run the game and do not modify the exe. Mark every fact [STAT], [HYPOTHESIS], [TO VERIFY] or "not established" (with what you checked). Do not guess.
Context: repo Dan1el-19/MultiFever3. Read first: docs/re_notes/tick_step_40444.md (your previous note, PR 135), docs/DECISIONS.md D-161 (the revised design), game_bridge/src/determinism_hooks.cpp (section "Hook 2b"), game_bridge/src/symbol_resolver.cpp (resolve_tick_step_targets). MPFever notes are a MAP only; take nothing from FeverLink3 or SwiftFever.
Repo rules: no hard-coded addresses, offsets or AOB in code; targets are resolved at runtime from strings, RTTI names, imports and function shape with exactly one result. RVAs only as documentation of build 40444.
Result: (a) a new section "Round 2 (D-161 revision)" appended to docs/re_notes/tick_step_40444.md (English, a table "question / result / mark", then one subsection per question), pushed to the branch of PR 135 (docs/re-tick-step-40444). No exe bytes, no large decompilation excerpts. (b) A comment in English on PR 130 (Dan1el-19/MultiFever3): five to ten lines with the verdict per question. Do NOT write hook code.

Questions:
1. GetTickCount resolution: do the strings "ecs::LandVehicleMoveSystem::Update2" and "ecs::AccountSystem::Update2" exist with count == 1, and is each referenced (LEA) by exactly the function that calls CGameTime::GetTickCount (0x2a9ca0)? Among the direct callees of those two functions, which call the GameTime component getter that CGameTime::GameTimeChanged and CGameTime::GetDate share (resolve_game_time_targets)? The resolver takes the callee common to both anchors after excluding GetUpdateCount and GetGameTime: is that set exactly { GetTickCount }? If not, name better anchors (strings in functions that call GetTickCount and no other GameTime reader). In the game on 2026-12-14 that rule was ambiguous on build 40444 [GRA]; the resolver now also requires that the candidate's only direct callee is the component getter and excludes GetSpeed. List every common callee of the two anchors that calls the getter, with its name and its direct callees, and say whether exactly one of them (GetTickCount) has the getter as its only direct callee.
2. GetTickCount signature: argument (CGameTime* in RCX?), return width (32-bit int in EAX, or 64-bit?), whether any caller uses the upper half of RAX, and whether the result is ever treated as unsigned. The detour returns int32 clamped to [0, INT32_MAX].
3. GetTickCount prologue: safe for a SafetyHook InlineHook (instruction boundaries within the first 14 bytes, RIP-relative instructions there, jumps into them)? Is it inlined anywhere else (a direct read of GameTime+0x3c outside GetTickCount on the Simulation Thread)?
4. Lua reads of tickCount: api.engine.getComponent(..., GAME_TIME) at 0xee28f0 / 0x1899fd0 reads GameTime+0x3c directly. Which field values does it copy into the Lua table, and is there a single runtime-resolvable function where the tickCount field could be replaced (so scripts see the same derived value as C++)? Do base-game scripts (res/scripts, res/config) read tickCount?
5. CalcGuiFrameTime: confirm the arguments (bucket RCX, sampleUs EDX, forceFixed R8B), that forceFixed = 1 returns 200000 without touching the buckets in a way that breaks later batches, and that the hook point at the function entry is safe for a MidHook (the code writes the low byte of R8 at entry).
6. CommandList::Swap: the number and kind of arguments (the hook passes four integer registers through and returns RAX), whether the return value is used by CGame::Sync, and whether anything after the call in CGame::Sync depends on state that a post-call hook could disturb (the hook only increments counters).
7. A batch that skips GameSim::Step entirely (RunGameSimLoop runs Replicate and the swapped commands, then the hooked GameSim::Step returns at once): what else in GameSim::Step runs even with steps == 0 besides tickCount += 1 and GameScriptSystem::Update(0, 0.0f) (interpolation snapshot, render-state publish, stepTime/gameTime outputs that CGame::Sync reads)? Does skipping it leave CGame::Sync or the GUI with stale or inconsistent data (stepTime 0, gameTime unchanged, the interpolation snapshot FUN_140159da0 not refreshed)?
```
