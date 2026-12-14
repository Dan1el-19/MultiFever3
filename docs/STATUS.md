# STATUS: punkt wejścia dla nowej sesji

Stan na **2026-12-05**. **Aktualny stan, mapa gałęzi i PR oraz kolejka zadań są w `PROGRESS.md` (korzeń repo): tam uzupełniaj przy każdej zmianie stanu.** Ten plik trzyma szczegóły techniczne: co zawiera stos, znane pułapki, zasady pracy, mapę dokumentów. `main` nie zawiera stosu testowego; baza pracy to gałąź PR 37 (`claude/auto-mods-resync-debug-17964103552979`, D-15). Starsze dokumenty mogą być nieaktualne: patrz sekcja 9.

**Poprawki z testów w grze, przeniesione na gałąź PR 37 (PR 53, 2026-12-05):** start sesji po wczytaniu świata i nowa sesja po zmianie świata (`WorldStartGate`, D-85; scenariusze `X_menu_*`), diagnostyka przerwania resyncu i `resync_debug=1` zachowujące `.sav` (D-90), czarna skrzynka per sesja `flight_<pid>_s<N>` (D-90), callback `app.saveGame` z 3 argumentami (D-87), dowód stanu zapisu `updateCount` sprzed zapisu i szczegóły `world_mismatch` (D-89), `mf3_auto` (segmenty `MF3AUTO`/`MF3RESYNC`/`MF3BRIDGE` zbierane w trakcie gry, klasyfikacja awarii, dowody `plik:linia`, punkty `L.*`, SKIP przy braku moda, mody mostka z `mf3_codec` przez `include`, D-86 i D-91), `Invoke-Gh` w `mf3_dev.ps1`, scenariusze ręcznego B3 (`X_B3_*`). **Nie przeniesiono:** linii z PR 26 (`world_entity=-1`, najpewniej psuje pauzę; `command_log.cpp` bez zmian), wspólnego `commands.log` (sprzeczny z D-52: zostają `commands_<pid>.log`) i `X_autosave.json` (kasuje autozapisy gracza; zastąpi go poprawione `B_autosave` z PR 49). Łączenie z istniejącym kodem PR 37: `mf3_auto` bierze zdarzenia sterownika ze `stdout.txt`, z przechwytu w trakcie gry i z `bridge.log` (`auto.log:`, D-78); próg `local_saves` monitora świata liczy też zapisy autozapisu P1 (`local_saves_total`). Weryfikacja: ctest 450/450 (clang, Linux), `check_docs.py`; Pester i kompilacja MSVC/mingw tylko w CI; **w grze nie sprawdzono**. Numeracja decyzji: D-85, D-86, D-87, D-89, D-90, D-91 (mapowanie: sekcja 6 pliku PROGRESS.md z PR 52).

**Sondy kafla w menu w grze (PR 76, 2026-12-09, D-109):** M3, M4 i M10 (czysta instalacja) przeszły; M9 nie: loader gry ładuje pod nazwą `::/gui/menu/main_menu.tl` także 79-bajtowy chunk `require`, więc prefiks i `mf3_menu.install` wykonują się dwa razy na jedno utworzenie menu. Po powrocie ze świata prefiks nie wykonał się ponownie (ścieżka z cache bajtkodu niepotwierdzona). Szczegóły: `docs/testing/menu_tile_probes.md` §3.

**Pomiar kryterium v1 (D-159, 2026-12-13; pierwszy pełny bieg PASS w grze 2026-12-14 na `MF3_TEST_B` [GRA], wyniki w `PROGRESS.md`, pozycja 10; duży zapis otwarty):** `cmd_timing=1` loguje każdą wykonaną komendę (`sync: cmd exec ... wait_ms=`) i koniec odtworzenia w Lua, linia `HB` sterownika ma prędkość gry `sp=`, `native=off` z `-BaseSave` uruchamia ten sam zapis bez części natywnej, grupa `V1` (`V1_bare`, `V1_session`), raport `tools/mf3_v1_report.py` w komentarzu PR. FPS przybliża licznik aktualizacji sterownika [HIPOTEZA]. Pierwszy przebieg w grze 2026-12-13 na `f5432be` [GRA]: opóźnienie akcji mediana 633 ms (host do joina) i 603 ms (join do hosta), 0 resynców w 27,8 min; okno 4x joina i punkt `V1.stopped` były błędne, poprawione (`wait_speed`); budowa joina wykonała się po końcu sesji, więc obie instancje planują drogi zaraz po wczytaniu świata; bez powtórki w grze.

Szybka ścieżka: `PROGRESS.md`, potem sekcje 4 (co robić), 6 (zasady pracy).

## 1. Cel i postęp

Cel: niezależny mod multiplayer do *Transport Fever 3* (build gry **40444**, wersja GOG), lockstep przez TCP, Windows x64, bez Steamworks i launchera.

