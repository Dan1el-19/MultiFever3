# Projekt warstwy sieciowej i protokołu lockstep (`core/` + `net/`)

Status: zaktualizowany wg decyzji koordynatora (2026-12-01).

## 0. Zatwierdzone decyzje architektoniczne (v1)

| Obszar | Decyzja v1 |
| :--- | :--- |
| **Transport** | Jedno połączenie **TCP** (WinSock2 na Windows / gniazda BSD na Linux) za jednym strumieniowym interfejsem `mf3::core::ITransport`. `TCP_NODELAY = 1`, nieblokujący `connect` z timeoutem, dual-stack listener `[::]` (`IPV6_V6ONLY = 0`, fallback IPv4), priorytet wysyłki `Control > Lockstep > Bulk`, `close_gracefully` przez drenaż zapisu → `shutdown(SD_SEND/SHUT_WR)` → krótki drenaż do EOF → `close()` |
| **NAT traversal** | Direct IP / LAN / VPN (Tailscale, ZeroTier itp.). Brak serwera sygnalizacyjnego i relayów w v1 |
| **Start sesji i zapis** | Start wyłącznie ze wspólnego zapisu z weryfikacją `save_sha256` w handshake (`HELLO_REQ` / `HELLO_ACCEPT` / `RejectReason::SaveMismatch`). Spóźnione dołączenie po starcie sesji (`next_tick > start_tick`) jest odrzucane kodem `RejectReason::SessionInProgress`. **Hot-join i `SaveTransfer*` odłożone do v2** |
| **Resync po desyncu** | Zostaje mechanizm `RESYNC_*` z `core/` (reload zapisu hosta). **W `net/` na `main` resync nie jest jeszcze zaimplementowany** (implementuje go otwarty PR 16, stan: `docs/STATUS.md`) — po wykryciu desyncu host wysyła `DESYNC_NOTICE` i zatrzymuje symulację |
| **Protokół** | **Jeden kanoniczny protokół w `core/`** (`core/net/protocol.hpp`, `core/net/frame.hpp`, `core/net/handshake.hpp`, `docs/PROTOCOL.md`, zgodnie z `AGENTS.md` §2.1) |
| **Hash hooków** | `hook_set_sha256` (kanoniczny hash zestawu aktywnych hooków, `AGENTS.md` §2.3) |
| **Ticki w pauzie** | `tick_rate_hz = 5` Hz (także w pauzie logicznej) **[DO WERYFIKACJI]** |
| **Pauza i prędkość** | `CmdData::GameSetSpeed` i pauza gracza mapowane na `SIM_CONTROL_REQ`; stan `paused` i `sim_speed` trafia do `TICK_BUNDLE` |
| **Ładunek komendy** | `cmd_kind` (`u16`: `API_CMD` vs `NATIVE_CMD`, format binarny `WorldBuildProposal` TBD) + nieprzezroczysty `cmd_data`; stała protokołu `kMaxCmdData = 512 KiB` używana przy dekodowaniu po obu stronach; `SequencerConfig::max_cmd_bytes` służy wyłącznie jako polityka hosta (`CmdRejectReason::PayloadTooLarge`) |

> **Ważne zastrzeżenia [DO WERYFIKACJI]:**
> - **Pojęcie „Tick”:** w protokole `Tick` to **licznik rund lockstepu niezależny od wewnętrznych liczników gry**. Mapowanie `Tick` na `GameTime.tickCount` / `updateCount` w TF3 jest **[DO WERYFIKACJI]** w grze.
> - **Komendy w pauzie:** wykonywanie komend gracza (np. budowa/wyburzanie) podczas pauzy gry przez natywny mechanizm TF3 w lockstepie jest **[DO WERYFIKACJI]** w grze.

---

## 1. Porównanie bibliotek transportu (archiwum analizy przed wyborem TCP)

Wersje i cechy portów zweryfikowano 2026-12-01 w źródłach upstream oraz w manifeście przypiętego baseline vcpkg (`ed403b3`). Na tej podstawie zatwierdzono **TCP (WinSock2 / BSD)** dla v1.

