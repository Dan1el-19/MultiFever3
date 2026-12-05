# PROGRESS: główny plik postępu MultiFever3

Stan na **2026-12-05, wieczór** (po testach w grze z 2026-12-05 i po scaleniu PR 47, 48, 51, 53 do gałęzi PR 37; head PR 37 = `777f5ce`). Ten plik jest jedynym miejscem, gdzie szybko widać: co działa, co nie, w której gałęzi jest aktualny kod i co robić dalej. Szczegóły techniczne: `docs/STATUS.md` (na `main` jest nieaktualny, aktualna wersja leży na gałęzi PR 37), `ENTRY.md`, `docs/DECISIONS.md`. Zasady pracy: `AGENTS.md`.

**Aktualizuj ten plik w tym samym PR, który zmienia stan** (merge, wynik testu w grze, nowa kolejność zadań).

## 1. Cel i stan jednym akapitem

Cel v1: grywalna sesja 2 graczy (wspólna firma, LAN/VPN) w *Transport Fever 3* (build **40444**, GOG, Windows x64), lockstep przez TCP, bez Steamworks i launchera. Dziś: sieć, protokół, resync, most C++-Lua i automatyzacja testów są gotowe i w części sprawdzone w grze, ale **nie ma jeszcze sesji, w której akcja gracza (budowa) przechodzi między dwiema kopiami gry**, a gra nie jest krokowana pod tick (stan świata obu graczy może się rozjechać). `main` nie dostał nic od PR 34; cała bieżąca praca jest na stosie gałęzi wokół **PR 37**.

## 2. Co działa w grze, co nie, co niesprawdzone

Oznaczenia: **[GRA]** zaobserwowane w uruchomionej grze. Źródła wyników: `docs/testing/wyniki_2026-12-04.md` (PR 35), komentarz z wynikami w PR 37 (z 2026-12-05) i `docs/testing/wyniki_2026-12-05.md` (PR 51).

**Uwaga:** tabela opisuje testy sprzed portu. Poprawki z PR 50 są teraz w gałęzi PR 37 (PR 53), ale **ten kod nie był jeszcze uruchamiany w grze** (build z CI, nie llvm-mingw z testu); wiersze "działa tylko z poprawkami z PR 50" czekają na powtórkę (zadanie 6).

| Obszar | Stan | Dowód |
| :--- | :--- | :--- |
| Automat testów (`discover`, `smoke`), sondy A1 (alokator IPC) i A2 (licznik w `GameTimeChanged`) | **działa** | [GRA] 2026-12-04 i 2026-12-05 |
| `reseed=1`, trzykrotne wczytanie świata bez crasha | działa | [GRA] 2026-12-03/04 (PR 19, 26) |
| Most komend: `EntitySetName` w obie strony | działa | [GRA] 2026-12-03 (PR 25) |
| Sesja host/join, handshake po sieci (hashe hooków i modów równe) | działa **tylko z poprawkami z PR 50** | [GRA] 2026-12-05 |
| Resync ręczny i po wymuszonym desyncu, wyjście do menu, zmiana świata (B_resync, B_desync, B_exit, A3) | działa **tylko z poprawkami z PR 50** | [GRA] 2026-12-05 |
| Czysty `d064b6d` (PR 37): sesja pada podczas wczytywania świata (`heartbeat_timeout` po ok. 4 s) | **nie działa** | [GRA] 2026-12-05 |
| Pauza dłuższa niż ok. 3 s zamyka sesję (`counter_unreadable_timeout`), join zostaje w pauzie | **nie działa** (regresja z PR 26, hipoteza) | [GRA] 2026-12-05; automat dał fałszywy PASS (`B.rewound`) |
| Autozapis P1 na 2 instancjach jednego PC: obie gry się wysypują ok. 3,5 min po zapisie, mimo błędu logowane `saved` | **nie działa** | [GRA] 2026-12-05 |
| `mod/mf3_bridge` bez `mf3_codec` (mod się nie ładuje po zwykłej instalacji) | **błąd** | [GRA] 2026-12-05 |
| `mf3_dev.ps1 install -Pr N` (parsowanie JSON z `gh`) | **błąd** (poprawka `Invoke-Gh` w PR 50) | [GRA] 2026-12-05 |
| Budowa (typ 52) i droga u drugiego gracza | **niesprawdzone** | brak przebiegu B3 |
| UI sesji (`mod/mf3_ui_1`): według logu okno się otwiera, wyglądu nie oglądano | niesprawdzone | stdout, 2026-12-05 |
| Odrzucenie handshake'u przy różnych hashach, ponowne dołączenie po zmianie świata | niesprawdzone / brak | 2026-12-05 |
| Krokowanie gry pod tick, determinizm stanu świata | **nie istnieje** (wymaga Ghidry) | `docs/STATUS.md` na PR 37 §4.2 |
| Drugi komputer przez VPN, procesory inne niż AMD | niesprawdzone | jedna platforma testowa: 1 PC AMD |

