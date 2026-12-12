# Cykl życia sesji `sync` a wczytywanie świata (build 40444)

Runda testów w grze z 2026-12-04 (wieczór) na PR 37 (`c360187`, stos PR 24 + 29, 30, 31, 33, 32 + poprawki skryptu), jedna platforma testowa (AMD). Oznaczenia: **[GRA]** zaobserwowane w grze, **[STAT]** z lektury kodu, **[HIPOTEZA]**.

**Stan poprawki z §3:** w chwili pisania rundy nie było jej na `origin`; od 2026-12-05 jest w stosie lokalnym (`cf55e12`, gałąź `fix/pr37-stack-2026-12-04`), bez PR. Wyniki z §4 dotyczą DLL zbudowanej lokalnie (llvm-mingw, clang 23.1.6), **nie** z CI (MSVC). Pierwsza część rundy (przed poprawką) szła na artefakcie CI PR 37.

## 1. Objaw (przed poprawką)

**Żadna sesja dwóch graczy nie ruszyła [GRA].** W każdym przebiegu z `sync=...` obie strony zamykały sesję `world changed or exited (heartbeat_timeout)` 4-5 s po `world found`, jeszcze w trakcie ładowania świata. Cała grupa B scenariuszy była zablokowana, a punkty typu "brak desyncu" i "monitor nie zamknął sesji" dawały fałszywe PASS.

Drugi, osobny problem: `Stopped` był stanem końcowym, więc po wczytaniu następnego świata sesja nie wstawała (A3: trzy światy, jedno `host listening`; `resync.trigger` odpowiadał `ERR:no_sync_runtime`) [GRA], [STAT].

## 2. Jak gra woła `Update` (hook `GameScriptSystem::Update`)

| Sytuacja | Obserwacja |
| :--- | :--- |
| Wczytywanie świata | `Update` wołany **raz**, potem cisza: 11,4 s przy pierwszym wczytaniu (sonda A2: `gap_us=11443015` między `n=1` a `n=2`) **[GRA]** |
| Świat działa | co ok. 200 ms, także w pauzie (`updateCount` wtedy stoi, `tickCount` rośnie) **[GRA]** |
| Menu główne | `Update` nie jest wołany **[GRA]** |
| Licznik świata (publikowany przez most) | czytelny już w trakcie ładowania i nadal czytelny w menu **[GRA]**: sam nie mówi, że świat działa |

Przyczyna z §1: pierwsze jedyne wywołanie wystarczało, żeby uznać świat za gotowy, a potem `WorldLifecycleMonitor` (PR 29) po 3 s ciszy uznawał świat za opuszczony.

## 3. Poprawka

### 3.1. `WorldStartGate` (`sync_ports`)

Sesja startuje dopiero, gdy wywołania `Update` przychodzą przez co najmniej 1000 ms bez przerwy dłuższej niż 1000 ms (pierwsza odczytana wartość to tylko punkt odniesienia). W logu: `sync: world found, starting host|join|loopback update_calls=N`.

### 3.2. Ponowne uzbrajanie (`sync_runtime`)

**Jeden wczytany świat dostaje najwyżej jedną sesję.** `Stopped` trwa, dopóki ten świat nie zniknie i nie ruszy następny:

- zatrzymanie z powodu zmiany świata: czekamy od razu na bramkę (§3.1);
- zatrzymanie z innego powodu (utrata hosta, `halted` po desyncu, błąd): runtime najpierw obserwuje monitorem, czy własny świat zniknął (`sync: the world of the stopped session is gone (...)`), dopiero potem czeka na bramkę. Dzięki temu nie ma pętli ponownych połączeń w tym samym świecie;
- nowa sesja (`sync: a new world is running, starting a new session`) zaczyna od zera: driver, host/klient/listener, zegar (`GameClock::reset`), rejestrator, monitor, kolejka mostu Lua, oczekujący ręczny resync; zapisy gry z poprzedniej sesji nie dają okna łaski w nowej;
- bez heartbeatu `Update` (brak hooka) światów nie da się odróżnić i `Stopped` pozostaje końcowy, jak wcześniej.

### 3.3. Skutki i ograniczenia

