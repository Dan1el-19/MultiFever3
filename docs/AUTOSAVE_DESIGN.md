# Autozapis w sesji (`sync_intercept=1`): projekt

Stan: 2026-12-07 (sekcje 8 i 9: D-103, D-104). P0 na gałęzi PR 24 (nietestowane w grze). **P1 zaimplementowane w wariancie z §6 (kod i testy na atrapach, nieuruchomione w grze)**; §3 poniżej to oryginalny projekt, odchylenia opisuje §6. Decyzja właściciela (D-58): **autozapisu nie wyłączamy**; przy crashach gry traci się duży postęp. Znaczniki: **[STAT]**, **[GRA]**, **[ICH KOD]** (MPFever, `docs/re_notes/mpfever_blockers_40444.md`), **[HIPOTEZA]**.

## 1. Fakty

- Autozapis gry idzie przez `CommandList::Add` jako typ 13 `GameSave` (pola m.in. `fileName`, `isAutosave`, `isMapsave`; `docs/re_notes/missing_cmd_types_40444.md`). Wołany z wątku UI. `UI::CGameUI::AutoSave` asertuje `!IsCurrentlySaving()` **[STAT, MPFever]**.
- Test w grze 2026-12-02 (PR 14, `sync_intercept=1`): typ 13 nie ma kodera, bramka go wstrzymywała bez końca, host się zawiesił (D-56). Przyczyna **[HIPOTEZA]**: wstrzymana komenda nigdy się nie kończy, UI zostaje w stanie "zapisuje".
- Zapis dużego świata blokuje silnik zapisującej gry na 2,4-4 s (mały) do 12-16 s (duży) **[ICH KOD]**; w tym czasie ta gra nie odpowiada na nic.
- Zapis zmienia świat gry, która zapisuje: obsługa zapisu usuwa puste komponenty `TerrainTileBrush` (MPFever NOP-uje to wywołanie) **[ICH KOD]**. Dwie gry zapisujące w różnych chwilach mają potem różne światy.
- MPFever: autozapis gry wyłączony na czas sesji, zamiast niego **host** zapisuje co N minut (opcja gry, domyślnie 10) w pauzie wszystkich gier, pod `autosave_<świat>_MPFever 1`/`2` na zmianę, pomija zapis, gdy nic się nie zmieniło, czeka na odtwarzane budowy (do 10 s), na koniec robi ostatni zapis. Klienci nie zapisują. `launcher/Server.cs` 909-960 **[ICH KOD]**.

## 2. Wymagania

1. Autozapis działa w sesji z interwałem z opcji gracza (`autosaveIntervalMinutes`), bez parsowania plików ustawień (GOG ≠ Steam).
2. Nie zawiesza gry i nie rozjeżdża światów.
3. Każdy peer ma własną, świeżą kopię (awaria klienta albo hosta nie kasuje postępu).
4. Nie nadpisuje zapisu, w którym się gra.
5. Stall zapisu (do 16 s) nie kończy sesji timeoutem.

## 3. Projekt

### P0: typ 13 lokalnie (można od razu, bez nowych celów)

- Bramka daje typowi 13 werdykt **`LocalPassThrough`**: komenda idzie natychmiast do oryginalnego `Add` (bez kodera, bez wstrzymania). Jest na gałęzi PR 24.
- Dodatkowo: znacznik `local_save tick=<tick sieci> update_count=<n> auto=<0|1>` w `commands.log` i czarnej skrzynce, żeby korelować rozjazdy sum z zapisami (dane do decyzji, czy P1 jest potrzebny już w v1).
- Stall: wątek sieciowy musi odpowiadać na `HEARTBEAT`/`PING` niezależnie od wątku UI (**sprawdzić w `game_bridge`, który wątek woła `poll()`**; kontrakt: `poll()` ≥ 20 Hz, `docs/SAVE_PROVIDER.md`). Jeśli `poll()` jest na wątku UI, zapis zatrzyma też sieć, a `idle_timeout_ms` musi być > 20 s w trybie testowym.
- Ryzyko: zapis w dowolnej chwili zmienia świat jednej gry (`TerrainTileBrush`), więc sumy mogą się rozjechać; siatką jest resync v1.
- NOP czyszczenia `TerrainTileBrush` rozwiązuje to dla zapisów ręcznych i P0; cel (kotwica: nazwa komponentu `TerrainTileBrush`/RTTI w obsłudze `GameSave`) wymaga Ghidry u Daniela. Do czasu NOP-a: zapis ręczny = ryzyko znane, nie blokujemy gracza.