| Kryterium | WinSock2 / BSD (TCP) *(wybrane v1)* | ENet (`lsalzman/enet`) | GameNetworkingSockets (Valve) | MsQuic (`microsoft/msquic`) | Gołe UDP (+ KCP) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Wersja (vcpkg / upstream)** | API systemu OS | vcpkg `1.3.18` / upstream `1.3.18` (fork `SirLynix/enet6` poza vcpkg) | vcpkg `1.6.1` / upstream `1.6.x` | vcpkg `2.4.8#1` / upstream `2.5.x` | OS API / KCP vcpkg `2.1.1` |
| **Licencja** | OS API | MIT | BSD-3-Clause (+ OpenSSL Apache-2.0, Protobuf BSD-3-Clause, Abseil Apache-2.0) | MIT (+ `quictls` Apache-2.0 na Linux / `0-rtt`) | OS API / KCP MIT |
| **Zgodność z `AGENTS.md` §2.2** | **Tak** | Nie (wymagałoby zmiany) | Nie | Nie | Nie |
| **Rozmiar / zależności** | ~0 KB; `ws2_32` / libc | ~100–150 KB C; `ws2_32` + `winmm` | Kilka–kilkanaście MB statycznie (OpenSSL + Protobuf + Abseil) | Kilka MB; w vcpkg wyłącznie DLL (`ONLY_DYNAMIC_LIBRARY`) | ~0 KB (~50 KB z KCP) |
| **CI (MSVC, Clang, GCC, MinGW)** | Błyskawiczne na 4/4 presetach | Błyskawiczne na 4/4 presetach | Ciężkie (OpenSSL + Protobuf + `protoc`); port vcpkg wymusza `-DUSE_CRYPTO=OpenSSL` | **Brak wsparcia dla `windows-mingw`** (`!mingw & !(static & staticcrt)`). Wymaga Perl, NASM, JOM | Błyskawiczne |
| **Niezawodność i kolejność** | 1 strumień reliable + ordered (`TCP_NODELAY=1`) + `FramedConnection` z priorytetami `Control > Lockstep > Bulk` | Do 256 kanałów: `RELIABLE` ordered, `UNRELIABLE` (`RELIABLE+UNSEQUENCED` brak) | `Reliable`/`Unreliable` + Connection Lanes | Niezależne strumienie + datagramy RFC 9221 + obowiązkowy TLS 1.3 | Gołe UDP bez gwarancji; KCP bez handshake'u i bulk CC |
| **IPv6 i transfer save'a (resync)** | Pełne dual-stack IPv4/IPv6; dojrzały CUBIC/BBR w jądrze OS | Brak IPv6 w `1.3.18`; słabsze okno przy setkach MB | Dual-stack; dobre na osobnym Lane | Dual-stack; dobre, ale certy self-signed pod Schannel utrudniają P2P | Dual-stack; wymaga własnego CC |
| **NAT / relay** | Direct IP / LAN / VPN | Brak wbudowanego (ułatwia UDP hole punching przez `intercept`) | Wbudowany ICE (STUN/TURN), ale bez Steamworks brak Valve SDR — wymaga własnego signalingu | Brak ICE/STUN/TURN | Wymaga własnego STUN/ICE (`libjuice` ma MPL-2.0 — weak copyleft) |

---

## 2. Architektura warstw (`core/` + `net/`)

```text
LockstepHost / LockstepClient          (net/session.hpp)
  ├── core::Sequencer                  (kolejka komend, opóźnienie wejścia, paused/sim_speed)
  ├── core::HostPacer / TickBarrier    (pacing hosta, bariera klienta)
  ├── core::DesyncDetector             (porównanie STATE_SUM co N ticków)
  ├── core::classify_first_frame / check_hello / effective_reject_reason
  └── FramedConnection                 (net/framed_connection.hpp)
        ├── core::FrameDecoder         (ramkowanie !MF3, limity pre-handshake/established)
        ├── kolejki priorytetowe       (Control > Lockstep > Bulk, atomowość ramki)
        ├── flush przed disconnect     (drenaż HELLO_REJECT / DISCONNECT przed close())
        └── mf3::core::ITransport      (JEDEN strumieniowy interfejs bajtowy)
              ├── TcpStream / TcpListener   (net/tcp_transport.hpp: WinSock2/BSD, TCP_NODELAY=1)
              └── InMemoryStream / Network  (net/memory_transport.hpp: deterministyczne testy)
```

### Kluczowe gwarancje implementacji w `net/`

1. **Handshake i ochrona zasobów:**
   - Weryfikacja w kolejności `core::check_hello`: `fail_closed` → nazwa gracza → `session_in_progress` (`RejectReason::SessionInProgress`, gdy `next_tick > start_tick`) → `max_clients` (ograniczone do `kMaxPeersInHello = 54`, walidowane przez `validate_host_config`, aby `HELLO_ACCEPT` zawsze mieścił się w limicie 4 KiB pre-handshake) → `game_build` → `hook_set_sha256` → `mod_set_sha256` → `save_sha256`.
   - `HostConfig::max_pending_handshakes` ogranicza liczbę nieautoryzowanych połączeń w stanie `AwaitingHello`, chroniąc hosta przed zalaniem gniazdami bez `HELLO_REQ`.
   - `HELLO_REJECT` i `DISCONNECT` są zamykane przez `FramedConnection::close_gracefully()`: po wydrenowaniu kolejek zapisu wywoływane jest pół-zamknięcie `shutdown(SD_SEND / SHUT_WR)`, krótkie dociągnięcie bufora odbiorczego do EOF (z limitem `eof_drain_timeout_ms`), a dopiero potem `close()`. Czas startu drenażu (`DrainingSlot::started_ms`) jest liczony od bieżącego `now_ms`, nigdy od przeterminowanego `last_activity_ms`.
2. **Sekwencjonowanie i opóźnienie wejścia:**
   - `client_seq` po stronie hosta jest podbijany **dopiero po pełnej walidacji** (i akceptacji przez `Sequencer` / politykę `SimControlPolicy`), więc odrzucone żądanie nie przesuwa licznika.
   - Dekodowanie `CmdSubmit` i `TickBundle` po obu stronach używa **stałej protokołu `kMaxCmdData = 512 KiB`**; `SequencerConfig::max_cmd_bytes` służy wyłącznie jako polityka hosta odrzucająca zbyt duże komendy przez `CmdAck(PayloadTooLarge)` (nie `QueueFull`, bez `ProtoError` przy rozbieżnych konfiguracjach).