- **v1** (grywalna sesja 2 graczy, wspólna firma, LAN/VPN): fundamenty są (protokół, sieć, resync v1, zszycie, hooki, kodek komend, most C++-Lua dla `api.cmd`, automatyzacja testów). **Nie ma jeszcze krokowania gry pod tick**; budowa (typ 52), hashe handshake'u, autozapis P1 i minimalne UI są w kodzie (PR 33, 43-45, 42), ale **żadne nie było uruchomione w grze**; Host/Join z UI nie istnieje. Z akcji gracza przez dwie kopie gry przeszedł dotąd tylko `EntitySetName` (test 2026-12-03).
- **Procentów nie podaję.** Szacunki z 2026-12-02 (v1 ok. 40%, v1+v2 ok. 20%) były oceną koordynatora, nie pomiarem, i są sprzed PR 29-33.
- **Rozwój trwa bez gry** (od 2026-12-05, Daniel przerwał testy; D-14): wszystko poniżej "czeka na grę" jest odłożone do jednej sesji testowej na buildzie z PR 37.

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
| 14 | `sync/` w `mf3_bridge.dll` (etap A, domyślnie wyłączone). Test 2026-12-02: loopback PASS, sesja cieniowa PASS, `sync_intercept=1` **FAIL** (autozapis, typ 13 bez kodera, zawiesza hosta; poprawka na gałęzi PR 24, D-56) | tak (częściowo) |
| 15, 21 | `mod_set_sha256` v2 + skaner modów + kolektor manifestu (**niepodpięte**) | nie |
| 16 | resync v1: `ISaveProvider`, strumieniowy zstd 1.6.0, `RESYNC_*`, host też wczytuje zapis (D-35, D-36); przegląd: `docs/reviews/pr16_review.md` | tylko testy |
| 17 | `tools/mf3_logdiff`: porównanie logów/zapisów dwóch instancji | n/d |
| 18 | projekt UI sesji (`UI_DESIGN.md`, `UI_NET_API.md`) | n/d |
| 20 | `tools/mf3_dev.ps1`: instalacja, config, start 1-2 instancji, zbieranie logów, restore | nie |
| 23, 27 | prior art MPFever/FeverLink3; MPFever a blokery, D-57, projekt autozapisu D-58 | n/d |
| 34 | `tools/mf3_auto.ps1`: automatyczne testy w grze (D-59, `docs/testing/AUTOMATION.md`) | tak: `discover`, `smoke` PASS |

Szczegóły techniczne: `ENTRY.md` (mapa modułów) i dokumenty z sekcji 8.

## 3. Zawartość stosu (gałąź PR 37)

Stan PR, gałęzi i testów w grze: `PROGRESS.md`. Poniżej tylko to, co kod stosu robi.

Z PR 24 (resync, PR 29-33; stan testów w grze: `PROGRESS.md` §2):
- **29** czyste zamknięcie sesji po wyjściu do menu/zmianie świata (`in_resync_` z 31 uwzględnione w monitorze świata);
- **30** pauza i prędkość przez lockstep (okno 1 s na powtórzenia). Podejrzenie: start sesji przestawia obie gry na 1x ([HIPOTEZA], test B1);
- **31** ręczny i automatyczny resync (`resync.trigger/status/force_desync`), uchwyty pod blokadą;
- **33** budowa (typ 52): rekord w Lua, kodek wersji 2. Zakłada ten sam wątek dla zdarzeń GUI i `CommandList::Add` ([HIPOTEZA], `stage_cmd` jest per wątek);
- **32** sondy `probe_alloc=1` i `probe_gametime=1` (instrukcja `docs/testing/probes_alloc_gametime.md`).

Przegląd stosu i nierozwiązane uwagi: `/mnt/project-files/reviews/przeglad_pr29_30_31_33_i_plan_testu.md` (3.2 start sesji przestawia prędkość: D-76; 3.7 `ResyncTempDir` bez pid: poprawione). Merge'e do `main` robi Daniel albo na jego wyraźne polecenie; CI musi być zielone.

## 4. Co robić dalej

### 4.1. Najbliższy krok: poprawki po testach 2026-12-05, potem powtórka
Kolejność zadań i ich stan: `PROGRESS.md` §4 (wyniki: `docs/testing/wyniki_2026-12-05.md`). Opis sesji testowej sprzed testów 2026-12-05:

Build z gałęzi PR 37, kopia zapisu z włączonymi `mf3_bridge` i `mf3_resync`. Automatyzacja: `tools/mf3_auto.ps1` (`docs/testing/AUTOMATION.md`): scenariusze `B_*` i `A3` (PR 29-31, 33, resync, `force_desync` za `resync_debug=1`) z kontrolą żywotności Lua (`L.bridge_alive`, `L.resync_alive`), powtórka sond A1/A2 po poprawkach (A1: poprawiony odczyt bajtu `call`; A2: statystyki per obiekt `CGameTime`). Ręcznie: budowa drogi i toru (typ 52, test wątków stage/`Add`), UI (część C), klikane pauza/prędkość. **Funkcje z PR 38-45 pokrywa grupa `C` (D-88, nieuruchomiona w grze; `B_autosave` i `B.rewound` poprawione, D-93: `run C -Pr 37 -Save <kopia>`), `B_hash_ok/mismatch/save/off`, `B_build` (sterownik sam składa proposal; `unsupported` = WARN), `B_logs`.** Pełny plan i prompt: `docs/testing/README.md`, `docs/testing/session_prompt.md`. Po testach `tools/mf3_dev.ps1 restore`. Dopiero po wynikach decyzja o merge stosu do `main`.
W grze Daniela jest **stary build PR 14 i mod `mf3_ui_probe`** (backup oryginałów w `C:\Users\Daniel\mf3_re\sync_stage_a\backup_orig`).

