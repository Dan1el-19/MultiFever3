# Automatyczne testy w grze: `tools/mf3_auto.ps1`

Jedno polecenie uruchamia grę (1 albo 2 instancje), sama wczytuje zapis, wykonuje kroki scenariusza, wychodzi bez zapisu, zbiera logi i wypisuje PASS/FAIL dla każdego punktu. Zastępuje ręczne: otwieranie gry, odliczanie czasu, klikanie prędkości, wczytywanie zapisów, kopiowanie logów. **Stan: napisane i przetestowane tylko na sztucznym środowisku (Lua 5.2 z atrapami gry, Pester na atrapie folderu gry). W prawdziwej grze nic jeszcze nie uruchomiono**; pierwsze uruchomienie to scenariusze `discover` i `smoke` (§3).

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
.\tools\mf3_auto.ps1 run A -Pr 24 -Save "MF3_TEST_A" -OutDir C:\Users\Daniel\mf3_re\auto
.\tools\mf3_auto.ps1 run B -Save "MF3_TEST"                       # dwie instancje, bez -Pr: używa tego, co zainstalowane
.\tools\mf3_auto.ps1 run A2 -DryRun                               # tylko plan
```

- `run <id|grupa|all> ...`: grupy `S` (setup), `A` (jedna instancja), `B` (dwie instancje, PR 29-31, 33), `C` (dwie instancje, nowe funkcje z PR 38-45, D-88). Każdy scenariusz to osobne uruchomienie gry.
- `-Save <nazwa>`: zapis do wczytania (po nazwie przez `app.findAllSavegames`; gdy nie znaleziono, sterownik loguje `LOAD_BYNAME_FAILED` i wczytuje ostatnio użyty zapis profilu **[GRA]**). **Zalecane: kopia testowa, nie własny zapis.** Bez `-Save` wczytywany jest ostatni zapis.
- `-Pr <nr>` / `-CiRun <id>` / `-From <folder|zip>`: najpierw `mf3_dev install` (DLL), na końcu `restore`; `-NoRestore` / `-Restore` zmieniają to zachowanie. Mody (sterownik, sondy) instaluje zawsze `mf3_dev` i też je przywraca `restore`.
- `-TimeoutScale 2`: podwaja limity (wolny PC). `-DelaySeconds` (domyślnie 5): odstęp startu instancji.
- Wynik: `<OutDir lub mf3\dev\auto>\<data>\<scenariusz>\` z plikami `report.md` (tabela PASS/FAIL z dowodami), `result.json`, `driver.txt` (linie sterownika), `discover.txt`, `logs\` (kopie `stdout.txt`, `bridge.log`, `commands.log`, configi), zrzuty `*.dmp`; w korzeniu `summary.md`. Kod wyjścia skryptu: 0 = brak FAIL, 1 = jakiś scenariusz FAIL, 2 = błąd skryptu.

### Przygotowanie zapisów (jednorazowo)

Mody są częścią zapisu (lista aktywnych modów w zapisie), więc skrypt nie może ich włączyć za Ciebie. Zrób raz kopie testowe: `MF3_TEST` (bez modów-sond; do `smoke`, `discover`, `B`, `A2`, `A3`) i `MF3_TEST_A1` (z włączonym modem "MF3 Allocator Probe", po jego zainstalowaniu przez skrypt albo `mf3_dev install -Mod`). Dla A1 użyj `-Save MF3_TEST_A1`. Punkt `A1.mod` sprawdza, czy mod rzeczywiście działa w zapisie.

## 3. Pierwsze uruchomienie: co jest niepewne

Rzeczy, których nie sprawdzono w grze (**[HIPOTEZA]**), a od których zależą kroki sterownika. Scenariusz `discover` je rozstrzyga, `smoke` sprawdza mechanizm; sterownik nic z tego nie zakłada (krok, któremu czegoś brakuje, zgłasza `unsupported` i idzie dalej, bez wyjątku):

| Co | Skutek, gdy nie działa |
| :--- | :--- |
| `api.cmd.makeGameSetSpeedCmd` i `sendCommand` w stanie `--script` (krok `set_speed`) | `S1.speed`/`A2.speed` na WARN; scenariusze A2 i B mierzą wtedy tylko tempo domyślne |
| `api.engine` + `GAME_TIME` w stanie `--script` (`SNAP`, `HB`, `wait_game_updates`) | `S1.counter` na WARN; sama automatyzacja działa |
| `app.findAllSavegames` + `api.type.SavegameId` (wczytanie po nazwie) | wczytanie ostatniego zapisu zamiast wskazanego (widać w `LOAD how=last`) |
| `app.saveGame(nazwa, cb, false, true)` (krok `save_game`, B8) | `B.save` WARN |
| ponowne wczytanie zapisu w działającym procesie (`reload_save`: A2, A3, B_exit) | sterownik może powstać od nowa; wykrywa to (`RESTART_DETECTED`, `G.restart` WARN), nie wpada w pętlę i wychodzi z gry |
| `os.getenv` jako IPC do mostka w stanie `--script` (krok `ipc`: resync) | `ipc` zgłasza `unsupported`; punkty resyncu FAIL |
| zegar `os.clock` przy `reseed=1` (deterministyczny, może stać) | sterownik wykrywa zamrożony zegar (`CLOCK_FROZEN`) i liczy czas w wywołaniach `update` (zakłada 30/s, `fallback_ups`) |
| `require` modułów `mf3_codec.codec` i `mf3_native` w stanie `--script` (krok `build`, `B_build`) | `BUILD ok=false why=no_codec_.../no_native_...`, krok `unsupported` (WARN); budowa tylko ręcznie (B3) |
| folder zapisów `<UserDataDir>\save` (`{SAVE_PATH}`, `B_hash_*`) **[STAT]** wg `resync_bridge.cpp` | wpis `sync_save` pominięty z ostrzeżeniem, punkty hashy FAIL; wtedy wpisać `sync_save` ręcznie do `config` scenariusza |
| autozapis gry co 1 minutę (opcja gracza; `B_autosave`) | brak `autosave saved`: punkty `A.saved*` FAIL; ustawić opcję w grze raz |
| `stdout.txt` wspólny dla dwóch instancji (`STATUS.md` §5) | w scenariuszach B punkty ze sterownika (`type: driver`) mają obniżony status do WARN; ocena opiera się na `bridge.log` (tagowany `pid=`) |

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

Scenariusze `A3`, `B_*` (poza `B_logs`) same instalują mody `mf3_bridge` i `mf3_resync` (klucz `mods`), ale instalacja nie włącza ich w zapisie: zapis testowy musi mieć oba mody włączone (np. kopia `MF3_TEST_B`). Punkty `L.bridge_alive` (`gui_hb>0` w linii `lua bridge status:`) i `L.resync_alive` (`hellos>0` w `resync lua status:`) zgłaszają FAIL, gdy strona Lua nie działa.

Plan źródłowy: `przeglad_pr29_30_31_33_i_plan_testu.md` §6 (pliki projektu) i `probes_alloc_gametime.md` (PR 32). Scenariusze `A1`/`A2` korzystają z moda `docs/testing/mods/mf3_allocprobe` i configu `probe_*` z PR 32: bez tego PR skrypt zgłosi brak moda.

## 5. Co zostaje do ręcznego sprawdzenia

Skrypt nie klika w interfejsie, tylko woła te same komendy. Zostaje (każdy scenariusz wypisuje swoją listę w sekcji "Zostaje do ręcznego sprawdzenia" raportu):

- **Budowa dróg i torów (B3, PR 33)**: narzędzie budowy z interfejsu wysyła zdarzenia GUI `builder.proposal*`, których sterownik nie wywoła; `B_build` sprawdza sam potok (koder, etap, `Add`, sieć, odtworzenie) krokiem `build`, ale zgodę silnika na drogę i ścieżkę z GUI trzeba raz sprawdzić ręcznie. Dwa przebiegi: domyślny i z `stage_match=latest` dopisanym do `config` obu slotów (D-82); co czytać w logu: `docs/testing/README.md`, wiersz B3.
- **Wyjście do menu głównego przyciskiem**: do czasu znalezienia funkcji w `discover.txt` zastępuje je `reload_save` (zmiana świata, ta sama ścieżka w mostku). Gdy `discover` pokaże funkcję wyjścia, dopisać krok `call` w scenariuszach A3 i B_exit.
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

- Config slotu: wpis `klucz=wartość`; `{SAVE_PATH}` w wartości zastępuje pełna ścieżka pliku `<nazwa z -Save>.sav` znaleziona w `<UserDataDir>\save` (podfoldery też; najnowszy plik; np. `sync_save={SAVE_PATH}`). Bez `-Save` albo bez pliku wpis jest pomijany z ostrzeżeniem (bridge liczy wtedy zapis jako niezweryfikowany, a punkty hashy dadzą FAIL). `-DryRun` pokazuje config każdego slotu po podstawieniu. **[STAT]** układ folderu zapisów wg `resync_bridge.cpp`; nie sprawdzono na prawdziwej grze.
- Kroki (`op`): `mark`, `wait_event {name, timeout}`, `wait_sec {sec}`, `wait_updates {n}`, `wait_game_updates {n}` (kroki symulacji; w pauzie nie rośnie), `load_save {name?, timeout}` i `reload_save` (czekają na `ready`; `-Save` wstawiane, gdy brak `name`), `set_speed {speed|cycle, times, interval_sec}` (0/1/2/4), `call {path, args}`, `native {fn, args}` (`require("mf3_native")`), `ipc {body, expect}` (ramka mostka przez `os.getenv`, np. `resync.trigger:auto`), `save_game {name}`, `snapshot`, `discover {targets}`, `build {from, to, stage, type_index}`, `quit`. `build` składa `SimpleProposal` z jednym odcinkiem drogi (dwa węzły), koduje go `mf3_codec`, wstawia etap przez `mf3_native.stage_cmd` (chyba że `stage: false`) i wysyła `codec.replay` (`api.cmd.sendCommand`), więc komenda typu 52 przechodzi przez `CommandList::Add`; linia `BUILD ok=... stage=... bytes=... cmd=...`; **[HIPOTEZA]**: stan `--script` widzi moduły `mf3_bridge` (`require` po nazwie albo `mf3_bridge_1::/...`), inaczej `unsupported`. Krok może mieć `required: true` (porażka przerywa scenariusz) i `times`/`interval_sec` (powtórzenia).
- Punkty (`checks`): `type: log` (`file`: `bridge.log` | `commands.log` (nazwa logiczna: czyta `commands_<pid>.log` wszystkich procesów i stary `commands.log`) | `stdout.txt`, `pattern` regex, `slot`: `any` | `1` | `2` | `all`), `type: driver` (`ev`, `match` regex po polach linii sterownika, `slot`), `type: exit` (`slot`, `code`), `type: file` (pliki zmienione po starcie scenariusza: `dir` `mf3` | `userdata`, `sub`, `glob`, `recurse`, `nonempty`, `min`), `type: common` (jak `log`, ale `pattern` ma nazwane grupy `(?<seq>\d+)`; liczy wartości grup występujące w KAŻDEJ instancji, np. ten sam `seq` i `tick` autozapisu). Wspólne: `min` (domyślnie 1; przy samym `max` 0), `max` (0 = "ma nie być"), `level`: `fail` (domyślnie) | `warn` | `info` (tylko pokazuje trafienia), `title`, `note`.
- Każdy scenariusz dostaje punkty wspólne: `G.start` (sterownik wystartował), `G.finish` (dobiegł końca), `G.process` (bez awarii, zawieszenia, limitu czasu), `G.restart`, `G.crashdump`.

## 7. Testy

`lua5.2 tests/lua/run.lua` (sterownik na atrapie gry: kroki, format linii, `unsupported`, limity, ochrona przed restartem) i `Invoke-Pester tests/powershell` (`tests/powershell/mf3_auto.Tests.ps1`: generowanie Lua, parsowanie linii, ocena punktów (też `file`, `common`), `{SAVE_PATH}`, scenariusze, przebieg scenariusza z podstawionym startem gry). CI: job `powershell` (analiza PSScriptAnalyzer obejmuje też `mf3_auto.ps1`) i `lua`.
