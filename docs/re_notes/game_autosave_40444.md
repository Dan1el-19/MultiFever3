# Game autosave, saving state, and `UI::CGameUI::AutoSave` hook target (build 40444)

- **Target binary:** `TransportFever3.exe` (GOG build 40444, PE32+ x86-64, image base `0x140000000`), SHA-256 `fdd723f54122364e7418837290dc91e6e57acedaa3e3b0a8752f3f59408786ab`.
- **Method:** static and read-only. Disassembly and decompilation in Ghidra 12.2 through GhidraMCP (no edits to the binary or Ghidra project), cross-checked with exact PE section scans on the copy of the executable and read-only inspection of `base/content/gui.zip`. The game was not run.
- **Context:** `docs/AUTOSAVE_DESIGN.md` (§7–§9, D-84, D-103, D-104), `docs/re_notes/command_layer_40444.md`, `docs/re_notes/missing_cmd_types_40444.md`, `docs/re_notes/mpfever_blockers_40444.md`, PR 124 (D-155).
- **RVAs:** build-40444 documentation only. Runtime code must never store RVAs, struct offsets, or byte signatures; targets are resolved at runtime with exact-uniqueness checks (fail-closed).
- **Marks:** `[STAT]` read from disassembly/decompilation, PE tables, or game script files; `[HYPOTHESIS]` inference not directly verified in a running game; `[TO VERIFY]` requires an in-game run; `not established` explicitly lists what was checked.

## 1. Summary

