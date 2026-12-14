# AGENTS.md: working rules for AI agents in `MultiFever3`

Binding rules for every agent working in this repository. **Read `docs/STATUS.md` first** (state, open PRs, next steps), then `ENTRY.md`; decisions and their reasons: `docs/DECISIONS.md`. This version follows the v1 architecture (`docs/ARCHITECTURE.md`).

## 1. Context, licence, clean-room

- Goal: a multiplayer mod for *Transport Fever 3*. Windows x64, IP-only, no Steamworks, no launcher.
- Name prefix: `mf3_` / `mf3::` (`mf3_core`, `mf3_bridge.dll`, `mf3_native`).
- Native language: C++23. Rust was rejected; do not propose it.
- **Clean-room (change of 2026-12-04, D-57):** code from **MPFever** (GPL-3.0-or-later from the version after 0.4.5) MAY be copied and adapted, **with attribution**: in the file header (author, repository, file, commit), an entry in `THIRD_PARTY_LICENSES.txt`, keeping the copyright notices and marking the changes; copied GPL code binds the repository to GPL-3.0 permanently (D-03). Copied MIT fragments (TPF3-MP inside MPFever) keep their MIT notice (D-53). By default the project still writes its own, faster implementation and copies only what is good and optimised. The rules of section 2 (no AOB, no hard-coded addresses, runtime resolver) also apply to copied code: MPFever's byte signatures serve as a map for Ghidra and do not go into the code. **Copying, paraphrasing and adapting the code of `SwiftFever` and `FeverLink3` (PolyForm Noncommercial) remains FORBIDDEN.** Allowed sources: code from this repository, MPFever and TPF3-MP (MIT) code with attribution, the official `base/tealdef` and `api/tealdef`, the official TF3 documentation, own spike results (`docs/spike_40444.md`, `docs/re_notes/`).
- Repository licence: currently GPL-3.0 (`LICENSE`). The specification assumed the author's own licence. GPL-3.0 applies (`docs/HANDOFF.md` section 1: the owner's choice); whether it is final remains to be confirmed (`docs/DECISIONS.md` D-03). Do not change `LICENSE` without the owner's instruction.
- **Dependencies:** permissive licences only (BSL-1.0, MIT, BSD-3-Clause, Apache-2.0). GPL/LGPL/AGPL are forbidden (exception: code copied from MPFever under D-57, not as a library, with attribution). If a library is dual-licensed (e.g. zstd: BSD-3-Clause OR GPL-2.0), choose the permissive licence and record the choice. Every new dependency: an entry in `THIRD_PARTY_LICENSES.txt` with its version and licence, checked in a current source (not from memory).

## 2. Hard architectural boundaries

1. **`core/` vs `game_bridge/`.** `core/` is pure, portable C++23 (MSVC, Clang, GCC). FORBIDDEN in `core/`: `<windows.h>`, `<winsock2.h>`, SafetyHook/Zydis headers and anything specific to `TransportFever3.exe`. The protocol, frames, lockstep queue, barrier, state sums, resync logic and diagnostics live in `core/` and have tests in `tests/core/`. Interfaces for v2 (`IStateHasher`, `IStatePatcher`) are pure interfaces without an implementation.
2. **Transport.** One TCP connection. Only WinSock2 / BSD sockets behind a thin `ITransport` layer are allowed. FORBIDDEN: ENet, GameNetworkingSockets, OpenSSL, Protobuf, Steamworks, MsQuic. SHA-256 through BCrypt in `game_bridge/`; `core/` knows only `Hash256` and the hashing interface.
3. **Hooks and fail-closed.** Inline hooks only through SafetyHook. FORBIDDEN: hard-coded addresses, offsets and AOB. Targets are described by RTTI class names, assertion strings, Lua function names and import names with the function's shape, resolved at runtime (`symbol_resolver`). A failure of any critical target puts the whole module into the fail-closed state (Host/Join blocked, log, message in the UI). Silently disabling single hooks is forbidden. The hash of the active hooks is part of the handshake.
4. **Modifying the game's memory is allowed** (owner's decision of 2026-12-01, with no limit on scope; needed among other things to hold back and inject commands and the randomness of scripts). Fail-closed from item 3 applies as an engineering rule: without the complete set of resolved targets, no memory writes and no hooks that change the game's behaviour. Game files on disk (exe, dll) are not modified. The v1 resync design (reloading the host's save) is unchanged.
5. **Companies.** `acting_company_id` in every command from the start. FORBIDDEN: overriding `getPlayer()` globally without an RAII guard (`ScopedCompanyContext`, Phase 4).
6. **Game scripts (Teal/Lua).** Scripts are written in Teal (`.tl`). Global variables are FORBIDDEN (use `local`; exception: `function data()` in resource files). UI only through `ModEntryPointExtension`. FORBIDDEN: hooking Vulkan, ImGui, JS/TS bundlers.
7. **Unconfirmed facts** (Lua 5.2, RTTI in the exe, determinism of `pairs()`, the possibility of wrapping `api.cmd`) are hypotheses to be verified in the spike. Do not assume them in code without marking them, and do not guess signatures or structure layouts.

## 3. Code standards

