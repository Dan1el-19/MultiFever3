# Prompt for a local Ghidra session: the `ScriptingSendEvent` command (type 27)

Status: 2026-12-13. Paste the block below to the local agent (Windows, Ghidra 12.2 + JDK 25, a COPY of `TransportFever3.exe` build 40444, read only). The result is a reverse-engineering note `docs/re_notes/scripting_send_event_40444.md` (own branch, note only, no code). Common rules: [`README.md`](README.md).

## Why

Type 27 (`ScriptingSendEvent`) delivers an event to the `handleEvent` callback of a game script in the simulation state. Script state is stored in saves (for example `timeOfDayMode` of `game_time.gs`, `docs/re_notes/getlocaltime_40444.md`), so the command changes the world and must be synchronised.

In a session the native gate sends a player command only when the Lua capture of `mf3_ui_wrap` has staged its encoded form (`NativeCommandEncoder`, strict mode). The bridge cannot encode type 27 from memory because the C++ type of `param` (+0x60) is not known. A measurement run on PR 127 (`f5432be`, `MF3_TEST_B`) logged `encode_failed type=27` eight times next to sixteen type-27 commands that did replicate: those eight commands were suppressed and ran nowhere. D-167 logs the event's names and the Lua-side reason; the native encoding below would remove the dependence on the Lua capture for this type.

## Anchors (strings, not addresses)

- The command variant name `ScriptingSendEvent` and its fields `fileName`, `id`, `name`, `param` (`docs/re_notes/command_layer_40444.md` §1: fileName@0x0, id@0x20, name@0x40, param@0x60 of the variant data [STAT]).
- The Lua names `makeScriptingSendEventCmd` and `sendScriptEvent`, `handleEvent`.
- The caller of `CommandList::Add` seen in the spike for type 27: the lambda of the GUI `sendScriptEvent` path (`docs/re_notes/sync_spike_40444.md` §2.3; its RVA documents build 40444 only).

## Done when

The note answers the questions below with [STAT] / [HIPOTEZA] marks. Most important are questions 1 and 2: the layout of `param` precisely enough to read and to rebuild it outside Lua, or "not established" with what was checked.

## Prompt (to paste)

```
You work on a COPY of TransportFever3.exe, build 40444 (GOG), in Ghidra 12.2, read only. Do not run the game and do not modify the exe. Answer in English, short, no preamble. Mark every fact [STAT] (from decompilation/disassembly), [HIPOTEZA], [DO WERYFIKACJI], or "not established" (with what you checked). Do not guess. Context: repo Dan1el-19/MultiFever3, docs/re_notes/command_layer_40444.md sections 1-3 (command variant, type 27 at fileName@0x0, id@0x20, name@0x40, param@0x60), docs/re_notes/sync_spike_40444.md section 2.3 (type 27 caller), docs/CMD_CODEC.md, mod/mf3_codec/schema.lua (type 27 encodes param as the codec's "any": nil, booleans, numbers, strings and tables of them with string or number keys).
Repo rules: no hard-coded addresses, offsets or AOB in code; RVAs only as documentation of build 40444. Take nothing from FeverLink3 or SwiftFever.
Result: one Markdown file docs/re_notes/scripting_send_event_40444.md in the style of docs/re_notes/command_layer_40444.md: a table "question / result / mark", a section "Layout of the command data", a section "Not established". No exe bytes and no large decompilation excerpts. Branch: new from main, only this file; PR with a short description. Do NOT write code.

1. The C++ type of ScriptingSendEvent.param (+0x60): its size, layout and destructor (a tree of variant values? a serialized buffer? a Lua registry reference?). If it is a value tree, the alternatives (nil, bool, integer, double, string, table/map, array, vector types, entity ids, userdata) and how a table's keys are stored and ordered.
2. The conversion from Lua to param inside makeScriptingSendEventCmd (and any other factory that builds a type 27 command): which Lua types it accepts, what it does with userdata (api.type.* objects such as Vec3f), functions, boolean keys, cycles and deep nesting; does it fail (Lua error) or drop the value. The reverse conversion that hands param to handleEvent.
3. Every place that builds a type 27 command and every Lua name bound to such a factory (api.cmd.makeScriptingSendEventCmd, an api.cmd.make.* alias, game.interface.sendScriptEvent or similar), and from which Lua states each is reachable (GUI game-script state, React UI state, simulation state).
4. Whether every such path ends in CommandList::Add on the UI thread (so the hook sees it) or some apply the command directly (as scripts in the simulation state do, docs/re_notes/getlocaltime_40444.md).
5. Whether the GUI callbacks of all mods' game scripts (guiUpdate, guiHandleEvent) share one Lua state, so that a wrapper installed by one mod on api.cmd is seen by the others, or each mod or the base game UI has its own api.cmd table.
6. Any limit on the size of param or of the strings, and whether the command keeps references to Lua objects after sendCommand returns.
```