- **Czarna skrzynka per sesja:** każda sesja w procesie pisze do `flight_<pid>_s<N>.mf3l` i `.txt` (`N` = 1, 2, ...; `rearm()` zwiększa numer), więc nowa sesja nie nadpisuje poprzedniej (`docs/SYNC_DESIGN.md` §11.7). Numer jest też w linii `sync: flight record written` w `bridge.log`. Nie sprawdzone w grze.
- Wyjście ze świata jest wykrywane po ciszy `Update` (3 s). Przeładowanie z przerwą krótszą niż 3 s i z licznikiem nie mniejszym niż przed nim nadal nie byłoby wykryte **[STAT]**.
- Join po własnym przeładowaniu, gdy host dalej biegnie, nie dołączy: `join: disconnected` po 10 s (hot-join to v2) **[GRA]**.
- Host, którego join wyszedł do menu, widzi rozłączenie, ale jego sesja zostaje `Running` bez klienta **[GRA]**.

### 3.4. Testy automatyczne

`tests/bridge/test_sync_runtime.cpp` (5 nowych przypadków: ładowanie nie startuje ani nie kończy sesji, nowa sesja po wyjściu do menu, przeładowanie bez menu, zapis z poprzedniej sesji bez łaski, join po utracie hosta czeka na nowy świat; 2 istniejące pompują dłużej) i `test_sync_ports.cpp` (`WorldStartGate`). Nowe przypadki runtime padały przed poprawką. Po niej: 406 testów, padają tylko 3 znane `rotating_log` (lokalny mingw); test B1 sterownika resyncu bywa niestabilny przy `ctest -j 8` (przed i po poprawce), 30/30 uruchomiony sam.

## 4. Wyniki w grze po poprawce

| Scenariusz | Pokrywa | Werdykt `mf3_auto` | Co to znaczy |
| :--- | :--- | :--- | :--- |
| A3 | PR 29, host sam | FAIL | jedyny FAIL: `L.bridge_alive` (§6). Trzy światy = trzy sesje, zatrzymanie `heartbeat_timeout` przy przeładowaniu |
| B_session | B1, B2, B7, B8 | FAIL | jedyny FAIL: `G.crashdump` (fałszywy, §6); część punktów sterownika WARN (wspólny `stdout.txt`) |
| B_desync | B5 | FAIL | desync wykryty (`auto_resync=1`), resync **przerwany** (§5) |
| B_resync | B4 | FAIL | ręczne wywołanie przyjęte, resync **przerwany** (§5); monitor nie zamknął sesji |
| B_exit | B6 | FAIL | punkty sesji PASS; FAIL tylko `G.crashdump` (po wcześniej ubitych instancjach) |
| wyjście do menu, host / join | pytanie 4 | FAIL | krok `call app.stopGame`; FAIL tylko `G.crashdump` |

Bez zawieszeń i minidumpów. `L.bridge_alive` i `L.resync_alive`: PASS we wszystkich przebiegach B, które je sprawdzały. Pierwsza próba B_resync została przerwana z zewnątrz przed wywołaniem resyncu i nie liczy się.

### Odpowiedzi na cztery pytania z rundy **[GRA]**

1. **Start sesji:** obie gry przechodzą na 1x (`paused=0 speed=1` u obu; join, wcześniej w pauzie, rusza).
2. **Zmiany prędkości i pauzy (`sync_intercept=1`):** 45 zmian identycznych u obu, 45/45 wykonanych w Lua, 0 odrzuconych przez hosta, `dropped=0`, bez desyncu. Dryf joina 0, hosta do -6 po zapisie gry. Pauza 25 s i zapis gry (przepuszczony lokalnie, `passed_local=1`) nie zamknęły sesji. Brak desyncu nie dowodzi determinizmu: `sim_tick` to liczba zamówionych kroków (`docs/LOGDIFF.md` §4).
3. **Budowa drogi u drugiego gracza:** **nie sprawdzone** (wymaga ręcznego kliknięcia).
4. **Wyjście do menu:** gdy wychodzi host, kończą obaj (host `world changed or exited`, join `host connection lost`). Gdy wychodzi join, kończy join; host widzi rozłączenie i zostaje `Running`. W menu żadna strona nie zaczyna nowej sesji.

## 5. Przerwanie resyncu (przyczyna ustalona i poprawiona, zadanie 8)

2 próby na 2 (automatyczna po `force_desync` i ręczna) **[GRA]**. Linii `host resync STARTED` nie ma w żadnej: host `host resync ABORTED tid=1 attempt=1 retry=1` ok. 1-2 s po wyzwoleniu, potem `tid=2 attempt=2 retry=0`, `client 1 disconnected reason=4`, `session halted`; join `client resync FAILED`.

