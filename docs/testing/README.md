# Testy w grze: plan sesji

**Ostatnie wyniki: [`wyniki_2026-12-05.md`](wyniki_2026-12-05.md)** (PR 37; sesja, resync, wyjście do menu, pauza, autozapis). Plan poniżej jest starszy niż te wyniki.

Pomiar czasów etapów resyncu (linie `resync SUMMARY` w `bridge.log`, bez flagi): [`resync_timing.md`](resync_timing.md); wystarczy przy dowolnym teście resyncu.

Testów w uruchomionej grze nie da się zrobić w chmurze: robi je Daniel na swoim PC (Windows, GOG, build 40444), a przy nim lokalny agent Claude Code, który prowadzi kroki, zbiera logi i pisze raport. Wszystkie oczekujące testy są złożone w **jedną sesję**, żeby nie uruchamiać gry kilka razy.

- **Automatyzacja: [`AUTOMATION.md`](AUTOMATION.md)** (`tools/mf3_auto.ps1`): jedno polecenie uruchamia grę (1 albo 2 instancje) ze scenariuszem, sama wczytuje zapis, zbiera logi i wypisuje PASS/FAIL. Pokrywa sondy PR 32 i testy PR 29/30/31/33 (grupy `A`, `B`) oraz funkcje z PR 38-45 (grupa `C`: autozapis, hashe handshake'u, przepływ budowy, osobne `commands_<pid>.log`); ręcznie zostaje budowa narzędziem z interfejsu, UI i interpretacja. Grupa `C` jest nieuruchomiona w grze. Sprawdzone w grze 2026-12-04 (`discover`, `smoke`): wyniki i znane błędy w [`wyniki_2026-12-04.md`](wyniki_2026-12-04.md).
- **Gotowy prompt dla lokalnego agenta: [`session_prompt.md`](session_prompt.md)** (części I-IV, kolejność, kryteria, format raportu). Wklej go agentowi w całości.
- Stan i kontekst: `docs/STATUS.md`. Narzędzie do instalacji/restore/start/collect: `tools/mf3_dev.ps1` (`docs/MF3_DEV.md`).
- Historyczne prompty (testy wykonane lub włączone do wspólnego): [`archive/`](archive/). Mody-sondy: [`mods/`](mods/).
- Prompty dla sesji z Ghidrą (analiza exe, bez gry): [`prompts/README.md`](prompts/README.md) (krokowanie, pętla i stan gry, pule wątków, kolejka ID, `TerrainTileBrush`, `EntityExists`, `getLocalTime`).
- **B3 (budowa drogi u drugiego gracza), test ręczny: [`manual_B3_road.md`](manual_B3_road.md).**
- Sondy alokatora IPC i licznika `GameTimeChanged` (osobne uruchomienia gry, `probe_alloc=1` / `probe_gametime=1`): [`probes_alloc_gametime.md`](probes_alloc_gametime.md).

## 1. Zasady (dla każdego testu)

1. Gra: `C:\GOG Games\Transport Fever 3`. **Innych instalacji (np. `F:\`) nie ruszać.**
2. Praca na **KOPII zapisu**; z gry wychodzić **BEZ zapisu**. Plików exe/dll gry nie modyfikujemy (poza podmianą `version.dll` i `mf3_bridge.dll` przez `mf3_dev.ps1`).
3. **Nie poprawiać kodu w trakcie testu.** Co nie działa, opisać (z liniami `bridge.log`); to jest cel testu.
4. **Nie zgadywać.** Czego nie ustalono: "nie ustalono" + co sprawdzono. Oznaczenia [GRA], [STAT], [HIPOTEZA].
5. Surowe logi zostają lokalnie (`C:\Users\Daniel\mf3_re\...`), do raportu tylko wycinki. Raport po polsku, krótko.
6. Jeśli coś się wywróci: zapisać wynik (ostatnie 30 linii `bridge.log`, godzina) i przejść do następnego niezależnego kroku.
7. Na końcu **`tools/mf3_dev.ps1 restore`** (przywraca DLL, mody i `config.txt` sprzed testów). Po rundzie 2026-12-04 DLL mostka nie są zainstalowane; backup sprzed wcześniejszych testów: `C:\Users\Daniel\mf3_re\sync_stage_a\backup_orig`.
8. Eksperymenty bridge'a są domyślnie wyłączone; test włącza je jawnie przez `mf3\config.txt` albo `MF3_CONFIG` (osobny plik per instancja).

## 2. Kolejność w sesji (wspólny plan)

| Krok | Kto | Co | Część w `session_prompt.md` |
| :--- | :--- | :--- | :--- |
| 1. **Bez gry** | agent sam | podmiana na NOWY artefakt PR 14 (`mf3_dev.ps1 install -Pr 14`) | I §0 |
| | | resolver `os.*` na kopii exe (`mf3_resolve_check`, gałąź PR 19) + pytania do Ghidry (`getLocalTime`) | IV A, IV C |
| | | odczyt plików gry `gui/` dla UI (pole tekstowe, ponowne otwarcie okna, rozmiar okna) | III dodatek (część "bez gry") |
| 2. **Gra A**, Daniel gra, agent prowadzi | Daniel + agent | zszycie, próba A: loopback, jedna instancja (ok. 10 min) | I §1 |
| | | UI, część C: panel `mf3_ui_probe` w grze, przycisk `Ping`, typ 27 w `commands.log`, userdata | III C + dodatek |
| | | sonda listy aktywnych modów z wczytanego zapisu (blok `+ Active mods:`) | II dopisek A-D |
| 3. **Gra B** (osobne uruchomienie, build PR 19) | Daniel + agent | czas w Lua: mod `mf3_ostime`, `reseed=1`, kryteria z listy | IV B |
| 4. **Gra C**: dwie instancje na localhost | Daniel + agent | zszycie, próba B (sesja cieniowa) + `mf3_logdiff`; próba C (`sync_intercept=1`, prędkość przez sieć) | I §2, §3 |
| 5. **Koniec** | agent | `mf3_dev.ps1 restore`, jeden raport z sekcjami I-IV | I §4 |

**Priorytet przy braku czasu: I.A, potem III.C, potem I.B.** (kolejność z końca dnia 2026-12-01).

## 3. Co sprawdza który test i co z wynikiem robić

| Test | PR / temat | Pytanie | Co dalej po wyniku |
| :--- | :--- | :--- | :--- |
| **I.A** zszycie, próba A | 14 | Czy przytrzymane akcje wykonują się poprawnie (z opóźnieniem ok. 0,4 s), bez zawieszeń narzędzi budowy; czy `pending` wraca do 0; czy komenda w pauzie się wykonuje; czy powstaje `flight_<pid>.mf3l` i przy jakim powodzie zapisu po wyjściu | poprawki wg wyników w PR 14, merge; następny krok techniczny to most C++↔Lua i krokowanie (`STATUS.md` §4.2) |
| **I.B** zszycie, próba B | 14 | Czy sesja cieniowa rusza w obu instancjach; dryf ticków (kalibracja `steps_per_tick_1x`); wynik `mf3_logdiff` | kalibracja kroków; `commands.log` piszą obie instancje (poprawka D-52; w przebiegach sprzed niej druga instancja pisała dopiero po zamknięciu hosta) |
| **I.C** zszycie, próba C | 14 | Czy pauza/prędkość z joina dociera do hosta i odwrotnie; co widać przy próbie budowy (`encode_failed type=52`), czy Esc ratuje narzędzie | potwierdzenie sensu przechwytu prędkości; wymóg kodera typu 52 |
| **B3** budowa (typ 52), `stage_match` | 33, D-82 | Czy narzędzie drogi/toru/stacji przechodzi przez sieć (host -> join, potem odwrotnie); czy wątek, na którym `cmd.stage` (zdarzenie GUI `builder.proposal*`), jest wątkiem `CommandList::Add`. **Dwa przebiegi**: (1) domyślnie (`stage_match=thread`), (2) z `stage_match=latest` w `config.txt` obu instancji (obok `sync_intercept=1`, `lua_bridge=1`). W `bridge.log` linia `lua bridge stage:` po budowie: `last_staged tid=X fp=F`, `last_taken tid=Y from_tid=X fp=F` (ten sam `fp` = ten sam payload), `miss`, `cross_thread`. Kryterium: brak `encode_failed type=52`, droga/tor u obu | jeśli (1) pada `miss>0` a (2) działa (`cross_thread>0`): wątki się różnią, `latest` zostaje domyślny po dopracowaniu; jeśli (1) działa: `tid` zgodne, przełącznik zbędny; jeśli oba padają: błąd w kodowaniu/zdarzeniach (`mf3_build_capture`, `staged_*` w statusie), nie w wątkach. **Powtórka po D-95 (po teście 2026-12-05, `staged=0`): `docs/testing/b3_retest.md`** |
| **B3a** odmowa budowy w podglądzie | D-94 | Czy narzędzie drogi pokazuje na czerwono tekst "MultiFever3: ..." i nie buduje, gdy podgląd jest odmawiany. Z `build_preview_refuse=1` obok `lua_bridge=1`, `sync_intercept=1`. (1) W resyncu (`resync.trigger` na hoście, w trakcie: ruszyć kursorem narzędzia drogi): komunikat `resync in progress` i brak możliwości kliknięcia; po resyncu komunikat znika (do 0,5 s). (2) Kształt niekodowalny: brak znanego wejścia w grze, więc tylko jeśli się trafi (log `MF3BRIDGE build capture encode error`, razem z komunikatem `unsupported shape`). (3) Bez klucza: zachowanie jak przed D-94 (żadnego komunikatu). W `bridge.log` brak wyjątków `gsGuiHandleEvent` | jeśli gra ignoruje zwrot (brak czerwonego tekstu, budowa możliwa): [HIPOTEZA] obalona, zostaje siatka (a); jeśli działa: rozważyć klucz domyślnie włączony po B3 |
| **III.C** UI | 18 (projekt), `mf3_ui_probe` | Czy okno MF3 pojawia się po wczytaniu zapisu, działa `Ping`, jak UI rozmawia z bridge (typ 27 w `Add`, `saveUserdata`/`loadUserdata`) | zatwierdzenie lub zmiana kontraktu `UI_DESIGN.md` §5; kod moda do repo (`mod/`) |
| **II** lista modów | 15, 21 | Co jest "listą sesji" (zapis czy zmiany w oknie wczytywania), jak ją odczytać w działającej grze (log, pamięć, parsowanie `.sav`) | zamknięcie N1 w `MOD_SET.md` i podpięcie kolektora |
| **V.A** sonda alokatora | sondy (po PR 24) | Czy `std::string` z wrappera `getenv` gry leży na stercie procesu i czy odpowiedzi IPC dłuższe niż 15 znaków (`HeapAlloc`) przeżywają destruktor gry (mod `mf3_allocprobe`, `probe_alloc=1`) | `HeapAlloc` zostaje, albo MidHook na `call [getenv]` / odpowiedzi do 15 znaków; instrukcja: `probes_alloc_gametime.md` |
| **V.B** sonda licznika | sondy (po PR 24) | Jak często woła się `CGameTime::GameTimeChanged`, z jakich wątków, czy licznik w nim jest już zwiększony względem `Update`, czy `engine` z `CGameTime` (+8) zgadza się z `Update` (`probe_gametime=1`) | odczyt licznika w hooku zamiast gettera na wielu wątkach (`docs/re_notes/mpfever_blockers_40444.md` §1) albo krokowanie; instrukcja: `probes_alloc_gametime.md` |
| **IV** czas w Lua | 19 | Czy `os.time/clock/date` w skryptach dają czas gry u obu instancji, w pauzie stoją, gra się nie wywraca | merge PR 19 lub poprawki; `getLocalTime` jako osobny punkt |

### Stan po rundzie 2026-12-04 (PR 37, testy automatyczne) **[GRA]**

Szczegóły i zastrzeżenia: [`../re_notes/session_lifecycle_40444.md`](../re_notes/session_lifecycle_40444.md). A3 i testy B poszły na lokalnym buildzie mingw z poprawką D-76, nie na artefakcie CI.

| Test | Wynik | Zostaje |
| :--- | :--- | :--- |
| S (`discover`, `smoke`), V.A (A1), V.B (A2) | PASS | `[HIPOTEZA]` w `os_hooks.cpp` do zmiany; rozrzut w pierwszym świecie niewyjaśniony |
| A3 (PR 29) | sesja w każdym z 3 światów; FAIL tylko `L.bridge_alive` (fałszywy u samotnego hosta) | punkt poprawiony (PR 50), w grze niesprawdzony (przebieg 2026-12-05 ubity przez strażnik czasu po 2 s) |
| B1, B2, B7, B8 (`B_session`) | start na 1x, 45/45 zmian prędkości, pauza 25 s i zapis bez zerwania | `mf3_logdiff` nie robiony |
| B3 (budowa, PR 33) | **niesprawdzone** (2026-12-05 też nie) | ręczne kliknięcie: [`manual_B3_road.md`](manual_B3_road.md) |
| B4, B5 (resync) | 2026-12-04 **FAIL** (przerwany 2/2); **2026-12-05 PASS** po D-87 i D-89 (build PR 50): B_resync 00:21, B_desync 08:38 ( `DESYNC tick=500` -> resync `COMPLETED` u obu) **[GRA]** | build z CI (MSVC) zamiast lokalnego llvm-mingw |
| B6 (`B_exit`) i wyjście do menu | sesje zamykają się; host po wyjściu joina zostaje `Running`. 2026-12-05: punkty E.* PASS, FAIL tylko `G.process` (strażnik czasu ubił join po 330 s, wcześniej przebiegi 468-483 s) | hot-join (v2); powtórzyć `B_exit` do końca |
| `B_session` 2026-12-05 | **PASS** (19 PASS, 1 INFO); `commands.log` pisały obie instancje (build PR 50 ze wspólnym plikiem; na PR 37 osobne `commands_<pid>.log`, D-52) | `mf3_logdiff` nie robiony |

## 4. Gdzie zapisać wyniki

| Wynik | Miejsce |
| :--- | :--- |
| Raport zszycia (I) | `docs/re_notes/sync_stage_a_40444.md` (jeszcze nie istnieje: powstanie po teście), osobna gałąź, PR do `main` bez zmian kodu |
| Fakty o modach (II) | `docs/re_notes/modset_40444.md` (jeszcze nie istnieje; dopisek z sondy listy modów w tym samym pliku) |
| UI (III) | `ui_discovery.md`, zrzut ekranu i kod `mf3_ui_probe` lokalnie u Daniela; wnioski do `docs/UI_DESIGN.md` §6 |
| Czas w Lua (IV) | `docs/re_notes/lua_os_time_40444.md` (nowy §6, na gałęzi PR 19) |
| Surowe logi i pliki | `C:\Users\Daniel\mf3_re\...` (lokalnie, poza repo) |

Po sesji zaktualizuj `docs/STATUS.md` (tabela PR, sekcja 4) i, jeśli zapadły decyzje, `docs/DECISIONS.md`.

## 5. Mody-sondy w repo (`mods/`)

Struktura jak w grze: `mod.json` bezpośrednio w katalogu moda; do instalacji `tools/mf3_dev.ps1 install -Mod docs\testing\mods\<nazwa>` (kopiuje do `%APPDATA%\Transport Fever 3\mods\<nazwa>`). Mody tylko czytają i drukują (`print` do `stdout.txt`).

| Mod | Do czego | Uwagi |
| :--- | :--- | :--- |
| `mods/mf3_ostime` | test IV (czas w Lua, linie `MF3OSTIME`) | włączyć w grze w MODS; kryteria w `session_prompt.md` IV B |
| `mods/mf3_allocprobe` | test V.A (odpowiedzi mostu dłuższe niż 15 znaków, linie `MF3ALLOCPROBE`) | tylko z `probe_alloc=1`; instrukcja `probes_alloc_gametime.md` |
| `mods/mf3_spike` | sonda Lua ze spike'a (linie `MF3PROBE`, `tickCount`/`updateCount`) | na czas testów `sync` **wyłączać**, żeby nie zakłócał; instrukcja i zbieranie: `archive/spike_probe_README.md`, `archive/collect.ps1`, `archive/console_probe.lua` |
| `mf3_ui_probe` | test III (panel UI) | **tylko lokalnie u Daniela**, nie ma go w repo |

## 6. Pułapki znane z poprzednich sesji

- Wynik `OK` z `mf3_logdiff` w sesji cieniowej jeszcze nic nie dowodzi: `sim_tick` to liczba zamówionych kroków, nie prawdziwa suma stanu (`docs/LOGDIFF.md` §4).
- Handshake w trybach `host/join` PR 14 nie liczy hashy (zera): niezgodny zapis NIE zostanie odrzucony. Obie instancje muszą wczytać TĘ SAMĄ kopię zapisu.
- Obie instancje dzielą `%APPDATA%`: osobny plik konfiguracji przez `MF3_CONFIG` (robi to `mf3_dev.ps1 start -Instances 2`), `stdout.txt` jest wspólny i nadpisywany; od D-52 każdy proces pisze własny `commands_<pid>.log` (build sprzed poprawki: `commands.log` drugiej instancji może się nie zapisywać; do sprawdzenia w grze, że oba pliki są niepuste).
- `stdout.txt` jest nadpisywany przy każdym starcie gry: zbieraj logi (`mf3_dev.ps1 collect`) przed kolejnym uruchomieniem.
- Gra domyślnie wysyła zrzuty awarii (`uploadCrashDumps` w `settings.lua`).
