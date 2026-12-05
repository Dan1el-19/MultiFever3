# AGENTS.md: zasady pracy agentów AI w `MultiFever3`

Wiążące reguły dla każdego agenta pracującego w tym repozytorium. **Najpierw przeczytaj `docs/STATUS.md`** (stan, otwarte PR, co dalej), potem `ENTRY.md`; decyzje i ich powody: `docs/DECISIONS.md`. Wersja zgodna z architekturą v1 (`docs/ARCHITECTURE.md`).

## 1. Kontekst, licencja, clean-room

- Cel: mod multiplayer do *Transport Fever 3*. Windows x64, IP-only, bez Steamworks, bez launchera.
- Prefiks nazw: `mf3_` / `mf3::` (`mf3_core`, `mf3_bridge.dll`, `mf3_native`).
- Język natywny: C++23. Rust odrzucony, nie proponować.
- **Clean-room (zmiana 2026-12-04, D-57):** kod **MPFever** (GPL-3.0-or-later od wersji po 0.4.5) WOLNO kopiować i adaptować, **z atrybucją**: w nagłówku pliku (autor, repo, plik, commit), wpis w `THIRD_PARTY_LICENSES.txt`, zachowanie not praw autorskich i oznaczenie zmian; kopiowany kod GPL wiąże repo z GPL-3.0 na stałe (D-03). Skopiowane fragmenty MIT (TPF3-MP w MPFever) zachowują notę MIT (D-53). Domyślnie nadal piszemy własną, szybszą implementację, a kopiujemy tylko to, co jest dobre i zoptymalizowane. Reguły §2 (bez AOB, bez twardych adresów, resolver w runtime) obowiązują także dla skopiowanego kodu: sygnatury bajtowe MPFever służą jako mapa do Ghidry, nie trafiają do kodu. **ZAKAZ kopiowania, parafrazowania i adaptowania kodu `SwiftFever` i `FeverLink3` (PolyForm Noncommercial) pozostaje bez zmian.** Dozwolone źródła: kod z tego repo, kod MPFever i TPF3-MP (MIT) z atrybucją, oficjalne `base/tealdef` i `api/tealdef`, oficjalna dokumentacja TF3, własne wyniki spike'u (`docs/spike_40444.md`, `docs/re_notes/`).
- Licencja repo: obecnie GPL-3.0 (`LICENSE`). Spec zakładała własną licencję autora. Obowiązuje GPL-3.0 (`docs/HANDOFF.md` §1: wybór właściciela); finalność do potwierdzenia (`docs/DECISIONS.md` D-03). Nie zmieniaj `LICENSE` bez polecenia właściciela.
- **Zależności:** tylko licencje permisywne (BSL-1.0, MIT, BSD-3-Clause, Apache-2.0). Zakaz GPL/LGPL/AGPL (wyjątek: kod skopiowany z MPFever wg D-57, nie jako biblioteka, z atrybucją). Jeśli biblioteka ma podwójną licencję (np. zstd: BSD-3-Clause OR GPL-2.0), wybierz permisywną i zapisz wybór. Każda nowa zależność: wpis w `THIRD_PARTY_LICENSES.txt` z wersją i licencją, sprawdzonymi w aktualnym źródle (nie z pamięci).

## 2. Twarde granice architektoniczne