**Potwierdzone w grze do tej pory [GRA]:** `mf3_auto` (`discover`, `smoke`: start do zapisu, wczytanie, licznik, prędkość, zapis, ponowne wczytanie, IPC); sesja 2 instancji z PR 24 bez `DESYNC`; most komend (`EntitySetName`); brak crasha drugiego wczytania na buildach 19/26; `GameTimeChanged` woła się 2x częściej niż `Update`, na tym samym wątku, w pauzie milczy, na przemian dla dwóch obiektów `CGameTime`; odpowiedzi IPC 17-znakowe wracały tysiące razy bez awarii.
**Nie działa / nieznane [GRA]:** pauza i prędkość z `sync_intercept=1` nie wykonują się (poprawka PR 30, nietestowana); `sync: command rejected ... by host` 34 razy przy zmianach prędkości, przyczyna nieustalona (log nie podaje `host_reason`); koniec sesji po wyjściu do menu (host nie zauważył; PR 29); czasy gier rozjeżdżają się (13 mar vs 3 mar 1900 po ok. 40 s): brak krokowania.
**Diagnostyka na następną rundę (D-78, PR 40, nietestowane w grze):** `sync: command rejected` ma `host_reason=`/`error=` (rozstrzyga 34 odrzucenia z `B_session`), linie sterownika `mf3_auto` są też w `bridge.log` jako `auto tid=N: MF3AUTO ...` (obie instancje), `mf3_logdiff` pomija `gs_guiUpdate` i wypisuje "powody odrzucenia".

### 4.2. Brakuje do v1 (kolejność)
Analiza MPFever z 2026-12-04 (`docs/re_notes/mpfever_blockers_40444.md`); autozapis: `docs/AUTOSAVE_DESIGN.md` (D-58). **Autozapis P1 zaimplementowany (2026-12-05, D-84, PR 45 w gałęzi PR 37, nieuruchomiony w grze)**: komenda lockstepu `SaveNow`, `AutosaveController` w `sync/`, writer przez `SaveBridgeChannel`, opcje `autosave=1` i `autosave_interval_min`, bez zmian w `net/`; co sprawdzić w grze: `docs/testing/autosave_p1.md`. P1 daje ten sam tick sieci, nie ten sam stan świata, dopóki nie ma krokowania pod tick (pkt 1 poniżej). Stan po stosie PR 24:
1. **Krokowanie gry pod tick** (`StepsForBatch`/pętla symulacji): dziś gra biega swobodnie, `sync/` tylko mierzy dryf (`GameTime.updateCount` vs tick sieci); do skalibrowania `steps_per_tick_1x`. **Wymaga Ghidry na exe**: prompt dla lokalnej sesji w `docs/testing/prompts/ghidra_steps_for_batch.md`; pozostałe prompty Ghidry (pętla i wskaźnik stanu, pule wątków, kolejka ID, `TerrainTileBrush`, `EntityExists`, `getLocalTime`): `docs/testing/prompts/README.md` (od 2026-12-05). Bez tego nie ma determinizmu, a `mf3_logdiff OK` nic nie dowodzi.
2. **Most C++ <-> Lua, reszta**: wykonanie cudzych komend działa dla `api.cmd` (PR 25); komendy spoza kodeka są wstrzymywane i zgłaszane (`sync_intercept`).
3. **Przesyłanie budowy (typ 52, `WorldBuildProposal`)**: kodek i przechwyt Lua są (PR 33, na gałęzi PR 24), **niesprawdzone w grze**. Niewiadoma: czy zdarzenie GUI (`cmd.stage`) i `CommandList::Add` są na tym samym wątku; od 2026-12-05 `stage_match=latest` (D-82, domyślnie wyłączone) dopasowuje etap niezależnie od wątku, a `bridge.log` pokazuje `tid` i odcisk etapu i pobrania (test B3, `docs/testing/README.md`). Bez dopasowania budowa nie przejdzie przez sieć (`command suppressed ... encode_failed type=52`). Natywny kodek bajtowy odrzucono (`Proposal` to graf C++, D-46); kodowanie idzie z Lua (`mod/mf3_codec/proposal.lua`). **Odmowa w podglądzie (2026-12-05, D-94, nieuruchomiona w grze):** `build_preview_refuse=1` (domyślnie wyłączone) każe `mf3_build_capture` zwracać z `gsGuiHandleEvent` `errorMessages` na `builder.proposalCreate`, gdy sesja przechwytuje komendy i kodek odrzucił kształt albo trwa resync; siatką zostaje wstrzymanie i zgłoszenie (D-45). [HIPOTEZA], że gra respektuje taki zwrot; test B3a w `docs/testing/README.md`. **Wyburzenia i próba `errorState.infos` (2026-12-13, D-166, domyślnie wyłączone `build_native_forms=1`; w grze 2026-12-14 na `dbaf15f`, PR 138: `D_build_suite_rail` i `D_build_suite` PASS z flagą, wyburzenia ulic przez `rm_tool=street_remove`; `building_remove` i `native_seg` niesprawdzone):** wyburzenia konstrukcji przez `createProposalRemove`, wyburzenia ulic przez `makeSegmentsRemoveProposal`, bezpośrednie `removedNodes` w `native_from_simple` oraz odczyt `errorState.infos` w próbach `mf3_auto_agent` i `codec.describe_result` (`PROGRESS.md`).
4. **Resync w grze**: podpięty w PR 24/31, **nietestowany** (czeka na sesję 4.1).
5. **UI sesji w grze**: okno `ModEntryPointExtension` (Host/Join/lobby/wskaźnik), `docs/UI_NET_API.md`. Wymaga wyniku testu UI część C. **Wersja minimalna jest w repo** (2026-12-05, `mod/mf3_ui_1`, Teal, status połączenia i ręczny resync hosta, `docs/UI_DESIGN.md` §7; **nietestowana w grze**); Host/Join/lobby dalej czekają na intenty w bridge i wynik części C. Lobby w menu głównym (kafelek, D-102): warstwa sieciowa `NetMenuLobby` nad fazą lobby `net/` gotowa w kodzie przenośnym i przetestowana bez gry (D-124); podpięcie do kanału menu bridge'a i przekazanie rozpoczętej sesji do `SyncRuntime` (`sync=menu`, `MenuLobbyService`) gotowe i przetestowane bez gry (D-127); przesyłanie zapisu hosta do joina w lobby gotowe w `net/` (D-128) i po stronie bridge'a z folderem zapisów, trasą `lobby.fetch_save` i widokiem w menu (D-129); host może usunąć gracza z lobby (`lobby.kick`, D-130) i wybrać inny zapis w otwartym lobby (`lobby.change_save`, D-131); aktualny stan w `PROGRESS.md`.
6. **Drobne punkty wejścia**: przechwyt `sendScriptEvent` (okna modów), `api.util.getLocalTime` (nie objęte hookami PR 19) (prompt: `docs/testing/prompts/ghidra_getlocaltime.md`), 12 typów komend spoza kodeka (`docs/re_notes/missing_cmd_types_40444.md`). Typ 13 lokalnie: zrobione w PR 24, test w grze czeka.
7. **Podpięcie hashy handshake'u** (**zrobione w PR 44, D-83, nietestowane w grze**): `hook_set_sha256` z rejestru faktycznie założonych hooków, `mod_set_sha256` z kolektora v2 (wszystkie zainstalowane mody po id albo `sync_mods=`), `save_sha256` z pliku `sync_save=` (bez ścieżki: zapis niezweryfikowany, zera). `sync_verify=0` wyłącza. **Otwarte**: skąd w grze wziąć ścieżkę wczytanego zapisu (automat `mf3_auto.ps1` mógłby ustawiać `sync_save`) i listę aktywnych modów (N1); czas liczenia dużych DLC (N5); test w grze (N6).
8. **Pierwsza pełna gra na 2 kopiach (localhost)**, potem **test na drugim komputerze przez VPN** (jedyna platforma testowa to 1 PC AMD: v1 tylko AMD, mieszane CPU = "nieprzetestowane").