## 3. Mapa gałęzi i PR

Stos jest liniowy: `main` ⊂ PR 25 ⊂ PR 24 ⊂ **PR 37** (zawiera też treść PR 19 w postaci równoważnych commitów, PR 28-33 i 38-46). Gałąź PR 37: `claude/auto-mods-resync-debug-17964103552979`, head `777f5ce`. Scalone do niej 2026-12-05: PR 47, 51, 48 i PR 53 (port poprawek z PR 50 bez linii z PR 26; CI 9/9). Nadal otwarte i celujące w nią: PR 49, 50.

| PR | Gałąź (baza) | Co zawiera | Rekomendacja |
| :--- | :--- | :--- | :--- |
| 19 | `claude/project-thread-rnqozp` (`main`) | `os.*` deterministyczne za `reseed=1`. Cała treść jest już w PR 25/24/37 | zostaw do scalenia stosu, potem zamknij jako wchłonięty |
| 25 | `feat/lua-cmd-bridge` (`main`) | most C++-Lua, zawiera 19. Przodek PR 37 | wchłonięty przez 37; zamknąć albo scalić razem ze stosem |
| 24 | `feat/save-provider-bridge` (`feat/lua-cmd-bridge`) | `ISaveProvider`, resync w grze, PR 28-33. Przodek PR 37 | j.w. |
| **37** | `claude/auto-mods-resync-debug-...` (`feat/save-provider-bridge`) | baza pracy: `resync_debug`, PR 38-46 (commands per pid, diagnostyka, start sesji, UI minimalne, `stage_match`, hashe handshake'u, autozapis P1, prompty Ghidry) | **zostaje bazą**; do `main` dopiero na słowo Daniela po testach |
| 26 | `fix/reseed-second-world` (`main`) | getter `GameTime` tylko w `Update`. **Linia `world_entity=-1` najpewniej psuje pauzę** | nie scalać w obecnej postaci; poprawka w zadaniu 2, potem zamknąć |
| 35 | `docs/testy-w-grze-2026-12-04` (`main`) | wyniki testów 2026-12-04 | wchłonięty (PR 50, port w PR 53); **do zamknięcia przez Daniela** |
| 36 | `claude/auto-fixes-...` (PR 35) | poprawki `mf3_auto` po pierwszym uruchomieniu | wchłonięty (PR 50, port w PR 53); **do zamknięcia przez Daniela** |
| 47 | `claude/project-thread-nrjqyt` (PR 37) | `check_docs.py` w CI, porządek STATUS, `docs/MERGE_PLAN.md` | **scalony do PR 37**; zamknięty |
| 51 | `docs/wyniki-pr37-2026-12-05` (PR 37) | wyniki testów 2026-12-05, STATUS/DECISIONS | **scalony do PR 37**; zamknięty |
| 48 | `claude/project-thread-vmmbgd` (PR 37) | `build_preview_refuse=1` (D-94), domyślnie wyłączone | **scalony do PR 37**; B3a czeka na grę |
| 49 | `claude/project-thread-myx65o` (PR 37) | scenariusze grupy `C` (D-88) | **nie scalać i nie uruchamiać `run C`** przed zadaniem 5 (po zadaniu 5 zsynchronizować z nową głową PR 37) |
| 50 | `fix/pr37-port-2026-12-05` (PR 37), draft | dokładnie to, co testowano 2026-12-05: PR 37 + PR 26 + PR 35/36 + poprawki | zadanie 1 zrobione w PR 53; **nie scalać, zamknąć** |
| 53 | `claude/port-pr50-to-pr37` (PR 37) | port poprawek z PR 50 na PR 37 bez linii z PR 26, D-85..D-91 | **scalony do PR 37**, zamknięty |

Gałęzie bez PR i do sprzątnięcia (usuwanie gałęzi robi Daniel lokalnie albo w GitHubie; wątki dostają 403):

| Gałąź | Powód |
| :--- | :--- |
| `claude/project-thread-0tx548`, `-bxurdg`, `-e4v1tn`, `-h2qv8j`, `-hw92b3`, `-pelsux`, `-tfg42c`, `-y5ivj0`, `-v28ju5`, `-nrjqyt` (PR 47), `-vmmbgd` (PR 48), `docs/wyniki-pr37-2026-12-05` (PR 51) | zmergowane (PR 38-48, 51) do gałęzi PR 37, nic własnego |
| `claude/mod-ids-check` | ten sam test co w PR 40 (`-pelsux`), tylko inna numeracja D-xx |
| `fix/pr37-stack-2026-12-04`, `fix/pr37-port-2026-12-05`, `claude/port-pr50-to-pr37` | źródło i pośrednie gałęzie portu; treść jest w PR 37 (PR 53), D-xx przeniesione; **do usunięcia** (po zamknięciu PR 50) |
| `docs/testy-w-grze-2026-12-02` | archiwum wyników 2026-12-02/03 (tylko dokumenty), bez PR; zostawić albo otworzyć PR z samymi dokumentami |

## 4. Kolejka zadań

Każde zadanie rozwojowe to osobny wątek i osobna gałąź od aktualnego head PR 37 (po scaleniu 47, 51, 48). Zmiany w `net/` tylko jako prompt dla zewnętrznego agenta. Testy w grze: jedna sesja lokalna na końcu (punkt 6).

| # | Zadanie | Zależy od | Uwagi |
| :--- | :--- | :--- | :--- |
| 0 | ~~Scalić do PR 37: 47, 51, 48~~ **zrobione 2026-12-05** | | |
| 1 | ~~Przenieść z PR 50 na PR 37~~ **zrobione: PR 53, scalony `777f5ce`, CI 9/9** (Daniel zamyka PR 35, 36, 50). Zakres: start sesji po wczytaniu świata i cykl po zmianie świata (`WorldStartGate`), callback `app.saveGame`, `Invoke-Gh`, diagnostyka resyncu, czarna skrzynka per sesja, przechwyt logów w `mf3_auto`. **Bez linii z PR 26**; przenumerować decyzje (sekcja 6); `commands.log` zostaje wg D-52 (per `pid`) | 0 | nic nie sprawdzono w grze |
| 2 | **Następne.** Licznik w pauzie (PR 26) i test jednostkowy, że pauza nie zamyka sesji (`counter_unreadable_timeout`) | 1 | poprawka `command_log.cpp`; nowe D-xx |
| 3 | **Następne.** `mf3_codec` w modzie przy każdej instalacji (`mf3_dev.ps1 install`, nie tylko `mf3_auto`) | 1 | test Pester |
| 4 | **Następne.** Autozapis: nazwa zależna od instancji (test na 1 PC), brak `saved` przy błędzie zapisu, sprawdzenie, czy gra zamawia kolejne autozapisy po porzuconej komendzie | 1 | kod w `sync/`, `game_bridge/`; wynik tylko w grze |
| 5 | PR 49: `B_autosave` (kolizja plików, kasowanie autozapisów gracza przez rotację) i `B.rewound` (fałszywy PASS: `max: 0` na każdy `sync: STOPPED` przed oczekiwanym zamknięciem) | 2, 4 | dopiero potem scalić 49 |
| 6 | Powtórka w grze: `B_session`, autozapis; ręcznie B3 (budowa, oba `stage_match`); potem czas Lua (`mf3_ostime`, `reseed=1`), N1 (lista modów i ścieżka zapisu), UI część C | 1-5 | robi Daniel lokalnie, jedna sesja |
| Równolegle | Sesje Ghidry (prompty w `docs/testing/prompts/` na PR 37): krokowanie `StepsForBatch`, pętla symulacji, kolejka ID, `getLocalTime` | | niezależne od 1-5; konieczne dla determinizmu |

## 5. Zasady

- **Merge do `main` wyłącznie na wyraźne polecenie Daniela.** Zielone CI jest warunkiem, nie wystarczy.
- Nie uruchamiać `run C` ani `B_autosave` przed zadaniem 5. Autozapis na dwóch instancjach jednego PC może wysypać obie gry.
- Testy w grze: kopia zapisu, wyjście z gry bez zapisu, przed testem odłożyć `autosave_*` gracza (rotacja gry kasuje starsze), instalacja i przywracanie przez `tools/mf3_dev.ps1`. Wynik PASS z automatu trzeba sprawdzić w `bridge.log` (`sync: STOPPED`).
- Fakty o binarce oznaczać [STAT] / [GRA] / [HIPOTEZA]; nie zgadywać. Adresy RVA tylko w notatkach, w kodzie resolver w runtime.
- Eksperymenty w `game_bridge/` są domyślnie wyłączone i włącza je `config.txt`.
- Clean-room: kod MPFever wolno kopiować z atrybucją (D-57); SwiftFever i FeverLink3 nie.
- Każde zadanie rozwojowe: osobny wątek, osobna gałąź, PR z zakresem, weryfikacją i otwartymi punktami; po zmianie stanu aktualizacja tego pliku i `docs/STATUS.md`.
- Zmiany w `net/`: prompt dla zewnętrznego agenta Daniela (wzór: `docs/reviews/pr16_fix_prompt.md`).

## 6. Numeracja decyzji D-xx (wykonana w PR 53)

Na gałęzi PR 37: D-75, D-76, D-78 do D-84 (D-76 = start sesji nadpisuje pauzę, D-81 = UI, D-82 = `stage_match`, D-83 = hashe handshake'u, D-84 = autozapis), D-85 do D-87, D-89 do D-91 (z portu) i D-94 (PR 48). W PR 49 jest D-88. Wolne: D-92, D-93, od D-95. Przeniesienie z gałęzi `fix` (zrobione w PR 53 według poniższej tabeli):

| Na gałęzi `fix` | Treść | Nowy numer |
| :--- | :--- | :--- |
| D-76 | jeden wczytany świat = najwyżej jedna sesja (nowa sesja po zmianie świata) | D-85 |
| D-81 | automat: brak moda w drzewie = SKIP, punkty `L.bridge`/`L.resync` | D-86 |
| D-82 | callback `app.saveGame` wg zachowania z gry (3 argumenty) | D-87 |
| D-83 | dowód stanu zapisu: `updateCount` sprzed `app.saveGame` | D-89 |
| D-84 | czarna skrzynka per sesja, diagnostyka przerwania resyncu | D-90 |
| D-86 | `mf3_auto`: przechwyt linii Lua, klasyfikacja awarii | D-91 |
| D-85 | wspólny `commands.log` obu instancji | **nie przeniesione**: sprzeczne z D-52 (osobne pliki per `pid`); w grze 2026-12-05 obie instancje zapisały własne `commands_<pid>.log`. Wrócić do tematu tylko, jeśli D-52 zawiedzie |

D-92 i D-93 zarezerwowane na zadania 2 (pauza) i 4 (autozapis); kolejne nowe decyzje od D-95. `tools/check_docs.py` (PR 47, już w PR 37) pilnuje unikalności D-xx, więc kolizje wyjdą w CI.

## 7. Dokumenty

| Temat | Gdzie |
| :--- | :--- |
| Stan szczegółowy (aktualna wersja na gałęzi PR 37) | `docs/STATUS.md` |
| Rejestr decyzji | `docs/DECISIONS.md` |
| Mapa modułów | `ENTRY.md` |
| Zasady, clean-room, build | `AGENTS.md` |
| Plan testów w grze, automat | `docs/testing/README.md`, `docs/testing/AUTOMATION.md` |
| Plan scalenia stosu do `main` | `docs/MERGE_PLAN.md` (na gałęzi PR 37) |
| Wyniki testów w grze | `docs/testing/wyniki_2026-12-04.md` (PR 35 / port w PR 37), `docs/testing/wyniki_2026-12-05.md` (PR 37) |
