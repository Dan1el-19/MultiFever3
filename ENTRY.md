# ENTRY.md: mapa projektu `MultiFever3`

Punkt wejścia dla agentów i ludzi. Stan: architektura v1 (uproszczone MVP). Moduły oznaczone *(planowane)* jeszcze nie istnieją w repo.

## 1. Kolejność czytania

0. `docs/STATUS.md`: **stan prac, postęp, otwarte PR, kolejność dalszych kroków do v1, zasady pracy.** Zacznij tutaj.
0a. `docs/DECISIONS.md`: rejestr decyzji (co, kiedy, dlaczego). `docs/testing/README.md`: plan testów w grze. `docs/HANDOFF.md`: historyczne pierwsze przekazanie (częściowo nieaktualne, patrz banner w pliku).
1. `AGENTS.md`: zakazy, clean-room, build.
2. Ten plik: znajdź zadanie w tabeli routingu (sekcja 4).
3. Specyfikacje: `docs/ARCHITECTURE.md` (decyzje, fazy), `docs/PROTOCOL.md` (ramki), `docs/SPIKE.md` (plan spike'a), `docs/spike_40444.md` (wyniki).

## 2. Mapa modułów

| Ścieżka | Rola | Dozwolone zależności | Weryfikacja |
| :--- | :--- | :--- | :--- |
| `core/` | `mf3_core`: czyste C++23, jedyny kanoniczny protokół i prymitywy lockstepu, patrz sekcja 2a | STL, `zstd` (BSD-3-Clause, prywatnie w `resync_codec.cpp`) | `ctest --preset linux-clang` (+ gcc, MSVC w CI) |
| `net/` | `mf3_net`: warstwa sieciowa nad `mf3::core` (`FramedConnection` z priorytetami `Control > Lockstep > Bulk` i pół-zamknięciem `shutdown_write` + drenaż EOF, `TcpStream`/`TcpListener` WinSock2/BSD z `TCP_NODELAY=1`, nieblokującym `connect` i dual-stack `[::]`, `InMemoryNetwork`/`InMemoryStream`, `LockstepHost`/`LockstepClient` z pełnym resyncem v1 `RESYNC_*` przez `ISaveProvider`, w tym wczytanie zapisu przez hosta `begin_host_load` i stan zatrzymania hosta `halted()` po końcowym błędzie resyncu, oraz faza lobby przed światem: `MOD_MANIFEST`/`MOD_SYNC_STATUS`/`LOBBY_START`, `set_mod_manifest`, `lobby_start`, D-114; stan lobby `LOBBY_STATE`/`LOBBY_READY`, `set_lobby_details`, `send_lobby_ready`, D-124; przesyłanie zapisu w lobby `LOBBY_SAVE_*` przez `ILobbySaveSource`/`ILobbySaveSink`, `request_lobby_save`, nadawca i odbiorca strumienia w `net/src/lobby_save_transfer.*`, D-128), niezależna od `mf3_bridge`. Decyzje: `docs/NET_DESIGN.md`, `docs/SAVE_PROVIDER.md` | `mf3_core`, STL, `ws2_32` (Windows) | `ctest -R "framed|memory_transport|peer_loop|resync|tcp|lobby"` (wszystkie presety CI) |
| `game_bridge/` | `mf3_resolver` (przenośny `symbol_resolver`, `lua_ipc` (m.in. trasa `auto.log:` dla sterownika `mf3_auto`: linia trafia do `bridge.log` z `pid`, nie liczy się do `route_count()`), `GameSaveProvider` + `SaveBridgeChannel` implementujące `ISaveProvider` z krokiem hosta B1), `mf3_activate` (hooki, fail-closed, `resync_bridge` z `BcryptSha256`), `mf3_bridge.dll`. Hook `makeseed`; logger komend na `CommandList::Add` (`mf3\commands.log`), logger skryptów, eksperymentalny reseed `math.random` (seed = nonce świata + `GameTime.updateCount` czytany z gry, bez licznika zastępczego; nonce ustawia sesja przez `set_reseed_world_nonce`) oraz `resync_provider=1` (`ISaveProvider` na współdzielonym IPC `os.getenv`, trasa `resync.`; linie diagnostyczne porażek i `resync_debug=1` zachowujące `.sav`: `docs/SAVE_PROVIDER.md` §5) są domyślnie wyłączone i włącza je `mf3\config.txt` (`log_commands=1`, `log_scripts=1`, `reseed=1`, `sync=loopback|host|join|menu`, `sync_*`, `lua_bridge=1`, `stage_match=thread|latest` i `stage_ttl_ms` (dopasowanie etapu komendy do `CommandList::Add`: domyślnie ten sam wątek, `latest` = najnowszy etap danego typu z dowolnego wątku, D-82), `build_preview_refuse=1` (odmowa budowy w podglądzie, trasa IPC `cmd.refuse`, `SessionGate` w `LuaBridge` publikowany przez `SyncRuntime`, D-94), `resync_provider=1`, `resync_debug=1` (odblokowuje `resync.force_desync`, D-75), `autosave=1`, `autosave_interval_min`, `auto_jobs=1` (skrzynka zadań automatu testów budowy: `auto_mailbox.hpp`, trasy IPC `cmd.auto_*`, D-122), `probe_alloc=1`, `probe_gametime=1`, `menu_tile=1`, `probe_menu=1`; brak lub błąd pliku = wyłączone). Za `menu_tile=1` / `probe_menu=1`: wstrzyknięcie jednolinijkowego prefiksu do `gui/menu/main_menu.tl` przez hook `lua_load` (`resolve_lua_load_targets`, `menu_tile.*` przenośne, `menu_tile_hook.*` Windows SafetyHook, D-109; `docs/re_notes/menu_lua_load_40444.md`, `docs/testing/menu_tile_probes.md`). Za `reseed=1`: deterministyczne `os.clock/time/date/getenv` w callbackach skryptów (`os_time.*` przenośne, `os_hooks.*` współdzielone ze wspólnym `LuaIpcDispatcher` dla tras `cmd.` i `resync.`, `resolve_os_time_targets`; `docs/re_notes/lua_os_time_40444.md`), wszystko albo nic z reseedem. Wpięcie `sync/` (`mf3_syncbridge`: `deferred_add`, `lua_bridge`, `sync_ports` z `WorldLifecycleMonitor` i `WorldStartGate`, `sync_runtime` (nowa sesja dla następnego świata, D-85; `docs/re_notes/session_lifecycle_40444.md`) + obsługa resync/auto-resync i `resync.trigger`/`resync.status`/`resync.force_desync` przez `SaveBridgeChannel`, `autosave_writer` (`SaveChannelAutosaveWriter`, autozapis P1 za `autosave=1`, D-84), `flight_dump`; Windows: `sync_hook`, detour `Add` + pętla na wątku UI + most C++ ↔ Lua za `lua_bridge=1`, `docs/SYNC_DESIGN.md` §11). Sondy tylko do obserwacji (`docs/testing/probes_alloc_gametime.md`): `probe_report.*` (przenośne: werdykt alokatora odpowiedzi IPC, statystyki `GameTimeChanged` vs `Update`), `alloc_probe.*` (Windows: trasa IPC `probe.` na `os.getenv` i bezpośrednie wywołanie wrappera `getenv`; mod `docs/testing/mods/mf3_allocprobe`), odczyty w hookach `GameTimeChanged` i `Update` w `command_log.cpp`. Kolektor manifestu modów i DLC (`mod_collect`, `mod_json`) podpięty do handshake'u przez `handshake_hashes.*` (rejestr hooków `note_active_hook`, `compute_handshake_hashes`, `AsyncHandshakeHashes` na wątku roboczym; klucze `sync_verify`, `sync_save`, `sync_mods`; D-83); indeks pakietów synchronizacji modów (`package_index`: skan w tym katalog Mod Hub, haszowanie w wątku roboczym) i strona mostu tras menu (`menu_mod_sync`: `lobby.hashes`, konwersje manifestu i statusu; `menu_ipc`: kodek tekstowy kanału menu, lustro `mf3_menu_ipc.lua`; `menu_routes`: router `lobby.*` i interfejs `IMenuLobbyNet` dla `net/`; `menu_lobby_net` w `mf3_syncbridge`: `NetMenuLobby`, implementacja `IMenuLobbyNet` nad fazą lobby `net/` z własnym wątkiem pompy w menu bez świata i transportem `ILobbyTransport` (TCP lub pamięć), D-124; `menu_lobby_service` w `mf3_syncbridge`: `MenuLobbyService` (indeks, `NetMenuLobby` i `MenuRoutes` razem, trasa `lobby.` na IPC `os.getenv` w trybie `sync=menu`); `lobby_save_files` w `mf3_syncbridge`: `FileLobbySaveSource` i `FolderLobbySaveSink` (zapis hosta czytany z folderu zapisów, zapis odebrany przez joina zapisywany obok, bez nadpisywania, D-129) oraz `menu_session.hpp` (`IMenuSessionSource`: przekazanie rozpoczętej sesji lobby do `SyncRuntime`, D-127); `package_index` liczy też `IndexStats`), przenośne, nieuruchomione w grze (`docs/MOD_SYNC.md` §8) i SHA-256 przez BCrypt (`bcrypt_sha256`, Windows) | `mf3_core`, `mf3_net` *(docelowo)*, Win32, SafetyHook, Zydis | `ctest` (resolver, provider i syncbridge wszędzie, aktywacja na Windows) + test w grze |
| `proxy/` | `version.dll`: ładuje `mf3_bridge.dll`, przekazuje eksporty do `version_chain.dll` obok siebie albo do systemowego | Win32 | `ctest` na Windows + start gry |
| `sync/` | `mf3_sync`: zszycie gra↔sieć (przenośne): `CommandGate` (werdykt hooka `Add`, kolejka), `SyncDriver` (pętla ticków, stan `Resyncing` z barierą `take_events() -> nonce -> observe()` przed `advance_tick()`, sumy per lane), `HybridCommandExecutor` / `IRemoteCommandQueue` (`lua_replay.hpp`: lokalne odroczenie + kolejka zdalnych `ApiCmd` do Lua), porty `HostPort`/`ClientPort` (opcjonalnie `resync_enabled`)/`ReplayPort`, `FlightRecorder` (czarna skrzynka i log do replayu), `AutosaveController` + `IAutosaveWriter` (`autosave.hpp`: zsynchronizowany autozapis P1, tick trzymany na czas zapisu; bramka: `SaveHandling`/`OutboundSave`, D-84). Interfejsy do strony gry w `ports.hpp`. Projekt: `docs/SYNC_DESIGN.md` | `mf3_core`, `mf3_net`, `mf3_resolver` | `mf3_sync_tests` (w `ctest`) |
| `mod/` | `mod/mf3_codec/` (Lua 5.2: `wire`, `schema` (z `disposition`: encode/local/debug/unsupported; typ 13 = `local`), `codec`, `proposal` (w tym `build_native_forms=1`, D-166: `createProposalRemove`, bezpośrednie `removedNodes`, log `rm_tool=`/`infos=`); tryb drzewa typu 52 za `build_wire=1` (D-113): `reflect` (pełny zrzut `__members` z cache klas, wektory po nazwie typu), `roles` (nazwy kandydatów jako zapas), `refs` (opisy referencji do istniejących encji, D-119), `money` (koszt budującego `mf3money` i księgowanie różnicy przy odtworzeniu, za `build_costs=1`, D-123), `tree` (binarne drzewo wartości + słownik napisów sesji), `build_wire` (sesja nadawcy/odbiorcy, pomiary); kodek komend `api.cmd` i `WorldBuildProposal`, `docs/CMD_CODEC.md`), `mod/mf3_bridge/` (`mf3_native` w tym `stage_preview`, `notify_world_exit`, `log_line` (diagnostyka do `bridge.log`, D-95), `refuse_state`, `trigger_resync`/`resync_status`/`force_desync`, `mf3_ui_wrap`, `mf3_build_capture` (za `build_preview_refuse=1` zwraca `errorMessages` z `gsGuiHandleEvent`, D-94; podglądy `builder.proposalCreate` przez `stage_preview`, D-117), `mf3_world_sums` (odczyt sum kont, krawędzi i węzłów dla `cmd.state_want`/`cmd.state_report`, D-112), `mf3_auto_agent` (wykonawca zadań budowy automatu testów w stanie GUI, za `auto_jobs=1`: plan miejsc, budowa i burzenie przez ścieżkę przechwytu, sondy, D-122), `mf3_replay`: przechwytywanie `api.cmd` oraz `builder.proposal*` przez `guiHandleEventScript` i odtwarzanie zdalnych komend przez kodek), `mod/mf3_resync/` (sterownik GUI `app.saveGame`/`app.loadGame` z potwierdzeniem stanu świata dla `GameSaveProvider`), `mod/tealdef/mf3_native.d.tl`. `mod/mf3_menu/` (warstwa Lua kafelka Multiplayer w menu głównym, D-105, szkielet; `docs/research/menu_lobby_lua.md`; biblioteka komponentów UI `mf3_menu_ui_theme/_model/_kit`, D-106, `docs/research/menu_ui_kit.md`; ekran wykrytych modów `mf3_menu_compat`, dane generowane przez `tools/gen_compat_data.py` z `docs/compat/compatibility.json`, D-110, `docs/COMPATIBILITY.md`). `mod/mf3_ui_probe/` (sonda frameworku UI gry: inwentarz runtime, galeria komponentów w menu i w grze, D-108; `docs/research/ui_framework_probe.md`). Planowane: UI przez `ModEntryPointExtension` | `base/tealdef`, `api/tealdef` | `lua5.2 tests/lua/run.lua` (kodek, proposal, most, resync), `tl check` + gra |
| `tests/` | testy Catch2: `core/`, `net/`, `bridge/` (syntetyczne obrazy PE), `proxy/` (Windows); `tests/lua/` (kodek komend, most, resync — własny runner) | `mf3_core`, `mf3_net`, Catch2 | `ctest` |
| `tools/` | `resolve_check` (resolver na pliku exe bez uruchamiania gry), `mf3_session_metrics.py` (Python: numbers per phase of two-instance runs from `bridge.log`), `mf3_logdiff` (Python: porównanie zapisów MF3L i logów dwóch instancji, wynik OK/DESYNC; `docs/LOGDIFF.md`), `mf3_v1_report.py` (Python: cztery liczby kryterium v1 z logów grupy `V1`, D-159; testy `python3 -I -m unittest discover -s tests/tools`), `mf3_dev.ps1` (instalacja DLL/modów, config, logi, start 1-2 instancji; `docs/MF3_DEV.md`), ``ui_inventory_static.py` (Python: statyczny inwentarz GUI gry z `gui.zip` i `api/tealdef`, tylko odczyt, test `tests/tools/test_ui_inventory_static.py`), `mf3_auto.ps1` + `auto/` (automatyczne testy w grze: orkiestrator, sterownik Lua `auto/driver/mf3_auto_driver.lua`, scenariusze `auto/scenarios/*.json`; `docs/testing/AUTOMATION.md`). `check_docs.py` (spójność dokumentów: odnośniki do plików, pliki `*.cpp` w tym pliku, unikalność D-xx; wyjątki w `check_docs_allow.txt`; job CI `docs`). Planowane: generator `target_table.gen.hpp` | Win32; Python 3, PowerShell, Ghidra | `python3 -I tools/check_docs.py`, `python3 -I -m unittest discover -s tests/tools` (`mf3_logdiff`, `check_docs`), `Invoke-Pester tests/powershell` (`mf3_dev`, `mf3_auto`, CI job `powershell`), reszta ręcznie na Windows |
| `docs/` | stan (`docs/STATUS.md`), decyzje (`docs/DECISIONS.md`), architektura, protokół, spike, notatki RE, plan testów w grze (`docs/testing/`, w tym mody-sondy `docs/testing/mods/`), przeglądy PR (`docs/reviews/`) | n/d | źródło prawdy |

### 2a. Zawartość `core/` (`core/include/mf3/core/`, implementacje w `core/src/`)

| Plik | Rola |
| :--- | :--- |
| `types.hpp` | `ClientId`, `Tick`, `WorldNonce`, `Hash256`, `Errc`, `Result<T>`, `fail()` |
| `hash.hpp` | `ISha256` i `ISha256Stream` (BCrypt w `game_bridge/`, atrapa/przenośny SHA-256 w testach) |
| `cmd/api_cmd.hpp` | `ApiCmdHeader`, `parse_api_cmd_header`, `hex_encode`/`hex_decode` (nagłówek `CmdKind::ApiCmd` dla `mod/mf3_codec`) |
| `net/byte_io.hpp` | `ByteWriter` i `ByteReader` (little-endian, błąd lepki, limity przed alokacją) |
| `net/frame.hpp` | nagłówek 16 B, `encode_frame`, strumieniowy `FrameDecoder` (limity pre-handshake/established) |
| `net/protocol.hpp` | struktury i kodeki wszystkich wiadomości z `docs/PROTOCOL.md` (w tym `ModManifestMsg`, `ModSyncStatusMsg`, `LobbyStart`, `LobbyStateMsg`, `LobbyReady` fazy lobby i `LobbySave*` przesyłania zapisu w lobby) |
| `net/handshake.hpp` | `classify_first_frame`, `check_hello`, kanoniczne bajty i skróty zestawu hooków/modów |
| `modset/mod_manifest.hpp` | kanoniczne bajty i skrót `mod_set_sha256` v2 (`docs/MOD_SET.md`) |
| `modset/mod_sync.hpp`, `modset/mod_sync_codec.hpp` | manifest synchronizacji modów: budowa po stronie hosta (`IPackageIndex`), diff po stronie joina, mapowanie na status, kodek `MOD_MANIFEST`/`MOD_SYNC_STATUS` (`docs/MOD_SYNC.md`; transport i faza lobby w `net/`, `docs/MOD_SYNC.md` §9) |
| `net/transport.hpp` | `ITransport` (jedno połączenie TCP + pół-zamknięcie `shutdown_write`; implementacje WinSock2/BSD i in-memory w `net/`, loopback w `tests/support/`) |
| `lockstep/sequencer.hpp` | `Sequencer`: host przyjmuje `CMD_SUBMIT`, planuje tick, emituje `TICK_BUNDLE` |
| `lockstep/barrier.hpp` | `TickBarrier` (klient: bariera ticków), `HostPacer` (host: limit przewagi nad najwolniejszym klientem) |
| `sync/state_sum.hpp` | `DesyncDetector` (porównanie sum hosta i klientów), `is_sum_tick` |
| `cmd/save_now.hpp` | `SaveNowPayload`, `encode_save_now`, `parse_save_now` (ładunek `CmdKind::SaveNow`, autozapis P1, D-84) |
| `sync/save_provider.hpp` | `ISaveProvider`, `ISaveReader`, `ISaveWriter`, `SaveMetadata` (abstrakcja zapisu/wczytania dla resyncu v1; kontrakt: `docs/SAVE_PROVIDER.md`) |
| `sync/lobby_save.hpp` | `ILobbySaveSource`, `ILobbySaveSink`, `ILobbySaveFile` (zapis hosta wysyłany w lobby i jego zapis u joina, D-128; `docs/MOD_SYNC.md` §9) |
| `sync/resync_codec.hpp` | `ZstdStreamCompressor` / `ZstdStreamDecompressor` (strumieniowy zstd z sumą kontrolną ramki i ochroną przed zip-bombami) |
| `sync/interfaces.hpp`, `company/context.hpp` | `IStateHasher`, `IStatePatcher`, `ICompanyContext`: puste interfejsy pod v2 / Fazę 4 |

### 2b. Pliki `*.cpp` bez własnego opisu w tabeli (sprawdza `tools/check_docs.py`)

Każdy `*.cpp` z `game_bridge/src`, `sync/src` i `net/src` musi występować w tym pliku jako token w backtickach. Pliki opisane w sekcji 2 (np. `lua_ipc`, `sync_runtime`) nie są tu powtarzane.

| Plik | Rola |
| :--- | :--- |
| `game_bridge/src/dllmain.cpp` | punkt wejścia `mf3_bridge.dll`: odczyt `config.txt`, start `mf3_activate` |
| `game_bridge/src/activate.cpp` | aktywacja hooków (`makeseed`, `Add`, skrypty), fail-closed, wycofanie częściowo założonego hooka |
| `game_bridge/src/config.cpp` | parser `mf3\config.txt` (klucze, w tym flagi determinizmu `det_script_pool`, `det_sim_step`, `det_free_id_sort`, `det_getlocaltime`; walidacja liczb, hostów i ścieżek; brak lub błąd = wyłączone) |
| `game_bridge/src/determinism.cpp` | portable fail-closed Host/Join block registry (`host_join_block_reason`), free-ID ascending range sort (`sort_free_id_range`), deterministic 100-ns game xtime (`game_xtime_ticks`), and `SimStepWorldState` (D-96..D-100) |
| `game_bridge/src/determinism_hooks.cpp` | SafetyHook implementations for `det_script_pool=1`, `det_sim_step=1`, `det_free_id_sort=1`, and `det_getlocaltime=1` (D-96..D-100) |
| `game_bridge/src/build_gate.cpp` | odcisk builda gry z nagłówków PE (bramka wersji 40444; to nie jest budowa torów) |
| `game_bridge/src/command_capture.cpp` | odczyt bajtów i obiektów komendy `Command` (dane do logu komend i bramki) |
| `game_bridge/src/reseed.cpp` | eksperymentalny reseed `math.random` per skrypt (D-49) |
| `game_bridge/src/rotating_log.cpp` | log plikowy z rotacją `.1` (podstawa logów mostka) |
| `sync/src/command_gate.cpp` | `CommandGate`: werdykt dla `Add`, kolejka wstrzymanych komend |
| `sync/src/sync_driver.cpp` | `SyncDriver`: pętla ticków, bariera, sumy, stan `Resyncing` |
| `sync/src/peer_ports.cpp` | `HostPort`, `ClientPort`, `ReplayPort` |
| `sync/src/flight_recorder.cpp` | `FlightRecorder`: czarna skrzynka i log do replayu |
| `sync/src/tick_pacing.cpp` | `TickTimer`: tempo ticków sieci |
| `sync/src/tick_stepper.cpp` | `TickStepper`: kolejka budżetów kroków per tick sieci, bramka po `CommandList::Swap`, przydział przez nadpisanie `GetSpeed` (`det_tick_step=1`, D-161) |
| `sync/src/world_sums.cpp` | `WorldReportBook`, `ActivityExecutor`, `WorldSumSampler`: linie świata (salda, krawędzie, węzły) tylko przy spauzowanej, ustabilizowanej grze (`docs/WORLD_SUMS.md`, D-112) |
| `net/src/framed_connection.cpp` | `FramedConnection`: ramki, priorytety `Control > Lockstep > Bulk`, pół-zamknięcie |
| `net/src/tcp_transport.cpp` | `TcpStream`/`TcpListener` (WinSock2/BSD) |
| `net/src/memory_transport.cpp` | `InMemoryNetwork`/`InMemoryStream` (testy) |
| `net/src/session.cpp` | `LockstepHost`/`LockstepClient`, resync v1, nonce świata po resyncu |

Nie ma jeszcze: dziennika komend i zrzutu diffu w `core/`. Maszyna stanów sesji (handshake, heartbeat, timeouty, pauza/prędkość, resync v1 przez `ISaveProvider`) i adapter TCP (WinSock2/BSD) żyją w `net/`.

## 3. Przepływ danych (v1)

```text
[UI w grze (Teal)] → akcja gracza → komenda api.cmd
        │
        ▼ (game_bridge: natywny przechwyt na CommandList::Add, docs/spike_40444.md §8)
[CMD_SUBMIT] ──TCP──► HOST (sekwencer): kolejkowanie, tick, bbox
                          │
        ◄── TICK_BUNDLE (każdy tick: komendy + granted_tick) ──┘
        │
        ▼ wykonanie komend na target_tick w jednakowej kolejności
[symulacja gry] ──► bariera: stop przy granted_tick (oficjalne API pauzy)
        │
        ▼ co N ticków
[STATE_SUM z API Lua] ──► host porównuje
        │ rozbieżność
        ▼
[diagnostyka + resync całej sesji: save hosta → zstd → RESYNC_CHUNK → reload]
```

## 4. Routing zadań

| Zadanie dotyczy | Czytaj najpierw | Edytuj | Test |
| :--- | :--- | :--- | :--- |
| Ramki, handshake, serializacja | `docs/PROTOCOL.md` | `core/include/mf3/core/net/`, `core/src/` | `ctest -R "frame|protocol|handshake|byte_io"` |
| Gniazda, `ITransport`, sesja, resync | `docs/PROTOCOL.md` §1–6, `docs/NET_DESIGN.md`, `docs/SAVE_PROVIDER.md` | `net/` (interfejsy w `core/include/mf3/core/{net/transport.hpp,sync/save_provider.hpp}`) | `ctest -R "framed\|memory_transport\|tcp\|peer_loop\|resync"` |
| Zszycie gra↔sieć (bramka komend, ticki, replay) | `docs/SYNC_DESIGN.md` | `sync/` | `./build/<preset>/tests/mf3_sync_tests` |
| Kolejka komend, bariera | `docs/ARCHITECTURE.md` §3.3 | `core/{include/mf3/core,src}/lockstep` | `ctest -R "sequencer|barrier|pacer|lockstep"` |
| Sumy stanu, resync (kodek) | `docs/PROTOCOL.md` §3.3, §6 | `core/{include/mf3/core,src}/sync` | `ctest -R "state_sum|resync_codec"` |
| Nowy hook, cel runtime | `docs/ARCHITECTURE.md` §3.1, notatki w `docs/re_notes/` | `game_bridge/` (tabela celów, `symbol_resolver`) | kompilacja CI + test w grze |
| Determinizm (`makeseed`, dryf) | `docs/ARCHITECTURE.md` §3.4, `docs/spike_40444.md` §9 | `game_bridge/src/` | `ctest -R "makeseed|resolver"` + test w grze |
| Firmy (Faza 4) | `docs/ARCHITECTURE.md` §3.6 | `core/company/`, `game_bridge/company/` | testy + sesja 2 firm |
| Kodek komend `api.cmd` (`cmd_data` kategorii API_CMD) | `docs/CMD_CODEC.md`, `docs/re_notes/command_layer_40444.md` | `mod/mf3_codec/`, `tests/lua/` | `lua5.2 tests/lua/run.lua` |
| UI i skrypty | `docs/ARCHITECTURE.md` §3.7 | `mod/` | `tl check` |
| Synchronizacja modów hosta do joinów (manifest, diff, kodek) | `docs/MOD_SYNC.md`, `docs/research/mod_sync.md` | `core/{include/mf3/core,src}/modset`; transport w `net/` wg `docs/testing/prompts/mod_sync_net.md` | `mf3_modset_tests "[modsync]"` |
| Kafelek Multiplayer w menu głównym, lobby (proponowane, D-102) | `docs/research/menu_tile.md`, `docs/research/menu_lobby_lua.md` | warstwa Lua: `mod/mf3_menu/`, testy `tests/lua/test_menu.lua`; docelowo `game_bridge/` (hook, trasy `lobby.*`: prompt `docs/testing/prompts/menu_tile_bridge.md`), wymagania dla `net/` w §5 dokumentu | `lua5.2 tests/lua/run.lua`; sondy M3-M10 w grze |
| Framework UI gry: sonda i galeria komponentów (D-108) | `docs/research/ui_framework_probe.md`, `docs/testing/prompts/ui_probe_m5.md` | `mod/mf3_ui_probe/`, `tools/ui_inventory_static.py`, testy `tests/lua/test_ui_probe.lua` | `lua5.2 tests/lua/run.lua`, `python3 -I -m unittest discover -s tests/tools`; w grze wg promptu |
| Mody z własnym UI: menu główne a gra, techniki i pułapki (research) | `docs/research/menu_ui_mods.md` | brak kodu | sondy U1-U6 w dokumencie |
| Test w grze (sesja z lokalnym agentem; B3 ręcznie: `docs/testing/manual_B3_road.md`) | `docs/testing/README.md`, `docs/MF3_DEV.md` | `tools/mf3_dev.ps1`, `docs/testing/` | wg `docs/testing/session_prompt.md` |
| Automatyczny test w grze (scenariusz, sterownik, punkty PASS/FAIL; automat budowy `D_build_suite`: `docs/testing/BUILD_SUITE.md`; kafel menu, sondy M5-M8 i lobby, grupa `M`: `docs/testing/MENU_AUTOMATION.md`) | `docs/testing/AUTOMATION.md` | `tools/mf3_auto.ps1`, `tools/auto/` | `lua5.2 tests/lua/run.lua` (sterownik), `Invoke-Pester tests/powershell` (`mf3_auto`) |
| Dokumenty, scalanie PR do `main` | `PROGRESS.md`, `docs/STATUS.md`, `docs/DECISIONS.md` | `docs/`, `ENTRY.md`, `tools/check_docs_allow.txt` | `python3 -I tools/check_docs.py` |
| Build, CI, zależności | `AGENTS.md` §4 | `CMakeLists.txt`, `CMakePresets.json`, `vcpkg.json`, `.github/` | CI |

## 5. Kontrakty między warstwami

1. **Tabela celów:** wygenerowany nagłówek `game_bridge/include/mf3/bridge/target_table.gen.hpp` (generator w `tools/ghidra/`). Zawiera wyłącznie nazwy klas RTTI, stringi asercji, nazwy funkcji Lua oraz nazwy importów z opisem kształtu funkcji. Bez offsetów i AOB, bez parsera JSON. `symbol_resolver` weryfikuje każdy cel w runtime, błąd = fail-closed.
2. **`mf3_native` (C++ ↔ Teal):** jedna tabela modułowa `require("mf3_native")`. Każda funkcja ma typy w `mod/tealdef/mf3_native.d.tl`. Funkcje nie rzucają wyjątków, zwracają `(wynik, err_msg)`.
3. **Protokół:** jedno połączenie TCP, `docs/PROTOCOL.md`. Handshake niesie `game_build`, `mf3_version`, hash aktywnych hooków i hash zestawu modów.

## 6. Fazy i DoD

Fazy po kolei, szczegóły w `docs/ARCHITECTURE.md` §7.

- **Faza 0: spike (Windows).** Wykonany na czystej instalacji GOG (build 40444); wyniki w `docs/spike_40444.md` i `docs/re_notes/`. Aktualny stan faz: `docs/STATUS.md`.
- **Faza 1: szkielet i determinizm.** `core/` w CI, proxy, `symbol_resolver` fail-closed, pomiar dryfu, dziennik komend, zrzut diffu.
- **Faza 2: lockstep, wspólna firma.** Jedno TCP, handshake z hashami, bariera, UI Host/Join, sesja 2 graczy.
- **Faza 3: desync i resync.** `STATE_SUM`, resync pełnego save'a.
- **Faza 4: Separate Companies.**
