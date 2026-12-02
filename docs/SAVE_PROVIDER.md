# Kontrakt `ISaveProvider` i podpięcie resyncu v1 do gry

Dokument opisuje abstrakcję zapisu/wczytania świata w `core/include/mf3/core/sync/save_provider.hpp` oraz strumieniowego SHA-256 w `core/include/mf3/core/hash.hpp`, które łączą warstwę sieciową (`mf3::net::LockstepHost` / `LockstepClient`) z warstwą gry (`game_bridge/`).

Sama maszyna stanów sieciowych (`RESYNC_START` → `RESYNC_CHUNK*` → `RESYNC_END` → `RESYNC_READY` → `SESSION_START`), kompresja strumieniowa zstd w locie i weryfikacja SHA-256 działają już w `core/` + `net/`. Warstwa gry dostarcza wyłącznie operacje zapisu, odczytu i wczytania pliku save'a.

## 1. Interfejsy po stronie `core/`

Wszystkie typy żyją w przestrzeni nazw `mf3::core`:

- `SaveMetadata`:
  - `Tick start_tick`: tick lockstepu, od którego wszyscy wznowią symulację po wczytaniu zapisu (zwykle `suggested_tick` przekazany przez hosta do `begin_capture`).
  - `std::uint64_t uncompressed_bytes`: dokładny rozmiar pliku zapisu w bajtach (przed kompresją zstd).
  - `Hash256 save_sha256`: SHA-256 nieskompresowanego zapisu.

  `start_tick` podaje provider, host go nie zgaduje: to pierwszy tick, którego gra hosta jeszcze nie wykonała w chwili zapisu (zapis zawiera stan sprzed tego ticku). Klient sprawdza, że `SESSION_START.start_tick == ResyncStart.new_start_tick`; rozbieżność kończy resync błędem.
- `ISaveReader`:
  - `Result<std::size_t> read(std::span<std::uint8_t> dst)`: czyta kolejny fragment nieskompresowanego zapisu (`0` oznacza czysty EOF). Każdy klient dostaje własny niezależny `ISaveReader` z `open_reader()`, dzięki czemu wolniejsi klienci nie blokują szybszych.
- `ISaveWriter`:
  - `Result<void> write(std::span<const std::uint8_t> data)`: zapisuje kolejne zdekompresowane bajty (np. do pliku tymczasowego na dysku).
  - `Result<void> begin_load(const SaveMetadata& meta, WorldNonce new_nonce)`: wywoływane dopiero po otrzymaniu `RESYNC_END`, zakończeniu ramki zstd oraz pozytywnej weryfikacji SHA-256.
  - `Result<std::optional<Hash256>> poll_load()`: nieblokujący odczyt stanu wczytywania w grze (`std::nullopt` = trwa wczytywanie, `Hash256` = wczytano zapis o tym skrócie, błąd = niepowodzenie).
  - `void abort() noexcept`: sprząta plik tymczasowy i ewentualny stan ładowania przy błędzie, niezgodnym hashu lub timeoucie.
- `ISaveProvider`:
  - Host: `begin_capture(transfer_id, suggested_tick, new_nonce)` → `poll_capture(transfer_id)` → `open_reader(transfer_id)` (osobny dla każdego klienta) → `begin_host_load(transfer_id, meta, new_nonce)` → `poll_host_load(transfer_id, meta)` → `release_snapshot(transfer_id)`.
  - Krok hosta `begin_host_load` / `poll_host_load`: host wczytuje własny zapis, żeby jego świat zgadzał się ze światem klientów. Wołany po `RESYNC_READY` od wszystkich (pozostałych) klientów, przed `SESSION_START`. `poll_host_load` zwraca `nullopt` w trakcie, SHA-256 wczytanego zapisu po zakończeniu (musi równać się `meta.save_sha256`) albo błąd. Limit czasu: `resync_load_timeout_ms`. Błąd lub timeout = host przerywa resync (`ResyncAbort` do klientów, zdarzenie `HostResyncAborted`). Domyślna implementacja nic nie robi i od razu zwraca `meta.save_sha256` (host zostaje w żywym świecie), więc provider produkcyjny MUSI ją nadpisać.
  - Ponowienie hosta (tylko przed `RESYNC_START`, patrz `docs/PROTOCOL.md` §6 pkt 9) oznacza ponowne `begin_capture` z NOWYM `transfer_id` (ten sam `new_nonce`) i `release_snapshot` poprzedniego `transfer_id`; provider musi to obsłużyć (porzucić niedokończone przechwytywanie, zwolnić migawkę). Po końcowym błędzie hosta (`halted()`) provider dostaje `release_snapshot` dla bieżącego `transfer_id`.
  - Klient: `begin_receive(transfer_id, expected_meta, new_nonce)`.
