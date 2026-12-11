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
| `game_bridge/` | `mf3_resolver` (przenośny `symbol_resolver`), `mf3_activate` (hooki, fail-closed), `mf3_bridge.dll`. Hook `makeseed`; logger komend na `CommandList::Add` (`mf3\commands.log`), logger skryptów i eksperymentalny reseed `math.random` (seed = nonce świata + `GameTime.updateCount` czytany z gry, bez licznika zastępczego; nonce ustawia sesja przez `set_reseed_world_nonce`) są domyślnie wyłączone i włącza je `mf3\config.txt` (`log_commands=1`, `log_scripts=1`, `reseed=1`, `sync=loopback|host|join` i `sync_*`; brak lub błąd pliku = wyłączone). Notatki: `docs/re_notes/command_layer_40444.md`, `docs/re_notes/sync_spike_40444.md` (wątki `Add`, `speedup`, wstrzymanie `Add`, dwie instancje). Wpięcie `sync/` (`mf3_syncbridge`: `deferred_add`, `sync_ports`, `sync_runtime`, `flight_dump` = zapis czarnej skrzynki `flight_<pid>.mf3l`/`.txt` okresowo, przy końcu sesji i zamknięciu gry, `SYNC_DESIGN.md` §11.7; Windows: `sync_hook`, detour `Add` + pętla na wątku UI) za `sync=loopback|host|join` w `config.txt` (domyślnie wyłączone, `docs/SYNC_DESIGN.md` §11). Kolektor manifestu modów i DLC (`mod_collect`, `mod_json`, niepodpięty); indeks pakietów synchronizacji modów (`package_index`: skan w tym katalog Mod Hub, haszowanie w wątku roboczym) i strona mostu tras menu (`menu_mod_sync`: `lobby.hashes`, konwersje manifestu i statusu; `menu_ipc`: kodek tekstowy kanału menu, lustro `mf3_menu_ipc.lua`; `menu_routes`: router `lobby.*` i interfejs `IMenuLobbyNet` dla `net/`; `menu_lobby_net` w `mf3_syncbridge`: `NetMenuLobby`, implementacja `IMenuLobbyNet` nad fazą lobby `net/` z własnym wątkiem pompy w menu bez świata i transportem `ILobbyTransport` (TCP lub pamięć), D-124; `package_index` liczy też `IndexStats`), przenośne, nieuruchomione w grze (`docs/MOD_SYNC.md` §8) i SHA-256 przez BCrypt (`bcrypt_sha256`, Windows). Planowane: mostek Lua | `mf3_core`, `mf3_net` *(docelowo)*, Win32, SafetyHook, Zydis | `ctest` (resolver wszędzie, aktywacja na Windows) + test w grze |
| `proxy/` | `version.dll`: ładuje `mf3_bridge.dll`, przekazuje eksporty do `version_chain.dll` obok siebie albo do systemowego | Win32 | `ctest` na Windows + start gry |
| `sync/` | `mf3_sync`: zszycie gra↔sieć (przenośne): `CommandGate` (werdykt hooka `Add`, kolejka), `SyncDriver` (pętla ticków: wykonanie z bundla, kroki gry, sumy per lane), porty `HostPort`/`ClientPort`/`ReplayPort`, `FlightRecorder` (czarna skrzynka i log do replayu). Interfejsy do strony gry w `ports.hpp`. Projekt: `docs/SYNC_DESIGN.md` | `mf3_core`, `mf3_net`, `mf3_resolver` | `mf3_sync_tests` (w `ctest`) |
| `mod/` | `mod/mf3_codec/` (Lua 5.2: `wire`, `schema`, `codec`; kodek komend `api.cmd`, `docs/CMD_CODEC.md`). `mod/mf3_menu/` (warstwa Lua kafelka Multiplayer w menu głównym, D-105, szkielet; `docs/research/menu_lobby_lua.md`; biblioteka komponentów UI `mf3_menu_ui_theme/_model/_kit`, D-106, `docs/research/menu_ui_kit.md`; ekran wykrytych modów `mf3_menu_compat`, dane generowane przez `tools/gen_compat_data.py` z `docs/compat/compatibility.json`, D-110, `docs/COMPATIBILITY.md`). `mod/mf3_ui_probe/` (sonda frameworku UI gry: inwentarz runtime, galeria komponentów w menu i w grze, D-108; `docs/research/ui_framework_probe.md`). Planowane: mod TF3 w Teal, UI przez `ModEntryPointExtension` | `base/tealdef`, `api/tealdef` | `lua5.2 tests/lua/run.lua` (kodek), `tl check` + gra |
| `tests/` | testy Catch2: `core/`, `net/`, `bridge/` (syntetyczne obrazy PE), `proxy/` (Windows); `tests/lua/` (kodek komend, własny runner) | `mf3_core`, `mf3_net`, Catch2 | `ctest` |
| `tools/` | `resolve_check` (resolver na pliku exe bez uruchamiania gry), `mf3_logdiff` (Python: porównanie zapisów MF3L i logów dwóch instancji, wynik OK/DESYNC; `docs/LOGDIFF.md`), `mf3_dev.ps1` (instalacja DLL/modów, config, logi, start 1-2 instancji; `docs/MF3_DEV.md`), `ui_inventory_static.py` (Python: statyczny inwentarz GUI gry z `gui.zip` i `api/tealdef`, tylko odczyt, test `tests/tools/test_ui_inventory_static.py`), `mf3_auto.ps1` + `auto/` (automatyczne testy w grze: orkiestrator, sterownik Lua `auto/driver/mf3_auto_driver.lua`, scenariusze `auto/scenarios/*.json`; `docs/testing/AUTOMATION.md`). Planowane: generator `target_table.gen.hpp` | Win32; Python 3, PowerShell, Ghidra | `python3 -I -m unittest discover -s tests/tools` (`mf3_logdiff`), `Invoke-Pester tests/powershell` (`mf3_dev`, `mf3_auto`, CI job `powershell`), reszta ręcznie na Windows |
| `docs/` | stan (`docs/STATUS.md`), decyzje (`docs/DECISIONS.md`), architektura, protokół, spike, notatki RE, plan testów w grze (`docs/testing/`, w tym mody-sondy `docs/testing/mods/`), przeglądy PR (`docs/reviews/`) | n/d | źródło prawdy |

