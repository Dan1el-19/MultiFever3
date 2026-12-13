# Prompt for a local Ghidra session: stepping the world per network tick (D-161)

Status: 2026-12-13. The first prompt below was answered by `docs/re_notes/tick_step_40444.md` (PR 135); its consequences are D-162. The "Follow-up (D-162)" section at the end is the remaining open question. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25 with its MCP server, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/tick_step_40444.md` and a short comment on the pull request that adds `det_tick_step` (PR 130, branch `claude/project-thread-bxu8uk`). Common rules: [`README.md`](README.md).

## Why

D-161 steps the game world per lockstep tick on top of hook 2 (`det_sim_step`, D-97): the session queues each tick's updates, the `CGameTime::GetSpeed` override inside `GameSim::Step` returns that budget (0 while nothing is due), and a MidHook at the entry of `CommandList::Swap` counts swaps so that a tick is granted only in a batch whose swapped commands contain everything the session added for it. The batch order (`CGame::Sync` on the Main Thread: `GetSpeed`, publish, flip, `onSync`, `CommandList::Swap`, signal; Simulation Thread: `Replicate`, apply swapped commands, `GameSim::Step`) and the pause path of `GameSim::Step` are known statically from `docs/re_notes/loop_state_ptr_40444.md` sections 1.2 to 1.5. The design rests on further assumptions that are marked [HYPOTHESIS] in the code and in `docs/DECISIONS.md` (D-161); this session should confirm or refute them before the first in-game run.

## Done when

The note answers questions 1 to 8 below with [STAT] / [HYPOTHESIS] marks, states for every assumption A1 to A6 whether it holds, and lists what the stepping must change if one does not. Everything not established is written as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2 (through its MCP server), read only. Do not run the game and do not modify the exe. Mark every fact [STAT] (from decompilation/disassembly), [HYPOTHESIS], [TO VERIFY] or "not established" (with what you checked). Do not guess.
Context: repo Dan1el-19/MultiFever3. Read first: docs/re_notes/loop_state_ptr_40444.md (sections 1.2-1.5, 6.1, 6.2, 7.2: CGame::Sync, CommandList::Swap, RunGameSimLoop, GameSim::Step, the 7 callers of CGameTime::GetSpeed), docs/re_notes/command_layer_40444.md (CommandList::Add), docs/re_notes/thread_pools_40444.md, docs/DECISIONS.md D-97 and D-161, sync/include/mf3/sync/tick_stepper.hpp (the design). MPFever notes in docs/re_notes/prior_art_mpfever_feverlink.md are a MAP of what to look for; take nothing from FeverLink3 or SwiftFever.
Repo rules: no hard-coded addresses, offsets or AOB in code; targets are described by strings, RTTI names, imports and function shape, resolved at runtime with exactly one result. RVAs only as documentation of build 40444.
Result: (a) one Markdown file docs/re_notes/tick_step_40444.md in English, in the style of docs/re_notes/loop_state_ptr_40444.md: a table "question / result / mark", one section per question, a section "Assumptions A1-A6" (holds / does not hold / not established, with the evidence), a section "What D-161 must change", a section "Not established". No exe bytes and no large decompilation excerpts. New branch from main, only this file, a pull request with a short English description. (b) A comment in English on the open pull request 130 (Dan1el-19/MultiFever3, branch claude/project-thread-bxu8uk, D-161): five to ten lines with the verdict on A1-A6 and a link to your note's pull request. Do NOT write hook code.

Design under review (D-161): per network tick (5 Hz) the session queues N updates (N = steps_per_tick_1x x speed). A MidHook at the ENTRY of CommandList::Swap counts swaps. The GetSpeed call inside GameSim::Step (unique call site) is overridden: it returns the queued updates of the oldest tick whose commands were all added before a counted swap (at most max_steps_per_batch, default 16, never two ticks in one batch), else 0, which takes the pause path.

Assumptions to check:
A1 Every CommandList::Add made on any thread before CommandList::Swap is entered lands in the list that this Swap moves into m_data+0x150 (one list, no second queue, Add and Swap serialised by the same lock or by the Main Thread). Name the lock if any.
A2 Exactly one Simulation Thread batch (Replicate, apply commands, GameSim::Step) follows each CommandList::Swap, and the commands swapped in are applied before that batch's GameSim::Step, also when the step count is 0. The pre-barrier initial batch runs before the first Swap.
A3 The step count returned by GetSpeed inside GameSim::Step is used only as the loop count (and max with g_debugPendingSteps); no time scaling, interpolation or catch-up inside Step or ecs::Engine::Step depends on it. A batch may carry any count from 0 to 16 without breaking anything (interpolation snapshot FUN_140159da0, invokeModificationLater, asserts).
A4 The pause path (steps == 0) leaves the simulated world unchanged except tickCount += 1 and one ecs::GameScriptSystem::Update with dt = 0. Who reads tickCount (random seeds? which systems?) and can a different number of pause batches on two machines change any simulated state, including through scripts (mods' update callbacks run with dt = 0)?
A5 The other six callers of CGameTime::GetSpeed (outside GameSim::Step) are UI/Main Thread only and keep seeing the game's real speed; none of them feeds the simulation.
A6 CommandList::Swap's entry is safe for a SafetyHook MidHook (prologue length, rip-relative instructions in the first 14 bytes, no jump into the first bytes), and "CommandList::Swap" still resolves with count == 1 together with the Sync cross-check.

Questions:
1. CommandList::Add and CommandList::Swap: the list object(s) at CGame+0x1e8, the lock, which threads call Add (UI Lua, GUI events, script events, network?), and whether an Add that races with Swap can land in neither or in the batch after (A1).
2. CGame::Sync and onSync(): what onSync() calls (callbacks registered by whom), whether anything in it adds commands, and the exact position of Swap relative to it (A2).
3. RunGameSimLoop: one batch per Sync, commands applied even when steps == 0, what happens to commands when the world stops (A2).
4. GameSim::Step: every use of the step count and of frameTimeUs; whether ecs::Engine::Step or any system reads GetSpeed, the update count or a batch-level value for timing; limits on steps per batch (A3).
5. Pause path: tickCount readers and consumers (random generators, script time, animations), whether ecs::GameScriptSystem::Update with dt = 0 can change state, and whether vehicles/animals/agents advance at all (A4).
6. CalcGuiFrameTime: inputs (stepTime, replTime), whether long idle batches (steps == 0 while waiting for the network) or long catch-up batches change guiFrameTime, and whether there is a runtime-resolvable way to keep guiFrameTime at 200 ms (the camera-recording flag CGame+0x298 is one; how is it set?). This decides steps_per_tick_1x (native: 1 update per batch at 1x).
7. The six other GetSpeed callers (A5) and anything on the Simulation Thread that reads the speed from CGameTime directly (not through GetSpeed).
8. CommandList::Swap prologue and resolution (A6).
```