### 4.3. Decyzje czekające na właściciela
Patrz `docs/DECISIONS.md` §7 (licencja, `mod_set_hash` v1 i `kProtoVersion`, budowa niezakodowalna; hashe handshake'u rozstrzygnięte w D-83, `commands.log` w D-52: oba czekają na grę). Przy pełnej autonomii (D-14) agenci wybierają rekomendowaną opcję i zapisują wybór w DECISIONS; **merge do `main` zostaje na słowo Daniela**.

### 4.4. v2 (po v1)
Szybki resync bez przeładowania zapisu, Merkle po ECS, PID pacing / adaptacyjny `input_delay`, CORE-MATH i przekierowanie importów (dopiero po pomiarze dryfu na 2 CPU), osobne firmy (Separate Companies, Faza 4), dołączanie w trakcie gry (hot-join), NAT traversal, profilowanie modów, szyfrowanie i hasło sesji, reconnect. **Rekomendacja: zaraz po v1 próbka wykonalności szybkiego resyncu**, bo tylko tam MF3 realnie wygrywa z MPFever/FeverLink3 (w v1 różnice w rozgrywce są małe: GOG, brak launchera, docelowo brak przycięć).

## 5. Znane pułapki i fakty, które łatwo przeoczyć

- **Przy wczytywaniu świata gra woła `Update` raz i milknie** (11 s przy pierwszym wczytaniu), a licznik świata jest czytelny także w trakcie ładowania i w menu **[GRA]**. Gotowości świata nie wolno wnioskować z samego licznika (D-85).
- **Gra sama wysyła producentowi log „nienormalnego zakończenia”**, gdy druga instancja zobaczy plik blokady pierwszej **[GRA]**; stąd też fałszywy `G.crashdump` w testach B.
- **[GRA 2026-12-10] Czytanie logów z dwóch instancji (B3):** długie linie `bridge.log` potrafią zgubić koniec wiersza i skleić się z wpisem drugiego procesu, więc wpis przypisuje się po `pid=` stojącym bezpośrednio przed nim, nie po początku wiersza. Asercje silnika (`map_util.h:22`, `GetComponentDataIndex`) są tylko we wspólnym `crash_dump/stdout.txt`; do instancji przypisuje się je po czasie odtworzenia (`replay_gui`) na joinie.
- **[GRA 2026-12-05] Pauza zamyka sesję** (`counter_unreadable_timeout`), join zostaje w pauzie bez sesji (build z PR 50, czyli z PR 26). [HIPOTEZA] przyczyna: linia PR 26 (`other_engine && same_game_time` → `world_entity=-1`) sprawia, że licznik znika w pauzie, a monitor świata zamyka sesję. **Ta linia nie jest na tej gałęzi**; [GRA 2026-12-05 wieczór, `bc88253`] pauza 10 i 30 s przechodzi bez niej. Drugie wczytanie świata w jednym procesie wiesza hosta, a pierwsze wczytanie na joinie daje czasem asercję `GetComponentDataIndex`: [HIPOTEZA] getter wołany z `on_script_callback` z zapamiętanym `engine`. D-92: getter tylko na wejściu `Update`; plan testu `docs/testing/second_world_load.md`.
- **[GRA 2026-12-13, duży zapis 65 modów, PR 122] Prędkość 4x spada sama do 2x, a obie instancje wysyłają ok. 23 komend `GameSetSpeed`/s z wartością spoza 0/1/2/4.** [HIPOTEZA] pomocnik prędkości gry obcina prędkość do `getEstimatedMaximumGameSpeed()` i zatwierdza ją w każdym kroku GUI. Poprawka (D-154, nieuruchomiona w grze): w sesji ocena zwraca 4 (`mf3_speed_clamp`), odrzucona komenda jest logowana z `speedup=` i sumowana co 10 s; `MF3_SPEED_CLAMP=1` wyłącza poprawkę.
- **[GRA 2026-12-13] Okno autozapisu u joina zostaje otwarte** (`game_saves_dropped=1`): porzucona komenda gry nie kończy się. Przyczyna [STAT, notatka Ghidry z PR 129]: `UI::CGameUI::AutoSave` pokazuje okno i ustawia flagę zapisu, którą kończy dopiero wykonana komenda; nakładka zamraża też licznik autozapisu gry. Poprawka (D-160, domyślnie wyłączona, nieuruchomiona w grze): `game_autosave_hook=1` (z `autosave=1`, u obu graczy) zatrzymuje `AutoSave` na wejściu i przekazuje prośbę do zsynchronizowanego zapisu; zastępuje próbę D-155 (usunięta).
- **[GRA 2026-12-05] Autozapis gry co 1 min** przy limicie 10 usuwa rotacją starsze autozapisy gracza; przed testem przenieść je do kopii. Dwie instancje na jednym PC piszą te same pliki `mf3_autosave_*`, co kończy się awarią gry. Poprawka (D-93, nie sprawdzona w grze): opcja `autosave_tag` (ustawiana przez `mf3_auto` przy 2 slotach), `saved` dopiero po znalezieniu pliku, log `autosave status: game_requests=...` pokazuje, czy gra dalej zamawia autozapisy.
- **[GRA 2026-12-05] `mod/mf3_bridge` nie zawiera `mf3_codec`**; bez kopii do `content/mf3_codec` strona Lua nie ładuje się. Naprawa (2026-12-05, nie sprawdzona w grze): `mod/mf3_bridge/mf3_include.json` + `mf3_dev.ps1 install -Mod` dokłada `mod/mf3_codec` do kopii roboczej moda przy każdej instalacji (testy Pester, `docs/MF3_DEV.md`). Ręczne kopiowanie folderu `mod/mf3_bridge` do `mods\` nadal go nie dołącza.

- **[GRA 2026-12-10, runda 7 budowy typu 52, `beb07d4`]** Droga, droga od węzła, wyburzanie (też join do host), droga przez budynki i tor odtwarzają się na drugiej instancji (werdykt silnika `success=true`); stacja przy torze wymagała poprawki (duplikat konstrukcji w propozycji natywnej, D-121). **Salda firm rozjeżdżają się** po wyburzeniach i drodze przez budynki (host -1,00 mln, join -2,11 mln; po dwóch pierwszych drogach równe): [HIPOTEZA] budujący dostaje zwrot za wyburzenie, replay płaci pełny koszt (tak opisuje to MPFever, rozdział "Refunds"); niewyjaśnione, diagnostyka w logach (`costs=`, `crm=`, `balance=`), szczegóły w D-121. **Poprawka (D-123, 2026-12-11, nieuruchomiona w grze):** koszt budującego idzie z komendą (`mf3money` w trybie drzewa), a odtwarzająca gra księguje różnicę komendą dziennika (`build_costs=1`, domyślnie wyłączone); komenda księgowania i jej znak są niezweryfikowane na 40444, scenariusz `D_build_suite_costs` na zapisie z kosztami. **D-126 (2026-12-11, nieuruchomione w grze):** wpis księgowania w formie MPFever (`JournalEntry.Type.CONSTRUCTION` i `JournalEntry.Construction[rodzaj]`, `time = -1`, pełne jednostki); replay, który silnik wycenił, a saldo się nie ruszyło (darmowa budowa, np. `urbangames_no_costs`), nie księguje niczego (`book=free_build`), bo inaczej różnice cen przesuwałyby pieniądze, jak w MPFever przed 0.6.7.
- **[GRA 2026-12-11, `D_build_suite` na `8a939fd`, PR 112] PASS:** droga, droga od węzła, wyburzenia (host i join), cena zgodna po obu stronach, brak `DESYNC` (sumy dróg bez id encji, D-135), resync wyzwolony w pauzie kończy się i gra wraca do biegu (D-136). Niepokryte: droga przez budynki (silnik zawsze zgłasza komunikat, `unsupported`), tor i stacja (`D_build_suite_rail`), koszty (`D_build_suite_costs`).
- **[GRA 2026-12-13, duży zapis z 65 modami, PR 122] Crash hosta przy odtwarzaniu przeróbki toru z joina:** asercja `it != components.end()` w `ecs::Engine::PostRemoveComponent` (`Engine.cpp:693`) krok po odtworzeniu 6. buildu (skrzyżowanie na istniejącym torze: 2 nowe węzły, 6 nowych odcinków, 3 usunięte odcinki, 1 usunięty węzeł, 4 usunięte konfiguracje węzłów). Wszystkie 9 odwołań rozwiązanych po pozycji (`missing=0`, id obu instancji niepowiązane), fabryka przyjęła wariant skryptowy `dropnew_renum`, asercja przyszła dopiero w silniku. **D-156 (PR 123 z wchłoniętym PR 131, nieuruchomione w grze):** build usuwający istniejące odcinki lub węzły nie idzie wariantami skryptowymi, gdy istnieje forma natywna; jedna kontrola `refs.guard` przed fabryką sprawdza usunięcia (dodatnie, raz, istnieją z komponentem, w tym `nodeConfigsToRemove`), nierozwiązane odwołania użyte w usunięciu lub jako koniec nowej krawędzi i końce nowych krawędzi; odrzucona budowa nie wykonuje się, ack jest porażką, a host po zamknięciu scope prosi o resync (`MF3BRIDGE replay refs_guard resync`, edycja budującego przepada). Join resyncu nie wymusi (`not_host`): loguje ostrzeżenie, a różnicę znajdzie dopiero desync check lub sumy świata. Który element asercji wywołał, to [HIPOTEZA] (minidump nieanalizowany).
- **Stacja w automacie budowy (D-125, 2026-12-11, nieuruchomiona w grze):** agent stawia stację kolejową za końcem toru T1 z konwersji silnika (próbny `makeProposalData` samej konstrukcji, dwie orientacje, przesunięcie w linię toru) i dokłada odcinek toru od węzła końcowego do wolnego końca stacji w formie narzędzia gry; join planuje ten sam odcinek i czeka na niego. Scenariusz `D_build_suite_rail` (od D-138 działa na `MF3_TEST_B`: bez toru w zapisie tor powstaje z listy typów torów gry, nieweryfikowane). Pola konwersji, `segmentsBefore` i `frozenNodes` w tej formie są niezweryfikowane na 40444.
- **Add woła tylko wątek UI** (w przebadanych akcjach); `Swap` na UI, dyspozytor i tick na wątku symulacji. Detour musi odroczyć wywołanie oryginału (`Command` + `std::function` + `weak_ptr<CmdProgress>` przenoszone do magazynu), Odroczenie wybrano zamiast `Suppress` z pustym wynikiem w `*rdx` (to tylko plan awaryjny). (`docs/re_notes/sync_spike_40444.md`)
- **Prędkość/pauza = typ 17 `GameSetSpeed`**, `speedup` 0/1/2/4. **Typ 27 (`ScriptingSendEvent`) widać w `Add` tylko dla jawnego `sendScriptEvent`**; zdarzenia GUI buildera nie przechodzą jako typ 27.
- **Tick sieci ≠ `updateCount`**. W pauzie `tickCount` rośnie, `updateCount` stoi, ticki sieci lecą (5 Hz), komendy w pauzie wykonują się na ticku bez kroków gry.
- **`ModEntryPointExtension` działa tylko w grze, nie w menu głównym**: UI pojawia się po wczytaniu zapisu. Rozszerzenie jest niewidoczne i otwiera okno przez `addSingletonWindow` **[STAT]**; czy okno da się otworzyć ponownie po zamknięciu i czy istnieje pole tekstowe: nieustalone (część C).
- **Dwie instancje TF3 da się uruchomić** na jednym PC (osobne logi per `pid`, konfig przez `MF3_CONFIG`). Pułapka z notatki spike'a: `commands.log` otwarty bez `FILE_SHARE_WRITE`, więc **druga instancja po cichu nie pisała `commands.log`**. Poprawka (D-52, 2026-12-05, PR 38, nie sprawdzona w grze): `commands_<pid>.log` osobno dla każdego procesu (+ `.1`), `bridge.log` z `FILE_SHARE_WRITE`. Starsze buildy: nadal jeden `commands.log`.
- **`sim_tick` w czarnej skrzynce to dziś liczba zamówionych kroków**, nie prawdziwa suma stanu gry (`docs/LOGDIFF.md` §4): wynik `OK` z `mf3_logdiff` jeszcze nic nie dowodzi o determinizmie.
- **Ryzyka determinizmu z prior art** (nowe, nasze dokumenty ich dotąd nie wymieniały; **[ICH DOCS/KOD]**, nie sprawdzone na naszym 40444, `docs/re_notes/prior_art_mpfever_feverlink.md` §3.9): (1) silnik seeduje losowania z `GameTime.tickCount` (liczy klatki, rośnie w pauzie), więc dwie gry różnią się samym tym; (2) kolejka wolnych ID encji (`deque`) ma kolejność zależną od historii silnika, bez sortowania nowe ID rozjeżdżają się po kilku budowach; (3) zwierzęta liczone na puli wątków (liczba kawałków zależy od PC), zmieniają ID węzłów octree. Do tego pula wątków skryptów (da się zredukować do jednego workera, trzy projekty to zrobiły). Wchodzą do planu v1 obok krokowania.
- **Wiele stanów Lua**: skrypty silnika biegną w ok. 14 stanach, osobny `mt19937` na stan; stąd reseed po stronie bridge'a (`docs/re_notes/command_layer_40444.md` §5).
- **[GRA 2026-12-10] Zapis zrobiony w pauzie blokuje start sesji na joinie** (build `4baa48a`): świat joina się wczytał, host nasłuchiwał, a przez ok. 170 s nie padło `world found, starting join` (`updateCount` stał). W powtórce, różniącej się tym, że join dostał 1x trzy sekundy po wczytaniu, sesja wystartowała. [HIPOTEZA] bramka startu albo licznik, który czyta, wymaga biegnącej symulacji. W scenariuszach z takim zapisem: krok `set_speed 1` po `load_save` na joinie.
- **[GRA 2026-12-13, duży zapis, PR 122] Sumy świata dają fałszywy `DESYNC` na żywym dużym zapisie:** pauza wykonuje się na tym samym ticku sieci, ale gry stoją przy innym liczniku aktualizacji symulacji, a ekonomia i miasta zmieniają salda i drogi co aktualizację (finanse, krawędzie 7451 i 7452 po ok. 3,5 min). D-157 (nieuruchomione w grze): `world_sums_guard=1` dodaje linię 10 `world_clock` i pomija linie 1, 8, 9 przy różnym liczniku; ograniczenie: prawdziwa różnica wychodzi tylko przy pauzie z równym licznikiem (do czasu krokowania, zadanie 8). Resync, który zawiesił wczytywanie na joinie, zaczął się 17 ms po komendzie prędkości automatu [HIPOTEZA: przyczyna]; sterownik `mf3_auto` wstrzymuje teraz komendy prędkości w trakcie resyncu (`SPEED_HELD`).
- **[GRA 2026-12-13] Ta sama blokada w lobby na dużym zapisie (`V_large_lobby`)**: `waiting for the world reason=no_counter`, sesja ruszała dopiero po ręcznym 1x. Przyczyna (z kodu): encja `GameTime` jest poznawana w `GameTimeChanged`, które w pauzie milczy, a `WorldStartGate` wymaga biegnącego `Update`. Obejście bez ręcznego kroku: `unpause_to_start=1` (domyślnie wyłączone, D-165, nie sprawdzone w grze, plan `docs/testing/paused_start.md`).
- **[GRA 2026-12-13, PR 127, `f5432be`] `encode_failed type=27` (8 times):** player `ScriptingSendEvent` commands that the Lua capture did not stage are suppressed and run on no peer (the worlds stay equal, the action is lost). D-167 (not run in the game): the drop line says `cause=not_captured` and names the event, `mf3_ui_wrap` logs its reason to `bridge.log`; native encoding of type 27 needs the C++ type of `param` (`docs/testing/prompts/ghidra_scripting_send_event.md`). [GRA 2026-12-14, comment on PR 141] all eight were the game's notification popups (`id="Notifications" name="add"`, four per instance); since D-167 (d) the gate runs them locally on each instance and does not send them (not run in the game).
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
- Merge'e do `main` robi Daniel (lub na jego polecenie). Każdy PR: zakres, weryfikacja, otwarte punkty. Przed PR z dokumentami: `python3 -I tools/check_docs.py` (nowy plik w `game_bridge/src`, `sync/src`, `net/src` = wpis w `ENTRY.md`; nowe D-xx tylko w `docs/DECISIONS.md`, bez przenumerowywania).

## 7. Środowisko lokalne Daniela (poza repo)

- `C:\Users\Daniel\mf3_re\`: surowe logi, sondy, wyniki RE (m.in. `modset\`, `ui_probe\`, `sync_stage_a\`, `Sonda*.sav`). **Tych plików nie ma w repo**; fakty z nich są streszczone w `docs/`. Wyniki spike'a: `docs/spike_40444.md`.
- Ghidra 12.2 + JDK 25 (analiza zawsze na KOPII exe, tylko odczyt).
- W grze (stan 2026-12-04): bez `version.dll` i `mf3_bridge.dll`; w folderze modów mod `mf3_ui_probe` (jego kodu nie ma w repo ani w plikach projektu; prawdopodobnie leży w `C:\Users\Daniel\mf3_re\ui_probe`, nie sprawdzono). Mod `mf3_spike` (sonda Lua) jest w `docs/testing/mods/mf3_spike`: na czas testów `sync` wyłączaj go w grze.
- Dane o platformie testowej: 1 PC AMD, 32 GB RAM; dwie instancje gry zmieściły się w pamięci (`docs/re_notes/sync_spike_40444.md` §4).

## 8. Mapa dokumentów

| Temat | Dokument |
| :--- | :--- |
| Rejestr decyzji z uzasadnieniami | `docs/DECISIONS.md` |
| Plan i prompty testów w grze | `docs/testing/README.md`, `docs/testing/session_prompt.md` |
| Automatyczne testy w grze (`tools/mf3_auto.ps1`, scenariusze JSON, sterownik Lua) | `docs/testing/AUTOMATION.md` |
| Zasady, clean-room, build | `AGENTS.md` |
| Mapa modułów i routing zadań | `ENTRY.md` |
| Architektura v1 (decyzje, fazy, DoD) | `docs/ARCHITECTURE.md` |
| Protokół, ramki, timeouty | `docs/PROTOCOL.md` |
| Warstwa sieciowa (`net/`) | `docs/NET_DESIGN.md` |
| Zszycie gry z siecią (`sync/`; §11 = bridge) | `docs/SYNC_DESIGN.md` |
| Kodek komend `api.cmd` | `docs/CMD_CODEC.md` |
| Mody i DLC (`mod_set_sha256` v2) | `docs/MOD_SET.md` |
| Synchronizacja modów hosta do joinów (manifest, diff, kodek; rdzeń `core/modset`, D-107) | `docs/MOD_SYNC.md` |
| UI sesji i API sieci dla UI | `docs/UI_DESIGN.md`, `docs/UI_NET_API.md` |
| Porównanie logów dwóch instancji | `docs/LOGDIFF.md` |
| Narzędzie deweloperskie (install/restore/start) | `docs/MF3_DEV.md` |
| Wyniki spike'a (build 40444) | `docs/spike_40444.md`, `docs/re_notes/` |
| Prior art (MPFever, FeverLink3, TPF3-MP, TpF2MP): budowa, krokowanie, determinizm, resync, mody | `docs/re_notes/prior_art_mpfever_feverlink.md` (opis mechanizmów; od 2026-12-04 kod MPFever wolno kopiować z atrybucją, D-57; FeverLink3/SwiftFever nie) |
| MPFever a blokery (getter GameTime, autozapis, `res.lua`, licznik GUI, IPC `getenv`), co da się bez gry | `docs/re_notes/mpfever_blockers_40444.md` |
| Cykl życia sesji `sync` a wczytywanie świata, wyniki testów PR 37, otwarte przerwanie resyncu (D-85) | `docs/re_notes/session_lifecycle_40444.md` |
| Autozapis w sesji (P0 lokalnie, P1 zsynchronizowany) | `docs/AUTOSAVE_DESIGN.md`, test: `docs/testing/autosave_p1.md` |
| Kontrola spójności dokumentów (odnośniki, `ENTRY.md`, D-xx; job CI `docs`) | `tools/check_docs.py`, wyjątki: `tools/check_docs_allow.txt` |
| Plan spike'a (archiwum) | `docs/SPIKE.md` |
| Przeglądy PR (6, 7, 16) | `docs/reviews/` |
| Prompty dla lokalnych sesji z Ghidrą (krokowanie, pętla/stan gry, pule wątków, kolejka ID, `TerrainTileBrush`, `EntityExists`, `getLocalTime`) | `docs/testing/prompts/README.md` |
| Historia pierwszego przekazania (częściowo nieaktualna) | `docs/HANDOFF.md` |

## 9. Dokumenty częściowo nieaktualne (nie zmieniaj ich treści bez potrzeby)

- `docs/HANDOFF.md`: tabela PR (tylko 1-4), plan etapów 1-6 i "Kolejne kroki" są historyczne; sekcje 1, 3, 6, 7 wciąż trafnie opisują cele, historię decyzji i ryzyka. Banner na górze pliku wskazuje na ten dokument.
- `docs/SPIKE.md`: plan, zrealizowany; wyniki w `docs/spike_40444.md`.
- `docs/NET_DESIGN.md` §0 i §2 mówią, że resync nie jest zaimplementowany w `net/`: prawda dla starszych wersji; resync implementuje PR 16 (zmergowany).
- `docs/PROTOCOL.md` §6 punkt 5 (host też ładuje zapis): decyzja D-35 (PR 16 zmergowany); w grze niesprawdzone.
- `docs/UI_DESIGN.md` §1: "próbka `mf3_ui_probe` nie uruchomiona w grze". Od tamtej pory części A i B (odczyt plików gry, zbudowanie moda) zostały wykonane, a mod jest zainstalowany; **część C (panel w grze) nadal czeka**.