### 2a. Zawartość `core/` (`core/include/mf3/core/`, implementacje w `core/src/`)

| Plik | Rola |
| :--- | :--- |
| `types.hpp` | `ClientId`, `Tick`, `WorldNonce`, `Hash256`, `Errc`, `Result<T>`, `fail()` |
| `hash.hpp` | `ISha256` i `ISha256Stream` (BCrypt w `game_bridge/`, atrapa/przenośny SHA-256 w testach) |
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
| `sync/save_provider.hpp` | `ISaveProvider`, `ISaveReader`, `ISaveWriter`, `SaveMetadata` (abstrakcja zapisu/wczytania dla resyncu v1; kontrakt: `docs/SAVE_PROVIDER.md`) |
| `sync/lobby_save.hpp` | `ILobbySaveSource`, `ILobbySaveSink`, `ILobbySaveFile` (zapis hosta wysyłany w lobby i jego zapis u joina, D-128; `docs/MOD_SYNC.md` §9) |
| `sync/resync_codec.hpp` | `ZstdStreamCompressor` / `ZstdStreamDecompressor` (strumieniowy zstd z sumą kontrolną ramki i ochroną przed zip-bombami) |
| `sync/interfaces.hpp`, `company/context.hpp` | `IStateHasher`, `IStatePatcher`, `ICompanyContext`: puste interfejsy pod v2 / Fazę 4 |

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
| Test w grze (sesja z lokalnym agentem) | `docs/testing/README.md`, `docs/MF3_DEV.md` | `tools/mf3_dev.ps1`, `docs/testing/` | wg `docs/testing/session_prompt.md` |
| Automatyczny test w grze (scenariusz, sterownik, punkty PASS/FAIL) | `docs/testing/AUTOMATION.md` | `tools/mf3_auto.ps1`, `tools/auto/` | `lua5.2 tests/lua/run.lua` (sterownik), `Invoke-Pester tests/powershell` (`mf3_auto`) |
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
