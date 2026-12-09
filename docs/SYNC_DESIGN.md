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

Lane to `sum_id` w istniejącym `STATE_SUM` (bez zmiany formatu): 1 finanse, 2 encje, 3 tick symulacji (jak w `PROTOCOL.md` §3.3), 4 pojazdy, 5 linie, 6 budowa, 7 Lua; 0x100 `exec_digest` dodaje sterownik. Linie świata (1 salda, 8 krawędzie, 9 węzły) czyta strona Lua tylko przy spauzowanej, ustabilizowanej grze i bez nich w pozostałych tickach (`kSumUnsampled`): `docs/WORLD_SUMS.md`, D-111. `IStateSampler` zwraca lane po `Tick`; `DesyncDetector` wskazuje pierwszy rozbieżny `sum_id`, który trafia do `Halted.lane` i zrzutu. **[DO WERYFIKACJI]**: skąd brać poszczególne sumy z API Lua (poza licznikami `GameTime` nic nie sprawdzono; saldo wymaga zwykłej gry).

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

## 11. Wpięcie w `mf3_bridge.dll`, etap A (stan: kod gotowy, testy w CI, **nie sprawdzone w grze**)

Podstawa: `docs/re_notes/sync_spike_40444.md` (PR 12). Przełącznik w `mf3\config.txt`, **domyślnie wyłączony**: `sync=loopback|host|join` (inne wartości i brak klucza = wyłączone). Zmienna środowiska `MF3_CONFIG=<pełna ścieżka pliku>` zastępuje `config.txt` dla jednego procesu (dwie instancje dzielą `%APPDATA%`, a potrzebują różnych trybów). Dodatkowe klucze: `sync_address` (join, domyślnie `127.0.0.1`), `sync_port` (27150), `sync_intercept=1` (host/join), `sync_steps_per_tick` (1), `sync_input_delay` (2).

### 11.1. Co jest zrobione

| Element | Gdzie | Uwagi |
| :--- | :--- | :--- |
| Detour `CommandList::Add` (SafetyHook `InlineHook`) | `game_bridge/src/sync_hook.cpp` | sygnatura `(list, wynik, Command, std::function, weak_ptr*)`; `Suppress` zwraca puste `*rdx` (null, bezpieczne dla 45 callerów). Cel z `resolve_command_list_add`, fail-closed: tylko build 40444 (odcisk PE), licznik `GameTime` musi być publikowany |
| Odroczenie `Add` | `deferred_add.{hpp,cpp}` | `DeferredStore::take` przenosi bitowo `Command` (0x38 B), `std::function` (0x40 B, poprawka wskaźnika implementacji dla małych funktorów) i `weak_ptr<CmdProgress>`, zeruje źródła; `release` woła oryginalny `Add` (trampolina) na wątku UI w ticku z bundla |
| Klasyfikator źródła | `UiThreadClassifier` | komenda z wątku UI = gracz; inny wątek = nie gracz (przechodzi do gry, licznik `other_thread`). Wątek UI = wątek największego widocznego okna procesu; do czasu ustalenia każda komenda to gracz |
| Pętla na wątku UI | `sync_hook.cpp` | `SetWindowsHookEx(WH_GETMESSAGE)` na wątku UI + wątek pomocniczy budzący go `PostThreadMessage(WM_NULL)` co 10 ms (zlewane). `SyncDriver::pump` i `ReplayScope` działają na wątku UI, tam gdzie wolno wołać `Add` |
| Enkoder | `NativeCommandEncoder` | `Strict`: tylko typ 17 (`speedup` jako `int32` @0, potwierdzone w grze) → `EncodedSpeed` → `SIM_CONTROL_REQ`; inne typy odrzucone (`EncodeFailed`: wstrzymane i zgłoszone, nigdy wykonane lokalnie). `Opaque` (loopback): każda komenda odroczona, na drut idzie bilet `{typ, token}` |
| Wykonawca | `DeferredExecutor` | własna komenda: `release(token)`; cudza: błąd (wchodzi do `exec_digest`, więc kończy się wykrytym desyncem, nie po cichu) |
| Zegar | `GameClock` | patrz 11.3 |
| Licznik `updateCount` | `command_log.cpp` | wątek symulacji publikuje licznik przy każdym `Update` (atomik), UI go czyta; ta sama maszyneria co reseed (`activate_game_time_counter`, bez zapisów do gry). `sync≠off` wyłącza logger `Add` (`log_commands` ignorowane: detour sync jest jedynym hookiem na `Add`; statystyki w `bridge.log` co 30 s) |
| Runtime | `sync_runtime.{hpp,cpp}` | `WaitingForWorld` → `Connecting` → `Running` → `Stopped` (bramka wraca do pass-through, oczekujące komendy są wykonywane w grze albo odrzucane, gdy świata już nie ma; gra idzie dalej jak single player). Świat uznaje za gotowy `WorldStartGate`: wywołania `Update` przez 1 s bez przerwy dłuższej niż 1 s. Jeden wczytany świat = najwyżej jedna sesja: `Stopped` trwa, aż ten świat zniknie i ruszy następny, wtedy cykl zaczyna się od zera (D-85). Bez heartbeatu `Update` `Stopped` jest końcowy. Szczegóły i wyniki z gry: `docs/re_notes/session_lifecycle_40444.md` |