- `ISha256` / `ISha256Stream` (`core/include/mf3/core/hash.hpp`):
  - `ISha256::create_stream()` jest czysto wirtualne: każda implementacja (BCrypt, przenośna, fake w testach) zwraca prawdziwy strumieniowy hasher (`update` + `finalize`) liczący SHA-256 w stałej pamięci O(1) podczas dekompresji dużych zapisów (dziesiątki–setki MB). Nie ma domyślnej implementacji buforującej całość.

## 2. Wymagania wdrożeniowe dla `game_bridge/`

1. **Brak blokowania pętli `poll()`:** wszystkie metody `ISaveProvider`, `ISaveReader` i `ISaveWriter` muszą być nieblokujące (lub delegować ciężkie operacje plikowe/gry na wątek roboczy albo kolejkę głównego wątku gry i raportować gotowość przez `poll_capture()` / `poll_load()`). Dzięki temu `LockstepHost::poll()` i `LockstepClient::poll()` utrzymują ciągły przepływ `HEARTBEAT_PING` / `HEARTBEAT_PONG` nawet przy zapisach 50–400 MB. Wołający musi wywoływać `poll()` hosta i klienta co najmniej 20 Hz przez cały resync (timeouty `resync_*` i heartbeat zakładają taką częstotliwość).
2. **Spójność rozmiaru i hasha:** suma bajtów zwróconych przez `ISaveReader::read()` do EOF musi dokładnie odpowiadać `SaveMetadata::uncompressed_bytes`, a ich SHA-256 musi zgadzać się z `SaveMetadata::save_sha256`. Rozbieżność powoduje przerwanie transferu dla danego klienta kodem `DisconnectReason::ResyncFailed` / `ResyncHashMismatch`.
3. **Bezpieczeństwo plików tymczasowych:** `ISaveWriter` powinien pisać do pliku tymczasowego (np. `mf3_resync_<transfer_id>.sav.tmp`), a `abort()` musi usuwać niedokończone pliki. W `begin_load()` należy ustawić także `new_nonce` dla deterministycznego reseedu (`set_reseed_world_nonce`) przed wznowieniem symulacji.
4. **Implementacja SHA-256 na Windows:** `game_bridge/` dostarcza implementację `ISha256` + `ISha256Stream` opartą o Windows BCrypt (`BCryptCreateHash` / `BCryptHashData` / `BCryptFinishHash`) zgodnie z `AGENTS.md` §2.2 (bez OpenSSL).
5. **Kolejność po stronie hosta w `game_bridge/`:** po każdym `poll()` hosta wywołać `take_events()`; na `HostResyncCompleted` ustawić `set_reseed_world_nonce(new_world_session_nonce)`, dopiero potem `advance_tick()`.
6. **Reakcja po stronie hosta:** po zakończeniu zapisu w `begin_capture`/`poll_capture` i przeładowaniu własnego zapisu przez hosta (`begin_host_load`/`poll_host_load`, patrz §1) host i wszyscy pozostali klienci startują wspólnie od `SaveMetadata::start_tick` z `new_world_session_nonce`.
7. **Czas życia:** provider (i `ISha256`) musi żyć dłużej niż `LockstepHost` / `LockstepClient`, które trzymają do niego surowy wskaźnik; niszczenie go przed nimi to użycie po zwolnieniu.

## 3. Podpięcie w `LockstepHost` i `LockstepClient`

```cpp
// Host:
LockstepHost host(host_cfg, &save_provider);
// lub: host.set_save_provider(&save_provider);

// Klient:
LockstepClient client(std::move(transport), client_cfg, &save_provider, &bcrypt_sha256);
// lub: client.set_resync_handlers(save_provider, bcrypt_sha256);
```

- Gdy `save_provider` jest podpięty i `HostConfig::auto_resync_on_desync == true`, wykrycie rozbieżności `STATE_SUM` automatycznie wstrzymuje `Sequencer` i rozpoczyna resync całej sesji w kolejnym `host.poll(now_ms)`.
- Zdarzenia dla wyższej warstwy (`sync/` / UI):
  - Host: `HostResyncStarted`, `HostResyncClientReady`, `HostResyncClientFailed`, `HostResyncCompleted`, `HostResyncAborted`.
  - Klient: `ClientResyncStarted`, `ClientResyncCompleted`, `ClientResyncFailed`.
- Klient, który nie zmieści się w timeoutach (`resync_stall_timeout_ms`, `resync_load_timeout_ms`, `resync_total_timeout_ms`) lub zwróci błędny SHA-256 (`ResyncHashMismatch`), zostaje odłączony pojedynczo, a pozostali gotowi klienci wznawiają sesję po wspólnym `SESSION_START`.