| # | Question | Result | Mark |
| :--- | :--- | :--- | :--- |
| 1 | How is `UI::CGameUI::AutoSave` reached, what is its signature, and in what order does it run? | Called from a single direct call site (`0x6602e2`) in `UI::CGameUI::DoStep` (`0x65f700`, vtable slot `+0x1a0`, driven by `UI::CComponent::Step2` on the `"Render Thread"` / UI loop). Signature: `void __cdecl UI::CGameUI::AutoSave(UI::CGameUI* this)`. Order: allocates `shared_ptr<CmdProgress>`, creates and displays the `"Autosave..."` progress overlay (category `"AUTOSAVE"`), collects `GuiSaveData`, captures a `640x360` screenshot, asserts `!IsCurrentlySaving()` (`GameUI.cpp:2500`), sets `IsCurrentlySaving() = 1` and zeroes the elapsed timer, dismisses error overlay `0xd05`, constructs the completion `std::function`, and calls `AutoSave2` (`0x65a780`) which builds `GameSave` (`type=13`, `isAutosave=1`, `isMapsave=*(this+0xd40)`) and calls `CommandList::Add` (`0x9db1c0`) with `weak_ptr<CmdProgress>`. | `[STAT]` |
| 2 | Where does `IsCurrentlySaving()` live, and who reads/writes it? | Inlined single-byte boolean `*(uint8_t*)(CGameUI + 0x1188)`. **Readers:** `DoStep`, `AutoSave` (asserts `0`), `AutoSave::<lambda_1>` (asserts `1`), and `UI::CGameUI::IsSavegameUIBlocked` (`0x661670`, exposed as `api.gui.game.isSavegameUIBlocked`). **Writers:** `CGameUI::CGameUI` ctor (`= 0`), `AutoSave` (`= 1`), `AutoSave::<lambda_1>` (`= 0`), `app.saveGame` (`0xdbc1c0`, `= 1`, no assert), and `app.saveGame`'s completion callback (`0xdbd160`, `= 0`, no assert). Crash/post-mortem save (`0x660eb0`) does not touch it. | `[STAT]` |
| 3 | What does `AutoSave::<lambda_1>` (`GameUI.cpp:2511`) do, and does `app.saveGame` explain the D-104 host crash? | `AutoSave::<lambda_1>::operator()` (`0x666ce0`) removes its `"Autosave..."` overlay by captured ID, shows error banner `0xd05` on failure, asserts `*(uint8_t*)(this + 0x1188) != 0` (`GameUI.cpp:2511`), and clears both `+0x1188` and `+0xe40` to `0`. `app.saveGame` writes and clears the exact same `+0x1188` without asserting. When our `app.saveGame` completed while the game's `AutoSave` command was held and later released, `0xdbd160` cleared `+0x1188` to `0` first, so `0x666ce0` hit the `IsCurrentlySaving()` assertion on completion. | `[STAT]` |
| 4 | How does the autosave scheduler work, and why does a dropped command leave the dialog stuck with no second autosave? | `*(int64_t*)(CGameUI + 0xe40)` is an elapsed-time accumulator in microseconds (initialized to `-2` in `CGameUI::CGameUI` for a 2-frame grace period). Each `DoStep` frame, if `GlobalSettings::autosaveIntervalMinutes` (`*(int32_t*)(g_globalSettings + 0x18)`) is `> 0` and no `"AUTOSAVE"` overlay is active (`0x27d7720`), `+0xe40` advances by `deltaTime` (or `+1` while `< 0`). When `+0x1188 == 0` and `+0xe40 > interval * 60'000'000`, `DoStep` calls `AutoSave(this)` and immediately zeroes `+0xe40 = 0`. Dropping the `GameSave` command prevents `AutoSave::<lambda_1>` from running, so the `"Autosave..."` overlay stays active forever, freezing `+0xe40` even if `app.saveGame` later clears `+0x1188`. | `[STAT]` |
| 5 | What is the hook point, and must it rearm the timer? | Inline hook at the entry of `UI::CGameUI::AutoSave` (`0x65a9c0`). Returning immediately keeps the game consistent: no overlay, no screenshot, no `+0x1188` write, no `GameSave` command. **No timer rearm is needed:** the sole caller (`DoStep`) immediately sets `*(int64_t*)(this + 0xe40) = 0` at `0x6602e7` right after `CALL AutoSave`, preventing any busy loop and re-firing once per `autosaveIntervalMinutes`. | `[STAT]` |
| 6 | Can `UI::CGameUI::AutoSave` be resolved uniquely at runtime? | Yes. `"UI::CGameUI::AutoSave"`, `"!IsCurrentlySaving()"`, `"Autosave..."`, `"UI::CGameUI::AutoSave::<lambda_1>::operator ()"`, and `"IsCurrentlySaving()"` each have `count == 1` in `.rdata` and `count == 1` RIP-relative `LEA` reference in `.text`, cross-checked via the lambda vtable (`0x3717c98`), the unique `AutoSave -> AutoSave2 -> CommandList::Add` chain, and `callers == 1` (`0x6602e2`). | `[STAT]` |
| 7 | Do manual and quick saves share the same state, and what happens if `app.saveGame` overlaps a manual save? | Both manual save (`save_game_page.tl:191`) and quick save (`game.tl:840-846`, `IA_QUICKSAVE`) call `app.saveGame` (`0xdbc1c0`) and share `+0x1188` and `+0xe40`. Overlapping two `app.saveGame` calls does **not** trigger `GameUI.cpp:2511` (neither asserts) and does **not** leak `"Saving..."` overlays (each has a distinct overlay ID). Because `+0x1188` is a single boolean rather than a counter, the first completion clears `+0x1188 = 0` prematurely while the second command is still queued/running, briefly unblocking `isSavegameUIBlocked()`. Disk/dispatcher interaction of back-to-back saves was not tested. | `[STAT]` + `[TO VERIFY]` |

## 2. Detailed findings

### 2.1 `UI::CGameUI::AutoSave` execution order (`0x65a9c0`, `[STAT]`)

