# ENTRY.md: mapa projektu `MultiFever3`

Punkt wejścia dla agentów i ludzi. Stan: architektura v1 (uproszczone MVP). Moduły oznaczone *(planowane)* jeszcze nie istnieją w repo.

## 1. Kolejność czytania

1. `AGENTS.md`: zakazy, clean-room, build.
2. Ten plik: znajdź zadanie w tabeli routingu (sekcja 4).
3. Specyfikacje: `docs/ARCHITECTURE.md` (decyzje, fazy), `docs/PROTOCOL.md` (ramki), `docs/SPIKE.md` (fakty do weryfikacji w grze).

## 2. Mapa modułów

| Ścieżka | Rola | Dozwolone zależności | Weryfikacja |
| :--- | :--- | :--- | :--- |
| `core/` | `mf3_core`: czyste C++23: typy, ramki, protokół, `ITransport`, kolejka lockstepu, bariera, sumy stanu, resync, diagnostyka, interfejsy pod v2 | STL, zstd | `ctest --preset linux-clang` (+ gcc, MSVC w CI) |
| `game_bridge/` *(planowane)* | `mf3_bridge.dll`: SafetyHook, `symbol_resolver`, WinSock2, SHA-256 (BCrypt), mostek Lua | `mf3_core`, Win32, `ws2_32`, `bcrypt`, SafetyHook, Zydis | kompilacja w CI (Windows) + test w grze (Windows) |
| `proxy/` *(planowane)* | `version.dll` ładujący `mf3_bridge.dll` | Win32 | kompilacja w CI + start gry |
| `mod/` *(planowane)* | mod TF3 w Teal, UI przez `ModEntryPointExtension` | `base/tealdef`, `api/tealdef` | `tl check` + gra |
| `tests/` | testy Catch2 dla `core/`, loopback TCP | `mf3_core`, Catch2 | `ctest` |
| `tools/` *(planowane)* | generator `target_table.gen.hpp` z Ghidry, harness 2 instancji | Python 3, Ghidra, PowerShell | ręcznie na Windows |
| `docs/` | architektura, protokół, spike, notatki RE | n/d | źródło prawdy |

## 3. Przepływ danych (v1)

```text
[UI w grze (Teal)] → akcja gracza → komenda api.cmd
        │
        ▼ (game_bridge: przechwycenie komendy [DO WERYFIKACJI: owinięcie w Lua])
[CMD_SUBMIT] ──TCP──► HOST (sekwencer): kolejkowanie, tick, bbox
                          │
        ◄── TICK_BUNDLE (każdy tick: komendy + granted_tick) ──┘
        │
        ▼ wykonanie komend na target_tick w jednakowej kolejności
[symulacja gry] ──► bariera: stop przy granted_tick (oficjalne API pauzy)
        │
        ▼ co N ticków
[STATE_SUM z API Lua] ──► host porównuje
        │ rozbieżność
        ▼
[diagnostyka + resync całej sesji: save hosta → zstd → RESYNC_CHUNK → reload]
```

## 4. Routing zadań

| Zadanie dotyczy | Czytaj najpierw | Edytuj | Test |
| :--- | :--- | :--- | :--- |
| Ramki, handshake, serializacja | `docs/PROTOCOL.md` | `core/net/` | testy ramek w `tests/core/` |
| Gniazda, `ITransport` | `docs/PROTOCOL.md` §1–2 | `core/net/transport`, `game_bridge/net/` | loopback w `tests/integration/` |
| Kolejka komend, bariera | `docs/ARCHITECTURE.md` §3.3 | `core/lockstep/` | testy w `tests/core/` |
| Sumy stanu, resync | `docs/PROTOCOL.md` §3.3, §6 | `core/sync/` | testy w `tests/core/` |
| Nowy hook, cel runtime | `docs/ARCHITECTURE.md` §3.1, notatki w `docs/re_notes/` | `game_bridge/` (tabela celów, `symbol_resolver`) | kompilacja CI + test w grze |
| Determinizm (`makeseed`, dryf) | `docs/ARCHITECTURE.md` §3.4 | `game_bridge/hooks/` | harness 2 instancji |
| Firmy (Faza 4) | `docs/ARCHITECTURE.md` §3.6 | `core/company/`, `game_bridge/company/` | testy + sesja 2 firm |
| UI i skrypty | `docs/ARCHITECTURE.md` §3.7 | `mod/` | `tl check` |
| Build, CI, zależności | `AGENTS.md` §4 | `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `.github/` | CI |

## 5. Kontrakty między warstwami

1. **Tabela celów:** wygenerowany nagłówek `game_bridge/include/mf3/bridge/target_table.gen.hpp` (generator w `tools/ghidra/`). Zawiera wyłącznie nazwy klas RTTI, stringi asercji i nazwy funkcji Lua. Bez offsetów i AOB, bez parsera JSON. `symbol_resolver` weryfikuje każdy cel w runtime, błąd = fail-closed.
2. **`mf3_native` (C++ ↔ Teal):** jedna tabela modułowa `require("mf3_native")`. Każda funkcja ma typy w `mod/tealdef/mf3_native.d.tl`. Funkcje nie rzucają wyjątków, zwracają `(wynik, err_msg)`.
3. **Protokół:** jedno połączenie TCP, `docs/PROTOCOL.md`. Handshake niesie `game_build`, `mf3_version`, hash aktywnych hooków i hash zestawu modów.

## 6. Fazy i DoD

Fazy po kolei, szczegóły w `docs/ARCHITECTURE.md` §7.

- **Faza 0: spike (Windows).** Wyniki do `docs/re_notes/`. Oczekuje na czystą instalację gry.
- **Faza 1: szkielet i determinizm.** `core/` w CI, proxy, `symbol_resolver` fail-closed, pomiar dryfu, dziennik komend, zrzut diffu.
- **Faza 2: lockstep, wspólna firma.** Jedno TCP, handshake z hashami, bariera, UI Host/Join, sesja 2 graczy.
- **Faza 3: desync i resync.** `STATE_SUM`, resync pełnego save'a.
- **Faza 4: Separate Companies.**
