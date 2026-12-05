# STATUS: punkt wejścia dla nowej sesji

Stan na **2026-12-05** (poprzednio 2026-12-04; `main` = `bf79c25`). Praca idzie na **stosie** na gałęzi `fix/pr37-stack-2026-12-04` (lokalnie, od `main`): PR 37 (`c360187`) + cykl sesji D-76 (`cf55e12`) + merge PR 26 (`64dcf24`) + merge PR 36/35 (`e95227f`) + poprawki rundy 2026-12-05 (`01607fd`..`8537757` i dokumentacja). **Wynik w grze 2026-12-05 (lokalny build llvm-mingw, nie artefakt MSVC z CI): resync działa end-to-end na localhost** (B_resync, B_desync, B_session PASS; `docs/re_notes/session_lifecycle_40444.md` §5-§7b). Tabele PR nie były w całości przeliczone od 2026-12-02: stan PR 19, 24, 25, 26 jest w ich komentarzach i na gałęziach. Ten plik jest źródłem prawdy o tym, co jest zrobione i co dalej. Przy każdej zmianie stanu (merge PR, wynik testu, nowa decyzja) zaktualizuj go w tym samym PR. Starsze dokumenty mogą być nieaktualne: patrz sekcja 9.

Szybka ścieżka: sekcje 1-2 (gdzie jesteśmy), 4 (co robić), 6 (zasady pracy).

## 1. Cel i postęp

Cel: niezależny mod multiplayer do *Transport Fever 3* (build gry **40444**, wersja GOG), lockstep przez TCP, Windows x64, bez Steamworks i launchera.

- **v1** (grywalna sesja 2 graczy, wspólna firma, LAN/VPN): ok. **40%** (szacunek koordynatora z 2026-12-04, nie przeliczany; od tego czasu resync działa w grze: B_resync i B_desync PASS 2026-12-05 na lokalnym buildzie mingw, więc właściciel może zaktualizować szacunek). Fundamenty są (protokół, sieć, zszycie, hooki, kodek komend), sesja dwóch instancji rusza (D-76), **pauza i prędkość idą przez lockstep** (45/45 zmian w B_session) i **resync po desyncu przechodzi w grze** (B_resync, B_desync PASS 2026-12-05). Nadal **nie ma przesłanej budowy ani innych komend gracza** (typ 52 niesprawdzony, B3).
- **v1 + v2: ok. 20%**. v2 to w większości RE o nieznanej wykonalności.

Procenty to szacunek koordynatora, nie pomiar.

## 2. Co jest na `main` (PR zmergowane)

| PR | Co | Sprawdzone w grze |
| :--- | :--- | :--- |
| 1-4 | dokumenty v1, szkielet repo i CI, rdzeń `core/`, `HANDOFF.md` | n/d |
| 5 | wyniki spike'a, `symbol_resolver`, hook `makeseed` (stała kolejność `pairs()`) | tak |
| 6 | sieć `net/`: TCP, handshake, lockstep host/klient, desync | tylko testy |
| 7, 8 | hook `CommandList::Add`, loggery, eksperymentalny reseed (domyślnie WYŁĄCZONE) | tak |
| 9 | kodek komend `api.cmd` w Lua (`mod/mf3_codec`, 51 z 63 typów) | nie |
| 10 | reseed z `GameTime.updateCount` + nonce świata | tak |
| 11 | `sync/`: bramka komend, pętla ticków, sumy per lane, czarna skrzynka, replay | tylko testy |
| 12, 13 | notatki RE: spike synchronizacji, brakujące typy komend, pula wątków Lua | n/d |
| 14 | `sync/` w `mf3_bridge.dll` (etap A, domyślnie wyłączone). Test w grze 2026-12-02: loopback PASS, sesja cieniowa PASS, `sync_intercept=1` **FAIL** (autozapis, typ 13 bez kodera, zawiesza hosta; nie włączać `sync_intercept=1` na hoście do poprawki). Szczegóły: komentarz testowy w PR 14 | tak (częściowo) |
| 15, 21 | `mod_set_sha256` v2 + skaner modów + kolektor manifestu (**niepodpięte**) | nie |
| 17 | `tools/mf3_logdiff`: porównanie logów/zapisów dwóch instancji | n/d |
| 18 | projekt UI sesji (`UI_DESIGN.md`, `UI_NET_API.md`) | n/d |
| 20 | `tools/mf3_dev.ps1`: instalacja, config, start 1-2 instancji, zbieranie logów, restore | nie |
| 16 | resync v1 w `core/` i `net/` (`ISaveProvider`, zstd) | tylko testy |
| 23, 27 | notatki: prior art, blokery a MPFever, kopiowanie z atrybucją (D-57), projekt autozapisu (D-58) | n/d |
| 34 | `tools/mf3_auto.ps1`: automatyczne testy w grze | tak, 2026-12-04 (błędy z tego uruchomienia poprawione w kolejnym PR, jeszcze nie sprawdzone w grze: `docs/testing/AUTOMATION.md` §8) |