- C++23. `core/`: MSVC `/W4 /WX`, Clang and GCC `-Wall -Wextra -Wpedantic -Werror`. Formatting: `.clang-format`; analysis: `.clang-tidy` (preset `linux-clang`, production targets only through `mf3_enable_tidy`, not tests).
- Exceptions do not cross the boundary of hooks and `extern "C"` (`noexcept` on detours and callbacks). Errors in `core/` and `game_bridge/` are returned as `mf3::core::Result<T>` (an own, minimal equivalent of `std::expected<T, Errc>`; `std::expected` is not available in Clang 18 with libstdc++ 13, checked locally: `__cpp_concepts` = 201907). Errors are `Errc` values returned by `fail()`; exceptions are not thrown.
- No nondeterminism in the simulation path: `std::unordered_*` is forbidden where the iteration order affects the logic or a hash (sorted vectors or `std::map`).
- Network: little-endian, fixed-width fields, **no floats**. Every `count`/`len` is checked against `payload_len` before allocation.
- Teal: `tl check` without errors or warnings; signatures of C++ calls from Lua in `mod/tealdef/mf3_native.d.tl`.

## 4. Build and verification

Until 2026-12-01 work and builds took place in the cloud (Linux); since then the owner also works in local sessions (Windows with the game), so the `windows-msvc`/`windows-mingw` presets may also be used locally. CI in GitHub Actions (Linux clang and gcc, Windows MSVC) remains the gate for merging. Pinned versions (checked on 2026-12-01 in current sources):

| Element | Version | Licence |
| :--- | :--- | :--- |
| Catch2 | 3.16.1 | BSL-1.0 |
| zstd | 1.6.0 | BSD-3-Clause OR GPL-2.0-only (choice: BSD-3-Clause) |
| SafetyHook | 0.7.0 | BSL-1.0 |
| Zydis | 4.1.1 | MIT |
| vcpkg (baseline in `vcpkg.json`) | ed403b3 (master, 2026-12-01) | MIT |
| CI runners | `ubuntu-24.04`, `windows-2025` | n/a |

`ubuntu-latest` is migrating to 26.04 (GitHub announcement of 2026-09-17), so CI pins `ubuntu-24.04`.

```bash
# core/ (Linux, fast loop)
cmake --preset linux-clang
cmake --build --preset linux-clang
ctest --preset linux-clang --output-on-failure
# likewise: linux-gcc; Windows: windows-msvc (VS) or windows-mingw (llvm-mingw, without Visual Studio)
# AddressSanitizer + UndefinedBehaviorSanitizer (also a CI job): linux-gcc-sanitize
```

After a change in `core/`, run at least one Linux preset locally; CI checks the rest. Code that parses bytes from the network, the save or the game's memory (decoders, resolvers) should also be run once under `linux-gcc-sanitize`. After a change in `mod/`: `tl check` (once a configuration exists). Changes in `game_bridge/` cannot be run in the cloud: CI on Windows compiles them, and the in-game test (2 instances) needs Windows with the game and is done by the owner.

When tests fail, rerun only what failed.

## 5. Working protocol

1. Before the first line of code: `docs/STATUS.md`, `ENTRY.md` (routing), the headers of the target module.
2. Missing information about the TF3 binary: do NOT guess. Add the symbol to the list "needed from the spike" and stop.
3. Verify versions, licences and the behaviour of external tools in current web sources. Without confirmation, say so explicitly.
4. Minimal scope of changes. No side refactors.
5. New logic in `core/` = a new test in `tests/core/` (for a bug, first a test that reproduces it).
6. New file, message type or `mf3_native` function: update `ENTRY.md` and `docs/PROTOCOL.md` or `mod/tealdef/mf3_native.d.tl` in the same commit.
7. Communication with the owner in chat sessions: in Polish, concise. Repository artefacts: in English (section 6).
8. Update the documentation together with the change: a PR merge, an in-game test result or a new decision = a change in `docs/STATUS.md` (PR table, order of steps) and, for a decision, a row in `docs/DECISIONS.md` (with date and reason; identifiers are not renumbered).
9. Experiments in `game_bridge/` are DISABLED by default and enabled through `mf3\config.txt`. In-game tests are done by the owner in one batched session (`docs/testing/README.md`); on a COPY of the save, leaving the game without saving, installing and restoring through `tools/mf3_dev.ps1`. Do not touch other game installations (e.g. `F:\`).
10. Changes to `net/` are handled by a separate external agent of the owner: prepare them as a prompt for that agent (template: `docs/reviews/pr16_fix_prompt.md`), unless the owner instructs otherwise. Merges to `main` are done by the owner or on the owner's explicit instruction.

## 6. Repository language and style

The repository is public. From 2026-12-05:

1. All repository text is written in **English** in a neutral, professional tone: documentation, code comments, commit messages, pull request titles and descriptions, and issue/review comments. Do not address individuals ("you", the owner) in documents; describe facts, decisions and state impersonally.
2. Conversation with the owner in chat sessions stays in **Polish** and short (section 5, item 7).
3. Pull requests: a clear title in the imperative or conventional form (`area: change`), a description with scope, verification and open points, and the repository's PR template when present. Commit messages: a short subject line, then a body that explains why.
4. Documents written before this rule are still in Polish. Every new or substantially edited document is written in English. Existing documents are migrated by dedicated translation tasks (one per document group, no mixing with feature changes); until a document is migrated, keep its language consistent within the file.
5. Keep `PROGRESS.md` current: it is the single source of status, branch/PR map and task queue. Other documents must not duplicate that state.
