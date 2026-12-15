# Automatyczne testy w grze: `tools/mf3_auto.ps1`

Jedno polecenie uruchamia grę (1 albo 2 instancje), sama wczytuje zapis, wykonuje kroki scenariusza, wychodzi bez zapisu, zbiera logi i wypisuje PASS/FAIL dla każdego punktu. Zastępuje ręczne: otwieranie gry, odliczanie czasu, klikanie prędkości, wczytywanie zapisów, kopiowanie logów. **Stan: uruchomione w grze 2026-12-04** (build 40444; rano: `discover` i `smoke` PASS, A i B przeszły do końca bez zawieszeń, wyniki w `wyniki_2026-12-04.md`; wieczorem: A1, A2, A3, B po poprawkach, `../re_notes/session_lifecycle_40444.md`); poza grą testowane na atrapach (Lua 5.2, Pester). Poprawki błędów z porannego uruchomienia: §8 (część sprawdzona w grze 2026-12-05 na buildzie PR 50, `wyniki_2026-12-05.md`; `Invoke-Gh` nie: `-Pr` nadal padało). Wyniki i fałszywe FAIL: §3.

## 1. Jak to działa

| Element | Co robi |
| :--- | :--- |
| `tools/mf3_auto.ps1` | orkiestrator: generuje mod-sterownik, instaluje go i mody-sondy przez `mf3_dev`, zapisuje config każdej instancji (`MF3_CONFIG`), czyści logi, startuje grę, pilnuje czasu, ocenia logi, pisze raport |
| `tools/auto/driver/mf3_auto_driver.lua` | szablon sterownika (Lua 5.2): maszyna kroków w `update`/`handleEvent` stanu `--script`; o postępie informuje liniami `MF3AUTO ...` w `stdout.txt` **i** (gdy działa kanał IPC mostka) w `bridge.log` tej instancji jako `auto tid=N: MF3AUTO ...` (ramka `auto.log:` na `os.getenv`; wiersz ma `pid`, więc dwie instancje się nie mieszają). Bez mostka (`os.getenv` zwraca `nil`) raportowanie wyłącza się po pierwszej próbie; wyłącznik w scenariuszu: `"report_ipc": false` |
| `tools/auto/mod/` | stałe pliki moda `mf3_auto_1` (generowany sterownik trafia do `content/mf3_auto_sN.lua`) |
| `tools/auto/scenarios/*.json` | scenariusze: kroki dla każdej instancji, konfig mostka, mody-sondy, punkty do sprawdzenia, lista rzeczy ręcznych |

Start do zapisu bez klikania to mechanizm ze spike'a (`docs/spike_40444.md` §11, **[GRA]**): `TransportFever3.exe --script "<modId>::/<plik>.lua"` (musi być pierwszym argumentem); plik zwraca z `data()` tabelę z `update` i `handleEvent`; gra zgłasza `mainMenuReady` (menu) i `ready` (świat wczytany); `app.loadGame(...)` wczytuje zapis, `app.quit(true)` zamyka grę bez zapisu. Skrypt wywołuje grę dokładnie tak: `--script "mf3_auto_1::/mf3_auto_s1.lua"` (druga instancja `..._s2.lua`).