Szczegóły techniczne: `ENTRY.md` (mapa modułów) i dokumenty z sekcji 8.

## 3. Otwarte PR (stan częściowy; otwarte 2026-12-04: 19, 24, 25, 26, 29, 30, 31, 32, 33)

| PR | Gałąź | Co | CI | Co dalej |
| :--- | :--- | :--- | :--- | :--- |
| **16** | `net/resync-v1` | resync v1: `ISaveProvider`, strumieniowy zstd 1.6.0, `RESYNC_*`, SHA-256 strumieniowy | do sprawdzenia | **Poprawki po przeglądzie (2026-12-02)**: blokery B1 (host wczytuje zapis: `begin_host_load`/`poll_host_load`) i B2 (jedna polityka błędów hosta, stan `halted()`) oraz uwagi M1-M14 poprawione, poza M11 i znanymi ograniczeniami. Czeka na sprawdzenie CI, przegląd i merge właściciela. Przegląd: `docs/reviews/pr16_review.md`; specyfikacja poprawek: `docs/reviews/pr16_fix_prompt.md` |
| **19** | `claude/project-thread-rnqozp` (`ac2965c`) | deterministyczne `os.clock/time/date/getenv` w skryptach (za `reseed=1`), opis: `docs/re_notes/lua_os_time_40444.md` (na gałęzi PR 19) | zielone | **FAIL w grze (2026-12-02)**: crash przy wczytaniu zapisu z `reseed=1`; wrapper `getenv` zwraca `std::string` przez ukryty wskaźnik (`rcx` wynik, `rdx` nazwa), hook ustawia tylko `rax=0`. Poprawka hooka (pusty `std::string` w `*rcx`) wypchnięta na gałąź, ponowny test: crash `getenv` zniknął, ale **drugie wczytanie świata w jednym procesie wywraca grę** (`0xc0000005` w getterze komponentu GameTime, stary wskaźnik `engine`; błąd z `main`, nie z PR 19, także na buildzie PR 25). Test 2026-12-03 (lokalny build mingw, `f13ef25`): bez crasha, ale zerowanie `engine` przy nowych stanach Lua dawało setki callbacków bez licznika z prawdziwym `os.*`; **usunięte**. Poprawką crasha jest PR 26 (getter tylko z `Update`), w PR 19 zostaje getter pod SEH; blokuje też PR 25 i 24 |
| **24** | `feat/save-provider-bridge` (`01c547d`) | `ISaveProvider` + przeładowanie zapisu przez hosta; zawiera PR 28 (`res.lua` w formie MPFever, typowany `SavegameId`; zmergowany do tej gałęzi, nie do `main`) | zielone | 2026-12-04: 8 startów z `reseed=1` bez crasha, sesja bez `DESYNC`. **Mody Lua nie były załadowane, resync nie testowany** (`docs/testing/wyniki_2026-12-04.md` §2). Wcześniej `9a8bf50`: FAIL (komentarz w PR) |
| **32** | `claude/project-thread-8csevj` (`b5c3a3f`) | sondy: alokator IPC, licznik w `GameTimeChanged` | zielone | 2026-12-04: sonda A nie włącza się (do poprawki), sonda B zebrała liczby, pytanie o licznik nierozstrzygnięte (`docs/re_notes/probes_alloc_gametime_40444.md`) |