### P1: zapis zsynchronizowany na ticku T (cel v1)

Idea: **wszyscy peerzy zapisują ten sam świat w tym samym ticku, równolegle**, każdy do własnego pliku. Czas całkowity = jeden zapis (nie zapis hosta + transfer), każdy ma kopię, a czyszczenie `TerrainTileBrush` wykonują wszyscy jednakowo na tym samym stanie, więc **światy nadal się zgadzają i NOP nie jest potrzebny dla autozapisu** **[HIPOTEZA, do sprawdzenia sumami]**.

1. **Wyzwalacz = autozapis samej gry.** Gra woła `Add(GameSave, isAutosave=1)` wg własnego timera (interwał gracza). Bramka rozpoznaje to po typie 13 i polu `isAutosave` (czytanie jednego bajtu z danych komendy, jak `speedup` w `NativeCommandEncoder`).
   - **Host**: żądanie = wyzwalacz. Komenda zostaje wstrzymana (D-42: `Command` + `std::function` + `weak_ptr<CmdProgress>` w magazynie) i **kończona jako zapis zsynchronizowany**: zwalniana w ticku T (patrz 3), albo zakończona bez zapisu, gdy 4. pominie zapis.
   - **Klient**: żądanie autozapisu jest zgłaszane hostowi (`SAVE_REQ`) tylko informacyjnie; własna komenda klienta jest **kończona bez zapisu** (wynik pusty), bo zapisem steruje host. Zapis klienta wykona się w T przez most GUI (pkt 3).
   - Interwał pochodzi więc z opcji hosta i nie wymaga czytania ustawień.
2. **Planowanie.** Host wybiera `T = next_tick + input_delay_ticks + margines`, wstawia do `TICK_BUNDLE(T)` znacznik `save_now` (z nazwą pliku slotu), wstrzymuje emisję bundli po T aż do `SAVE_DONE` od wszystkich (barierą jest istniejący lockstep) i wraca do normalnej emisji. Duplikaty żądań w oknie `0,5 × interwał` są pomijane (odpowiedź `skip`).
3. **Wykonanie na ticku T u każdego peera**: po wykonaniu komend ticku T i opróżnieniu kolejki odtwarzania (`LuaBridge::in_flight_ == 0`, odpowiednik "czekaj na budowy w toku" z MPFever) wywołanie zapisu przez most GUI (`app.saveGame(nazwa, cb, false, true)`, ten sam kod co resync v1, `mod/mf3_resync`), nazwa `autosave_<świat>_MF3 1`/`2` na zmianę, **nigdy nazwa granego zapisu**. Po `cb`: `SAVE_DONE` do hosta. Host ma własny zapis jak każdy.
4. **Pomijanie**: bez zmian od ostatniego zapisu (liczba wykonanych komend i `updateCount` bez zmian: w pauzie nic się nie dzieje) zapis jest pomijany (`skip`).
5. **Timeouty**: na czas zapisu zegary bezczynności są zawieszone; `save_timeout_ms` = 180 s (jak MPFever czeka na odpowiedź gry), po przekroczeniu: ostrzeżenie, sesja trwa dalej, brak zapisu. Zapis nieudany u klienta nie jest rozjazdem.
6. **Zapis ręczny gracza** (`isAutosave=0`): P0 (lokalnie). Zapis szybki tak samo.
7. **Koniec sesji**: host przy zamknięciu może zrobić ostatni zapis zsynchronizowany (opcja `autosave_on_close`, domyślnie wyłączona).

### Zależności P1