### 11.2. Tryby

- `loopback`: jedna instancja, sesja tylko z lokalnym graczem. **Każda** komenda gracza przechodzi pełną drogę (wstrzymanie, sekwencer hosta, bundle, wykonanie odroczone), opóźniona o `input_delay` ticków (domyślnie 2 × 200 ms). Sprawdza detour i odroczenie bez drugiej gry; gra jest w pełni grywalna (także pauza i prędkość: to zwykłe komendy).
- `host` / `join` bez `sync_intercept`: **sesja cieniowa**. Ticki, sumy (`sim_tick`, `exec_digest`), rejestrator; bramka w pass-through, komendy graczy wykonują się od razu. Mierzy mapowanie ticków na `updateCount` i zgodność dwóch instancji, nic nie zmienia w grze. Hashe handshake'u (zapis, hooki, mody) **nie są liczone** (zera po obu stronach; brak SHA-256 w moście): tylko sesje testowe.
- `host` / `join` z `sync_intercept=1`: gracz jest przechwytywany; działa tylko prędkość/pauza (`SIM_CONTROL_REQ`), reszta jest wstrzymywana i zgłaszana w logu, dopóki nie ma mostu do kodeka (11.5). Gra nie wykonuje prędkości z sesji (11.5).

Host czeka na jednego klienta (`max_clients = 1`), potem `begin()`; brak hot-join (v1).

### 11.3. Pauza, tick i `updateCount` (uwaga z przeglądu, przyjęta)

Tick lockstepu **nie jest** licznikiem gry. `GameTime.updateCount` w pauzie stoi, a ticki lecą dalej (5 Hz, `PROTOCOL.md`), więc:

