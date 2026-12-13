# Prompt for a local Ghidra session: the game's autosave (`UI::CGameUI::AutoSave`)

Status: 2026-12-07, extended 2026-12-13 (questions 8 and 9, report on PR 124). Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/game_autosave_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md).

## Why

The synchronised autosave (D-84, D-103, D-104, `docs/AUTOSAVE_DESIGN.md` sections 6 to 9) replaces the game's own autosave with a save that both peers write at one tick through `app.saveGame`. The game's own `GameSave` command (type 13, `isAutosave=1`) that triggers the request cannot be handled cleanly from the command hook:

- dropped (D-84): the first synchronised save works, then the game never orders another autosave and its autosave indicator stays visible [GRA 2026-12-06];
- released after our save (D-103): the host crashed with `GameUI.cpp:2511: UI::CGameUI::AutoSave::<lambda_1>::operator (): Assertion 'IsCurrentlySaving()' failed` right after the game's own save finished [GRA 2026-12-07].

D-104 works around it with a host timer and keeps the command dropped. The clean fix is what MPFever does: hook `UI::CGameUI::AutoSave` itself so that the game never creates the command and its saving state is never touched. That needs a runtime-resolvable target and a clear picture of the saving state.

## Anchors (strings, not addresses)

- Assertion text `IsCurrentlySaving()` with the file name `GameUI.cpp` (at least two sites: `AutoSave` itself, which asserts the opposite, and the completion lambda at about line 2511).
- Function names `UI::CGameUI::AutoSave`, `IsCurrentlySaving`; the command type name `GameSave` with the fields `fileName`, `isAutosave`, `isMapsave` (`docs/re_notes/missing_cmd_types_40444.md`).
- The Lua side `app.saveGame` (same saving facility, `docs/SAVE_PROVIDER.md`).

## Done when

The note answers the questions below with [STAT] / [HYPOTHESIS] marks, names one hookable target for `AutoSave` with a runtime method that yields exactly one result in the exe, and states what the hook must return so the game stays consistent. Everything not established is written as "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Write the note, the PR and the comment in English (public repository, neutral tone), short, no preamble. Mark every fact [STAT] (from decompilation/disassembly), [HYPOTHESIS], [TO VERIFY], or "not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/spike_40444.md sections 7-9 (how targets were found), docs/AUTOSAVE_DESIGN.md sections 7-9, docs/re_notes/mpfever_blockers_40444.md (MPFever notes as a MAP of what to look for; its addresses belong to other builds; take nothing from FeverLink3 or SwiftFever).
Repo rules: no hard-coded addresses, offsets or AOB in code; targets are described by assertion strings, RTTI names, imports and function shape, resolved at runtime, and every step of the method must give EXACTLY ONE result in the exe (otherwise fail-closed). Give RVAs only as documentation of build 40444.
Result: one Markdown file docs/re_notes/game_autosave_40444.md in the style of docs/re_notes/command_layer_40444.md: a table "question / result / mark", a section "Runtime method to find the target" (step by step, no RVAs in code), a section "Contract" (arguments and result, what the hook replaces, how many bytes it overwrites, rip-relative relocations), a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short description. Do NOT write hook code.

1. UI::CGameUI::AutoSave: how is it reached (a timer in the UI update? which thread?), what are its arguments and result, what does it do in order: the first assertion (!IsCurrentlySaving()), setting of the saving state, building of the GameSave command (fileName, isAutosave=1, isMapsave=0), the call to CommandList::Add with a callback (std::function), and the progress object.
2. The saving state: where does IsCurrentlySaving() read from (a member of CGameUI? a counter? the same state that app.saveGame uses), who sets it to true and who clears it (list every writer: AutoSave, the Lua save path app.saveGame, the manual save and quick save paths, the completion callbacks).
3. The completion lambda (GameUI.cpp about line 2511): what it does when the GameSave command finishes (assertion IsCurrentlySaving(), clearing the state, UI indicator, rescheduling the autosave timer). Does a save started by app.saveGame clear the same state? Does that explain the assertion when our save ends before the game's command completes?
4. The scheduler: where is the next-autosave time kept, what sets it (the interval from the player's setting autosaveIntervalMinutes), and what happens to it when the command never completes (our observation: the game never orders a second autosave and the indicator stays visible).
5. The hook point: one function entry (AutoSave) whose replacement by "return without doing anything" keeps the game consistent (no state set, no command, timer rescheduled or left), or the smallest place inside it where a MidHook can skip the whole body. State the contract (arguments, result, bytes overwritten, relocations) and whether the timer must be rearmed by the hook to avoid a busy loop of calls.
6. Runtime method: how to find AutoSave from strings/RTTI with exactly one result (the assertion strings, the call to CommandList::Add with type 13, the lambda's vtable or name), and the risks (inlining, several copies, a second caller such as a manual save).
7. Is a manual save or quick save affected by the same state, and may our synchronised save (app.saveGame) overlap with a manual save? What does the game do when two saves overlap?
8. The autosave dialog: which UI element shows "Autozapis..." and what closes it. Observation [GRA 2026-12-13]: on the joiner the game's GameSave command was dropped (never executed) and the dialog stayed open. Is it closed only by the completion lambda of point 3? Does a hook on AutoSave (point 5) also keep the dialog from opening?
9. Game speed (game Lua files on disk, not the exe): find GameSpeedHelper (expected in res/scripts or the gui folder, e.g. gui/main/game.tl or its compiled .lua) and state [STAT] whether it clamps the chosen speed to api.gui.game.getEstimatedMaximumGameSpeed() and commits the clamped value (a GameSetSpeed command) on every GUI step while the engine's speed differs; quote at most a few lines with file and line numbers. Observation [GRA 2026-12-13]: 4x fell back to 2x on a large save and about 23 GameSetSpeed commands a second carried a value outside 0/1/2/4. Also state where getEstimatedMaximumGameSpeed comes from in the exe (what it measures), if it can be found.
When done, post a short summary (answers to points 1-9 with marks, the chosen hook target and its runtime method) as a comment on PR 124 in Dan1el-19/MultiFever3, in English, neutral tone, with a link to the note's PR.
```