| Zależność | Stan | Gdzie rozstrzyga |
| :--- | :--- | :--- |
| Pauza i krokowanie pod tick (tick T = ten sam stan świata u wszystkich) | **nie ma**: `GameClock::show_sim_state` tylko loguje, gra biega swobodnie (STATUS §4.2 pkt 2) | najpierw krokowanie; P1 bez niego jest nieokreślone |
| Zakończenie wstrzymanej komendy `GameSave` bez zapisu (wynik pusty, UI wraca do normy) | nieznane | test w grze: czy po "suppress" UI nie wisi i `IsCurrentlySaving()` jest fałszem |
| `isAutosave` czytelne z danych komendy | z `CL` §3 (pole istnieje), offset nieznany | odczyt danych `Command` w grze, log przy `log_commands=1` |
| Wywołanie `app.saveGame` z GUI w czasie sesji | `mod/mf3_resync` (PR 24), nietestowane | test resyncu |
| `SAVE_REQ` / `save_now` / `SAVE_DONE` w protokole | nie ma | `net/`: prompt dla agenta (poniżej) |

### Zmiany w `net/` (prompt dla zewnętrznego agenta, `AGENTS.md` §5 pkt 10)

- `SIM_CONTROL_REQ` action `3 = SAVE_REQ` (`u8 value`: bit0 = isAutosave) C→H; host odpowiada przez pole w `TICK_BUNDLE`.
- `TICK_BUNDLE`: pole `u8 save_flags` + `u8 save_slot` (0 = brak; 1/2 = slot nazwy); dopisać do `docs/PROTOCOL.md` i wersji protokołu.
- `SAVE_DONE` C→H (`u64 world_session_nonce`, `u64 tick`, `u8 ok`); host po T wstrzymuje emisję do kompletu `SAVE_DONE` lub `save_timeout_ms`.
- Zegary bezczynności zawieszone na czas zapisu; testy: zapis klienta wolniejszy niż host, zapis nieudany, rozłączenie w trakcie.

## 4. Czego to NIE robi

- Nie wyłącza autozapisu gry (w P1 jego timer jest wyzwalaczem, nie zapisem).
- Nie odpowiada na pytanie, czy zapis wpływa na determinizm (sprawdzają sumy po P0 i po P1).
- Nie obejmuje zapisu na dedykowanym serwerze.

## 5. Kolejność prac

1. P0 w grze (typ 13 lokalnie): potwierdzić, że autozapis nie wiesza i co robią sumy po zapisie.
2. Odczyt `isAutosave` i test zakończenia komendy bez zapisu.
3. Krokowanie pod tick i pauza (osobna pozycja v1).
4. Protokół (`net/`), P1 w `sync/`, test dwóch instancji.

## 6. Implementacja P1 (2026-12-05, D-84): odchylenia od §3

Zakres: `core/` (`CmdKind::SaveNow`, `core/cmd/save_now.hpp`), `sync/` (`autosave.hpp`: `AutosaveController`, `IAutosaveWriter`; bramka: `SaveHandling`, `OutboundSave`; `SyncDriver`), `game_bridge/` (`autosave_writer`: `SaveChannelAutosaveWriter`, koder typu 13, `read_game_save_flags`, opcje `autosave=1`, `autosave_interval_min`). **`net/` bez zmian.**

| Projekt (§3) | Wykonanie | Dlaczego |
| :--- | :--- | :--- |
| `SAVE_REQ` C->H, `save_flags` i `save_slot` w `TICK_BUNDLE`, `SAVE_DONE` | jedna komenda lockstepu `CmdKind::SaveNow` (6 B), tylko od hosta | nie wymaga zmian w `net/`; ten sam tick i miejsce w bundlu u każdego peera z definicji |
| host wstrzymuje emisję do kompletu `SAVE_DONE` | peer trzyma tick T po komendach (bez kroków i `TICK_DONE`) do końca swojego zapisu; barierą jest istniejący `max_lead_ticks` | host czeka na najwolniejszego bez nowej wiadomości |
| zawieszenie zegarów bezczynności na czas zapisu | `idle_timeout_ms` = 60 s przy `autosave=1` (host i klient), `save_timeout_ms` = 180 s | zmiana w `net/` odłożona; UI blokuje się na czas zapisu (12-16 s) |
| host: zapis komendą `app.saveGame` z mostu GUI, klient tak samo | wszyscy przez `SaveBridgeChannel` (`start_save`, pliki `mf3_autosave_1/2`); własna komenda `GameSave` hosta jest odroczona w `DeferredStore` i **porzucona** (`discard`) | jedna droga zapisu u wszystkich; zamiast zwalniać oryginał |
| klient zgłasza hostowi `SAVE_REQ` informacyjnie | własny autozapis klienta kończy się bez pliku (`CommandRejected`, zdarzenie `skipped reason=client_request`), plik powstanie z zamówienia hosta | nie ma po co wysyłać informacji, której host nie używa |

