# Prompt for a local session: the game's speed control (`GameSpeedHelper`, `getEstimatedMaximumGameSpeed`)

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only; the game's own script files are read from the install folder or its packed archive, also read only). The result is a note `docs/re_notes/game_speed_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md).

## Why

In the large-save run of 2026-12-13 (65 mods, PR 122) every switch to 4x fell back to 2x after 10 to 100 s without player input, and both games sent about 23 `GameSetSpeed` commands (type 17) a second whose `speedup` was outside 0/1/2/4 (suppressed by the gate as `unsupported_speed`, 36,136 log lines) [GRA, logs of the run; the value was not logged].

What the logs establish [GRA]: the flood runs only while the speed is 4x; its rate (25 to 37 per second) matches the GUI frame rate; the three falls to 2x are identical on both peers and originate at the host's own GUI as an accepted request (`sim_target_from_speedup(2)`), not from a player, a mod or a scenario step; at those moments the host simulated at about half the expected rate (40 to 45 updates per 5 s instead of 100).

The mechanism below is taken from two other projects and is a [HYPOTHESIS] for build 40444, never read in this build's script: the game's `GameSpeedHelper` (`gui/main/game.tl`, the sender is near line 720: `api.cmd.sendCommand(api.cmd.makeGameSetSpeedCmd(clampSpeedup(speedup)), function(...) ...)`) clamps the chosen speed to `api.gui.game.getEstimatedMaximumGameSpeed()` (a local performance estimate) and commits the clamped value on every GUI step while the engine's speed differs, without any button press (MPFever `mpfever_ui.script.lua` 465-482; TPF3-MP `speed_control.script.lua` 177-187). In a session the gate suppresses the command and never runs its callback, so the engine's speed never changes and the condition stays true: that would explain the per-frame flood, the non-integer or otherwise unsupported values (the estimate is not restricted to 0/1/2/4), and the fall to 2x when the estimate reaches exactly 2.

The module `mf3_speed_clamp` (PR 124) holds the estimate at 4 in a session. That removes the symptom and also the game's protection for a PC that cannot sustain the speed; the root cause (why the estimate falls, and whether the helper's retry depends on the command's callback) is open and decides whether the clamp is the right fix, whether the callback of a suppressed speed command has to be answered, or whether the real problem is the simulation rate on a large save.

## Anchors (not addresses)

- Lua names: `GameSpeedHelper`, `clampSpeedup`, `makeGameSetSpeedCmd`, `getEstimatedMaximumGameSpeed`, `GameSpeed.speedup`, in the game's GUI scripts (`gui/main/game.tl` or its compiled form); `api.gui.game` as the table that carries the estimate.
- Exe: the function behind `getEstimatedMaximumGameSpeed` (Lua binding name string), the speed-related names `CGameTime::GetSpeed`, `GameSim::Step`, `StepsForBatch` (`docs/re_notes/loop_state_ptr_40444.md`).

## Done when

The note answers the questions below with [STAT] / [HYPOTHESIS] marks, quotes at most a few lines of script with file and line numbers, names where the estimate comes from and what it measures, and says whether the per-frame commit can be stopped without hooking the exe (a Lua wrapper) and what the helper does with the command's callback. Everything not established is written as "not established" with what was checked.

## Prompt (to paste)

```
You work on the game's script files and on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify any game file. Write the note, the PR and the comment in English (public repository, neutral tone), short, no preamble. Mark every fact [STAT] (from the script text or decompilation/disassembly), [HYPOTHESIS], [TO VERIFY], or "not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/re_notes/mpfever_blockers_40444.md and docs/re_notes/loop_state_ptr_40444.md (MPFever notes are a MAP of what to look for; take nothing from FeverLink3 or SwiftFever), `mf3_speed_clamp` of PR 124 (the current workaround).
Repo rules: no hard-coded addresses, offsets or AOB in code; give RVAs only as documentation of build 40444. Quote at most a few lines of game script, with file and line numbers.
Result: one Markdown file docs/re_notes/game_speed_40444.md in the style of docs/re_notes/command_layer_40444.md: a table "question / result / mark", a section "Not established". Branch: new from main, only this file; PR with a short description. Do NOT write hook code.

Script side (find the files first: the game's GUI scripts, possibly packed; list where you found them):
1. GameSpeedHelper in gui/main/game.tl (around line 720): the whole path from a speed button or hotkey to api.cmd.sendCommand(api.cmd.makeGameSetSpeedCmd(...)). What does clampSpeedup do (inputs, the estimate, rounding: can it return a value other than 0/1/2/4, for example 3 or a fraction)?
2. Which code calls this path on every GUI step, under which condition (for example "engine speed ~= requested speed"), and where does it read the engine's speed from (GameSpeed.speedup of the game state)? Does the condition depend on the command's callback (the function(...) argument: cmdCounter:get() ~= nil)? What happens when the callback never runs (our gate suppresses the command and never calls it)?
3. Does the helper ever lower the speed on its own (without a player input), and under which condition: the estimate falling below the chosen speed? any other automatic slowdown (low FPS, events, pause on a notification)?
4. Every other caller of makeGameSetSpeedCmd or setGameSpeed in the game's own scripts (hotkeys, pause menu, tutorial, game start/load, autosave), and what they send.
5. The estimate: what api.gui.game.getEstimatedMaximumGameSpeed returns (type, range, can it be 0 or fractional) and how often it changes.

Exe side:
6. Where does the native behind getEstimatedMaximumGameSpeed take its value from, and what does it measure (the time of simulation steps? GUI frame time? an average over how many steps? thresholds that map the measurement to 1/2/3/4)? Which thread updates it? Is the estimate affected by waiting (a simulation thread blocked by a held step) as MPFever reports for its lockstep?
7. Does the engine itself throttle or change the simulation speed (outside the Lua helper) when the simulation cannot keep up (GameSim::Step, StepsForBatch, a catch-up cap)? Observation [GRA 2026-12-13]: on the host 40 to 45 updates per 5 s at the moments of the falls, 100 expected at 4x.

For each point also say what it implies for the options: (a) keep holding the estimate at 4 in a session (mf3_speed_clamp), (b) answer the callback of a suppressed speed command instead, (c) neither, because the cause is the simulation rate.
When done, post a short summary (answers 1-7 with marks) as a comment on PR 124 in Dan1el-19/MultiFever3, in English, neutral tone, with a link to the note's PR.
```