PR 14 (zmergowany) i 19 oba zmieniają `game_bridge/src/command_log.cpp`, `game_bridge/CMakeLists.txt` i `ENTRY.md`: przy merge 19 spodziewaj się konfliktu (nie sprawdzono). PR 25 (most C++-Lua): FAIL w grze, dwa testy (próba 1: `require` bez `.lua`, crash `getenv`, `mf3_ui_wrap.res.lua` psuje UI). Test 2 (`bae3443`): `codec.lua` nadal bez `.lua` w `require` (poprawione), drugie wczytanie świata wywraca grę (błąd `reseed` z `main`, poprawka w PR 19), **sesja `sync` nie kończy się po wyjściu do menu** (stoi tylko przy cofnięciu licznika; nie poprawione, otwarte). Test 3 (2026-12-03, `b5d47e8`): most działa: komenda `EntitySetName` przez opakowane `api.cmd` dochodzi w obie strony (host i join); dwuargumentowe wywołanie odrzucał koder (`forceSameEntity`, poprawione domyślną wartością `false`); droga gracza z UI nieopakowana (res.lua wyłączony), pauza/prędkość z `sync_intercept=1` nie wykonują się (znane). **Poprawki na gałęzi (czekają na ponowny test w grze)**: nazwy `require` z `.lua`, `res.lua` wyłączony (`mod/mf3_bridge/disabled/`), IPC `os.getenv` czyta nazwę z `std::string` w `rdx` i odpowiada przez `std::string` w `rcx` (odpowiedzi > 15 znaków alokowane na stercie procesu: **[HIPOTEZA]**, zadziała, jeśli `operator new` gry to malloc UCRT). PR 24 (`ISaveProvider`): nietestowany w grze, z analizy kodu FAIL. **Poprawki na gałęzi (czekają na test w grze)**: scalony poprawiony PR 25, `require` z `.lua`, `SaveGameInfo` -> `SaveGameId` przed `app.loadGame` (wg `api/tealdef`), typ 13 (`GameSave`) przepuszczany lokalnie przez bramkę (autozapis/`app.saveGame` nie zawisną przy `sync_intercept=1`); callback `app.saveGame` nie niesie błędu (nieustalone, czy gra woła go przy nieudanym zapisie). Merge'e robi właściciel (Daniel) albo na jego wyraźne polecenie; CI musi być zielone.

**Stos na gałęzi PR 24 (`feat/save-provider-bridge`), 2026-12-04:** zmergowane do niej PR 29 (czyste zamknięcie sesji po wyjściu do menu), 30 (pauza i prędkość przez lockstep), 31 (ręczny i automatyczny resync, `resync.trigger/status/force_desync`), 33 (serializacja budowy, typ 52, kodek wersji 2) i ta gałąź z sondami (PR 32). Po przeglądzie scalenia: monitor świata z 29 uwzględnia `in_resync_` z 31; uchwyty `resync.*` działają pod blokadą (nie wywołają się po zniszczeniu runtime); testy z wersją kodeka 2; test typu 52 uwzględnia zadanie `GameSetSpeed` z początku sesji (30 przestawia obie gry na 1x na starcie sesji (potwierdzone w grze, niżej)). Niezałatwione: `resync.force_desync` zamknięte kluczem `resync_debug=1` (D-75, osobny PR; do czasu merge dostępne dla każdego moda); **Test w grze 2026-12-04 (PR 37, `c360187`; `docs/re_notes/session_lifecycle_40444.md`):** na artefakcie CI żadna sesja nie ruszała (`heartbeat_timeout` w trakcie ładowania świata); z poprawką D-76 (lokalny build mingw, bez CI) 29: zmiana świata i wyjście do menu kończą sesję **[GRA]**; 30: obie gry na 1x na starcie, 45/45 zmian prędkości bez odrzuceń **[GRA]**; 31: desync wykryty, resync przerwany 2/2 (2026-12-04), **po poprawkach D-82 i D-83 resync przechodzi** (2026-12-05, B_resync i B_desync PASS **[GRA]**); 33: budowa niesprawdzona. Przechwyt budowy (33) zakłada ten sam wątek dla zdarzeń GUI i `CommandList::Add` ([HIPOTEZA]). Do main nic z tego nie trafiło (PR 24 celuje w gałąź PR 25).

## 4. Co robić dalej