Reguły hosta (`AutosaveController::plan_order`): pomija zapis, gdy poprzednie zamówienie jest młodsze niż `autosave_interval_min / 2` (`TooSoon`), gdy od ostatniego zapisu nic się nie zmieniło (`NoChanges`: tick bez pauzy albo komenda gracza; w pauzie bez komend zero) i gdy zamówienie lub zapis trwa (`Busy`). Sloty 1 i 2 na zmianę, `save_seq` rośnie. Pominięta komenda `GameSave` jest kończona jak odrzucona (`release_failed`, dla komendy bez encji to `discard`: **callback nie jest wołany**).

Peer po `SaveNow`: czeka na opróżnienie kolejki odtwarzania `LuaBridge` (`pending == 0 && in_flight == 0`, do 10 s, potem pomija zapis), `begin()`, odpytuje do końca albo 180 s (wtedy `cancel`). Nieudany, przeterminowany lub pominięty zapis to **nie** rozjazd: wynik `on_save_now` zależy tylko od bundla (trafia do exec digest), nie od lokalnego zapisu. Resync i halt przerywają zapis (`cancel`). `WorldLifecycleMonitor` dostaje zapis zsynchronizowany jak lokalny (okres łaski 30 s).

Stan na dziś, do sprawdzenia w grze (`docs/testing/autosave_p1.md`): (1) czy odroczona i porzucona komenda `GameSave` zostawia grę w normie (`IsCurrentlySaving`, timer autozapisu, okno zapisu); (2) czy `app.saveGame` pod pniem `mf3_autosave_N` tworzy plik i woła callback; (3) offsety `isAutosave`/`isMapsave` (0x2d0/0x2d1, **[STAT]**); (4) czas blokady UI i czy 60 s bezczynności wystarcza; (5) czy sumy po zapisie zgadzają się (hipoteza z §3: czyszczenie `TerrainTileBrush` u wszystkich jednakowo); (6) **tick T to ten sam stan świata dopiero po krokowaniu pod tick** (STATUS §4.2 pkt 2): do tego czasu P1 daje ten sam tick sieci, nie ten sam `updateCount`.

## 7. Two instances on one PC, file check, dropped command (2026-12-05, D-93)

Evidence: `docs/testing/wyniki_2026-12-05.md` section 3.2 (two instances of one PC, build of the PR 37 stack with the PR 50 fixes).