## Follow-up (D-162): scripts in pause batches

Why: with `det_tick_step=1` the batches between ticks that have no budget run the pause path of `GameSim::Step`, and `ecs::GameScriptSystem::Update(engine, ?, 0.0f)` runs every script there (tick_step_40444.md section 5.3). Peers run different numbers of such batches, so a script (base game or mod) that mutates state, counts its calls or draws random numbers without checking for `dt > 0` diverges. The bridge cannot gate the call without its signature, and MF3's own scripts read the world counter in those updates (D-92), so a blanket skip is not an option yet.

```
Same setup and rules as above (COPY of TransportFever3.exe build 40444, Ghidra 12.2, read only, do not run the game, mark every fact [STAT] / [HYPOTHESIS] / [TO VERIFY] / "not established"). Read docs/re_notes/tick_step_40444.md section 5 and docs/DECISIONS.md D-162 first.
Result: append a section "Scripts at dt = 0" to a NEW note docs/re_notes/tick_step_scripts_40444.md (new branch from main, only this file, a short English pull request). No hook code.
Questions:
1. The exact signature and calling convention of ecs::GameScriptSystem::Update (this, engine, the second argument, dt: which registers) and of its two callees game_script_util::Update and game_script_util::PostUpdate, as seen from the call in GameSim::Step.
2. What game_script_util::Update does with dt: is dt passed to the Lua `update` of every script, is it compared with 0 or with a threshold anywhere, and does a script with dt == 0 differ from one with dt > 0 in anything but the argument (state commit, command flush, timers)?
3. Is there a place that runs at dt == 0 that MF3 could skip per script rather than for all scripts (a per-script call with an identifiable script id or name), so the MF3 bridge's own scripts keep running? Which structure holds the script's resource name?
4. Can the `state:set()` commit and the script command flush be skipped when no script ran, and does anything else in ecs::GameScriptSystem::Update (scheduling, pool use, the counters MF3 reads) have to run in every batch?
5. Do the vanilla scripts under base/ (game scripts, if their files are readable from the install) read the `dt` argument of update(), or count calls? List those that act on dt == 0 with file and line, or say the files were not available.
6. Is type 57 (GamePerformSimulationSteps) ever sent by a script through api.cmd.sendCommand in the simulation state (apply_command without CommandList::Add)?
```