## 4. Implementacja w `game_bridge/` i `mod/mf3_resync/`

- **Przenośny rdzeń (`game_bridge/include/mf3/bridge/save_provider.hpp`, `src/save_provider.cpp`):**
  - `GameSaveProvider` implementuje `ISaveProvider` (w tym obowiązkowe `begin_host_load` / `poll_host_load` — krok hosta B1).
  - Nieblokujące hashowanie pliku zapisu działa na osobnym wątku roboczym (`HashWorker`) przez `ISha256::create_stream()` w kawałkach 1 MiB (pamięć O(1)).
  - Niezależne czytniki `FileSaveReader` trzymają współdzielony strażnik pliku migawki (`SnapshotFile`), więc `release_snapshot(transfer_id)` usuwa plik dopiero po zamknięciu ostatniego czytnika (bez naruszenia współdzielenia uchwytów na Windows).
  - Po stronie klienta `FileSaveWriter` zapisuje do `<save_dir>/mf3_resync_<pid>_<transfer_id>.sav.tmp`, liczy strumieniowy SHA-256, przed `begin_load` podmienia plik atomowo na `.sav`, ustawia `new_nonce` (`on_world_nonce`), a `abort()` / destruktor sprząta pliki tymczasowe.
  - `SaveBridgeChannel` implementuje `IGameSaveDriver` jako maszynę stanów IPC podpiętą jako trasa `resync.` do wspólnego `LuaIpcDispatcher` w `os_hooks.cpp` (`lua_ipc.hpp/.cpp`, prefiks `__MF3_IPC_v1__:<len>:`). `start_save` / `start_load` odrzucają wywołania przy trwającej operacji (`Errc::OutOfOrder`, bez nadpisywania). Zakończenie `LOAD` wymaga pełnego protokołu: C++ nadaje `load_nonce` oraz kontroluje generację (`resync.poll:<gen>` odrzuca nieaktualne `<gen>`), Lua potwierdza wywołanie `resync.load_begin:<tid>:<nonce>:<gen>` przed `app.loadGame`, nowy stan Lua dostaje wyzwanie `OK:<new_gen>:CONFIRM:<tid>:<nonce>:<save>` z `resync.hello` (samo `resync.hello` nigdy nie kończy `LOAD`), a dopiero `resync.loaded:<tid>:<nonce>:<new_gen>:<world_entity>:<update_count>:<tick_count>` z żywym stanem świata (`world_entity >= 0`, `GameTime.updateCount >= 0`, zgodność z `expected_update_count` / licznikiem silnika) przełącza `LOAD` na `Succeeded`.
- **Aktywacja na Windows (`game_bridge/src/resync_bridge.cpp`, `resync_provider=1` w `mf3\config.txt`, domyślnie WYŁĄCZONE):**
  - Fail-closed: wymaga zgodności buildu (`kBuild40444`), dostępnego `BcryptSha256`, `%APPDATA%\Transport Fever 3\save` oraz współdzielonego hooka `os.getenv` z `os_hooks.cpp` (`activate_os_getenv_ipc` + `register_os_getenv_ipc_route("resync.", ...)` — zero podwójnych `MidHook`ów przy jednoczesnym `reseed=1` i `lua_bridge=1`).
  - Udostępnia `active_save_provider()` i `active_resync_sha256()`, które żyją do końca procesu (dłużej niż `LockstepHost`/`LockstepClient`).
- **Strona gry (`mod/mf3_resync/`):** skrypt GUI (`guiUpdateScript`) łączy `SaveBridgeChannel` z `app.saveGame`, `app.findAllSavegames` / `app.loadGame` oraz `api.engine.util.getWorld()` / `GameTime` (nie potwierdza wczytania w menu głównym).
- **Integracja z `sync/`:** `HostPort` / `ClientPort` (z `resync_enabled = true`) i `SyncDriver` (`SyncState::Resyncing`) utrzymują wywołania `poll()` podczas resyncu i blokują `advance_tick()` do czasu, aż wołający odbierze `HostResyncCompleted`, ustawi `set_reseed_world_nonce` i przekaże zdarzenie do `SyncDriver::observe()`.
- **[DO WERYFIKACJI W GRZE, build 40444 GOG]:** współdziałanie `resync_provider=1` + `lua_bridge=1` + `reseed=1` na jednym hooku `os.getenv`, dokładna sygnatura `app.saveGame(name, cb, false, true)` i pól `SaveGameId` z `app.findAllSavegames`, odczyt `api.engine.util.getWorld()` + `GameTime` w pierwszym `guiUpdate` po `app.loadGame`.