- **Shared files.** Both instances share `%APPDATA%\Transport Fever 3\save` and wrote `mf3_autosave_1.*` at the same time; each got a `Rename filesystem_error` (`.sav` on one, `.jpg` on the other). Fix: `autosave_tag=NAME` in the config gives each instance its own stems (`mf3_autosave_<tag>_<slot>`). `tools/mf3_auto.ps1` sets `autosave_tag=slot<N>` automatically for scenarios with `autosave=1` and two or more slots. Two computers do not need it.
- **False `saved`.** The `app.saveGame` callback reported success although the rename failed. The writer now checks the file (exists, not empty, written after `begin()`, waits up to `autosave_verify_timeout_ms` = 3 s for it) and reports `FAILED` otherwise. The check needs the save folder of the resync provider, so it is active exactly when `resync_provider=1` is. [HIPOTEZA] that the game writes `.sav` before it calls the callback: if it does not, the 3 s wait covers a short lag; a longer lag would show up as `FAILED` with `file is missing` although the file appears later, and the log line names the path to look at.
- **Crash ~3.5 min after the save.** `nlohmann::json::type_error` 316 (invalid UTF-8) in the game's own code, with `mf3_bridge.dll` frames on the stack (stack scan, not an unwind). Hypothesis in the results: the localized Windows error text of the failed rename is serialized into a periodic report. With distinct files there is no failed rename, so the next test shows whether the crash disappears with its cause. If it does not, the minidumps decide (D-90 keeps them).
- **Does the game order autosaves after its command was dropped?** Not decided by the 2026-12-05 run: the host's game made no second request in 3.5 minutes at a 1-minute interval and the join's game requested once, but both games were already failing or hung, and the first save itself had failed. Static facts: `UI::CGameUI::AutoSave` asserts `!IsCurrentlySaving()` [STAT, MPFever notes]; the dropped command is never completed (its callback is never called, D-84). If `IsCurrentlySaving()` depends on that command, the game would stay "saving" and either stop ordering or hit the fatal assertion at the next timer. Instrumentation (D-93): `autosave status: game_requests=N ...` every 30 s and a one-time `autosave WARNING: the game has not requested an autosave for ...` after three intervals of silence following a save; `B_autosave` must see at least two requests of the host's game (`docs/testing/autosave_p1.md`, criterion 3).
- **Fallbacks if the game stops ordering** (not implemented, each needs the game to be decided on): (a) after our own save, release the game's held `GameSave` instead of dropping it (the game then writes its own `autosave_N`; the cost is a second save and a write outside the synchronised tick), (b) zero the game's autosave timer while a session is active and let the host order the saves from our own timer (what MPFever does with `UI::CGameUI::AutoSave`, needs a new hook target), (c) complete the dropped command's callback with a failure result once a way to do it without running the command is found.


## 8. Release of the game's command and the host's own timer (2026-12-06, D-103)

Evidence: PR 37 head `90f268b`, `B_autosave` (comment on PR 37, 2026-12-06). The first synchronised autosave worked on both instances (same `seq=1 tick=280`, about 0.9 s, files of about 18.8 MB, no `DESYNC`). The host's game then requested no further autosave for about 6 minutes at a 1 minute interval (`game_requests=1`), and the autosave indicator stayed visible in both games. This is consistent with the hypothesis of section 7: the dropped `GameSave` command is never completed, so the game keeps its autosave state busy.

Change (fallback (a) of section 7 plus a watchdog):

- **The game's command is never dropped.** The controller owns the token of the held command and releases it (the original `Add` runs) once the synchronised save is over, whatever the outcome. The game then completes its own autosave and can order the next one. The cost is a second, native save of the same world inside the held tick: on a large save it doubles the freeze of each autosave (12-16 s in the prior-art figures). If the native save turns out to be unwanted, the next step is fallback (b) of section 7 (hook the game's autosave and zero its timer), which needs a new target.
- **Where the release happens.** Host, order placed: after the synchronised save of that order (the tick is held until then, so the command is queued before the next steps of every peer alike). Host, order skipped (`no_changes`, `too_soon`, `busy`): at once, or after the running save. Client: held until the host's save is over, at most `hold_for_order_ms` (20 s), because the client's own timer fires independently of the host's order. Saves that fail, time out, or whose replay queue never drains also release the command, so the game still saves natively in those cases. Resync and halt release nothing; held commands go out after the session runs again (`service()`), or with the deferred store when the session stops.
- **The command no longer travels with the order.** It was tracked together with the `SaveNow` order, so an order rejected by a resync dropped it. The controller keeps it instead; a lost order is forgotten after `order_timeout_ms` (30 s) and its command released.
- **Own timer (host).** `own_timer_ms` = 1.5 x `autosave_interval_min`. When the game has requested at least once and neither a request nor an order happened for that long, the host orders a save itself (`CmdKind::SaveNow`, no game command behind it, so there is nothing to release). One attempt per period; `no_changes` still skips. It is a safety net: if the game stays silent after the release, the synchronised saves continue. Clients never order.
- **Log.** `autosave status:` now prints `game_saves_released`, `game_saves_held` and `timer_orders` next to `game_requests`.