1. **`core/` vs `game_bridge/`.** `core/` to czyste, przenośne C++23 (MSVC, Clang, GCC). ZAKAZ `<windows.h>`, `<winsock2.h>`, nagłówków SafetyHook/Zydis i czegokolwiek specyficznego dla `TransportFever3.exe` w `core/`. Protokół, ramki, kolejka lockstepu, bariera, sumy stanu, logika resyncu i diagnostyka żyją w `core/` i mają testy w `tests/core/`. Interfejsy pod v2 (`IStateHasher`, `IStatePatcher`) to czyste interfejsy bez implementacji.
2. **Transport.** Jedno połączenie TCP. Wolno tylko WinSock2 / gniazda BSD za cienką warstwą `ITransport`. ZAKAZ: ENet, GameNetworkingSockets, OpenSSL, Protobuf, Steamworks, MsQuic. SHA-256 przez BCrypt w `game_bridge/`; `core/` zna tylko `Hash256` i interfejs hashowania.
3. **Hooki i fail-closed.** Hooki inline wyłącznie przez SafetyHook. ZAKAZ twardych adresów, offsetów i AOB. Cele opisane są nazwami klas RTTI, stringami asercji, nazwami funkcji Lua i nazwami importów z kształtem funkcji, rozwiązywanymi w runtime (`symbol_resolver`). Błąd któregokolwiek krytycznego celu ⇒ cały moduł w stanie fail-closed (blokada Host/Join, log, komunikat w UI). Zakaz cichego wyłączania pojedynczych hooków. Hash aktywnych hooków jest w handshake.
4. **Modyfikacja pamięci gry jest dozwolona** (decyzja właściciela z 2026-12-01, bez ograniczeń zakresu; potrzebna m.in. do wstrzymywania i wstrzykiwania komend oraz losowości skryptów). Fail-closed z pkt 3 obowiązuje jako zasada inżynierska: bez kompletu rozwiązanych celów żadnych zapisów ani hooków zmieniających zachowanie gry. Plików gry na dysku (exe, dll) nie modyfikujemy. Projekt resyncu v1 (przeładowanie save'a hosta) bez zmian.
5. **Firmy.** `acting_company_id` w każdej komendzie od początku. ZAKAZ globalnego nadpisywania `getPlayer()` bez strażnika RAII (`ScopedCompanyContext`, Faza 4).
6. **Skrypty gry (Teal/Lua).** Piszemy w Teal (`.tl`). ZAKAZ zmiennych globalnych (używaj `local`; wyjątek: `function data()` w plikach zasobów). UI wyłącznie przez `ModEntryPointExtension`. ZAKAZ hookowania Vulkana, ImGui, bundlerów JS/TS.
7. **Fakty niepotwierdzone** (Lua 5.2, RTTI w exe, determinizm `pairs()`, możliwość owinięcia `api.cmd`) traktuj jako hipotezy do weryfikacji w spike'u. Nie zakładaj ich w kodzie bez oznaczenia i nie zgaduj sygnatur ani układów struktur.

## 3. Standardy kodu

- C++23. `core/`: MSVC `/W4 /WX`, Clang i GCC `-Wall -Wextra -Wpedantic -Werror`. Formatowanie: `.clang-format`, analiza: `.clang-tidy` (preset `linux-clang`, tylko targety produkcyjne przez `mf3_enable_tidy`, nie testy).
- Wyjątki nie przekraczają granicy hooków i `extern "C"` (`noexcept` na detourach i callbackach). Błędy w `core/` i `game_bridge/` zwracaj jako `mf3::core::Result<T>` (własny, minimalny odpowiednik `std::expected<T, Errc>`; `std::expected` nie jest dostępne w Clang 18 z libstdc++ 13, sprawdzone lokalnie: `__cpp_concepts` = 201907). Błędy to wartości `Errc` zwracane przez `fail()`; nie rzucamy wyjątków.
- Brak niedeterminizmu w ścieżce symulacji: zakaz `std::unordered_*` tam, gdzie kolejność iteracji wpływa na logikę lub hash (posortowane wektory lub `std::map`).
- Sieć: little-endian, pola stałej szerokości, **bez floatów**. Każdy `count`/`len` sprawdzany względem `payload_len` przed alokacją.
- Teal: `tl check` bez błędów i ostrzeżeń; sygnatury wywołań C++ z Lua w `mod/tealdef/mf3_native.d.tl`.

## 4. Build i weryfikacja

Do 2026-12-01 praca i buildy odbywały się w chmurze (Linux); od tej pory właściciel pracuje w lokalnych sesjach (Windows z grą), więc lokalnie wolno używać też presetów `windows-msvc`/`windows-mingw`. CI w GitHub Actions (Linux clang i gcc, Windows MSVC) pozostaje bramką dla merge. Wersje przypięte (sprawdzone 2026-12-01 w aktualnych źródłach):

| Element | Wersja | Licencja |
| :--- | :--- | :--- |
| Catch2 | 3.16.1 | BSL-1.0 |
| zstd | 1.6.0 | BSD-3-Clause OR GPL-2.0-only (wybór: BSD-3-Clause) |
| SafetyHook | 0.7.0 | BSL-1.0 |
| Zydis | 4.1.1 | MIT |
| vcpkg (baseline w `vcpkg.json`) | ed403b3 (master, 2026-12-01) | MIT |
| Runnery CI | `ubuntu-24.04`, `windows-2025` | n/d |

`ubuntu-latest` migruje na 26.04 (zapowiedź GitHub z 2026-09-17), dlatego CI przypina `ubuntu-24.04`.

```bash
# Rdzeń core/ (Linux, szybka pętla)
cmake --preset linux-clang
cmake --build --preset linux-clang
ctest --preset linux-clang --output-on-failure
# analogicznie: linux-gcc; Windows: windows-msvc (VS) albo windows-mingw (llvm-mingw, bez Visual Studio)
```

Po zmianie w `core/` uruchom co najmniej jeden preset Linux lokalnie, a CI sprawdza resztę. Po zmianie w `mod/`: `tl check` (gdy powstanie konfiguracja). Zmian w `game_bridge/` nie da się uruchomić w chmurze: kompiluje je CI na Windows, a test w grze (2 instancje) wymaga Windows z grą i jest robiony przez właściciela.

Przy porażce testów uruchamiaj ponownie tylko to, co padło.

## 5. Protokół pracy

1. Przed pierwszą linią kodu: `docs/STATUS.md`, `ENTRY.md` (routing), nagłówki docelowego modułu.
2. Brak informacji o binarce TF3: NIE zgaduj. Dopisz symbol do listy "potrzebne ze spike'u" i zatrzymaj się.
3. Wersje, licencje i zachowanie zewnętrznych narzędzi weryfikuj w aktualnych źródłach web. Brak potwierdzenia: napisz to wprost.
4. Minimalny zakres zmian. Bez pobocznych refaktorów.
5. Nowa logika w `core/` = nowy test w `tests/core/` (dla błędu najpierw test reprodukujący).
6. Nowy plik, typ wiadomości lub funkcja `mf3_native`: zaktualizuj w tym samym commicie `ENTRY.md` oraz `docs/PROTOCOL.md` lub `mod/tealdef/mf3_native.d.tl`.
7. Komunikacja z właścicielem w sesjach czatu: po polsku, zwięźle. Artefakty w repozytorium: po angielsku (sekcja 6).
8. Aktualizuj dokumentację razem ze zmianą: merge PR, wynik testu w grze albo nowa decyzja = zmiana w `docs/STATUS.md` (tabela PR, kolejność kroków) i, dla decyzji, wiersz w `docs/DECISIONS.md` (z datą i uzasadnieniem; identyfikatorów nie przenumerowuj).
9. Eksperymenty w `game_bridge/` są domyślnie WYŁĄCZONE i włącza je `mf3\config.txt`. Testy w grze robi właściciel w jednej zbiorczej sesji (`docs/testing/README.md`); na KOPII zapisu, wyjście z gry bez zapisu, instalacja i przywracanie przez `tools/mf3_dev.ps1`. Innych instalacji gry (np. `F:\`) nie ruszaj.
10. Zmiany w `net/` prowadzi osobny zewnętrzny agent właściciela: przygotuj je jako prompt dla niego (wzór: `docs/reviews/pr16_fix_prompt.md`), chyba że właściciel poleci inaczej. Merge'e do `main` robi właściciel lub na jego wyraźne polecenie.

## 6. Repository language and style

The repository is public. From 2026-12-05:

1. All repository text is written in **English** in a neutral, professional tone: documentation, code comments, commit messages, pull request titles and descriptions, and issue/review comments. Do not address individuals ("you", the owner) in documents; describe facts, decisions and state impersonally.
2. Conversation with the owner in chat sessions stays in **Polish** and short (section 5, item 7).
3. Pull requests: a clear title in the imperative or conventional form (`area: change`), a description with scope, verification and open points, and the repository's PR template when present. Commit messages: a short subject line, then a body that explains why.
4. Documents written before this rule are still in Polish. Every new or substantially edited document is written in English. Existing documents are migrated by dedicated translation tasks (one per document group, no mixing with feature changes); until a document is migrated, keep its language consistent within the file.
5. Keep `PROGRESS.md` current: it is the single source of status, branch/PR map and task queue. Other documents must not duplicate that state.