- **Przyczyna nieustalona.** Obie próby szły przy małej ilości wolnej pamięci (1,2-1,6 GB wolnego commit), więc jej wpływu nie można wykluczyć.
- Z lektury `net/` (`session.cpp`, `pump_resync`) **[STAT]**: przerwanie przed powiadomieniem joina wskazuje na etap przechwytywania zapisu u hosta ("save capture failed / timed out"). Nie potwierdzone logiem.
- `HostResyncAborted` ma pole `reason`, którego `pump_running` nie loguje. Przed następną próbą: dopisać je do linii w `bridge.log`.
- Brak `mf3_resync_*.sav` na dysku niczego nie dowodzi: `SnapshotFile` usuwa plik przy zwalnianiu (miniatury `.jpg` zostają).

**Przyczyna ustalona (B_desync, 2026-12-04 23:29, 11+ GB wolnego commit) [GRA].** `bridge.log`: `poll_capture FAILED tid=1 stage=saving err=bad_value detail=GameSave__0x...`, potem ABORTED; `stdout.txt`: `MF3RESYNC save cb tid=2 args=3 types=userdata,boolean,table`, `save reported ... ok=0 detail=GameSave_ 0x...`. Pliki `mf3_resync_<pid>_<tid>.sav` (ok. 18,8 MB) były pełne. Gra woła callback `app.saveGame` jako `(GameSave, boolean, table)` (tealdef: `function()` **[STAT]**, niezgodne); stary `on_saved` brał pierwszy argument za tekst błędu. Poprawione w zadaniu 8 (`mf3_resync_core.lua`: wartość logiczna rozstrzyga; linia `save cb` ma teraz `flag=` i `keys=`); opis: `docs/SAVE_PROVIDER.md` §5.2. Znaczenie flagi i pól tabeli: **[HIPOTEZA]** do potwierdzenia w kolejnym przebiegu.

## 6. Fałszywe wyniki `mf3_auto` i pułapki

- `G.crashdump`: druga instancja bierze plik blokady pierwszej (albo wcześniej ubitej) za nienormalne zakończenie, a **gra sama wysyła wtedy log tamtej sesji producentowi** (`Uploaded abnormal termination lock file ...` w `stdout.txt`) **[GRA]**. Przed testami rozważyć wyłączenie `uploadCrashDumps` w ustawieniach gry.
- `L.bridge_alive` w A3: samotny host nie przechodzi do `Running`, a linię `lua bridge status` pisze tylko ten stan. Mod działa, punkt nie może przejść.
- B_desync zostawił też `crash_dump\error.json`; plik zniknął, treść nieznana.

## 7. Sondy PR 32 (artefakt CI PR 37, przed poprawką) **[GRA]**

- **A1 (alokator):** `alloc probe RESULT process_heap`, `bad=0`, bez awarii. Założenie o `HeapAlloc` w `os_hooks.cpp` można oznaczyć jako potwierdzone (zmiana w kodzie niezrobiona).
- **A2 (licznik w `GameTimeChanged`):** 4 obiekty `CGameTime` (po 2 na świat), każdy wołany raz na krok, w pauzie wcale. Ostatni hook przed `Update` ma zawsze licznik **o 1 mniejszy** niż ten `Update` (1271/1271), czyli hook jest przed zwiększeniem. Rozkład po obiektach w pierwszym świecie ma trzy kubełki (niewyjaśnione). Hipoteza "`CGameTime+8` to ten sam `engine` co w `Update`" niepotwierdzona (200 i 203 z 907 zgodnych w świecie 1, 0 w świecie 2).

## 7b. Przebieg B_resync 2026-12-04 23:36 (artefakt a1f4a39): host odrzuca własny zapis **[GRA]**