- komendy z bundla ticku w pauzie wykonują się od razu na początku ticku, w kolejności sekwencera (zakupy, edycja linii, budowa w pauzie; kolejność przydziału encji wynika z kolejności bundla, a nie z licznika gry). Nie ma osobnego licznika `pause_seq`: bundle ticku w pauzie robi to samo;
- mapowanie tick → `updateCount` obowiązuje tylko poza pauzą: `GameClock::begin_steps` jest wołane tylko dla ticków z `steps > 0`; każdy taki tick oczekuje o `steps` więcej aktualizacji, a zegar zapisuje dryf (licznik rzeczywisty − oczekiwany) i loguje go co 25 ticków (`tickmap ...` w `bridge.log`). Dryf kalibruje `steps_per_tick_1x` (domyślnie 1: ok. 5 aktualizacji/s przy 1x w pomiarze spike'u, **do potwierdzenia**);
- gra **nie jest** zamrażana ani krokowana przez mf3 (swobodny bieg): `steps_finished()` jest zawsze prawdą, tick nie czeka na grę (inaczej pauza gracza zakleszczyłaby sesję: ticki stałyby czekając na licznik, który w pauzie nie rośnie). Suma `sim_tick` to zatem liczba aktualizacji zamówionych przez sesję (taka sama u wszystkich z konstrukcji), a nie licznik rzeczywisty.
- licznik cofnięty (wczytano inny zapis) kończy sesję (`world changed`). Kończy ją też cisza `Update` przez 3 s (wyjście do menu albo wczytywanie świata, PR 29). Przeładowanie z krótszą przerwą i z licznikiem nie mniejszym niż przed nim nadal **nie byłoby** wykryte (otwarte; docelowo sygnał z wczytania świata).

Testy: `tests/bridge/test_sync_runtime.cpp` (`pause: ticks go on...`), `test_sync_ports.cpp` (zegar).

### 11.4. Callback narzędzia budowy (uwaga z przeglądu, przyjęta)

- **Narzędzie zamknięte lub zmienione między akcją a ticku:** `release` sprawdza licznik użyć bloku kontrolnego `weak_ptr<CmdProgress>` (MSVC: `_Uses` @+8). Wygasły = callback **nie jest wołany** (pusta `std::function`, `Add` obsługuje to jako brak callbacku), komenda wykonuje się, bo inni gracze ją wykonują. Pusty `weak_ptr` (brak bloku) to nie wygaśnięcie. Wyciek stanu lambdy w takim przypadku jest zamierzony (nie wołamy jej destruktora). **Założenie niezweryfikowane:** że `weak_ptr<CmdProgress>` rzeczywiście ginie razem z narzędziem, które czeka na wynik (spike §3.3 nie ustalił, co chroni callback).
- **Komenda odrzucona** (host odmówił, błąd lokalny): zdarzenie `CommandRejected` → `release_failed`: zepsuta zostaje rewizja pierwszej encji w wektorze rewizji (`Command` +8, element 16 B), więc dispatcher gry widzi niezgodność rewizji, nie wykonuje komendy i zgłasza `success = 0` do callbacku (spike `command_layer_40444.md` §2, **[STAT]**, niezweryfikowane w grze). Komenda bez encji nie ma rewizji do zepsucia: jest porzucana, callback nie jest wołany (narzędzie może zostać w oczekiwaniu; potrzebne RE: gdzie narzędzie ustawia `+0x9e0`).
- **Odrzucenie dopiero w `exec_tick`** (kolizja z budową drugiego gracza): komenda wykonuje się u wszystkich i u wszystkich kończy porażką po stronie gry (niezgodność rewizji lub kolizja w `Proposal`); `success = 0` trafia do callbacku z gry, bez udziału mf3.
- Własność argumentów: zakładamy konwencję MSVC „wołany niszczy argumenty przekazane przez wartość" (spike §3.1). Gdyby było inaczej, wykonana komenda zostawia wyciek; nic nie jest niszczone dwa razy (źródła są wyzerowane). Wynik `Add` (wskaźnik na licznikowany blok 16 B) jest porzucany bez destruktora: mały wyciek na komendę z callbackiem.

### 11.5. Czego nie ma (potrzebne ze spike'u, zatrzymano się zgodnie z `AGENTS.md` §2.2)

1. **Most C++ ↔ Lua** (kodek `mod/mf3_codec` działa na obiektach Lua, hook widzi natywny `Command`): bez niego nie da się zakodować komend innych niż typ 17 do wysłania ani odtworzyć komendy innego gracza (`DeferredExecutor` odmawia). Potrzebne: `lua_State` stanu GUI i silnika, adresy `luaL_loadbufferx`/`lua_pcallk`/`lua_getglobal`/`lua_pushlstring` (kotwice stringów do ustalenia w Ghidrze) albo inny kanał (np. pliki `saveUserdata`/`loadUserdata`).
2. **Zamrażanie i krokowanie symulacji** (`IGameControl.freeze/begin_steps` naprawdę): kandydat to komenda `GamePerformSimulationSteps` (typ 57) + pauza `GameSetSpeed(0)`, ale wymaga natywnego zbudowania `Command` (alokator gry dla `unique_ptr<variant>`) albo mostu z punktu 1. Alternatywa: blokada wątku symulacji w `GameScriptSystem::Update` na budżecie kroków; wymaga ustalenia kolejności dispatchera komend względem `Update` i momentu `Swap` bufora komend (wątek UI) względem ticku.
3. **Zastosowanie prędkości/pauzy sesji w grze** (`show_sim_state` tylko loguje): ten sam brak konstruktora `Command`/mostu.
4. **Sygnał wczytania świata** (dziś: licznik cofnięty i heartbeat `Update`: cisza kończy sesję, równe wywołania przez 1 s zaczynają następną; to wnioskowanie z częstości, nie sygnał gry, `docs/re_notes/session_lifecycle_40444.md`).
5. **Hashe handshake'u** (SHA-256 zapisu przez BCrypt, hash hooków, hash modów).
6. Z przeglądu zewnętrznego (poza zakresem tego etapu, **otwarte**): (a) 12 z 63 typów komend jest poza kodekiem (`CMD_CODEC.md` §4–5: `GameSave`, `WorldBuildProposal`, część typów skryptowych/edytora) — przed pełnym testem trzeba sprawdzić w logu z gry (`log_commands=1` w jednym przebiegu), czy gracz w podstawowej rozgrywce nie wysyła żadnego z nich poza `Proposal`/`SimpleProposal` (finanse, tabor, stacje); (b) pula wątków skryptów Lua (10 wątków w pomiarze, `command_layer_40444.md` §5, §7): po podmianie `os.time/clock/date` i przechwycie `sendScriptEvent` sprawdzić przy cięższych modach, czy kolejność efektów skryptów jest zdeterminowana; FeverLink3 wymusza jednego workera (idea z zewnątrz, nie kopiujemy kodu).

### 11.6. Wątki

Detour wywołuje bramkę na wątku, który woła `Add` (UI). Runtime, sesja i `SyncDriver` żyją na wątku UI (pętla z 11.1); jedyne wejście z innych wątków to bramka i sklep odroczeń (mutexy). Wątek pomocniczy tylko budzi wątek UI i raz szuka okna gry. Jeśli okno gry nie zostanie znalezione, pętla nie startuje, sesja się nie zaczyna, a detour przepuszcza wszystko.

### 11.7. Czarna skrzynka na dysku (`flight_dump`)

Bez zapisu `FlightRecorder` na dysk `tools/mf3_logdiff` nie widzi sum stanu (`docs/LOGDIFF.md` §4 pkt 1). Zapis robi `FlightDumper` (`game_bridge/src/flight_dump.cpp`, przenośny, dysk za `IFileSink`):

- **Pliki** w `%APPDATA%\Transport Fever 3\mf3\`: `flight_<pid>_s<N>.mf3l` (`FlightRecorder::serialize()`, MF3L v1) i `flight_<pid>_s<N>.txt` (`format_text()`). `<pid>` w nazwie, bo dwie instancje dzielą katalog; `<N>` to numer sesji w procesie (1 dla pierwszej, `SyncRuntime::rearm()` zwiększa go o 1, czyli tam, gdzie D-85 uzbraja nową sesję po zmianie świata). Rejestrator trzyma wszystko (pojemność 0), więc plik obejmuje całą sesję. Następna sesja w tym samym procesie (D-85) pisze do własnych plików (`_s2`, `_s3`, ...) i nie rusza plików poprzedniej; wpis w `bridge.log` niesie numer (`sync: flight record written (<powód>): flight_<pid>_s<N>.mf3l, session=<N>, ticks=...`), więc log da się dopasować do pliku. Zapisy kolejnych sesji, które wypadają blisko siebie, nie zastępują się nawzajem (kolejka zadań `FlightDumper` trzyma najwyżej jedno zadanie na sesję).
- **Kiedy:** (1) przy końcu sesji, czyli w `SyncRuntime::stop()`: tamtędy przechodzi `Halted` po desyncu, utrata połączenia, zmiana świata i ręczny stop; (2) okresowo, co `flight_dump_every_ticks` ticków (domyślnie 300 = minuta przy 5 Hz), żeby crash zostawił plik; (3) przy zamknięciu gry: hak `WH_GETMESSAGE` na wątku UI widzi `WM_QUIT` / `WM_CLOSE` i woła `SyncRuntime::dump_flight_now` (zapis na tym wątku, bo proces nie poczeka na wątek roboczy). **Nie w `DllMain`**: tam jest loader lock, a CRT i inne moduły mogą być już zwolnione. Ten sam stan nie jest zapisywany drugi raz. Czy gra przepuszcza `WM_QUIT`/`WM_CLOSE` przez swoją pętlę komunikatów, nie jest sprawdzone w grze; zapis okresowy jest siatką bezpieczeństwa (najwyżej minuta ticków mniej).
- **Wątki:** wątek UI w `stop()` tylko kopiuje rejestrator do pamięci (`submit`); serializację i zapis robi własny wątek `FlightDumper`, więc gra nie czeka na dysk. Zapis przy zamknięciu gry (`write_now`) idzie na wątku UI i rezygnuje, gdy blokada zapisu jest zajęta, zamiast czekać. Koszt okresowego zapisu na wątku UI to kopia rejestratora w pamięci (pojemność 0: cała sesja, rośnie liniowo z długością gry; przy wielogodzinnych sesjach do rozważenia pierścień albo przyrostowy zapis).
- **Atomowość:** zapis do `<plik>.tmp` + `MoveFileEx(REPLACE_EXISTING)`; przerwanie w środku nie zostawia połowy pliku.
- **Błędy:** brak `%APPDATA%`, błąd dysku albo rekord za duży na format (`serialize` → `TooLarge`; wtedy powstaje tylko `.txt`) trafiają do `bridge.log` (`sync: flight record written ... INCOMPLETE`) i do liczników; gra idzie dalej.
- **Granice:** crash między zapisami gubi do jednej minuty ticków. Sumy `sim_tick` to dziś liczba zamówionych kroków (`LOGDIFF.md` §4 pkt 2), prawdziwe sumy stanu czekają na `IStateSampler`. **Nie sprawdzone w grze** (część Windows: kompilacja sprawdzona mingw, logika w testach `test_flight_dump.cpp`).

### 11.8. Most C++ ↔ Lua (`lua_bridge=1`, `mod/mf3_bridge/`)

Rozwiązuje pkt 1 z §11.5 dla komend `api.cmd` obsługiwanych przez `mod/mf3_codec` bez zgadywania sygnatur `lua_*` ani używania plików na dysku:

- **Kanał IPC bez kolizji z PR #19 i resynkiem:** wykorzystuje już rozwiązane w `os_hooks.cpp` (PR #19, `resolve_os_time_targets`) wywołanie wrappera `getenv` wewnątrz `os.getenv` (dostępne w każdym stanie Lua: React GUI, `guiUpdateScript` i `updateScript`, `docs/spike_40444.md` §3 `[GRA]`). `os_hooks.cpp` utrzymuje **jeden** współdzielony `LuaIpcDispatcher` (`register_os_getenv_ipc_route` / `unregister_os_getenv_ipc_route`), więc trasy `cmd.` (`lua_bridge=1`) i `resync.` (`resync_provider=1`) dzielą ten sam pojedynczy `MidHook` na `os.getenv`, a pozostałe klucze (`PATH`, `USERNAME`, …) przechodzą bez zmian do polityki PR #19 (`nil` w callbackach przy `reseed=1`, oryginał CRT poza nimi). Przy `reseed=0` instalowany jest wyłącznie współdzielony hook `os.getenv` (`activate_os_getenv_ipc`), fail-closed.
- **Nadawca (`mod/mf3_bridge/content/mf3_ui_wrap.lua` → `NativeCommandEncoder`):** owija wywoływalne tabele `api.cmd.make*Cmd` (tagowanie w słabej tabeli `{__mode="k"}`, z pominięciem `GameSetSpeed` 17 i `ScriptingSendEvent` z `id=="mf3_ui"` wg D-44) oraz `api.cmd.sendCommand`. Przed wywołaniem oryginału koduje komendę przez `mf3_codec.encode` i wywołuje `mf3_native.stage_cmd(type_id, bytes)` (po powrocie zawsze `clear_stage()`). Synchroniczny `CommandList::Add` na wątku UI pobiera bufor per wątek (`LuaBridge::take_staged_cmd`; dopasowanie do wątku jest **[HIPOTEZA]** dla typu 52: zdarzenie GUI `builder.proposal*` i `Add` mogą być na różnych wątkach, więc `stage_match=latest` w `config.txt` bierze najnowszy etap tego samego typu z dowolnego wątku, młodszy niż `stage_ttl_ms`, jednorazowo, a starsze etapy tego typu odrzuca; domyślnie `thread`, D-82; diagnostyka: linia `lua bridge stage:` w `bridge.log` z `tid` i odciskiem FNV-1a etapu i pobrania), odracza natywny `Command` + callback w `DeferredStore` (D-42) i wysyła `CmdKind::ApiCmd` po TCP. Komendy bez etapu (np. budowa dróg typ 52) nadal kończą fail-closed (`EncodeFailed`).
- **Odbiorca (`HybridCommandExecutor` → `LuaBridge` → `mod/mf3_bridge/content/mf3_replay.lua`):** `HybridCommandExecutor` (`sync/include/mf3/sync/lua_replay.hpp`) sprawdza nagłówek `ApiCmd` (`core/include/mf3/core/cmd/api_cmd.hpp`: `ver=1`, `type_id <= 62`, `<= MAX_CMD_DATA`) i kolejkuje `ReplayJob` w `LuaBridge`. Skrypt silnika `updateScript` (`role="sim"`) odpytuje `mf3_native.poll_replay("sim")`, woła `mf3_codec.replay(api, bytes, {api=api})` (w silniku omija `Add`) i potwierdza `ack_replay`. W pauzie (gdy `updateScript` stoi) `LuaBridge::set_paused(true)` odblokowuje odczyt dla `guiUpdateScript` (`role="gui"`), które wchodzi na swoim wątku w `mf3::sync::ReplayScope` (`begin_replay_scope`/`end_replay_scope`), dzięki czemu `CommandGate` przepuszcza odtwarzaną komendę przez `Add` bez zapętlenia. Jeśli `end_replay_scope()` zwróci błąd lub rzuci wyjątek, `mf3_replay` wymusza zamknięcie zakresu (`reset_replay_scope()` → `cmd.replay_scope:reset`), loguje `FAIL-CLOSED` i wyłącza dalsze odtwarzanie, aby lokalne komendy gracza nigdy nie omijały `CommandGate`. Wpisy `in_flight_` bez `cmd.ack` po `in_flight_timeout_ms` (domyślnie 10 s) są automatycznie usuwane z zapisem wyniku `ack_timeout` (późny ack dostaje `ERR:timed_out`), a `mf3_replay` ponawia przejściowe błędy `ack_replay` w ograniczonej kolejce `pending_acks`, więc kolejka nie staje po 64 zadaniach.
- **Kontrakt:** `mod/tealdef/mf3_native.d.tl`, domyślnie wyłączone (`lua_bridge=1` w `mf3\config.txt`), sprawdzenie `wire.selftest()` + `schema.fingerprint()` fail-closed. **[DO WERYFIKACJI W GRZE, build 40444 GOG]:** ścieżka `filePath` zasobu `mf3_ui_wrap.res.lua` (`react-replacement-config`), wywołanie `mf3_codec.replay` w stanie silnika i GUI w pauzie, koegzystencja z `reseed=1` i `resync_provider=1`.

