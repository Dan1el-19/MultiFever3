# Prompt poprawek: PR 16 (resync v1), gałąź `net/resync-v1`

Pracujesz na PR 16 (MultiFever3). Przegląd: `docs/reviews/pr16_review.md` (kody B1, B2, M1..M14). Zasady: zmiany tylko w `core/`, `net/`, `tests/`, `docs/`. Bez przenumerowywania istniejących kodów i typów wiadomości, bez zmiany `kProtoVersion`, `MAX_CMD_DATA`. Nie ruszaj `game_bridge/`, `sync/`, `mod/`. Najpierw zrób merge `origin/main` do gałęzi (main ma `BcryptSha256` w game_bridge; po merge build ma przejść na wszystkich presetach). Nie rób force-push.

## Obowiązkowe (blokery)

1. **B1: krok hosta.** Dodaj do `ISaveProvider` metody `begin_host_load(const SaveMetadata&, WorldNonce)` i `poll_host_load()` (zwraca `Result<std::optional<Hash256>>`, jak `ISaveWriter::poll_load`) z domyślną implementacją "od razu gotowe, hash = meta.save_sha256", żeby istniejące fakes działały. W `LockstepHost` dodaj etap między "wszyscy klienci gotowi" a `SESSION_START`: host wywołuje `begin_host_load`, czeka na `poll_host_load` (timeout `resync_load_timeout_ms`, błąd = `HostResyncAborted` jak w B2), dopiero potem `sequencer_.reset`, `pacer_.reset`, `SESSION_START` i `HostResyncCompleted`. Klienci w `WaitingStart` mają już swój timeout; dopilnuj, żeby `resync_load_timeout_ms` po stronie klienta (oczekiwanie na `SESSION_START`) nie wygasał przed hostem (dodaj margines albo licz od `RESYNC_READY` + load hosta). Zaktualizuj PROTOCOL.md §6 (przywróć krok "host też ładuje", usuń `[DO WERYFIKACJI]` na rzecz opisu haka) i SAVE_PROVIDER.md. Testy: host z opóźnionym `poll_host_load`, błąd `begin_host_load`, timeout.
2. **B2: jedna polityka błędów hosta.** Błąd `begin_capture`, błąd/timeout `poll_capture`, przekroczenie `max_resync_save_bytes`, błąd `begin_host_load`: `HostResyncAborted`, opcja `HostConfig::resync_max_attempts` (domyślnie 2 łącznie), kolejna próba po krótkiej zwłoce, po wyczerpaniu klienci dostają `DISCONNECT(ResyncFailed)` (nie `ResyncTimeout`), a host jawnie zdejmuje `desync_detected_` albo przechodzi w stan `Halted` wystawiony przez `bool halted()` i zdarzenie. Obie dotychczasowe ścieżki (`abort_host_resync` i błąd w `start_resync`) mają zachowywać się tak samo. Testy dla każdej z nich.

## Do poprawy w tym samym PR

3. **M1:** `ISha256::create_stream()` czysto wirtualne; usuń `BufferedSha256Stream`; w testach `PortableSha256` ma override (już ma). Po merge z main dopisz `BcryptSha256::create_stream` tylko jeśli build Windows bez tego pada (inaczej zostaw to przeglądowi game_bridge i napisz w opisie PR).
4. **M2:** w SAVE_PROVIDER.md zdefiniuj `start_tick` jako pierwszy tick, którego gra hosta jeszcze nie wykonała w momencie zapisu (podaje go provider). Klient: `SESSION_START.start_tick` musi równać się `ResyncStart.new_start_tick`, inaczej `fail_protocol`; test.
5. **M3:** zastąp stałą liczbę chunków na `poll()` budżetem bajtów (do `resync_send_high_water_bytes`), `resync_max_chunks_per_poll` zostaw jako górny limit, domyślnie podnieś do 16. Dopisz w SAVE_PROVIDER.md wymóg częstotliwości wołania `poll()` podczas resyncu (>= 20 Hz).
6. **M4:** klient w `Desynced` używa `max(idle_timeout_ms, resync_capture_timeout_ms + 5000)` jako limitu bezczynności; dodaj `ClientConfig::resync_capture_timeout_ms` (domyślnie 60000). Test.
7. **M5:** `kMaxDisconnectReason` w `protocol.hpp` i użycie w 3 dekoderach.
8. **M6:** `HostResyncCompleted::dropped_commands` (liczba zgubionych zaakceptowanych komend z `Sequencer` przed `reset`; dodaj akcesor w `Sequencer`), opis semantyki w PROTOCOL.md §6.
9. **M7:** wpis do historii zmian w PROTOCOL.md: usunięte retry x3 i "brak SHA-256", nowe limity timeoutów.
10. **M8:** `LockstepHost` przyjmuje `const ISha256*` (opcjonalnie, nullptr = bez weryfikacji); gdy jest, liczy SHA-256 w locie przy pierwszym czytniku i przy rozbieżności z `meta.save_sha256` robi abort po stronie hosta (B2, kod `ResyncFailed`), zanim wyśle koniec do klientów. Test.
11. **M9:** `LockstepClient::handle_resync_abort` dopuszcza stan `Running`. Test ręcznego `start_resync` bez `DesyncNotice` zakończonego timeoutem przechwycenia.
12. **M10:** egzekwuj bezczynność hosta w `ResyncCapturing` i `ResyncStreaming` (pomijaj tylko `ResyncAwaitingReady`); `resync_total_timeout_ms` domyślnie 600000, liczony od startu transferu; opisz w PROTOCOL.md §5.
13. **M13:** dopisz testy z listy w przeglądzie (capture error/timeout, rozłączenie klienta w trakcie streamingu, dwa resync-i pod rząd, desync w trakcie resync-u, HELLO i CMD w trakcie resync-u, ResyncAbort od klienta, shutdown w trakcie, zapis 0 B, błąd i niezgodny rozmiar readera, host bez klientów).
14. **M12:** w CI usuń podwójne uruchomienie testu 50 MB (zostaw jedno z `-V`), w `core/CMakeLists.txt` uprość wybór celu zstd.
15. **M14:** nonce nowej sesji: zamiast `old+1` mieszaj `old_nonce` i `transfer_id` (taki sam sposób mieszania jak w `set_reseed_world_nonce`, sprawdź docs i PR 10), niezerowy. Usuń zerowanie 64 KiB bufora na stosie (`std::vector` w obiekcie klienta albo `static thread_local`). Dopisz w SAVE_PROVIDER.md, że provider musi żyć dłużej niż host.

## Poza zakresem (zostaw, wpisz do opisu PR jako znane ograniczenia)

M11 (kompresja N razy), `loaded_save_sha256` jako skrót pliku (poprawność świata sprawdza kolejny StateSum), brak wznowienia po zerwaniu.

## Weryfikacja

`ctest` na linux-clang, linux-gcc i windows-msvc zielone, clang-tidy bez nowych uwag, clang-format. W opisie PR wypisz, co z listy jest zrobione, a co nie, oraz czasy transferu 50 MiB po zmianach. Opis PR zaczynij od dwóch linii atrybucji, które już ma ten PR.