3. **Wykrywanie desyncu, wyścig `DesyncNotice` vs `TickBundle` i resync v1:**
   - `DesyncDetector` porównuje `STATE_SUM` co `state_sum_interval_ticks`. Rozbieżność zatrzymuje hosta (`desync_detected = true`) i rozsyła `DESYNC_NOTICE` na priorytecie `Control`.
   - Gdy podpięto `mf3::core::ISaveProvider` (kontrakt w `docs/SAVE_PROVIDER.md`) oraz `auto_resync_on_desync = true`, host wstrzymuje `Sequencer` (`resync_in_progress`), pobiera zapis z providera, kompresuje go strumieniowo w locie (zstd, niski poziom z sumą kontrolną ramki) i rozsyła `RESYNC_START` / `RESYNC_CHUNK` (`Priority::Bulk`, ≤ 256 KiB z wysokim znakiem kolejki) / `RESYNC_END`. Klienci dekompresują strumieniowo z limitem rozmiaru, liczą SHA-256 przez `ISha256Stream`, wczytują zapis i zgłaszają `RESYNC_READY`. Klienci ze złym hashem (`ResyncHashMismatch`), przekroczonym limitem (`ResyncTooLarge`) lub przekroczonym timeoutem (`ResyncTimeout`) są odłączani; pozostali wznawiają sesję po wspólnym `SESSION_START` z nowym `world_session_nonce` i `start_tick`.
   - Po `RESYNC_READY` od wszystkich klientów host sam wczytuje zapis (`ISaveProvider::begin_host_load` / `poll_host_load`, limit `resync_load_timeout_ms`) i dopiero wtedy resetuje stan i wysyła `SESSION_START`. Polityka błędów hosta: ponowienie przechwytywania tylko przed `RESYNC_START` (`resync_max_attempts`), błąd po powiadomieniu klientów jest końcowy: `DISCONNECT(ResyncFailed)` i stan zatrzymania (`halted()`: bez ticków, `HELLO` odrzucane `FailClosed`, wyjście przez `start_resync()` lub zamknięcie). Szczegóły: `docs/PROTOCOL.md` §6.
   - Klienci w stanach `Desynced`, `ResyncReceiving`, `ResyncLoading` i `WaitingStart` (po resyncu) bezpiecznie ignorują opóźnione `TICK_BUNDLE`, `CMD_ACK` i `DESYNC_NOTICE` ze starym `world_session_nonce` zamiast podnosić `PROTO_ERROR`. Host analogicznie ignoruje spóźnione `TICK_DONE` i `STATE_SUM` ze starego nonce podczas resyncu.
5. **Faza lobby przed światem (D-114, `docs/MOD_SYNC.md` §9):** klient z bitem `kCapModhubSync` w `client_caps` trafia po `HELLO_ACCEPT` do fazy `Lobby` hosta (stan `ClientState::Lobby` klienta), dostaje `MOD_MANIFEST` i zgłasza `MOD_SYNC_STATUS`; host (`set_mod_manifest`, `lobby_ready`, `lobby_start`) wysyła `LOBBY_START` dopiero, gdy każdy klient lobby jest `Ready`. Peer w lobby nie jest peerem sesji (brak `PEER_JOINED`/`PEER_LEFT`, resync go nie obejmuje). Osobne timeouty (`lobby_idle_timeout_ms`, pong albo status liczą się jako aktywność) i limit tempa statusów. Faza wymaga tylko `poll()`, bez działającego świata.
4. **Cykl ładowania i timeouty:**
   - Fazy ładowania wspólnego zapisu (`AwaitingReady` u hosta, `LoadingSave`/`WaitingStart` u klienta) używają dłuższego `loading_timeout_ms` (domyślnie 300 s wg `docs/PROTOCOL.md` §5), niezależnego od `idle_timeout_ms` (10 s w `Running`) i `handshake_timeout_ms` (5 s w `AwaitingHello`).
   - Nieudane ładowanie lokalnego zapisu (`notify_save_loaded(..., false)`) wysyła `JoinReady(ok=false)`, inicjuje łagodne zamknięcie transportu i emituje `ClientDisconnected(ResyncFailed)`.
5. **Pauza i prędkość gry:**
   - `SimControlReq` (polityki `HostOnly`, `AnyCanPause`, `Anyone`) planuje zmiany w `core::Sequencer`; pauza wchodzi na `next_tick`, wznowienie i zmiana prędkości na `next_tick + input_delay_ticks`, a każde `TickBundle` przenosi aktualne `paused` i `sim_speed`.
   - Docelowa częstotliwość ticków lockstepu w pauzie to 5 Hz **[DO WERYFIKACJI]**; mapowanie licznika `Tick` na liczniki silnika gry i zachowanie komend w pauzie również pozostają **[DO WERYFIKACJI]** w TF3.
