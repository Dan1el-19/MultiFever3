# Zszycie gry z siecią lockstep (`sync/`)

Status: projekt + implementacja części testowalnej bez gry (`sync/`, `tests/sync/`). Wszystko, co dotyka gry, jest za interfejsami z `sync/include/mf3/sync/ports.hpp` i oznaczone **[DO WERYFIKACJI]**. Protokół i `net/` bez zmian.

## 1. Zasada

Komenda gracza **nigdy nie wykonuje się w chwili akcji**. Hook na `CommandList::Add` ją wstrzymuje, koduje i wysyła (`CMD_SUBMIT`); wykonuje się u wszystkich (nadawca też) dopiero z `TICK_BUNDLE`, na początku `target_tick`, w kolejności z bundla. Pauza i prędkość idą przez `SIM_CONTROL_REQ`. `input_delay` stały w v1.

```text
gracz ─► Add (hook) ─► CommandGate ─► kolejka ─► SyncDriver ─► LockstepHost/Client ─► sieć
                          │ Suppress                              │
                          ▼                                       ▼
                   (gra nic nie robi)                  TICK_BUNDLE (u wszystkich)
                                                                  │
   ICommandExecutor ◄── SyncDriver ──► IGameControl (freeze, kroki) ──► sumy (lane) ──► STATE_SUM
```

## 2. Moduły (`sync/`, `mf3_sync`, przenośne C++23, zależy od `core/`, `net/`, `mf3_resolver`)

| Plik | Rola |
| :--- | :--- |
| `ports.hpp` | interfejsy do strony gry: `ICommandEncoder`, `ICommandExecutor`, `IGameControl`, `IStateSampler`, `IOriginClassifier`; identyfikatory lane sum |
| `command_gate.hpp` | `CommandGate`: werdykt `PassToGame` / `Suppress`, ograniczona kolejka (wielowątkowa), `ReplayScope`, diagnostyka odrzuceń |
| `sim_control.hpp` | `GameSetSpeed(speedup)` → pauza / prędkość 1, 2, 4 (inne = odrzucone z diagnostyką) |
| `tick_pacing.hpp` | `steps_for_tick` (ile kroków gry na tick), `TickTimer` (rytm ticków hosta, 5 Hz) |
| `sync_driver.hpp` | `SyncDriver`: pętla `pump()`; jeden kod dla hosta, klienta i replayu |
| `peer_ports.hpp` | `HostPort`, `ClientPort` (opakowują `LockstepHost`/`LockstepClient` bez zmian w `net/`), `ReplayPort` |
| `flight_recorder.hpp` | czarna skrzynka (pierścień N ticków) i pełny log (capacity 0): serializacja binarna `MF3L`, zrzut tekstowy |

## 3. Wstrzymanie natychmiastowego wykonania

Detour `CommandList::Add` woła `gate.on_add(call, read)`. `Suppress` = detour **nie woła oryginału**. `Add` ma 5 argumentów (`rcx` lista, `rdx` bufor wyniku, `r8` `Command&`, `r9` callback, stos: `weak_ptr<CmdProgress>*`; `command_layer_40444.md` §1), więc przy `Suppress` detour musi zwrócić poprawny wynik w `rdx`. Zakodowanie odbywa się **w hooku, na wątku gry**: `Command&` żyje tylko do końca wywołania.

**[DO WERYFIKACJI, wymaga RE]**
1. Co `Add` zwraca przez `rdx` (prawdopodobnie `boost::signals2::connection`) i czy pusty/zerowy obiekt jest bezpieczny dla wołających. Plan awaryjny: wołać oryginał na komendzie, a z listy usunąć dodany element (wymaga układu `CommandList`).
2. Callback (`r9`) i `weak_ptr<CmdProgress>` wstrzymanej komendy: narzędzia budowy mogą na nie czekać. Wstrzymany callback/progress trzeba zachować i wywołać przy wykonaniu u nadawcy; stąd `local_token` w `EncodedCommand` (wraca w `ExecContext` tylko u nadawcy). Format tokenu i wywołanie to sprawa mostka Lua/C++.
3. Czy wątek wołający `Add` ma dostęp do stanu Lua potrzebnego kodekowi (`mod/mf3_codec`). Dla `sendCommand` z GUI wywołanie biegnie w stanie GUI, więc jest to prawdopodobne.

Fail-closed: w trybie `Intercept` komenda gracza, której nie da się zakodować (nieobsługiwany typ, limit kodeka, wyjątek, pełna kolejka, nieznany typ), jest **wstrzymana i zgłoszona** (`CommandDropped`), nigdy wykonana lokalnie.

## 4. Skąd pochodzi komenda (decyzje koordynatora 1 i 2)