`UI::CGameUI::AutoSave` (`0x65a9c0`, 903 B, `.pdata` root `[0x65a9c0, 0x65ad4a)`) is a private non-virtual method (`?AutoSave@CGameUI@UI@@AEAAXXZ`) with zero vtable or function-pointer references in the binary (its only data reference is its `.pdata` entry at `0x41b311c`) and one direct call site (`0x6602e2`) inside `UI::CGameUI::DoStep` (`0x65f700`, vtable slot `+0x1a0` of `UI::CGameUI` vtable `0x37154d8`, invoked recursively from `UI::CComponent::Step2` at `0x2738230`). `DoStep` starts with a release-elided call `0x56100("Render Thread")` (a single `RET` stub), confirming it runs on the UI/render frame thread.

Exact order inside `UI::CGameUI::AutoSave(UI::CGameUI* this)`:

1. **Progress object:** allocates a `std::shared_ptr<CmdProgress>` (`std::_Ref_count_obj2<CmdProgress>`, 0x18 B, initial counter `0`).
2. **Progress overlay (before the assertion):** retrieves the UI manager (`vtable +0xb0`) and overlay manager (`*(mgr + 0x350)`), allocates a monotonic overlay ID (`0x27d7710`), constructs a progress widget (`0x798030`) with `"Autosave..."` (`0x3716100`) and a ref-counted copy of the `shared_ptr<CmdProgress>`, and registers it (`0x27d6f30`) under category `"AUTOSAVE"` (`0x3d11648`).
3. **Save metadata and screenshot:** fills a stack `GuiSaveData` (`0x180` B) via `0x65b7c0(this, &guiSaveData)` and captures a `640x360` (`0x280 x 0x168`) `GameScreenshot` via `0xd7e0c0`.
4. **Assertion:** checks `*(uint8_t*)(this + 0x1188) != 0` (`0x65abbf`); if non-zero, aborts via `0x30885e0` with `"!IsCurrentlySaving()"`, `GameUI.cpp:2500` (`0x9c4`), `"UI::CGameUI::AutoSave"`.
5. **State mutation:** sets `*(uint8_t*)(this + 0x1188) = 1` (`0x65abcc`) and `*(int64_t*)(this + 0xe40) = 0` (`0x65abd3`).
6. **Clear previous error banner:** calls `0x27d7760(overlayMgr, 0xd05)` to dismiss any prior save-error overlay.
7. **Callback and `AutoSave2`:** constructs a `std::function<void(bool, std::optional<platform::SaveGameError>, const std::string&, bool)>` using `UI::CGameUI::AutoSave::<lambda_1>` (vtable `0x3717c98`, `_Do_call` `0x666ce0`), capturing `{this, overlayId}`, and calls `UI::(anonymous)::AutoSave2` (`0x65a780`, 567 B, sole caller = `AutoSave`) with `(this->m_game (+0x6e0), guiSaveData, screenshot, this->m_saveName (+0xd48), *(bool*)(this + 0xd40), callback, sharedProgress)`.
8. **Inside `AutoSave2` (`0x65a780`):**
   - Creates `std::weak_ptr<CmdProgress>` from `sharedProgress`.
   - Wraps the outer callback in a `std::function<void(const Command&)>` (`AutoSave2::<lambda_1>`, vtable `0x3716a80`, `_Do_call` `0x666c60`), which on completion verifies variant index `0xd`, reads `success` (`cmd + 0x30`), `error` (`data + 0x2f8`), `fileName` (`data + 0x2b0`), and `isMapsave` (`data + 0x2d1`), and forwards them to the captured `AutoSave::<lambda_1>`.
   - Calls `makeGameSaveCmd` (`0x9f3410`, variant index `0xd` = 13) with `fileName` copied from `this + 0xd48`, **`isAutosave = 1` (hard-coded)**, and **`isMapsave = *(bool*)(this + 0xd40)`** (not hard-coded `0`; reflects map-editor mode `[HYPOTHESIS]`).
   - Calls `CommandList::Add` (`0x9db1c0`, call site `0x65a965`) on `*(m_game + 0x1e8)` passing `(Command&, callback, &weakProgress)`.