Still open (game test, `docs/testing/autosave_p1.md`): (1) does the released command complete the game's autosave state (indicator disappears, `game_requests` grows every interval), (2) does the native save after ours change the world or the next sums, (3) is the native save acceptable on a large save, (4) behaviour of slot 2, the rotation back to slot 1 and manual saves, which the 2026-12-06 run did not reach.

## 9. The release crashed the host; back to dropping, the host timer carries the saves (2026-12-07, D-104)

Evidence: PR 69 head `f1db7ae`, `B_autosave` (comment on PR 69, 2026-12-07). The first synchronised autosave worked on both peers (`seq=1 tick=280`, `took_ms` 922 and 938). The released `GameSave` command of the host then wrote the game's own `autosave_*.sav` (about 0.7 s), and about one second after our save the host stopped responding: `GameUI.cpp:2511: UI::CGameUI::AutoSave::<lambda_1>::operator (): Assertion 'IsCurrentlySaving()' failed`. The join did not crash.

Reading (a [HIPOTEZA], not verified): the game's `AutoSave` sets a saving state before it queues the command, and the completion lambda of that command asserts that the state is still set and then clears it. Our own save goes through `app.saveGame`, which uses the same facility and clears the state when it ends. When the released command completes afterwards, the state is already false and the assertion fails. With the command dropped (2026-12-06) the lambda never runs, so there is no crash, but the game's scheduler never orders again.

Consequences for the design:

- **Release is not usable** with `app.saveGame` as the save path. It stays as `autosave_release_game_save=1` (diagnosis only).
- **Default: drop the command, the host's own timer orders the saves** (D-104). The game's own autosave is effectively off for the session, which is what MPFever achieves with its hook on `UI::CGameUI::AutoSave`. The timer starts after the game's first request, fires one interval after the last order (`own_timer_ms` = 2 x `min_gap_ms`), and `no_changes` / `busy` still skip. `autosave_interval_min` therefore sets the cadence.
- **Open risks of the default** (game test): (1) the dropped command leaves the game's autosave state as it was on 2026-12-06 (indicator visible); whether `app.saveGame` for the second and third slot still works in that state was not exercised, because that run had only one save; (2) whether a manual save or quick save still works; (3) whether the host timer keeps the cadence.
- **Proper fix**, if (1) or (2) fail: hook `UI::CGameUI::AutoSave` so that the game never creates the command (the fallback (b) of section 7). It needs a target found from the exe: `docs/testing/prompts/ghidra_game_autosave.md`.

**Game result 2026-12-09 (`8bfc645`) [GRA]:** the default (drop plus host timer) passed `B_autosave`: 9 consecutive synchronised saves on both peers over about 10 minutes, slots alternating, manual and quick save unaffected, no assertion. Risks (1) and (2) above did not materialise in this run. Details: `docs/testing/autosave_p1.md`.

## 10. The joiner's dialog on a large save; the game's autosave stopped at its entry (2026-12-13, D-160)

Evidence [GRA]: the large-save run of 2026-12-13 (65 mods, results file of PR 122, branch `claude/project-thread-optr8b`): two synchronised autosaves worked (8.7 s and 9.4 s), but the joiner's autosave dialog stayed on screen with `game_saves_dropped=1`.

Cause [STAT, Ghidra note of build 40444, PR 129, file game_autosave_40444.md of the reverse-engineering notes on its branch]: `UI::CGameUI::AutoSave` shows the "Autosave..." overlay, sets the game UI's `IsCurrentlySaving()` flag and sends `GameSave`; only the command's completion clears both. A dropped command (D-104) therefore leaves the overlay, and the overlay also freezes the game's autosave timer. `app.saveGame` writes and clears the same flag, which is why releasing the game's command after it asserted (section 9).

Fix (default off): `game_autosave_hook=1` with `autosave=1` on both peers. The entry of `AutoSave` is hooked (target resolved at runtime, exactly one candidate per step, fail-closed); while a session intercepts commands with synchronised saves, the detour queues the request as a synchronised autosave and returns without the original, so no game opens its dialog or sends `GameSave`. The host orders the save for every peer at the game's own interval; the host's timer of section 9 stays as a safety net. The experiment `autosave_client_release=1` (D-155, releasing the client's command) was removed before any game run.