- Zaobserwowane w grze: komendy `sendCommand` ze skryptów silnika (`update`/`handleEvent`) **omijają** `Add` i wykonują się natychmiast (`command_layer_40444.md` §1). Przez `Add` idą: narzędzia z C++ (Bulldozer, StreetBuilder, ConstructionBuilder, StreetTerminalBuilder) i `sendCommand` z GUI. Skrypty silnika wykonują się deterministycznie u wszystkich, więc nie idą siecią.
- Zabezpieczenie na wypadek, gdyby jakiś kod symulacji jednak wołał `Add`: `IOriginClassifier` (`Origin::Player` / `Simulation`). Komenda `Simulation` przechodzi do gry bez wysyłania. Zalecana implementacja: wątek (zbiór wątków UI/GUI = gracz, reszta = symulacja) i/lub adres powrotu (`AddCall::return_address`). **[DO WERYFIKACJI]**: `log_commands=1` w `mf3\config.txt` zapisuje wątek i callera każdej komendy; jeden przebieg z budową, zakupem, pauzą i wczytaniem gry pokaże, czy kiedykolwiek wołają `Add` wątki inne niż UI.
- `ReplayScope` (thread_local) przepuszcza wszystko, co samo odtwarzanie komendy wywoła przez hook (replay `sendCommand` w stanie GUI wchodzi do `Add` synchronnie). Replay w stanie silnika wykonuje się natychmiast i `Add` omija; to jest preferowana droga (wykonanie w ustalonym miejscu ticka). **[DO WERYFIKACJI]**: z którego wątku/kontekstu wolno wołać `api.cmd.sendCommand` w trakcie ticka.
- Drugi punkt wejścia: `sendScriptEvent`. `ScriptingSendEvent` (wariant 27) został zaobserwowany na `Add` (zdarzenia GUI→silnik z `sendCommand`). Jeśli `sendScriptEvent` z GUI ma własną ścieżkę poza `Add`, ten sam werdykt zapewnia `gate.intercept(EntryPoint::ScriptEvent, ...)`; ładunek idzie tym samym kodekiem (typ 27, `cmd_kind = ApiCmd`), bez zmian protokołu. Rozstrzygnięcie wymaga logu z gry (patrz wyżej).
- `WorldBuildProposal` (52): koder za `ICommandEncoder` (`NativeCmd`), niezweryfikowany. Sterownik nie wie nic o jego formacie.

## 5. Tick a zegar gry

`Tick` to licznik rund sesji, nie licznik gry (`NET_DESIGN.md` §0). Przyjęty model: **gra jest zamrożona przez mf3**; w każdym ticku (1) wykonują się komendy z bundla, (2) gra dostaje dokładnie `steps_for_tick` aktualizacji, (3) zamrożenie, (4) tick zakończony (sumy). `steps_for_tick = paused ? 0 : steps_per_tick_1x * speed`; w pauzie ticki trwają (komendy w pauzie wykonują się na ticku bez kroków, 5 Hz), ale gra nie krokuje. Host emituje ticki z rytmem `TickTimer` (`tick_rate_hz`), ograniczony przez `HostPacer`; klient bierze bundle od razu po zakończeniu poprzedniego ticku (do `max_ticks_per_pump` na wywołanie).

**[DO WERYFIKACJI]**: czy da się zamrozić symulację i dać dokładnie N kroków oficjalnym API (kandydaci: `GamePerformSimulationSteps`/`makeGamePerformSimulationStepsCmd` jako komenda debug, pauza przez `GameSetSpeed(0)`, licznik `GameTime.updateCount`, który w pauzie stoi, a `tickCount` rośnie, `spike_40444.md` §6); `steps_per_tick_1x` do skalibrowania; zachowanie wykonania komend w pauzie (`NET_DESIGN.md` §0). Licznik `updateCount` i `world_nonce` robi równoległy wątek reseedu; sterownik tylko przez `IGameControl`.

`TICK_DONE` klient wysyła w `consume_next_tick()` na **początku** ticku (nie po jego krokach), więc `HostPacer` widzi klienta o jeden tick do przodu. Akceptowalne w v1; patrz prompt dla `net/` w §9.

## 6. Wykonanie i tokeny

`SyncDriver` wykonuje komendy bundla w kolejności z bundla przez `ICommandExecutor::execute` (w `ReplayScope`). Własne komendy rozpoznaje po `client_id`; token pasuje po `client_seq` (klient) albo po kolejności (host, którego `client_seq` jest wewnętrzny). Odrzucenie przez hosta (`CMD_ACK`) i błędy lokalne wracają jako `CommandRejected` (UI: "akcja odrzucona", także przy pauzie/prędkości bez uprawnień). Błąd wykonania (`ExecFailed`) nie zatrzymuje sesji, ale wchodzi do skrótu `exec_digest` (lane 0x100: tick, klient, seq, powodzenie, hash danych, pauza/prędkość), więc błąd tylko u jednego gracza kończy się wykrytym desyncem.