9. **Cleanup:** frees stack temporaries and releases the local `shared_ptr<CmdProgress>` reference; the `"Autosave..."` widget retains ownership until removed by the completion callback.

Because the `"Autosave..."` overlay, `CmdProgress`, `GuiSaveData`, and screenshot all happen *before* the `!IsCurrentlySaving()` check, any MidHook placed after the prologue would either leak the overlay or pay the screenshot cost. Hooking the entry of `UI::CGameUI::AutoSave` avoids all of them.

### 2.2 Saving state (`CGameUI + 0x1188`) and completion callbacks (`[STAT]`)

A full scan of `.text` for 32-bit displacement `0x1188` (41 occurrences total) cross-checked against all functions in the `GameUI.cpp` address range (`0x648000..0x668000`), all 58 distinct functions calling `UI::GetGlobalGameUI` (`0x660dc0`), and the `app.saveGame` completion lambda (`0xdbd160`) accounts for every access to `CGameUI + 0x1188`:

| Function (RVA) | Access | Details |
| :--- | :--- | :--- |
| `UI::CGameUI::CGameUI` (`0x648660`) | Write `0` (`0x6496d8`) | Zeroes `+0x1188` (and `+0x1189`) on construction |
| `UI::CGameUI::DoStep` (`0x65f700`) | Read (`0x6602cd`) | Guards `CALL AutoSave`: requires `+0x1188 == 0` |
| `UI::CGameUI::AutoSave` (`0x65a9c0`) | Read (`0x65abbf`), Write `1` (`0x65abcc`) | Asserts `+0x1188 == 0` (`GameUI.cpp:2500`), then sets `1` and zeroes `+0xe40` |
| `UI::CGameUI::AutoSave::<lambda_1>` (`0x666ce0`) | Read (`0x666d2d`), Write `0` (`0x666d3b`) | Removes overlay `overlayId`, shows error `0xd05` if `!success`, asserts `+0x1188 != 0` (`GameUI.cpp:2511`), then clears `+0x1188 = 0` and `+0xe40 = 0` |
| `UI::CGameUI::IsSavegameUIBlocked` (`0x661670`) | Read (`0x661674`) | Returns `true` if `+0x1188 != 0` or secondary flag `*( *( *(this+0xef0) + 8 ) + 0x98 ) + 0x748 != 0`; bound to `api.gui.game.isSavegameUIBlocked` via `0x10135a0` |
| `app.saveGame` (`0xdbc1c0`) | Write `1` (`0xdbc42e`) | Sets `+0x1188 = 1` and `+0xe40 = 0` **without checking or asserting** `!IsCurrentlySaving()` |
| `app.saveGame` completion (`0xdbd160`) | Write `0` (`0xdbd534`) | Invokes Lua callback (if state alive), removes its `"SAVE"` overlay by ID, shows error `0xd05` if `!success`, then clears `+0x1188 = 0` and `+0xe40 = 0` **without asserting** |

`makeGameSaveCmd` (`0x9f3410`) has **exactly two callers** in the entire binary: `AutoSave2` (`0x65a780`) and `app.saveGame` (`0xdbc1c0`). No other code path queues a `GameSave` command. Crash/post-mortem saving (`0x660eb0` -> `0x6625a0`) bypasses both `CommandList::Add` and `+0x1188`.

**Root cause of D-104:** `app.saveGame` (`0xdbc1c0` / `0xdbd160`) manipulates the exact same `*(uint8_t*)(CGameUI + 0x1188)` flag as `AutoSave`. When the game's `AutoSave` set `+0x1188 = 1`, MF3 held its `GameSave` command, ran a synchronised save via `app.saveGame` (whose completion `0xdbd160` cleared `+0x1188 = 0`), and then released the held `AutoSave` command, `AutoSave::<lambda_1>` (`0x666ce0`) ran with `+0x1188 == 0` and aborted at `GameUI.cpp:2511`.

