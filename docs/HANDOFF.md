# MultiFever3: dokument przekazania pracy

> **CZĘŚCIOWO NIEAKTUALNY (stan z 2026-12-01 rano).** Aktualny stan, otwarte PR i kolejność dalszych kroków: [`STATUS.md`](STATUS.md); decyzje z uzasadnieniami: [`DECISIONS.md`](DECISIONS.md). Nieaktualne w tym pliku: §2 (tabela PR kończy się na #4; teraz PR 1-21, patrz STATUS), §4 (plan etapów 1-6, zastąpiony sekcją 4 w STATUS), §8 (kolejne kroki). Wciąż trafne: §1 (cel, zasady), §3 (historia decyzji i uproszczeń), §5.1-5.3 (plan spike'a, archiwalnie), §6 (ryzyka), §7 (build).

Stan na 2026-12-01. Dokument ma pozwolić nowej osobie (lub nowej sesji agenta) przejąć projekt bez dostępu do wcześniejszych rozmów. Czytaj razem z `AGENTS.md` (zasady), `ENTRY.md` (mapa), `docs/ARCHITECTURE.md` i `docs/PROTOCOL.md` (specyfikacja v1). Fakty niepotwierdzone są oznaczone **[DO WERYFIKACJI]**.

## 1. Cel i zasady

- **Cel:** niezależny mod multiplayer do *Transport Fever 3* (TF3). Windows x64, połączenia IP-only (IPv4/IPv6), bez Steamworks i bez zewnętrznego launchera. Wspólna firma w v1, potem tryb Separate Companies.
- **Język natywnego rdzenia:** C++23. Rust był rozważany i odrzucony (decyzja z 2026-12-01).
- **Clean-room (twarda zasada):** zakaz kopiowania, parafrazowania i adaptowania kodu `MPFever` (GPL-3.0), `SwiftFever` i `FeverLink3`, w całości, bez wyjątku wersji. Dozwolone źródła: kod z tego repo, oficjalne `base/tealdef` i `api/tealdef`, oficjalna dokumentacja TF3, własne wyniki spike'u. Praca na maszynie, na której skonfigurowany jest MPFever, nie nadaje się do spike'u clean-room (patrz sekcja 5).
- **Licencja repo:** GPL-3.0, wybrana przez właściciela (decyzja z 2026-12-01). Oryginalna spec zakładała własną licencję autora, ale właściciel zostawił GPL-3.0. Zależności muszą mieć licencje zgodne z tym wyborem; w praktyce trzymamy się permisywnych (BSL-1.0, MIT, BSD, Apache-2.0), wykaz w `THIRD_PARTY_LICENSES.txt`.
- **Styl współpracy z właścicielem:** po polsku, zwięźle, bez wstępów. Wersje, licencje i zachowanie zewnętrznych narzędzi sprawdzać w aktualnych źródłach, a brak potwierdzenia pisać wprost. Nie generować kodu bez konkretnego polecenia.

## 2. Stan repozytorium

Repo: `Dan1el-19/MultiFever3`, gałąź domyślna `main`.

| PR | Zawartość | Stan |
| :--- | :--- | :--- |
| #1 | `docs/ARCHITECTURE.md`, `docs/PROTOCOL.md` v1, `AGENTS.md`, `ENTRY.md`, `docs/SPIKE.md`, `THIRD_PARTY_LICENSES.txt` | zmergowany |
| #2 | szkielet: CMake z presetami, vcpkg, clang-format, clang-tidy, CI (Linux clang/gcc, Windows MSVC) | zmergowany |
| #3 | rdzeń `core/`: ramki, protokół, handshake, `Sequencer`, `TickBarrier`, `HostPacer`, `DesyncDetector`, interfejsy v2; 58 testów Catch2 | zmergowany, CI zielone |
| #4 | ten dokument | otwarty |

Zawartość `core/`: `ENTRY.md` sekcja 2a. Nie ma jeszcze: transferu save'a (chunkowanie, zstd), logiki połączenia (heartbeat, timeouty, maszyna stanów sesji), dziennika komend i zrzutu diffu, całego `game_bridge/`, `proxy/`, `mod/` i `tools/`.

## 3. Historia decyzji

### 3.1. Pierwotna specyfikacja
Właściciel przygotował cztery pliki (`AGENTS`, `ENTRY`, `ARCHITECTURE`, `PROTOCOL`) jako szkic bardzo rozbudowanego systemu: dwa gniazda TCP z `BULK_ATTACH`, PID pacing, drzewo Merkle z AVX2, odczyt ECS, `IStatePatcher`, delty Zstd, CORE-MATH i przekierowanie importów matematycznych, runtime probe `lua_State`, SDK dla modów. Dokumenty nie były finalne. Analiza (niespójności i uproszczenia) została zrobiona w osobnym pliku `analysis.md`, którego streszczenie jest poniżej.

### 3.2. Uproszczenia (Z = zostaje, U = upraszczamy, W = wycinamy do v2)

| Obszar | Decyzja |
| :--- | :--- |
| Proxy `version.dll` + SafetyHook | Z |
| Podział `core/` + `game_bridge/`, Catch2, testy bez gry | Z |
| Lockstep komend, host jako sekwencer | Z |
| Dwa gniazda TCP + `BULK_ATTACH` + token | U: jedno połączenie TCP, save chunkami z przeplotem heartbeatów |
| Nagłówek ramki 16 B | U: zostaje, naprawione niespójności, liczby stałoprzecinkowe zamiast floatów |
| Hash aktywnych hooków w handshake (fail-closed) | Z |
| SHA-256 | BCrypt w `game_bridge/` (zakaz OpenSSL), `core/` zna tylko `ISha256` |
| Merkle AVX2, `ecs_reader`, `IStatePatcher` z implementacjami, delty Zstd | W (v2). Desync v1: tanie sumy z API Lua, resync = pełny reload save'a hosta |
| Skaner RTTI i tabela celów | U: mała tabela w wygenerowanym nagłówku |
| PID pacing | W (v2). V1: bariera ticków plus `HostPacer` |
| `build_lock` z bbox | U: kolejność hosta rozstrzyga kolizje. Deduplikacja wyburzeń i przestrzenne bbox: v2 |
| CORE-MATH / przekierowanie IAT | odłożone do pomiaru dryfu na 2 instancjach i 2 CPU |
| `allModParams`, runtime probe, `mf3_sdk` | W (v2). V1: identyczny zestaw modów i parametrów (hash w handshake) |
| Separate Companies | najpierw wspólna firma; `acting_company_id` w protokole od początku |
| Teal + `tl check`, UI przez `ModEntryPointExtension` | Z |

### 3.3. Trzy korekty właściciela do uproszczeń
1. Tabela celów bez offsetów i AOB. Tylko nazwy klas RTTI, stringi asercji i funkcje Lua rozwiązywane w runtime; błąd = fail-closed. Bez parsera JSON.
2. Hash aktywnych hooków zostaje w handshake.
3. Hook `luai_makeseed` w v1, chyba że spike pokaże deterministyczne `pairs()`.

### 3.4. Inne decyzje
- Rust odrzucony, C++23 (2026-12-01).
- GPL-3.0 w repo (wybór właściciela).
- Własny `Result<T>` w `core/` zamiast `std::expected`: Clang 18 (najnowszy na runnerach GitHub) z libstdc++ 13 nie udostępnia `std::expected` (`__cpp_concepts` = 201907, sprawdzone lokalnie). Opis w `AGENTS.md`.
- Semantyka `granted_tick` w `TICK_BUNDLE`: poprzednia wersja protokołu była sprzeczna (klient nie może symulować ticku bez jego komend). Poprawiona w `docs/PROTOCOL.md` (PR #3).
- Zakaz kodu MPFever stosowany w całości, nie "powyżej v0.4.5" jak w pierwotnej spec.
- Fakty od właściciela: TF3 natywnie wspiera Teal, ma `api/tealdef`, `base/tealdef` i `ModEntryPointExtension`; CORE-MATH jest na MIT, MPFever na GPL-3.0.
- Fakty z sieci: SafetyHook BSL-1.0 (0.7.0, wymaga Zydis); Zydis MIT (4.1.1); zstd BSD-3-Clause lub GPLv2 (1.6.0); Catch2 3.16.1. Wersje w `vcpkg.json` (baseline) i `THIRD_PARTY_LICENSES.txt`.

## 4. Plan etapów

Plan ma sześć etapów, zaakceptowany przez właściciela. Kolejność trybów: najpierw wspólna firma, potem Separate Companies.

| Etap | Zakres | Stan |
| :--- | :--- | :--- |
| 1 | Dokumenty v1 | zrobiony (PR #1) |
| 2 | Szkielet repo, CMake, vcpkg, CI | zrobiony (PR #2) |
| 3 | `core/`: ramki, handshake, sekwencer, bariera, sumy desyncu, interfejsy v2 | zrobiony (PR #3) |
| 4 | Harness: host i klient na symulatorze gry (bez gry), z testami rozłączeń, desyncu i resyncu. Obejmuje dokończenie `core/`: maszynę stanów sesji (heartbeat, timeouty z `PROTOCOL.md` §5), transfer save'a (chunkowanie, zstd z sumą kontrolną ramki), dziennik komend i zrzut diffu desyncu | nie zaczęty |
| 5 | Szkielety Windows budowane w CI: `version.dll` (proxy) i `mf3_bridge.dll` z rejestrem hooków w trybie fail-closed, jeszcze bez celów hooków | nie zaczęty |
| 6 | Po spike'u na legalnej kopii gry: pomiar dryfu na 2 instancjach, potem hooki (tabela celów, `symbol_resolver`, przechwycenie `api.cmd`) i mod w Teal (UI Host/Join); sesja 2 graczy we wspólnej firmie, następnie Separate Companies | wymaga Windows z legalną kopią gry |

Fazy produktu (DoD) są w `docs/ARCHITECTURE.md` §7: Faza 0 spike, Faza 1 szkielet i determinizm, Faza 2 lockstep ze wspólną firmą, Faza 3 desync i resync, Faza 4 Separate Companies.

## 5. Spike

### 5.1. Plan
Instrukcja w `docs/SPIKE.md` (części A–D: tealdef, sonda Lua w grze, determinizm `pairs()`, analiza binarki w Ghidrze). Cel: rozstrzygnąć, czy komendy da się przechwytywać w Lua, czy `luai_makeseed` da się zahookować i jest potrzebny, jakie cele runtime trafią do tabeli celów.

### 5.2. Status
Spike został wykonany raz w grze (wyniki wstępne w 5.4), ale na kopii, która nie spełnia wymogu clean-room, więc zostanie powtórzony od nowa na czystej kopii z GOG. Wymaga legalnej, czystej kopii TF3 na Windowsie: kopia o niejasnym pochodzeniu została odrzucona, a konfiguracja MPFever przy instalacji nie pasuje do pracy clean-room. Plan: wersja ze sklepu GOG ([strona gry](https://www.gog.com/en/game/transport_fever_3): gra w sprzedaży, oznaczenie "DRM-free", sprawdzone 2026-12-01). Przed częścią D przeczytać EULA (patrz 6.4).

### 5.3. Wstępne wyniki z publicznej dokumentacji (niesprawdzone w grze)
Źródło: oficjalna dokumentacja skryptowa TF3 (`wiki.transportfever3.com/script-doc/...`). Strony czytane przez narzędzie streszczające, dwie najdłuższe tylko częściowo.

| Obszar | Co dokumentacja mówi | Ocena |
| :--- | :--- | :--- |
| Komendy | `api.cmd` działa w stanie GUI, Engine i w konsoli. W Engine wykonuje się natychmiast, z GUI i konsoli w następnym kroku symulacji | `sendCommand` w Lua, **[DO WERYFIKACJI: sonda B]** |
| Prędkość | `makeGameSetSpeedCmd(speedup)`; osobna komenda prędkości kalendarza. Funkcji pauzy nie znaleziono; `speedup = 0` jako pauza to domysł | **[DO WERYFIKACJI]** |
| Kroki symulacji | `makeGamePerformSimulationStepsCmd(amount)`; czy mody mogą jej użyć, nie wiadomo | **[DO WERYFIKACJI]** |
| Zapis i wczytanie | `app.saveGame`, `app.loadGame`, `saveUserdata`, `loadUserdata`; `deleteSavegame` zablokowane dla modów; dostępność pozostałych dla modów i stanów nieopisana | **[DO WERYFIKACJI]** |
| Odczyt stanu | `api.engine`: licznik ticków (`GameTime`), `GameSpeed`, `Account` (saldo, pożyczka), `PlayerOwned` | kandydaci na `STATE_SUM` |
| Cykl życia skryptu | `update`, `postUpdate`, `handleEvent`, `guiUpdate`, `guiHandleEvent`; częstotliwość wywołań nieopisana | **[DO WERYFIKACJI]** |
| Globalne | zamiast `require` jest `ug_require`; o `io`, `os`, `package`, gniazdach brak informacji | **[DO WERYFIKACJI]** |
| UI | `ModEntryPointExtension` tylko jako sygnatura typu; React: `RegisterWrapperRecipe`, `CallOriginalRecipe`, `ReplaceRecipe` mogą pozwolić opakować komponenty UI | hipoteza przechwytywania akcji gracza |
| `api.gui` | `fireGuiScriptEvent`, `setInGameMenuPause`, `getEstimatedMaximumGameSpeed`, odczyt czasu symulacji; brak API sieci i ogólnego odczytu plików | brak sieci w Lua (wg przeczytanych fragmentów) |
| Sieć | brak API w indeksie; transport prawdopodobnie natywnie (`game_bridge/`) lub osobny proces; pomysł: pliki przez `saveUserdata`/`loadUserdata` jako łącznik | hipoteza |
| Determinizm | nieopisany | nieznane |

### 5.4. Spike na czystej kopii GOG (wykonany)
Wyniki i decyzje: `docs/spike_40444.md`. Poniższa tabela w §5.5 to wcześniejsze, wstępne wyniki; nieaktualne są wiersze o `sendCommand` i `math.random` (`spike_40444.md` §4 i §5).

### 5.5. Wstępne wyniki (archiwalne)
Wyniki z jednego uruchomienia sondy; nie traktować jako ostatecznych do czasu powtórki.

| Pytanie | Wynik |
| :--- | :--- |
| Wersja Lua | Lua 5.2 |
| Sandbox | brak `io` i sieci w Lua |
| Kolejność `pairs()` | niedeterministyczna między restartami gry, więc potrzebny hook `luai_makeseed` |
| `math.random` | deterministyczne |
| `api.cmd.sendCommand` | chroniony, nie da się go owinąć w Lua; przechwycenie komend wymaga hooka natywnego |

Lua kontra kod natywny: duża część sterowania grą wygląda na wykonalną w Lua, ale trzy rzeczy rozstrzygające o architekturze są nieznane: przechwycenie komend z UI, determinizm i sieć.

## 6. Otwarte pytania i ryzyka

1. **Determinizm.** Czy dwie instancje na różnych CPU zachowują się identycznie (matematyka zmiennoprzecinkowa, kolejność `pairs()`, PRNG)? Pierwszy kod w grze ma mierzyć dryf na 2 instancjach i 2 CPU. CORE-MATH i przekierowanie IAT dopiero po pomiarze.
2. **Przechwytywanie komend.** Rozstrzygnięte: przechwyt natywny na `CommandList::Add`; potwierdzenie w grze otwarte (`spike_40444.md` §4 i §8).
3. **`makeseed`.** Rozstrzygnięte: osobna funkcja, hook sprawdzony w grze, jedna kolejność `pairs()` dla kluczy tekstowych (`spike_40444.md` §5.1 i §9). Otwarte: różnice `math.random` w stanach `gs_update`.
4. **EULA.** W EULA zaszytej w grze nie znaleziono zapisu o reverse engineeringu, właściciel zezwolił na analizę (`spike_40444.md` §7). To nie jest porada prawna.
5. **RTTI w exe.** Włączone; `ecs::Engine` i `ecs::ComponentManager` bez własnego RTTI, kotwicą są stringi asercji (`spike_40444.md` §7 i §9).
6. **Pauza symulacji przez oficjalne API** (bariera ticków): czy jest dostępna dla modów i czy działa deterministycznie.
7. **Wielkość save'ów** (160–394 MB wg pierwotnej spec, niepotwierdzone) i czas resyncu przez jedno połączenie TCP.
8. **Zakres współrzędnych świata** (Q24.8 w `bbox`) i format `cmd_data`: zależą od sygnatur `api.cmd`.
9. **Brak szyfrowania i uwierzytelniania** w v1 (świadomy koszt braku OpenSSL). Sesje przez zaufaną sieć/VPN.
10. **Zmiany gry po patchu.** MPFever stracił poprawki synchronizacji przy zmianie buildu; hash hooków i `game_build` w handshake mają to wykrywać.

## 7. Jak budować i testować

- **Presety** (`CMakePresets.json`): `linux-clang` (z clang-tidy), `linux-gcc`, `windows-msvc` (z konsoli deweloperskiej VS). Wymagana zmienna `VCPKG_ROOT`.

```bash
cmake --preset linux-clang
cmake --build --preset linux-clang
ctest --preset linux-clang
```

- **CI** (`.github/workflows/ci.yml`): `format` (clang-format), `linux-clang`, `linux-gcc`, `windows-msvc`. Runnery przypięte do `ubuntu-24.04` i `windows-2025` (`ubuntu-latest` migruje na 26.04). Klon vcpkg na runnerze jest płytki, więc CI pobiera commit z `builtin-baseline`.
- **Środowisko chmurowe:** pobieranie tarballi z `github.com` przez vcpkg bywa blokowane (403). Lokalnie można zbudować Catch2 z klona git i podać `CMAKE_PREFIX_PATH`, z atrapą `VCPKG_ROOT` zawierającą pusty `scripts/buildsystems/vcpkg.cmake`. Ścieżkę vcpkg i MSVC weryfikuje wtedy CI.
- **Wersje i licencje:** `vcpkg.json` (baseline), `THIRD_PARTY_LICENSES.txt`, tabela w `AGENTS.md` §4.
- **Czego nie da się zrobić w chmurze:** uruchomienia gry, testów 2 instancji i spike'u. Wymagają Windows z legalną kopią TF3.
- **Format:** `clang-format --dry-run --Werror` na plikach `.cpp`/`.hpp` (styl w `.clang-format`).

## 8. Kolejne kroki

1. Zrecenzować i zmergować ten PR.
2. Zrobione: spike na czystej kopii z GOG, wyniki w `docs/spike_40444.md`.
3. Etap 4 (czysto chmurowy, można zacząć bez spike'u): harness host + klient na symulatorze gry, maszyna stanów sesji, transfer save'a, dziennik komend. Po dodaniu zstd dopisać wersję do `vcpkg.json` i `THIRD_PARTY_LICENSES.txt` (wybrać licencję BSD-3-Clause).
4. Etap 5 (chmura, CI na Windows): szkielety `version.dll` i `mf3_bridge.dll` z rejestrem hooków fail-closed, bez celów.
5. Zrobione: hook logujący i resolver `CommandList::Add`, mapa 63 typów komend z polami i offsetami, wyjaśnione `math.random` (`docs/re_notes/command_layer_40444.md`). Kod gotowy, niesprawdzony w grze: licznik `GameTime.updateCount` i `set_reseed_world_nonce` dla reseedu. Otwarte: serializacja `WorldBuildProposal`, test reseedu na dwóch instancjach, test w grze deterministycznych `os.time`/`os.clock`/`os.date`/`os.getenv` (kod w PR, `re_notes/lua_os_time_40444.md`; otwarte `api.util.getLocalTime`), tabela celów i `sum_id` do `STATE_SUM`.

## 9. Zasady pracy (skrót)

- Jedna gałąź i jeden PR na etap. Gałęzie agentów: `claude/...`; push poza przydzieloną gałęzią wymaga zgody właściciela.
- Nowa logika w `core/` wymaga testu w `tests/core/`. Nowy typ wiadomości: aktualizacja `docs/PROTOCOL.md` i `ENTRY.md` w tym samym commicie.
- Nie zgadywać sygnatur ani offsetów gry. Brakujący fakt o binarce: zatrzymać się i opisać, co trzeba wyeksportować z Ghidry.
- Każdy PR: opis z zakresem, weryfikacją i otwartymi punktami; CI zielone przed merge. Merge robi właściciel lub na jego wyraźne polecenie.