## 7. Sumy per podsystem i czarna skrzynka (decyzja 3)

Lane to `sum_id` w istniejącym `STATE_SUM` (bez zmiany formatu): 1 finanse, 2 encje, 3 tick symulacji (jak w `PROTOCOL.md` §3.3), 4 pojazdy, 5 linie, 6 budowa, 7 Lua; 0x100 `exec_digest` dodaje sterownik. `IStateSampler` zwraca lane po `Tick`; `DesyncDetector` wskazuje pierwszy rozbieżny `sum_id`, który trafia do `Halted.lane` i zrzutu. **[DO WERYFIKACJI]**: skąd brać poszczególne sumy z API Lua (poza licznikami `GameTime` nic nie sprawdzono; saldo wymaga zwykłej gry).

`FlightRecorder(capacity N)` trzyma ostatnie N ticków (bundle + sumy). Przy `Halted` właściciel zapisuje `serialize()` (do ponownego odtworzenia) i `format_text()` (do zgłoszenia błędu) w `%APPDATA%\Transport Fever 3\mf3\`. Komendy w zrzucie tekstowym to długość i FNV-1a danych.

## 8. Testy na jednej maszynie (ograniczenie: jeden komputer)

1. **Nagraj / odtwórz.** Sesja (także hosta samego) zapisuje pełny log (`FlightRecorder` z capacity 0) z sumami co `state_sum_interval_ticks`. `ReplayPort` odtwarza go na **tym samym zapisie** przez ten sam `SyncDriver`; rozbieżność sumy zatrzymuje z lane i tickiem. Sprawdza determinizm gry względem samej siebie (seed `makeseed`/reseed, kolejność wykonania, kroki), nie różnice między CPU. W testach (`test_sync_driver.cpp`): odtworzenie odtwarza świat co do sumy, a wymuszone odchylenie zostaje wykryte.
2. **Dwie instancje przez localhost**, jeśli TF3 da się uruchomić dwa razy **[DO WERYFIKACJI]** (mutex/blokada instancji, wspólny katalog użytkownika `%APPDATA%\Transport Fever 3`, konflikt zapisów, GPU/okno). `TcpStream` na `127.0.0.1` jest gotowy w `net/`.
3. Test na dwóch różnych CPU (dryf zmiennoprzecinkowy) dopiero na końcu v1.

W CI: `mf3_sync_tests` (31 przypadków: gate, pacing, recorder, sterownik z dwoma peerami na `InMemoryNetwork` i fałszywą grą, replay).

## 9. Zmiany w `net/` (prompt dla zewnętrznego agenta; nic nie zmieniono)

Nie blokują zszycia; poprawiają dokładność.
1. `LockstepClient::consume_next_tick()` wysyła `TICK_DONE` przy pobraniu ticku. Prośba: rozdzielić na `peek_next_tick()` (bundle bez wysyłki) i `complete_tick()` (wysyła `TICK_DONE` po zakończeniu kroków gry); stare `consume_next_tick()` zostaje jako suma obu. Powód: `HostPacer` ma widzieć faktycznie ukończone ticki.
2. `LockstepHost::submit_local_command()` zwraca tylko tick, a `client_seq` hosta jest wewnętrzny. Prośba: zwracać `{scheduled_tick, client_seq}` (albo zdarzenie `HostCommandRejected`), żeby sterownik mógł jednoznacznie dopasować tokeny własnych komend hosta (dziś dopasowanie po kolejności).
3. `ClientCommandAcked` dochodzi jako zdarzenie po `poll()`; sterownik dopasowuje wykonanie po `client_seq`, więc kolejność nie szkodzi (bez zmian).

## 10. Kolejne kroki (wymagają Windows i gry)

1. Detour `Add` w `game_bridge` wołający `CommandGate` (domyślnie wyłączony, `config.txt`), z rozwiązaniem §3.1–3.2; log `thread`/`caller` z §4.
2. `ICommandEncoder` na `mod/mf3_codec` (most C++↔Lua) i `ICommandExecutor` w stanie silnika.
3. `IGameControl`: zamrożenie i `begin_steps(N)`; kalibracja `steps_per_tick_1x`.
4. `IStateSampler` z lane z API Lua.
5. Test: nagranie sesji i replay na tym samym zapisie; potem dwie instancje na localhost.