Zawieszenie i awaria: limit czasu scenariusza (`timeoutSec`), wykrycie zastoju (brak przyrostu logów przez `stallSec` i okno gry nie odpowiada), przy tym zrzut pamięci (`MiniDumpWriteDump`, domyślnie mały; `-FullDump` pełny; `-NoDump` wyłącza) i ubicie gry. Awaria = kod wyjścia różny od 0 albo nowe pliki w `crash_dump\`. Gra domyślnie wysyła zrzuty awarii (`uploadCrashDumps`); tego skrypt nie zmienia.

## 2. Użycie

```powershell
.\tools\mf3_auto.ps1 list
.\tools\mf3_auto.ps1 run S -Save "MF3_TEST"                       # discover + smoke (mechanizm)
.\tools\mf3_auto.ps1 run A2 -Pr 32 -Save "MF3_TEST" -OutDir C:\Users\Daniel\mf3_re\auto   # A1: -Save MF3_TEST_A1, A3: -Save MF3_TEST_B (§2)
.\tools\mf3_auto.ps1 run B -Save "MF3_TEST_B"                     # dwie instancje, bez -Pr: używa tego, co zainstalowane
.\tools\mf3_auto.ps1 run A2 -DryRun                               # tylko plan
```

- `run <id|grupa|all> ...`: grupy `S` (setup), `A` (jedna instancja), `B` (dwie instancje, PR 29-31, 33), `C` (dwie instancje, nowe funkcje z PR 38-45, D-88), `D` (dwie instancje, zautomatyzowana budowa i burzenie przez mod: `D_build_suite`, D-122, `BUILD_SUITE.md`; warianty na innych zapisach poza grupą `D`: `D_build_suite_costs` w grupie `D_costs`, D-123, i `D_build_suite_rail` w grupie `D_rail`, D-125). `M` (kafel Multiplayer w menu, sondy M5-M8 i lobby na dwóch instancjach: `M_tile`, `M_ui_probe`, `M_saves`, `M_lobby`, D-144, `MENU_AUTOMATION.md`). `Q` (profil szybki, D-171: `Q_session`, pięć scenariuszy `B` w jednym uruchomieniu). `MS` (pobieranie brakującego moda z Mod Hub w lobby na dwóch instancjach: `M_modsync` i nieniszczący `M_modsync_hide`, D-152, `MENU_AUTOMATION.md`). Każdy scenariusz to osobne uruchomienie gry.
- `-Save <nazwa>`: zapis do wczytania (po nazwie przez `app.findAllSavegames`; gdy nie znaleziono, sterownik loguje `LOAD_BYNAME_FAILED` i wczytuje ostatnio użyty zapis profilu **[GRA]**). **Zalecane: kopia testowa, nie własny zapis.** Bez `-Save` wczytywany jest ostatni zapis.
- `-Save2 <nazwa>`: drugi zapis dla scenariuszy, których zmienne środowiska slotu zawierają `{SAVE2}` (np. `M_lobby_save`, D-158); bez tej opcji taki scenariusz jest pomijany (SKIP, `brak: -Save2`).
- `-Pr <nr>` / `-CiRun <id>` / `-From <folder|zip>`: najpierw `mf3_dev install` (DLL), na końcu `restore`; `-NoRestore` / `-Restore` zmieniają to zachowanie. `-Comment` (z `-Pr` albo `-CommentPr <nr>`): po testach wstawia komentarz z wynikiem pod PR (`gh pr comment`; ten sam tekst zawsze trafia do comment.md w folderze przebiegu). Mody (sterownik, sondy) instaluje zawsze `mf3_dev` i też je przywraca `restore`.
- `-TimeoutScale 2`: podwaja limity (wolny PC). `-DelaySeconds` (domyślnie 5): odstęp startu instancji.
- Wynik: `<OutDir lub mf3\dev\auto>\<data>\<scenariusz>\` z plikami `report.md` (tabela PASS/FAIL z dowodami), `result.json`, `driver.txt` (linie sterownika), `discover.txt`, `logs\` (kopie `stdout.txt`, `bridge.log`, `commands.log`, configi), zrzuty `*.dmp`; `mf3_auto.ps1` nie zbiera ani nie ocenia plików czarnej skrzynki (`flight_<pid>_s<N>.mf3l`/`.txt` w `%APPDATA%\Transport Fever 3\mf3\`, jeden komplet na sesję procesu; `mf3_logdiff` dostaje ścieżki jawnie, `docs/LOGDIFF.md` §4); w korzeniu `summary.md`. Werdykt scenariusza: PASS, FAIL albo SKIP (scenariusz nie wystartował, bo w drzewie repo brakuje moda z `mods`; SKIP nie jest FAIL-em, ale widać go w podsumowaniu). Kod wyjścia skryptu: 0 = brak FAIL, 1 = jakiś scenariusz FAIL, 2 = błąd skryptu.

- Grupa `V1` (D-159): pomiar kryterium v1 (`PROGRESS.md` §5). `V1_bare` (jedna instancja, pliki natywne zdjęte z folderu gry na czas testu) i `V1_session` (host i join z `cmd_timing=1`), obie z fazami `P1_1x` (5 min) i `P2_4x` (10 min). `-BaseSave <nazwa>`: zapis tej samej mapy bez modów MF3 dla `V1_bare` (gra włącza mody per zapis); bez niego bazą jest zapis z `-Save`, a raport podaje, że mody Lua MF3 działały. Po teście skrypt woła `tools/mf3_v1_report.py` i dokleja `v1_report.md` (opóźnienie akcji, resynce na godzinę, aktualizacje na sekundę i prędkość symulacji w fazach, baza bez moda) do komentarza `-Comment`. Wymaga Pythona 3 (`py` albo `python`). Przykład: `.\tools\mf3_auto.ps1 run V1 -Pr <nr> -Save MF3_TEST_B -BaseSave MF3_TEST -Comment`.

### Profil szybki (D-171): minuty zamiast godzin

- `.\tools\mf3_auto.ps1 run quick -Save MF3_TEST_B -Pr <N> -Comment`: zestaw szybki, czyli scenariusze z `quick.suite` w JSON (`Q_session`, `M_lobby`), około 11 minut wg planu. `run quick` włącza `-Quick`.
- `-Quick` (przy dowolnym `run`): scenariusze z blokiem `quick` idą skróconą wersją, pozostałe bez zmian (ostrzeżenie w logu). `-BudgetMin <min>`: przerywa przed startem gry, gdy szacunek planu przekracza budżet. `list` i każdy `run` pokazują szacunek czasu (czekania, start gry, wczytania, zadania budowy; **to liczba z planu, nie pomiar**; `estLoadSec` scenariusza i `est` kroku ją korygują).
- `Q_session` (grupa `Q`) zastępuje pięć uruchomień (`B_session`, `B_resync`, `B_desync`, `B_exit`, `B_hash_ok`, razem około 42 minut wg planu, każde z osobnym startem dwóch gier) jednym: start sesji i skróty hashy, prędkość i pauza z obu stron, pauza 12 s, ręczny resync (`ERR:not_host` u joina), wymuszony desync z automatycznym resyncem, zmiana świata na joinie i potem na hoście. Nie obejmuje autozapisu, zapisu w sesji (`B8`) ani odrzuceń handshake'u (`B_hash_mismatch`, `B_hash_save`, `B_hash_off`). Wymaga `-Save` (plik `.sav` w folderze zapisów, `sync_save`) i kopii z włączonymi `mf3_bridge_1`, `mf3_resync_1`.
- Krok `wait_ipc` kończy czekanie, gdy mostek odpowie tak, jak trzeba (domyślnie trasa `resync.status`: `state=running`, `completed=N`), zamiast stałej liczby sekund; `timeout` jest dawnym snem jako górną granicą (po nim krok kończy się FAIL i punkt `Q.waits` to pokazuje). Format: sekcja 6.
- Blok `quick` scenariusza (`suite`, `timeoutSec`, `stallSec`) i obiekty `quick` w krokach i punktach nadpisują ich pola w profilu szybkim (krótszy `sec`, inny `op`, `level`, `min`); `{"skip": true}` usuwa krok albo punkt. Profile mają: `Q_session`, `M_lobby`, `V1_bare`, `V1_session`, `V_large_baseline`, `V_large_session`, `V_large_drift`. Brak profilu: `D_build_suite*` (stałe czekania pokrywają odtwarzanie w pauzie; bez danych nie wiadomo, ile wolno skrócić).
- Granice: nic z tego nie było uruchomione w grze (D-171). Krótsze okna dają słabszy PASS punktów negatywnych (brak `DESYNC`, brak zamknięcia sesji); liczby `V1` z profilu szybkiego sprawdzają przyrząd i nie są pomiarem kryterium v1 (`PROGRESS.md` §5). FAIL z profilu szybkiego powtórz w pełnej wersji, zanim uznasz go za błąd produktu.

### Przygotowanie zapisów (jednorazowo)

Mody są częścią zapisu (lista aktywnych modów w zapisie), więc skrypt nie może ich włączyć za Ciebie: instaluje je do `mods\`, ale włączyć je musisz w zapisie sam, raz. Zrób kopie testowe:

- `MF3_TEST`: bez modów-sond (do `smoke`, `discover`, `A2`).
- `MF3_TEST_A1`: z włączonym modem "MF3 Allocator Probe" (`A1`; punkt `A1.mod` sprawdza, że mod działa).
- `MF3_TEST_B`: z włączonymi `mf3_bridge_1` i `mf3_resync_1` (`A3` i wszystkie `B_*`). Punkty `L.bridge` i `L.resync` (linie `MF3BRIDGE connected` i `MF3RESYNC connected` w `stdout.txt`) dają FAIL, gdy mody nie działają w zapisie, więc grupa B nie przejdzie "po cichu" bez strony Lua (stało się tak 2026-12-04).

Zapis z `Sonda.sav` ma włączony `mf3_spike_1`: kopia pliku to nie kopia "bez modów"; kopię zrób przez wczytanie z przefiltrowaną listą modów i zapis.

## 3. Pierwsze uruchomienie: co było niepewne

Wyjście do menu głównego [GRA, 2026-12-04, wieczór]: krok `{"op":"call","path":"app.stopGame"}` działa.

**Znane fałszywe wyniki [GRA]:**

- `G.crashdump` w scenariuszach z dwiema instancjami: druga bierze plik blokady pierwszej (albo wcześniej ubitej) za awarię. Gra sama wysyła wtedy log tamtej sesji producentowi. **Poprawione**: filtr `Test-AutoCrashFileName` pomija `stdout.txt` i `<uuid>_<nr>.txt` (w rundzie 2026-12-04 widziane `_1000`, `_2002`, `_3004`, `_4006`, `_5008`; to był stary skrypt bez filtra). Prawdziwa awaria nadal daje FAIL. Reguła `Get-AutoCrashReport` (crash_dump jest wspólny dla wszystkich instalacji gry, także własnej gry właściciela uruchomionej obok): liczą się nowe pliki (po starcie scenariusza) poza pingiem; `error.json` z `"type": "ping"` i `"count": 0` to rutynowy zapis, nie awaria (czytane regexem z bloku `errorInfo`, bo `ConvertFrom-Json` nie parsuje prawdziwych plików). **Gdy po scenariuszu nie działa żaden `TransportFever3.exe`, każdy nowy plik awarii to FAIL, bez względu na uuid** ([GRA]: log startowy `<uuid>_1000.txt` niesie uuid POPRZEDNIEJ sesji, więc po nim nie da się rozpoznać sesji testowej). Gdy działa inna gra: FAIL tylko dla sesji z własnym `<uuid>_<nr>.txt` z okna testu (zapisuje go obsługa awarii); pomijany jest tylko plik dowodnie cudzy (`sessionInfo.started` sprzed startu scenariusza; `.dmp` dziedziczy czas z json, którego `minidumpId` to jego nazwa); cała reszta (nowsza sesja, brak czasu startu, `.dmp` bez json) to WARN z wyjaśnieniem w dowodzie, nigdy nie jest ignorowana. Własna gra właściciela, która wystartowała w oknie testu, daje WARN, nie FAIL i nie PASS.
- `L.bridge_alive` u samotnego hosta (A3): w logu A3 nie było linii `lua bridge status` (okres 30 s, światy żyły 14-26 s). **Poprawione**: w A3 punkt szuka `lua bridge ACTIVE:` (linia z inicjalizacji DLL, zawsze jest); działanie strony Lua sprawdza `L.bridge` (`MF3BRIDGE connected`). W B zostaje `gui_hb=[1-9]` w `lua bridge status` u obu instancji.
- Przy dwóch instancjach punkty ze sterownika bywają WARN przez wspólny `stdout.txt` (instancje nadpisują sobie bajty pliku i przerywają sobie linie). Łagodzenie: skrypt co 0,5 s czyta `stdout.txt` i zbiera zdarzenia `MF3AUTO` w trakcie gry (`Add-AutoMarkerCapture`), a parser dzieli wiersz na segmenty od każdego `MF3AUTO ` (`slot=` przypisuje segment do instancji, urwane segmenty mają `Truncated`). Czy to odzyska linie zgubione w rundzie 2026-12-04 (`SPEED`, `SAVE_CB` slotu 1): **nie sprawdzone w grze**; statyczny parser na starych logach odzyskuje tylko 0-3 zdarzenia na scenariusz, bo reszta była nadpisana.
- Linie Lua (`MF3RESYNC ...`, `MF3BRIDGE ...`, segmenty od każdego wystąpienia znacznika do następnego znacznika `MF3AUTO`/`MF3RESYNC`/`MF3BRIDGE` albo końca wiersza, także w środku wiersza po urwanym obcym wierszu) są zbierane tym samym odczytem co zdarzenia sterownika (bez drugiego odczytu pliku), bez duplikatów i w kolejności pojawienia się. Trafiają do `logs\stdout_captured.txt` w folderze wyników, a sprawdzenia `type: log` na `stdout.txt` widzą sumę: końcowy plik + przechwycone linie (`Read-AutoLogSet -CapturedLine`). Przy 2 instancjach brak trafienia w `stdout.txt` dla sprawdzenia `fail` bez `max` daje WARN z notą o niepełnych liniach (jak `driver`); sprawdzenia z `max` (zakaz wystąpienia) i na `bridge.log` zostają bez zmian, jedna instancja też. Wynik B_resync 2026-12-04: `L.resync` FAIL mimo działającego mostu, bo linii nie było w końcowym pliku. **Nie sprawdzone w grze.**

Poniższe rzeczy były **[HIPOTEZA]**. Kolumna "2026-12-04" mówi, co rozstrzygnęła pierwsza runda. Sterownik nadal nic z tego nie zakłada (krok, któremu czegoś brakuje, zgłasza `unsupported` i idzie dalej, bez wyjątku).

| Co | Skutek, gdy nie działa | 2026-12-04 |
| :--- | :--- | :--- |
| `api.cmd.makeGameSetSpeedCmd` i `sendCommand` w stanie `--script` (krok `set_speed`) | `S1.speed`/`A2.speed` na WARN; scenariusze A2 i B mierzą wtedy tylko tempo domyślne | **[GRA]** wywołanie przechodzi (`ok=true`) |
| `api.engine` + `GAME_TIME` w stanie `--script` (`SNAP`, `HB`, `wait_game_updates`) | `S1.counter` na WARN; sama automatyzacja działa | **[GRA]** działa po wczytaniu świata (w menu `game_time=no`) |
| `app.findAllSavegames` + `api.type.SavegameId` (wczytanie po nazwie) | wczytanie ostatniego zapisu zamiast wskazanego (widać w `LOAD how=last`) | **[GRA]** działa (`LOAD how=byName`) |
| `app.saveGame(nazwa, cb, false, true)` (krok `save_game`, B8) | `B.save` WARN | **[GRA]** zapis powstaje; w B_session linia sterownika zginęła we wspólnym `stdout.txt` |
| ponowne wczytanie zapisu w działającym procesie (`reload_save`: A2, A3, B_exit) | sterownik może powstać od nowa; wykrywa to (`RESTART_DETECTED`, `G.restart` WARN), nie wpada w pętlę i wychodzi z gry | **[GRA]** stan `--script` przeżywa przeładowanie (A2, B_exit) |
| `os.getenv` jako IPC do mostka w stanie `--script` (krok `ipc`: resync) | `ipc` zgłasza `unsupported`; punkty resyncu FAIL | **[GRA]** ramka dochodzi do mostka (odpowiedź `ERR:unknown_cmd` na buildzie bez resyncu) |
| zegar `os.clock` przy `reseed=1` (deterministyczny, może stać) | sterownik wykrywa zamrożony zegar (`CLOCK_FROZEN`) i liczy czas w wywołaniach `update` (zakłada 30/s, `fallback_ups`) | w grupie B (`reseed=1`) `CLOCK_FROZEN` nie wystąpiło |
| `require` modułów `mf3_codec.codec` i `mf3_native` w stanie `--script` (krok `build`, `B_build`) | `BUILD ok=false why=no_codec_.../no_native_...`, krok `unsupported` (WARN); budowa tylko ręcznie (B3) | nie sprawdzono (D-88) |
| folder zapisów `<UserDataDir>\save` (`{SAVE_PATH}`, `B_hash_*`) **[STAT]** wg `resync_bridge.cpp` | wpis `sync_save` pominięty z ostrzeżeniem, punkty hashy FAIL; wtedy wpisać `sync_save` ręcznie do `config` scenariusza | nie sprawdzono (D-88) |
| autozapis gry co 1 minutę (opcja gracza; `B_autosave`) | brak `autosave saved`: punkty `A.saved*` FAIL; ustawić opcję w grze raz | nie sprawdzono (D-88) |
| `stdout.txt` wspólny dla dwóch instancji (`STATUS.md` §5) | w scenariuszach B punkty ze sterownika (`type: driver`) mają obniżony status do WARN; ocena opiera się na `bridge.log` (tagowany `pid=`) | **[GRA]** potwierdzone: linie giną |

Wzorce w punktach `log` pochodzą z kodu gałęzi PR 29/31/32 (teksty `sync: STOPPED: ...`, `sync: host resync STARTED` itd.) i z `probes_alloc_gametime.md`; jeśli któryś PR zmieni tekst logu, punkt pokaże FAIL z dowodem "brak trafień" i wzorzec trzeba poprawić w JSON.

## 4. Scenariusze (`list`)

| Id | Grupa | Inst. | Pokrywa | Wymaga |
| :--- | :--- | :--- | :--- | :--- |
| `discover` | S | 1 | lista pól `app`/`api` w menu i świecie (`discover.txt`) | zapis |
| `smoke` | S | 1 | sam mechanizm: start do zapisu, licznik, prędkość, wyjście | zapis |
| `A1` | A | 1 | PR 32, sonda A (alokator IPC): `probe_alloc=1`, 150 s | build z PR 32, zapis z modem sondy |
| `A2` | A | 1 | PR 32, sonda B (licznik w `GameTimeChanged`): 60 s 1x, 20 s 2x, 20 s 4x, pauza 30 s, ponowne wczytanie, 60 s | build z PR 32 |
| `A3` | A | 1 | PR 29: zmiana świata zamyka sesję i port (host sam) | build z PR 29, zapis z włączonym modem `mf3_bridge` |
| `B_session` | B | 2 | B1 (stan po starcie sesji), B2 (pauza i prędkość z obu stron, szybkie klikanie), B7 (pauza 25 s), B8 (zapis w sesji): PR 30, 29 | build po scaleniu 29, 30, 31, 33 w PR 24 |
| `B_resync` | B | 2 | B4: ręczny resync z hosta, `ERR:not_host` z joina, monitor świata nie zamyka sesji (PR 31, pkt 3.3) | j.w. |
| `B_desync` | B | 2 | B5: `force_desync` (wymaga `resync_debug=1`, ustawiane w scenariuszu, D-75), DESYNC, automatyczny resync (PR 31) | j.w. |
| `B_exit` | B | 2 | B6: zmiana świata na joinie, potem na hoście, czyste zamknięcie (PR 29) | j.w. |
| `B_autosave` | C | 2 | autozapis P1 (PR 45, D-84), kryteria 1-7 z `autosave_p1.md`: `synchronised autosave ON`, ten sam `seq`/`tick` w obu `bridge.log`, `mf3_autosave_N.sav`, brak `FAILED`/`TIMED OUT`/`DESYNC`; ok. 7 min | build z PR 37, zapis z modami, **autozapis co 1 min w opcjach gry** |
| `B_hash_ok` | C | 2 | hashe handshake'u (PR 40, D-83): te same mody i ten sam zapis, hashe równe, sesja startuje | `-Save` z plikiem w `<UserDataDir>\save` |
| `B_hash_mismatch` | C | 2 | join z `sync_mods=none`: host odrzuca `reason=4 (mod set differs)`, join zatrzymuje sesję | j.w. |
| `B_hash_save` | C | 2 | join bez `sync_save`: host odrzuca `reason=8 (save differs)` | j.w. |
| `B_hash_off` | C | 2 | `sync_verify=0` po obu stronach: sesja startuje mimo różnic, ostrzeżenie w logu | j.w. |
| `B_build` | C | 2 | przepływ typu 52 bez klikania: krok `build` (koder, `cmd.stage`, `api.cmd`), `stage_match=latest`, kontrola `command suppressed ... type=52`, liczniki `staged/consumed/enqueued/ok` | j.w.; krok `unsupported` = WARN, nie FAIL |
| `B_logs` | C | 2 | osobne `commands_<pid>.log` (PR 38): dwa niepuste pliki, komenda typu 17 w obu | build z PR 37 |
| `Q_session` | Q | 2 | profil szybki (D-171): `B_session` (B1, B2, B7), `B_resync` (B4), `B_desync` (B5), `B_exit` (B6) i `B_hash_ok` w jednym uruchomieniu, czekania przez `wait_ipc` | zapis testowy z modami mostka (`-Save MF3_TEST_B`), build z PR 53 lub nowszy |
| `V1_bare` | V1 | 1 | baza kryterium v1 (D-159): `native=off`, zapis z `-BaseSave`, fazy `P1_1x` i `P2_4x`, prędkość w `HB` (`sp=`) | `-BaseSave` (zapis bez modów MF3), pliki natywne zainstalowane przez `mf3_dev` |
| `V1_session` | V1 | 2 | sesja z `cmd_timing=1`: te same fazy, przełączenia prędkości z obu stron, budowa R1 i RJ (jak `D_build_suite`, plany obu dróg zaraz po wczytaniu świata, przed fazami), linie `sync: cmd exec`; raport `v1_report.md` | zapis z modami MF3 (`MF3_TEST_B`), build z D-159 |
| `V_large_baseline` | V | 2 | duży zapis bez sesji: 1x i 4x po 240 s | `-Save` z dużym zapisem |
| `V_large_session` | V | 2 | sesja `host`/`join` z `world_sums=1`: tempo, pauzy, budowa z obu stron, ręczny resync | j.w., mody zapisu włączone |
| `V_large_drift` | V | 2 | jak wyżej bez `world_sums` (bez automatycznych resynców) | j.w. |
| `V_large_lobby` | V | 2 | lobby z dużym zapisem i modami z Mod Huba, start z menu, obie instancje wyłączają pauzę | każdy mod zapisu z Mod Huba (lobby odrzuca kopie lokalne) i zapis wykonany przy nich |

Scenariusze `A3`, `B_*` (poza `B_logs`) same instalują mody `mf3_bridge` i `mf3_resync` (klucz `mods`), ale instalacja nie włącza ich w zapisie: zapis testowy musi mieć oba mody włączone (np. kopia `MF3_TEST_B`). Punkty `L.bridge_alive` (`gui_hb>0` w linii `lua bridge status:`) i `L.resync_alive` (`hellos>0` w `resync lua status:`) zgłaszają FAIL, gdy strona Lua nie działa.

Plan źródłowy: `przeglad_pr29_30_31_33_i_plan_testu.md` §6 (pliki projektu) i `probes_alloc_gametime.md` (PR 32). Scenariusze `A1`/`A2` korzystają z moda `docs/testing/mods/mf3_allocprobe` i configu `probe_*` z PR 32: bez tego PR skrypt zgłosi brak moda.

Liczby z przebiegów grupy V (klatki wywołań sterownika, `updateCount`, `tickCount` na fazę oraz różnica `updateCount` między instancjami) liczy `python tools/mf3_session_metrics.py <bridge.log> --run V_large`. Wyniki pierwszego przebiegu: [`wyniki_2026-12-13_v1_large_save.md`](wyniki_2026-12-13_v1_large_save.md).

## 5. Co zostaje do ręcznego sprawdzenia

Skrypt nie klika w interfejsie, tylko woła te same komendy. Zostaje (każdy scenariusz wypisuje swoją listę w sekcji "Zostaje do ręcznego sprawdzenia" raportu):

- **Budowa dróg i torów (B3, PR 33)**: narzędzie budowy z interfejsu wysyła zdarzenia GUI `builder.proposal*`, których sterownik nie wywoła; `B_build` sprawdza sam potok (koder, etap, `Add`, sieć, odtworzenie) krokiem `build`, ale zgodę silnika na drogę i ścieżkę z GUI trzeba raz sprawdzić ręcznie. Dwa przebiegi: domyślny i z `stage_match=latest` dopisanym do `config` obu slotów (D-82); co czytać w logu: `docs/testing/README.md`, wiersz B3.
- **Wyjście do menu głównego**: scenariusze A3 i B_exit nadal używają `reload_save`; krok `call` z `app.stopGame` (sprawdzony w grze) można do nich dopisać.
- **UI sesji (część C)**: panel `ModEntryPointExtension`, klik w `Ping`, zrzuty ekranu.
- **Interpretacja liczb** sond (rozkłady z A2): skrypt zbiera linie i liczy trafienia, wnioski wg tabel w `probes_alloc_gametime.md`.
- **Porównanie ticków obu instancji**: `tools/mf3_logdiff` na `logs\` z folderu wyniku (`docs/LOGDIFF.md`); wynik `OK` jeszcze nic nie dowodzi (`STATUS.md` §5).
- **Autozapis gry (typ 13)** w dłuższej sesji.
- **Płynność i odczucie gry** (przycięcia, opóźnienie komend).

## 6. Format scenariusza (JSON)

```json
{ "id": "A2", "group": "A", "instances": 1, "title": "...", "needs": ["..."], "mods": ["docs/testing/mods/mf3_allocprobe"],
  "timeoutSec": 900, "stallSec": 180,
  "slots": [ { "config": ["probe_gametime=1"], "steps": [ {"op": "wait_event", "name": "mainMenuReady"}, {"op": "load_save"}, {"op": "wait_sec", "sec": 60}, {"op": "quit"} ] } ],
  "checks": [ {"id": "A2.active", "type": "log", "file": "bridge.log", "pattern": "gametime probe ACTIVE"} ],
  "manual": ["..."] }