### 4.1. Najbliższy krok: jedna sesja testowa w grze
**Automatyzacja (od 2026-12-04, uruchomiona w grze tego samego dnia):** `tools/mf3_auto.ps1` uruchamia grę z `--script`, sam wczytuje zapis, wykonuje kroki, zbiera logi i wypisuje PASS/FAIL (`docs/testing/AUTOMATION.md`). Zastępuje ręczne odliczanie i klikanie dla sond PR 32 (A1, A2), PR 29 (A3) i testów B (sesja, resync, desync, zmiana świata). Zostaje ręcznie: budowa, UI, interpretacja. `run S` (`discover`, `smoke`), A1 i A2: PASS **[GRA]**; A3 i grupa B: tabela w `docs/re_notes/session_lifecycle_40444.md` §4. Zostają: budowa (B3: **instrukcja ręczna `docs/testing/manual_B3_road.md`**), build z CI (MSVC) zamiast lokalnego llvm-mingw, A3 po poprawce `L.bridge_alive` (5f518cb; ostatni pełny A3 2026-12-04 21:41, przebieg 2026-12-05 ubity przez strażnik czasu po 2 s), B_exit do końca (punkty E.* PASS, FAIL tylko `G.process`: strażnik czasu ubił join po 330 s; wcześniejsze przebiegi trwały 468-483 s). **Runda 2026-12-05 [GRA]:** B_resync PASS (00:21, `188c150`, `resync COMPLETED tid=1` u hosta i klienta), B_desync PASS (08:38, `8537757`: `DESYNC tick=500 lane=sim_tick` -> automatyczny resync `COMPLETED` u obu), B_session PASS (19 PASS, 1 INFO; `commands.log` pisały obie instancje, 560 i 548 linii). Przyczyny przerwań resyncu z 2026-12-04: D-82 (callback `app.saveGame`) i D-83 (dowód zapisu sprzed `app.saveGame`).
Poprawki narzędzia po porannej rundzie (PR 36: fałszywy `G.crashdump`, `Invoke-Gh`, `include` kodeka dla modu mostka w B i A3, SKIP przy brakującym modzie, `A1.done`; D-81): do sprawdzenia w grze; wyniki porannej rundy: `docs/testing/wyniki_2026-12-04.md` §5. Do B i A3 potrzebna kopia zapisu `MF3_TEST_B` z włączonymi `mf3_bridge_1` i `mf3_resync_1`.
Wszystkie czekające testy są złożone w jeden plan: **`docs/testing/README.md`** (priorytety, kolejność, stan każdego testu) i gotowy prompt do wklejenia lokalnemu agentowi: `docs/testing/session_prompt.md`. Priorytet przy braku czasu: zszycie próba A, potem UI część C, potem zszycie próba B.
Po rundzie 2026-12-04 w folderze gry nie ma `version.dll` ani `mf3_bridge.dll`; w folderze modów nadal są `mf3_ui_probe` i `mf3_spike`. Backup oryginałów sprzed starszych testów: `C:\Users\Daniel\mf3_re\sync_stage_a\backup_orig`. Po testach `tools/mf3_dev.ps1 restore`.
**Dwie sondy w grze (PR 32, na bazie PR 24; przetestowane 2026-12-04, wyniki na końcu akapitu):** `probe_alloc=1` (czy odpowiedzi IPC dłuższe niż 15 znaków, `HeapAlloc`, pasują do alokatora gry: [HIPOTEZA] z `os_hooks.cpp`) i `probe_gametime=1` (częstość i moment odczytu licznika w `CGameTime::GameTimeChanged` względem `Update`). Instrukcja, kryteria wyniku i dalsze kroki: `docs/testing/probes_alloc_gametime.md`; każda sonda w osobnym uruchomieniu gry. **Test w grze 2026-12-04 (`b5c3a3f`, komentarz w PR 32):** sonda A się nie włączyła (odczyt bajtu `call` po założeniu MidHooka dawał bajt skoku, poprawione: adres wrappera czytany przed hookiem; `DONE` po liczbie wywołań albo 60 s na kontekst), odpowiedzi IPC 17-znakowe wróciły tysiące razy bez awarii [GRA]. Sonda B: hook `GameTimeChanged` woła się 2x częściej niż `Update`, na tym samym wątku, w pauzie milczy, na przemian dla **dwóch obiektów `CGameTime`** [GRA]; statystyki są teraz liczone osobno dla każdego obiektu (wynik ponownego testu czeka). `+8` jako ten sam `engine` oraz moment odczytu licznika w hooku: nierozstrzygnięte w tym teście. **Ponowny test (PR 37, wieczór):** A: `RESULT process_heap`, bez awarii **[GRA]** (oznaczenie w `os_hooks.cpp` zmienione na `[GRA]` w e30aea6; układ dla wyrównania >= 4096 B zostaje `[HIPOTEZA]`). B: ostatni hook przed `Update` ma licznik zawsze o 1 mniejszy; `+8` jako ten sam `engine` niepotwierdzone (`docs/re_notes/session_lifecycle_40444.md` §7).