- Callback `app.saveGame` działa (poprawka z zadania 8): `save requested tid=1`, `save reported ok exists=1 size=18814721`, `host resync STARTED tid=1 start_tick=487`. Klient wczytał zapis, host wczytał własny (ok. 20 s później), potem `poll_host_load FAILED tid=1 stage=host_loading err=bad_value detail=world_mismatch`, `ABORTED reason=ResyncFailed(4)`.
- Liczb `updateCount` w logu nie było (linie `load confirm rejected` zginęły we wspólnym `stdout.txt`). Tempo `GameTime.updateCount` ok. 5/s; zapis robi wątek symulacji ("Simulation Thread - Saving").
- **[HIPOTEZA, najbardziej prawdopodobna]** Lua podawał jako stan zapisu odczyt z chwili callbacku (symulacja poszła dalej), a plik ma `updateCount` z chwili zapisu, więc po wczytaniu `got < expected`. Poprawka (zadanie 8b): Lua zgłasza odczyt SPRZED `app.saveGame` (dolna granica), odczyt z callbacku tylko gdy tamtego nie ma. Diagnostyka: `detail=world_mismatch:expected=<u>:got=<u>:max=<n>` i `detail=engine_world_mismatch:engine=<u>:got=<u>:max=<n>` (bez spacji), linia `MF3RESYNC save cb ... u_before=<u> u_after=<u>`, `load confirm rejected ... updateCount=<u>`. Do potwierdzenia w kolejnym przebiegu.

## 7c. Runda 2026-12-05 (lokalny build llvm-mingw, `8537757`; surowe raporty lokalnie u właściciela) **[GRA]**

- **Przyczyna przerwania nr 2 potwierdzona i poprawiona (poprawka PR 50, D-89):** `MF3RESYNC save cb ... u_before=1229 u_after=1231`, po wczytaniu `updateCount=1230`, czyli plik leży między odczytami, a nie na odczycie z callbacku. Przyczyna nr 1 (callback `app.saveGame` z 3 argumentami, D-87): `flag=true` przy udanym zapisie.
- **B_resync PASS** (00:21, build PR 50): host i klient `resync COMPLETED tid=1` (zapis, hash, transfer, wczytanie u obu, weryfikacja hasha hosta).
- **B_desync PASS** (08:38, build PR 50): `DESYNC tick=500 lane=sim_tick` i automatyczny resync `COMPLETED` u obu. **B_session PASS** (19 PASS, 1 INFO); `commands.log` pisały obie instancje (560 i 548 linii, przeplecione) w buildzie PR 50 ze wspólnym plikiem; na PR 37 każdy proces ma własny `commands_<pid>.log` (D-52), bez testu w grze; czarna skrzynka `flight_<pid>_s<N>` (D-90).
- **B_exit:** punkty E.* PASS, FAIL tylko `G.process` (strażnik czasu ubił join po 330 s; wcześniejsze przebiegi 468-483 s). **A3 nieuruchomiony** (ubity po 2 s z tego samego powodu).
- Zostawione pliki testowe w folderze zapisów (`mf3_resync_{4520,6536}_{1,2}.sav/.jpg`, `mf3_auto_B8.*`, starsze `mf3_resync_*.jpg`): do decyzji właściciela.
- Testy lokalne: ctest 424/424, Pester 70/70; `tests/lua/run.lua` 92 ok, 1 FAIL w `test_wire` (f64 wektor 20: `3.4028234663852886e+038` vs `e+38`, LuaBinaries linkuje msvcrt.dll z 3-cyfrowym wykładnikiem; test bez zmian względem `main`).

## 8. Czego nie sprawdzono

Budowa (typ 52, PR 33) i jej przechwyt (B3: `docs/testing/manual_B3_road.md`); autozapis gry w sesji (sprawdzony tylko zapis wywołany ze skryptu); ~~udany resync~~ (sprawdzony 2026-12-05, §7c); poprawka na DLL z CI (MSVC); drugi komputer i sieć inna niż localhost; długa sesja.

## 9. Odtworzenie

- Stos PR 37 nie zawiera poprawek PR 36: `-Pr` w `mf3_auto.ps1` może paść na wyjściu `gh` (użyć `-From <artefakt>`), a kodek trzeba dołożyć do moda `mf3_bridge`.
- Lokalny build llvm-mingw nie wymaga już flagi `-DCMAKE_CXX_FLAGS=-Wno-error=language-extension-token` (od 2026-12-05 `game_bridge/CMakeLists.txt` ustawia `-Wno-language-extension-token` per plik dla `alloc_probe.cpp` i `command_log.cpp`, gdzie jest `__try`). Na MSVC nie sprawdzane; CI tego nie potrzebowało.
- Zapis testowy: kopia z włączonymi modami `mf3_bridge` i `mf3_resync` (`docs/testing/AUTOMATION.md` §2).
- Surowe logi zostają lokalnie u właściciela (poza repo).