```

- `mods`: lista modów do zainstalowania razem ze sterownikiem. Wpis to ścieżka względem korzenia repo albo obiekt `{ "path": "mod/mf3_bridge", "include": [ { "from": "mod/mf3_codec", "to": "content/mf3_codec" } ] }` (`include` kopiuje folder do moda przed instalacją; od 2026-12-05 `mf3_dev` robi to samo sam z `mod/mf3_bridge/mf3_include.json`, więc wpis w scenariuszu jest już redundantny i bezpieczny: istniejący folder docelowy jest nadpisywany, nie zagnieżdżany). Gdy w drzewie repo brakuje moda lub folderu z `include`, scenariusz kończy się SKIP z nazwą brakującego elementu (mody mostka są na gałęzi PR 24, sonda `mf3_allocprobe` na gałęzi PR 32: uruchom skrypt z drzewa, które je zawiera).
- `protectSaves`: lista wzorców nazw plików (np. `["autosave_*"]`) w `<UserDataDir>\save` (także podfoldery); przed startem skrypt kopiuje pasujące pliki do `<wynik>\<id>\protected_saves`, a po teście przywraca te, które zniknęły (rotacja autozapisów gry przy limicie 10 plików; wynik 2026-12-05). Istniejących plików nie nadpisuje. Używa go `B_autosave`.
- `autosave_tag`: przy 2 slotach z `autosave=1` skrypt sam dopisuje `autosave_tag=slot<N>`, jeśli scenariusz go nie ustawia (osobne pliki `mf3_autosave_<tag>_<slot>.sav` na jednym PC, D-93).
- Config slotu: wpis `klucz=wartość`; `{SAVE_PATH}` w wartości zastępuje pełna ścieżka pliku `<nazwa z -Save>.sav` znaleziona w `<UserDataDir>\save` (podfoldery też; najnowszy plik; np. `sync_save={SAVE_PATH}`). Bez `-Save` albo bez pliku wpis jest pomijany z ostrzeżeniem (bridge liczy wtedy zapis jako niezweryfikowany, a punkty hashy dadzą FAIL). `-DryRun` pokazuje config każdego slotu po podstawieniu. **[STAT]** układ folderu zapisów wg `resync_bridge.cpp`; nie sprawdzono na prawdziwej grze.
- Kroki (`op`): `mark`, `wait_event {name, timeout}`, `wait_sec {sec}`, `wait_updates {n}`, `wait_game_updates {n}` (kroki symulacji; w pauzie nie rośnie), `load_save {name?, timeout}` i `reload_save` (czekają na `ready`; `-Save` wstawiane, gdy brak `name`), `set_speed {speed|cycle, times, interval_sec}` (0/1/2/4), `ensure_running {timeout, probe_sec}` (ponawia prędkość 1x, aż licznik gry rośnie; D-134), `wait_speed {speed, not, hold_sec, timeout}` (czeka, aż `GameSpeed.speedup` równa się `speed`, z `not: true` aż się od niej różni, przez `hold_sec` s; join `V1_session` oznacza tak fazy, które ustawia host; D-159), `call {path, args}`, `native {fn, args}` (`require("mf3_native")`), `ipc {body, expect}` (ramka mostka przez `os.getenv`, np. `resync.trigger:auto`), `save_game {name}`, `snapshot`, `discover {targets}`, `build {from, to, stage, type_index}`, `wait_ipc {body, match, field, ge, hold_sec, min_sec, poll_sec, timeout}` (czeka, aż trasa IPC mostka, domyślnie `resync.status`, odpowie wzorcem `match` (wzorzec Lua) i/lub liczbą po `<field>=` nie mniejszą niż `ge`; linia `WAIT_IPC result=ok|timeout waited=`; D-171), `job {job, timeout}` (zadanie dla agenta budowy w stanie GUI moda `mf3_bridge`, za `auto_jobs=1`: `docs/testing/BUILD_SUITE.md`, D-122), `quit`. `build` składa `SimpleProposal` z jednym odcinkiem drogi (dwa węzły), koduje go `mf3_codec`, wstawia etap przez `mf3_native.stage_cmd` (chyba że `stage: false`) i wysyła `codec.replay` (`api.cmd.sendCommand`), więc komenda typu 52 przechodzi przez `CommandList::Add`; linia `BUILD ok=... stage=... bytes=... cmd=...`; **[HIPOTEZA]**: stan `--script` widzi moduły `mf3_bridge` (`require` po nazwie albo `mf3_bridge_1::/...`), inaczej `unsupported`. Krok może mieć `required: true` (porażka przerywa scenariusz) i `times`/`interval_sec` (powtórzenia).
- Punkty (`checks`): `type: log` (`file`: `bridge.log` | `commands.log` (nazwa logiczna: czyta `commands_<pid>.log` wszystkich procesów i stary `commands.log`) | `stdout.txt`, `pattern` regex, `slot`: `any` | `1` | `2` | `all`), `type: driver` (`ev`, `match` regex po polach linii sterownika, `slot`), `type: exit` (`slot`, `code`), `type: file` (pliki zmienione po starcie scenariusza: `dir` `mf3` | `userdata`, `sub`, `glob`, `recurse`, `nonempty`, `min`), `type: common` (jak `log`, ale `pattern` ma nazwane grupy `(?<seq>\d+)`; liczy wartości grup występujące w KAŻDEJ instancji, np. ten sam `seq` i `tick` autozapisu), `type: pair` (grupy `(?<key>..)` i `(?<val>..)`: ostatnia wartość dla klucza w każdej instancji musi być równa, `min` kluczy wspólnych; np. saldo i liczba krawędzi po budowie). `type: abort` (przyczyna przerwania resyncu z `bridge.log`: linie `host resync ABORTED ... reason=`, `host resync client failed`, `client resync FAILED` i `resync provider: <op> FAILED ... err= detail=`; WARN, gdy są, INFO, gdy ich nie ma; w B_resync i B_desync jako `R.abort_reason`). Wspólne: `min` (domyślnie 1; przy samym `max` 0), `max` (0 = "ma nie być"), `level`: `fail` (domyślnie) | `warn` | `info` (tylko pokazuje trafienia), `title`, `note`.
- Slot może mieć `env`: obiekt `{ "MF3_NAZWA": "wartość" }` ze zmiennymi środowiska procesu gry (nazwy `MF3_[A-Z0-9_]+`, wartość bez nowej linii, `{SAVE}` zastępuje nazwa z `-Save`); używa tego grupa `M` (D-144), bo stan menu gry nie ma dostępu do plików, a konfig czyta tylko DLL.
- Kroki `probe_saves {name?, timeout}` (M7: lista zapisów i kształt wyniku `app.getSavegameInfo`) i `load_wait_start {name?, timeout, hold}` (M8: `app.setWaitForStartReadyGame`, wczytanie, bariera, `app.startReadyGame`); `-Save` wstawiane, gdy brak `name`. Opis: `MENU_AUTOMATION.md`.
- `native` (`on`/`off`, domyślnie `on`), `save` (`main`/`base`) i `metrics` (`baseline`/`session`) (D-159): `native=off` zdejmuje na czas scenariusza pliki natywne zainstalowane przez `mf3_dev` (SHA-256 równe zapisanemu w stanie; plik o innym SHA-256 albo `mf3_bridge.dll` nieznany stanowi daje SKIP) i przywraca je po teście (`mode.txt` w folderze wyniku); `save=base` wczytuje zapis z `-BaseSave`; `metrics` oznacza wynik do raportu `mf3_v1_report.py`.
- Linia `HB` sterownika ma pole `sp=` (prędkość gry z `GAME_SPEED`, [HIPOTEZA] na 40444, `n/a`, gdy nieczytelna).
- Każdy scenariusz dostaje punkty wspólne: `G.start` (sterownik wystartował), `G.finish` (dobiegł końca), `G.process` (bez awarii, zawieszenia, limitu czasu), `G.restart`, `G.crashdump`.

### Dowody w raporcie

`report.md` ma sekcję "Dowody (FAIL i WARN)": do 3 linii na punkt w postaci `plik:numer: tekst` (numer to pozycja w wczytanym zestawie; dla `bridge.log` najpierw rotowany `.1`, potem bieżący plik), a gdy nic nie pasuje: co i ile linii przeszukano. `R.abort_reason` pokazuje wszystkie linie przerwania (do 8). Te same linie są w `result.json` (`checks[].evidenceLines`).

## 7. Testy

`lua5.2 tests/lua/run.lua` (sterownik na atrapie gry: kroki, format linii, `unsupported`, limity, ochrona przed restartem) i `Invoke-Pester tests/powershell` (`tests/powershell/mf3_auto.Tests.ps1`: generowanie Lua, parsowanie linii, ocena punktów (też `file`, `common`), `{SAVE_PATH}`, scenariusze, przebieg scenariusza z podstawionym startem gry). CI: job `powershell` (analiza PSScriptAnalyzer obejmuje też `mf3_auto.ps1`) i `lua`.

## 8. Błędy z uruchomienia 2026-12-04 i ich stan

Poprawione w kodzie, **nie sprawdzone jeszcze w grze** (CI sprawdza tylko testy Pester na atrapie):

1. `G.crashdump` fałszywie FAIL przy dwóch instancjach: `Test-AutoCrashFileName` pomija log startowy hosta `crash_dump\<uuid>_<nr>.txt`. Liczą się nadal inne nowe pliki (np. `.dmp`).
2. `-Pr` i `-CiRun` padały, gdy `gh` pisał na stderr: `Invoke-Gh` (`tools/mf3_dev.ps1`) czyta stdout osobno od stderr; stderr trafia tylko do komunikatu błędu.
3. `B_*` i `A3` nie instalowały modów mostka: dostały `mods` (`mf3_bridge` z kodekiem, `mf3_resync`) i punkty `L.bridge`, `L.resync`, `L.failclosed`. Wymagają kopii zapisu `MF3_TEST_B` (§2).
4. `run A` z `main`: scenariusz bez swojego moda to SKIP z komunikatem, a nie przerwanie całego uruchomienia (mod `mf3_allocprobe` jest tylko na gałęzi PR 32).
5. `A1.done`: wystarcza jedna linia `DONE` (liczniki sondy są osobne w każdym stanie Lua); `A1.done_update` (WARN) sprawdza osobno `gs_update`.

Nadal znane ograniczenie (łagodzone bieżącym zbieraniem zdarzeń, patrz wyżej): dwie instancje dzielą `crash_dump\stdout.txt`, więc część linii sterownika ginie (punkty `driver` mają przez to WARN zamiast FAIL w B). Obejścia w skrypcie nie ma (sterownik nie ma `io`; ocena opiera się na `bridge.log` z `pid=`).