### 4.2. Brakuje do v1 (kolejność)
Analiza MPFever z 2026-12-04 (`docs/re_notes/mpfever_blockers_40444.md`) wskazuje poprawki możliwe bez gry: `res.lua` w formie `filePath="mod_1::/plik.script"` + `doReplaceFn="doReplace"` (tekst), `api.type.SavegameId.new()` w `mf3_resync_core.lua`, IPC przez `char*` (MidHook na `call [getenv]` wewnątrz wrappera), odczyt licznika w hooku `GameTimeChanged`. Autozapis: `docs/AUTOSAVE_DESIGN.md` (D-58).
1. **Most C++ ↔ Lua**: wykonanie przesłanej komendy u drugiego gracza. Dziś siecią idzie tylko pauza/prędkość (typ 17); komendy innych typów są wstrzymywane i zgłaszane (`sync_intercept`), cudze nie są odtwarzane. Kodek po stronie Lua jest (`mod/mf3_codec`).
2. **Krokowanie gry pod tick**: dziś gra biega swobodnie, `sync/` tylko mierzy dryf (`GameTime.updateCount` vs tick sieci). Do skalibrowania `steps_per_tick_1x`.
3. **Przesyłanie budowy (typ 52, `WorldBuildProposal`)**: największa niewiadoma, brak kodera. Bez tego budowa dróg/torów nie przejdzie przez sieć (`command suppressed ... encode_failed type=52`). Natywny kodek bajtowy odrzucono (`Proposal` to graf C++, `docs/DECISIONS.md` D-46); do zbadania, co niesie `param` zdarzeń GUI `builder.proposal*`.
4. **Resync podpięty do gry: zrobiony na stosie i sprawdzony w grze 2026-12-05 (localhost, lokalny build)**; zostaje merge stosu (PR 16, 24 i spółka) i test na buildzie z CI. Uwagi dla `ISaveProvider`: provider musi nadpisać `begin_host_load`/`poll_host_load` (domyślnie no-op) i trzymać kolejność po `poll()` hosta: `take_events()` -> `set_reseed_world_nonce` (na `HostResyncCompleted`) -> `advance_tick()`; `poll()` co najmniej 20 Hz (`docs/SAVE_PROVIDER.md`).
5. **UI sesji w grze**: okno `ModEntryPointExtension` (Host/Join/lobby/wskaźnik), snapshot sieci dla UI (`docs/UI_NET_API.md`). Wymaga wyniku testu UI część C.
6. **Drobne punkty wejścia**: przechwyt `sendScriptEvent` (okna modów), `api.util.getLocalTime` (nie objęte hookami PR 19), zapis gry (typ 13) przepuszczany lokalnie (**zrobione w PR 24**: bramka przepuszcza typ 13 lokalnie, test w grze czeka), 12 typów komend spoza kodeka (`docs/re_notes/missing_cmd_types_40444.md`).
7. **Podpięcie hashy handshake'u**: dziś w trybach `host/join` są zerami (zapis niezgodny NIE zostanie odrzucony). Potrzebne: `save_sha256`, `mod_set_sha256` (lista aktywnych modów z wczytanego zapisu: otwarte N1, `docs/MOD_SET.md`), `hook_set_sha256`.
8. **Pierwsza pełna gra na 2 kopiach (localhost)**, potem **test na drugim komputerze przez VPN** (jedyna platforma testowa to 1 PC AMD: v1 tylko AMD, mieszane CPU = "nieprzetestowane").