### 2.3 Scheduler (`CGameUI + 0xe40`, `GlobalSettings + 0x18`, `[STAT]`)

- `*(int64_t*)(CGameUI + 0xe40)` stores elapsed microseconds since the last save/reset (not a next-deadline timestamp). `CGameUI::CGameUI` initializes it to `-2` (`0x649191`).
- `GetGlobalSettings()` (`0x2c7790`) returns `g_globalSettings`; `autosaveIntervalMinutes` is stored as an `int32_t` at `+0x18` (parsed in `0x2bc300`).
- In `UI::CGameUI::DoStep(this, time, deltaTime)` (`0x660274..0x6602ee`):
  1. If `*(int32_t*)(g_globalSettings + 0x18) <= 0`: autosave logic is skipped.
  2. Queries `0x27d7720(overlayMgr, "AUTOSAVE")`. Only when `0` (no active overlay tagged `"AUTOSAVE"` — which matches both `"Autosave..."` and the `0xd05` error banner), `+0xe40` advances: if `< 0`, `+0xe40 += 1` (skipping `deltaTime` for the first two frames after load); otherwise `+0xe40 += deltaTime`.
  3. Computes `threshold = (int64_t)autosaveIntervalMinutes * 60'000'000` (`0x3938700`).
  4. If `*(uint8_t*)(this + 0x1188) == 0` and `*(int64_t*)(this + 0xe40) > threshold`: calls `UI::CGameUI::AutoSave(this)` (`0x6602e2`) and **immediately executes `*(int64_t*)(this + 0xe40) = 0`** (`0x6602e7`).
- When a `GameSave` command from `AutoSave` is dropped and never completes, `AutoSave::<lambda_1>` never removes its `"Autosave..."` overlay, so the indicator remains on screen permanently and `0x27d7720(overlayMgr, "AUTOSAVE")` stays non-zero, freezing `+0xe40` permanently (preventing any second native autosave even if `app.saveGame` later clears `+0x1188`).

### 2.4 Manual save, quick save, and overlap (`[STAT]` + `[TO VERIFY]`)

Inspection of `base/content/gui.zip` confirms `[STAT]`:

- **Manual save** (`gui/menu/save_game_page.tl:189-207`) calls `app.saveGame(name, cb, isMapEditor, false)`. Passing `param_6 = false` updates `CGameUI + 0xd48` (the default savegame name).
- **Quick save** (`gui/main/game.tl:840-846`, input action `IA_QUICKSAVE`) calls `app.saveGame(name, cb, isMapEditor, true)`. Passing `param_6 = true` leaves `CGameUI + 0xd48` unchanged (same as MF3's synchronised save).
- **Pause menu** (`gui/main/pause_menu.tl:69-71`, `138-179`) polls `api.gui.game.isSavegameUIBlocked()` (`0x661670`) to disable Save, Load, and Quit buttons while `+0x1188 != 0`.

When MF3's `app.saveGame` overlaps a manual or quick save:

- **No `GameUI.cpp:2511` crash `[STAT]`:** neither `0xdbc1c0` nor `0xdbd160` asserts on `+0x1188`.
- **No stuck `"Saving..."` overlay `[STAT]`:** each `app.saveGame` call allocates its own overlay ID (`0x27d7710`) and its callback removes only that ID (`0x27d7760`).
- **Premature clear of `+0x1188` `[STAT]`:** because `+0x1188` is a boolean rather than a reference count, whichever `app.saveGame` finishes first clears `+0x1188 = 0` and `+0xe40 = 0` while the second `GameSave` command is still queued or running. During that window, `isSavegameUIBlocked()` can briefly return `false`. With `AutoSave` hooked, native autosave cannot fire during that window.
- **Sequential execution `[STAT]` / `[TO VERIFY]`:** both commands are enqueued into `CommandList::Add` (`0x9db1c0`) and executed sequentially by the command dispatcher; interaction between two overlapping saves writing back-to-back during a held synchronised tick has not been tested in-game.

## 3. Runtime method

Every step below was verified on `TransportFever3.exe` (build 40444) to produce **exact count == 1** (`[STAT]`). Any count != 1 must fail-closed. No RVAs, struct offsets, or byte signatures are stored in code.

1. **Primary string anchor:** find null-terminated ASCII `"UI::CGameUI::AutoSave"` in `.rdata` (`count == 1`, `0x3716110`). Find all RIP-relative `LEA` instructions in `.text` referencing it (`count == 1`, `0x65ad29`). Resolve its containing `.pdata` root entry -> `auto_save_rva` (`0x65a9c0`, `[0x65a9c0, 0x65ad4a)`).
2. **Co-located string cross-checks:**
   - Null-terminated `"!IsCurrentlySaving()"` in `.rdata` (`count == 1`, `0x3716128`) -> RIP-relative `LEA` in `.text` (`count == 1`, `0x65ad3d`) -> `.pdata` root **must equal** `auto_save_rva`.
   - Null-terminated `"Autosave..."` in `.rdata` (`count == 1`, `0x3716100`) -> RIP-relative `LEA` in `.text` (`count == 1`, `0x65aaca`) -> `.pdata` root **must equal** `auto_save_rva`.
3. **Completion lambda and vtable cross-check:**
   - Null-terminated `"UI::CGameUI::AutoSave::<lambda_1>::operator ()"` in `.rdata` (`count == 1`, `0x37160b8`) -> `LEA` in `.text` (`count == 1`, `0x666d53`) -> `.pdata` root `lambda_rva` (`0x666ce0`).
   - Null-terminated `"IsCurrentlySaving()"` in `.rdata` (`count == 1`, `0x37160e8`) -> `LEA` in `.text` (`count == 1`, `0x666d67`) -> `.pdata` root **must equal** `lambda_rva`.
   - Locate all 8-byte-aligned `.rdata` pointers equal to `image_base + lambda_rva` (`count == 1`, `0x3717ca8`, slot 2 at `+0x10` of `std::_Func_impl_no_alloc` vtable `vtable_rva = slot_rva - 0x10 = 0x3717c98`).
   - Verify `auto_save_rva` contains an `LEA` referencing `vtable_rva` (`count == 1` inside `auto_save_rva`, `0x65abff`).
4. **`CommandList::Add` path cross-check** (requires `add_rva` from `resolve_command_list_add`):
   - Scan direct `CALL rel32` targets inside `auto_save_rva`; require **exactly 1** callee (`auto_save2_rva`, `0x65a780`) that itself contains a direct `CALL rel32` to `add_rva` (`count == 1` inside `auto_save2_rva`, `0x65a965`).
   - Verify direct `CALL rel32` callers of `auto_save2_rva` across `.text` has `count == 1` (`0x65ac50` inside `auto_save_rva`).
5. **Single-caller guard:** scan all direct `CALL rel32` instructions to `auto_save_rva` across `.text`; require `count == 1` (`0x6602e2`, inside `UI::CGameUI::DoStep` `[0x65f700, 0x6603c6)`).

### Risks

- **Inlining `AutoSave` into `DoStep` in a future build:** the assertion strings would resolve to `DoStep` (`0x65f700`), which is a virtual method with `0` direct `CALL` sites, so step 5 (`callers == 1`) fails closed instead of hooking the frame loop.
- **Inlining `AutoSave2` into `AutoSave`:** step 4 fails closed (detectable; a future build that inlines `AutoSave2` would have `auto_save_rva` calling `add_rva` directly).
- **Second caller added in a future build:** step 5 fails closed until verified that the new caller also resets the timer or expects no side effects.
- **Stripped assertion strings:** steps 1–3 fail closed; fallback anchor if ever needed would be the RTTI type descriptor `.?AV<lambda_1>@?1??AutoSave@CGameUI@UI@@AEAAXXZ@` (`0x3d97c60`), not used on 40444.

## 4. Contract

- **Hook target:** entry of `UI::CGameUI::AutoSave` (build 40444 RVA `0x65a9c0`, `.pdata` root `[0x65a9c0, 0x65ad4a)`, non-chained).
- **Hook type:** SafetyHook inline hook at function entry (`noexcept` detour).
- **ABI and signature:** Microsoft x64 calling convention, `void __cdecl (void* game_ui)` — `rcx = UI::CGameUI* this`, no other arguments, `void` return `[STAT]`.
- **Behaviour when active (session running):** return immediately without invoking the trampoline. Optionally notify the host's autosave controller that the game's `autosaveIntervalMinutes` interval has elapsed so the host can schedule a synchronised save via `app.saveGame` without reading `settings.lua`. When no session is active, forward to the original trampoline.
- **Timer rearm:** **not required `[STAT]`**. `UI::CGameUI::DoStep` immediately zeroes `*(int64_t*)(this + 0xe40)` right after `CALL AutoSave` (`0x6602e7`), so an immediate return will not busy-loop and will naturally be called again after another `autosaveIntervalMinutes`.
- **Prologue layout and relocations (build 40444, `[STAT]`):**
  - First three instructions save `RBX`, `RSI`, `RDI` to shadow space (`MOV [RSP+0x10], RBX` = 5 B; `MOV [RSP+0x18], RSI` = 5 B; `MOV [RSP+0x20], RDI` = 5 B), followed by `PUSH RBP` (1 B).
  - A 5-byte near jump overwrites 1 instruction (5 B); a 14-byte far jump fallback overwrites 3 instructions (15 B).
  - **Zero RIP-relative instructions** appear in the first 39 bytes (the first RIP-relative instruction is at `+0x27`, loading `__security_cookie`), and there are no branch targets inside the prologue.
- **Thread:** UI/render thread (`"Render Thread"`, same thread as `UI::CGameUI::DoStep`, `CommandList::Add`, and `app.saveGame`) `[STAT]`; runtime thread-ID check `[TO VERIFY]`.

## 5. Not established

- **In-game verification of the hook `[TO VERIFY]`:** the entry hook on `UI::CGameUI::AutoSave` has not been built or run in-game yet; confirming zero hanging overlay on joiner, absence of `GameUI.cpp:2511`, and periodic re-entry every `autosaveIntervalMinutes` on host requires an in-game run.
- **Thread ID in a running game `[TO VERIFY]`:** `"Render Thread"` is statically present as a stub argument at the entry of `DoStep` (`0x65f759`); exact thread equality with `CommandList::Add` and `app.saveGame` in a live session is not newly measured here (consistent with `docs/re_notes/sync_spike_40444.md`).
- **Secondary flag in `IsSavegameUIBlocked` (`0x661670` -> `0x4f9b20`) `[NOT ESTABLISHED]`:** checked `0x661670` and `0x4f9b20` (reads `*(uint8_t*)(*( *(this+0xef0) + 8 ) + 0x98) + 0x748`), did not trace all writers of that secondary flag.
- **Exact meaning of `CGameUI + 0xd40` `[HYPOTHESIS]`:** confirmed `[STAT]` that `AutoSave` passes `*(uint8_t*)(this + 0xd40)` as `isMapsave` to `AutoSave2` -> `makeGameSaveCmd`; assumed to be the map-editor flag, not traced back to `CGameUI` construction arguments.
- **Concurrent manual save + synchronised `app.saveGame` in `apply_command` `[TO VERIFY]`:** checked `app.saveGame` (`0xdbc1c0`) and its completion callback (`0xdbd160`); did not inspect `apply_command` (`0x9dfb80`) case 13 or `StandardSaveGameBackend` for re-entrancy or file-name collision when a manual save runs immediately before or after our synchronised save during a held tick.