### 4.3. Decyzje czekające na właściciela
Patrz `docs/DECISIONS.md` §7 (licencja, polityka błędów resyncu, hashe handshake'u, sposób przesłania budowy (kierunek: D-54; otwarta polityka dla budowy niezakodowalnej), jak traktować sondę `probe_gametime` z twardym offsetem `CGameTime`+8 (wyjątek od AGENTS.md §2.3 albo usunięcie), drobne uwagi z przeglądu stosu (rotacja logów przy 2 pisarzach, nonce w `begin_host_load` przy porażce startu, WARN w `mf3_auto` przy 2 instancjach: `DECISIONS.md` §7 pkt 8-9), co zrobić z plikami testowymi w folderze zapisów (`mf3_resync_{4520,6536}_{1,2}.sav/.jpg`, `mf3_auto_B8.*`, starsze `mf3_resync_*.jpg`: nie usuwano). Naprawa `commands.log` dla 2 instancji zamknięta (D-85).

### 4.3a. Poza zakresem tej rundy (tylko opis)
- **Krokowanie gry pod tick** (4.2 pkt 2), **UI sesji** (pkt 5), **hashe handshake'u** (pkt 7), **nowe typy komend** (pkt 6) i **budowa (typ 52)**: bez zmian względem 4.2.
- **Hot-join i powrót joina**: host zostaje `Running` po wyjściu joina; join po własnym przeładowaniu świata nie wraca do sesji (`join: disconnected` po 10 s). Opisane w `session_lifecycle_40444.md`, v2.

### 4.4. v2 (po v1)
Szybki resync bez przeładowania zapisu, Merkle po ECS, PID pacing / adaptacyjny `input_delay`, CORE-MATH i przekierowanie importów (dopiero po pomiarze dryfu na 2 CPU), osobne firmy (Separate Companies, Faza 4), dołączanie w trakcie gry (hot-join), NAT traversal, profilowanie modów, szyfrowanie i hasło sesji, reconnect. **Rekomendacja: zaraz po v1 próbka wykonalności szybkiego resyncu**, bo tylko tam MF3 realnie wygrywa z MPFever/FeverLink3 (w v1 różnice w rozgrywce są małe: GOG, brak launchera, docelowo brak przycięć).

## 5. Znane pułapki i fakty, które łatwo przeoczyć

- **Przy wczytywaniu świata gra woła `Update` raz i milknie** (11 s przy pierwszym wczytaniu), a licznik świata jest czytelny także w trakcie ładowania i w menu **[GRA]**. Gotowości świata nie wolno wnioskować z samego licznika (D-76).
- **Gra sama wysyła producentowi log „nienormalnego zakończenia”**, gdy druga instancja zobaczy plik blokady pierwszej **[GRA]**; stąd też fałszywy `G.crashdump` w testach B.
- **Add woła tylko wątek UI** (w przebadanych akcjach); `Swap` na UI, dyspozytor i tick na wątku symulacji. Detour musi odroczyć wywołanie oryginału (`Command` + `std::function` + `weak_ptr<CmdProgress>` przenoszone do magazynu), Odroczenie wybrano zamiast `Suppress` z pustym wynikiem w `*rdx` (to tylko plan awaryjny). (`docs/re_notes/sync_spike_40444.md`)
- **Prędkość/pauza = typ 17 `GameSetSpeed`**, `speedup` 0/1/2/4. **Typ 27 (`ScriptingSendEvent`) widać w `Add` tylko dla jawnego `sendScriptEvent`**; zdarzenia GUI buildera nie przechodzą jako typ 27.
- **Tick sieci ≠ `updateCount`**. W pauzie `tickCount` rośnie, `updateCount` stoi, ticki sieci lecą (5 Hz), komendy w pauzie wykonują się na ticku bez kroków gry.
- **`ModEntryPointExtension` działa tylko w grze, nie w menu głównym**: UI pojawia się po wczytaniu zapisu. Rozszerzenie jest niewidoczne i otwiera okno przez `addSingletonWindow` **[STAT]**; czy okno da się otworzyć ponownie po zamknięciu i czy istnieje pole tekstowe: nieustalone (część C).
- **Dwie instancje TF3 da się uruchomić** na jednym PC (osobne logi per `pid`, konfig przez `MF3_CONFIG`). Pułapka ze spike'a (**poprawiona w e30aea6, D-85**): `commands.log` bez `FILE_SHARE_WRITE` powodował, że druga instancja pisała dopiero po wyjściu hosta. Teraz obie piszą do wspólnego pliku (wiersze rozróżnia `pid=`; linie > 1024 B mogą się przeplatać); w buildach sprzed poprawki pułapka nadal obowiązuje. Przy 2 instancjach `stdout.txt` jest wspólny i nadpisywany: linie Lua zbiera `mf3_auto` do `logs/stdout_captured.txt` (D-86); czarna skrzynka: `flight_<pid>_s<N>` (D-84).
- **`sim_tick` w czarnej skrzynce to dziś liczba zamówionych kroków**, nie prawdziwa suma stanu gry (`docs/LOGDIFF.md` §4): wynik `OK` z `mf3_logdiff` jeszcze nic nie dowodzi o determinizmie.
- **`Sonda.sav` ma włączony mod `mf3_spike_1`**: kopia pliku nie jest kopią "bez modów". Mody są częścią zapisu.
- **Przy dwóch instancjach log startowy pierwszej trafia do `crash_dump\<uuid>_1000.txt`**: to nie awaria.
- **Ryzyka determinizmu z prior art** (nowe, nasze dokumenty ich dotąd nie wymieniały; **[ICH DOCS/KOD]**, nie sprawdzone na naszym 40444, `docs/re_notes/prior_art_mpfever_feverlink.md` §3.9): (1) silnik seeduje losowania z `GameTime.tickCount` (liczy klatki, rośnie w pauzie), więc dwie gry różnią się samym tym; (2) kolejka wolnych ID encji (`deque`) ma kolejność zależną od historii silnika, bez sortowania nowe ID rozjeżdżają się po kilku budowach; (3) zwierzęta liczone na puli wątków (liczba kawałków zależy od PC), zmieniają ID węzłów octree. Do tego pula wątków skryptów (da się zredukować do jednego workera, trzy projekty to zrobiły). Wchodzą do planu v1 obok krokowania.
- **Wiele stanów Lua**: skrypty silnika biegną w ok. 14 stanach, osobny `mt19937` na stan; stąd reseed po stronie bridge'a (`docs/re_notes/command_layer_40444.md` §5).
- Adresy RVA w notatkach RE dotyczą **wyłącznie builda 40444** i nie trafiają do kodu (resolver w runtime, fail-closed). Po patchu gry fakty trzeba zweryfikować od nowa.

## 6. Zasady pracy (skrót; pełne reguły w `AGENTS.md`)

- Eksperymentalne funkcje bridge'a są **domyślnie WYŁĄCZONE** i włącza je `%APPDATA%\Transport Fever 3\mf3\config.txt` (`log_commands`, `log_scripts`, `reseed`, `sync=...`); brak lub błąd pliku = wyłączone. Nie zmieniaj tej domyślnej.
- **Fail-closed**: brak któregokolwiek krytycznego celu = żadnych zapisów do pamięci gry ani hooków zmieniających zachowanie.
- **Nie zgadywać faktów RE.** Oznaczaj: **[STAT]** (analiza statyczna, Ghidra/pliki), **[GRA]** (zaobserwowane w uruchomionej grze), **[HIPOTEZA]**, **[DO WERYFIKACJI]**, "nie ustalono" (z opisem, co sprawdzono).
- **Clean-room (zmiana 2026-12-04, D-57)**: kod MPFever wolno kopiować z atrybucją (nagłówek pliku, `THIRD_PARTY_LICENSES.txt`); zakaz kopiowania/parafrazowania SwiftFever i FeverLink3 bez zmian (`AGENTS.md` §1).
- **Testy w grze robi Daniel.** Łącz je w jedną sesję i daj krótki prompt (wzór: `docs/testing/session_prompt.md`). Z gry wychodzi się BEZ zapisu, na KOPII zapisu. Do instalacji i przywracania używaj `tools/mf3_dev.ps1` (`docs/MF3_DEV.md`), nie ręcznego kopiowania.
- Gra: GOG, `C:\GOG Games\Transport Fever 3`. **Innych instalacji (np. `F:\`) nie ruszać.** Plików exe/dll gry nie modyfikujemy; pamięć gry w procesie wolno (decyzja właściciela, `docs/DECISIONS.md`).
- Zmiany w `net/` robi osobny zewnętrzny agent Daniela: zmiany w tym katalogu przygotuj jako prompt dla niego (wzór: `docs/reviews/pr16_fix_prompt.md`, `docs/testing/archive/modset_net_agent.md`), chyba że Daniel poleci inaczej.
- Komunikacja z Danielem: **po polsku, krótko i bezpośrednio**, bez wstępów i emotikon. Wersje, licencje i zachowanie zewnętrznych narzędzi sprawdzaj w aktualnych źródłach; brak potwierdzenia pisz wprost.
- Praca i buildy w chmurze (Linux), CI na Linux (clang, gcc) i Windows (MSVC). Kod `game_bridge/` kompiluje tylko CI Windows; w grze go uruchamia właściciel. Po teście, który padł, uruchamiaj ponownie tylko to, co padło.
- Merge'e do `main` robi Daniel (lub na jego polecenie). Każdy PR: zakres, weryfikacja, otwarte punkty.

## 7. Środowisko lokalne Daniela (poza repo)

- `C:\Users\Daniel\mf3_re\`: surowe logi, sondy, wyniki RE (m.in. `modset\`, `ui_probe\`, `sync_stage_a\`, `Sonda*.sav`). **Tych plików nie ma w repo**; fakty z nich są streszczone w `docs/`. Wyniki spike'a: `docs/spike_40444.md`.
- Ghidra 12.2 + JDK 25 (analiza zawsze na KOPII exe, tylko odczyt).
- W grze (stan po rundzie 2026-12-05: `restore` po każdym przebiegu, bez `version.dll` i `mf3_bridge.dll`); w folderze modów mod `mf3_ui_probe` (jego kodu nie ma w repo ani w plikach projektu; prawdopodobnie leży w `C:\Users\Daniel\mf3_re\ui_probe`, nie sprawdzono). Mod `mf3_spike` (sonda Lua) jest w `docs/testing/mods/mf3_spike`: na czas testów `sync` wyłączaj go w grze.
- Dane o platformie testowej: 1 PC AMD, 32 GB RAM; dwie instancje gry zmieściły się w pamięci (`docs/re_notes/sync_spike_40444.md` §4).

## 8. Mapa dokumentów

| Temat | Dokument |
| :--- | :--- |
| Rejestr decyzji z uzasadnieniami | `docs/DECISIONS.md` |
| Plan i prompty testów w grze | `docs/testing/README.md`, `docs/testing/session_prompt.md` |
| Automatyczne testy w grze (`tools/mf3_auto.ps1`, scenariusze JSON, sterownik Lua) | `docs/testing/AUTOMATION.md` |
| Wyniki testów w grze 2026-12-04 i sondy PR 32 | `docs/testing/wyniki_2026-12-04.md`, `docs/re_notes/probes_alloc_gametime_40444.md` |
| Zasady, clean-room, build | `AGENTS.md` |
| Mapa modułów i routing zadań | `ENTRY.md` |
| Architektura v1 (decyzje, fazy, DoD) | `docs/ARCHITECTURE.md` |
| Protokół, ramki, timeouty | `docs/PROTOCOL.md` |
| Warstwa sieciowa (`net/`) | `docs/NET_DESIGN.md` |
| Zszycie gry z siecią (`sync/`; §11 = bridge, na gałęzi PR 14) | `docs/SYNC_DESIGN.md` |
| Kodek komend `api.cmd` | `docs/CMD_CODEC.md` |
| Mody i DLC (`mod_set_sha256` v2) | `docs/MOD_SET.md` |
| UI sesji i API sieci dla UI | `docs/UI_DESIGN.md`, `docs/UI_NET_API.md` |
| Porównanie logów dwóch instancji | `docs/LOGDIFF.md` |
| Narzędzie deweloperskie (install/restore/start) | `docs/MF3_DEV.md` |
| Wyniki spike'a (build 40444) | `docs/spike_40444.md`, `docs/re_notes/` |
| Prior art (MPFever, FeverLink3, TPF3-MP, TpF2MP): budowa, krokowanie, determinizm, resync, mody | `docs/re_notes/prior_art_mpfever_feverlink.md` (opis mechanizmów; od 2026-12-04 kod MPFever wolno kopiować z atrybucją, D-57; FeverLink3/SwiftFever nie) |
| MPFever a blokery (getter GameTime, autozapis, `res.lua`, licznik GUI, IPC `getenv`), co da się bez gry | `docs/re_notes/mpfever_blockers_40444.md` |
| Cykl życia sesji `sync` a wczytywanie świata, wyniki testów PR 37, wyniki rundy 2026-12-05 (D-76, D-82, D-83) | `docs/re_notes/session_lifecycle_40444.md` |
| Autozapis w sesji (P0 lokalnie, P1 zsynchronizowany) | `docs/AUTOSAVE_DESIGN.md` |
| Plan spike'a (archiwum) | `docs/SPIKE.md` |
| Przeglądy PR (6, 7, 16) | `docs/reviews/` |
| Historia pierwszego przekazania (częściowo nieaktualna) | `docs/HANDOFF.md` |

## 9. Dokumenty częściowo nieaktualne (nie zmieniaj ich treści bez potrzeby)

- `docs/HANDOFF.md`: tabela PR (tylko 1-4), plan etapów 1-6 i "Kolejne kroki" są historyczne; sekcje 1, 3, 6, 7 wciąż trafnie opisują cele, historię decyzji i ryzyka. Banner na górze pliku wskazuje na ten dokument.
- `docs/SPIKE.md`: plan, zrealizowany; wyniki w `docs/spike_40444.md`.
- `docs/NET_DESIGN.md` §0 i §2 mówią, że resync nie jest zaimplementowany w `net/`: prawda dla `main`; implementuje go PR 16 (otwarty).
- `docs/PROTOCOL.md` §6 punkt 5 (host też ładuje zapis) jest `[DO WERYFIKACJI]`; blokuje to B1 z PR 16.
- `docs/UI_DESIGN.md` §1: "próbka `mf3_ui_probe` nie uruchomiona w grze". Od tamtej pory części A i B (odczyt plików gry, zbudowanie moda) zostały wykonane, a mod jest zainstalowany; **część C (panel w grze) nadal czeka**.
