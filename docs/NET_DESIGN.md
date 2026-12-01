# Projekt warstwy sieciowej i protokołu lockstep (`net/`)

Status: propozycja techniczna do decyzji koordynatora (stan na 2026-12-01). Dokument nie przesądza ostatecznego wyboru biblioteki transportowej ani nie modyfikuje `game_bridge/` ani istniejącego rdzenia `core/`.

## 0. Relacja do obecnego repozytorium (`core/` i `AGENTS.md`)

- W `core/` istnieją już elementy protokołu v1 (`ByteWriter`/`ByteReader`, strumieniowe `core::ITransport`, `FrameDecoder`, `protocol.hpp`, `handshake.hpp`, `Sequencer`, `TickBarrier`, `HostPacer`, `DesyncDetector`).
- W `AGENTS.md` §2.2 obowiązuje obecnie decyzja v1: **jedno połączenie TCP** (WinSock2 / gniazda BSD) oraz zakaz ENet, GameNetworkingSockets, OpenSSL, Protobuf, Steamworks i MsQuic.
- Moduł `net/` (`mf3_net`) jest zaprojektowany jako **niezależny od `mf3_bridge`** i **niezależny od konkretnej biblioteki transportowej**: abstrahuje transport na poziomie zdarzeń, wiadomości i kanałów (`Control`, `Lockstep`, `Bulk`), dzięki czemu po decyzji koordynatora można podpiąć dowolny backend (adapter TCP nad `core::ITransport`, ENet, GNS albo MsQuic) bez przepisywania protokołu ani sesji lockstepu.
- `net/` korzysta z przenośnych prymitywów `mf3::core` (`Result<T>`, `Errc`, `Hash256`, `ByteWriter`, `ByteReader`) bez wprowadzania zależności od Win32/WinSock ani bibliotek zewnętrznych.

---

## 1. Porównanie bibliotek transportu (C++ / Windows x64 + CI Linux/Windows)

Wersje i cechy portów zweryfikowano 2026-12-01 w źródłach upstream oraz w manifeście przypiętego baseline vcpkg (`ed403b3`).

### 1.1. Zestawienie

| Kryterium | WinSock2 / BSD (TCP) *(baseline `AGENTS.md`)* | ENet (`lsalzman/enet`) | GameNetworkingSockets (Valve) | MsQuic (`microsoft/msquic`) | Gołe UDP (+ opcjonalnie KCP) |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Wersja (vcpkg / upstream)** | API systemu OS | vcpkg `1.3.18` / upstream `1.3.18` (fork `SirLynix/enet6` poza vcpkg) | vcpkg `1.6.1` / upstream `1.6.x` | vcpkg `2.4.8#1` / upstream `2.5.x` | OS API / KCP vcpkg `2.1.1` |
| **Licencja** | OS API | **MIT** | **BSD-3-Clause** (port vcpkg linkuje OpenSSL Apache-2.0, Protobuf BSD-3-Clause, Abseil Apache-2.0) | **MIT** (na Linux / z `0-rtt`: zvendowany `quictls/openssl` Apache-2.0) | OS API / KCP **MIT** |
| **Zgodność z obecnym `AGENTS.md` §2.2** | **Tak** | Wymaga zmiany `AGENTS.md` | Wymaga zmiany `AGENTS.md` (GNS + OpenSSL + Protobuf) | Wymaga zmiany `AGENTS.md` | Wymaga zmiany `AGENTS.md` (UDP zamiast TCP) |
| **Rozmiar / zależności** | ~0 KB narzutu; `ws2_32` / libc | ~100–150 KB C; tylko `ws2_32` + `winmm` | Ciężkie: kilka–kilkanaście MB statycznie z OpenSSL + Protobuf + Abseil | Kilka MB; **w vcpkg wyłącznie DLL (`ONLY_DYNAMIC_LIBRARY`)** | ~0 KB (z KCP ~50 KB, 2 pliki C) |
| **Budowanie w CI (MSVC, Linux Clang/GCC, MinGW)** | Błyskawiczne, bez problemów na wszystkich 4 presetach | Błyskawiczne (<5 s) na MSVC, Clang, GCC i `windows-mingw` | Wolne bez cache (OpenSSL + Protobuf + `protoc` + Abseil). Port vcpkg sztywno ustawia `-DUSE_CRYPTO=OpenSSL` (użycie BCrypt wymaga overlay portu) | **Nie wspiera `windows-mingw`** (`!mingw & !(static & staticcrt)` w `vcpkg.json`). Wymaga Perl, NASM, JOM/Make. Na Linux buduje fork OpenSSL | Błyskawiczne na wszystkich presetach |
| **Niezawodność i kolejność** | 1 strumień reliable + ordered. Wymaga `TCP_NODELAY=1` i ramkowania | Do 256 kanałów: `RELIABLE` (ordered per-channel, auto-fragmentacja), `UNRELIABLE` (sequenced lub unsequenced; `RELIABLE+UNSEQUENCED` niedozwolone) | Wiadomości `Reliable` / `Unreliable` / `NoNagle` + **Connection Lanes** (priorytety i wagi pasma, brak HoL między torami), auto-fragmentacja | Niezależne strumienie reliable+ordered (0 HoL między strumieniami) + opcjonalne datagramy unreliable (RFC 9221) | Gołe UDP: brak gwarancji. KCP: reliable+ordered ARQ bez handshake'u, sesji i congestion control pod bulk |
| **Duży transfer save'a (20–400 MB)** | Bardzo dobry (dojrzały CUBIC/BBR w jądrze); wymaga chunkowania z przeplotem lub drugiego gniazda, aby nie blokować heartbeatów | Wymaga chunkowania (16–64 KiB) z własnym oknem na osobnym kanale; okno retransmisji słabsze niż TCP przy setkach MB | Dobry na osobnym Lane o niższym priorytecie; kontrola przepływu wbudowana | Bardzo dobry (osobny strumień QUIC, brak HoL dla lockstepu, Cubic/BBR) | Złe bez własnego congestion control (KCP jest zbyt agresywny domyślnie pod bulk 200 MB) |
| **IPv6** | Pełne dual-stack | **Brak w `lsalzman/enet 1.3.18`** (tylko IPv4; IPv6 tylko w forkach `enet6`/`zpl-c/enet`) | Pełne dual-stack | Pełne dual-stack | Pełne dual-stack |
| **Szyfrowanie** | Brak (v1: zaufana sieć/VPN) | Brak (opcjonalne callbacki w `enet6`) | Wbudowane (AES-GCM-256, X25519/Ed25519) | Obowiązkowe TLS 1.3 (wymaga certyfikatów self-signed / pinningu w P2P — kłopotliwe ze Schannel) | Brak |
| **NAT traversal / relay** | Brak (TCP hole punching zawodne; port-forwarding / IPv6 / VPN) | Brak wbudowanego, ale UDP ułatwia hole punching; `ENetHost::intercept` pozwala obsłużyć STUN/punch na tym samym gnieździe | Wbudowany klient ICE (STUN + TURN + UDP hole punching), **ale bez Steamworks brak serwerów Valve SDR** — potrzebny własny signaling + STUN/TURN | Brak wbudowanego ICE/STUN/TURN (ma Connection Migration po zestawieniu połączenia) | Najłatwiejsza integracja z własnym STUN/punch/relay lub biblioteką ICE |

### 1.2. Uwaga o NAT traversal i relay

Żadna z powyższych bibliotek **nie rozwiązuje NAT traversal samodzielnie bez zewnętrznej infrastruktury** (serwera sygnalizacyjnego + STUN, a dla Symmetric NAT także serwera TURN/relay):
- **Direct IP / VPN (zero infrastruktury):** przekierowanie portu (lub UPnP przez `miniupnpc` 2.3.4, BSD-3-Clause), bezpośrednie IPv6 albo sieci mesh (Tailscale, ZeroTier, Radmin VPN). Działa z każdym transportem, w tym TCP.
- **UDP hole punching + własny lekki signaling:** działa z ENet / GNS / UDP / QUIC. Wymaga małego serwera pośredniczącego w wymianie kandydatów (oraz opcjonalnie TURN/relay dla Symmetric NAT). Uwaga licencyjna: popularne `libjuice` (vcpkg `1.7.6`) jest na **MPL-2.0** (weak copyleft — poza listą licencji permisywnych z `AGENTS.md` §1).
- **Valve SDR:** dostępny wyłącznie przez Steamworks SDK — niedostępny dla kopii GOG ani dla open-source builda GNS.

### 1.3. Wstępne rekomendacje (do decyzji koordynatora)

1. **Opcja A — TCP (WinSock2/BSD, obecny baseline `AGENTS.md`) za interfejsem `mf3::net::ITransport`:**
   - *Kiedy wybrać:* jeżeli v1 pozostaje IP-only / LAN / VPN i priorytetem jest najprostsza, bezproblemowa implementacja oraz szybki transfer dużych save'ów (20–400 MB) bez dodatkowych zależności.
   - *Kluczowy argument pod lockstep:* deterministyczny lockstep i tak wymaga dostarczenia **każdej** komendy i każdego bundla w ścisłej kolejności (strata pakietu wstrzymuje symulację zarówno w TCP, jak i w reliable-UDP). Jedynym realnym problemem jednego TCP jest HoL między `Bulk` (transfer zapisu) a `Control` (heartbeat) — co rozwiązuje kolejka priorytetowa chunków w adapterze lub drugie gniazdo bulk w v2.
2. **Opcja B — ENet (`1.3.18` z vcpkg, lub `SirLynix/enet6` jeśli IPv6 wymagane):**
   - *Kiedy wybrać:* jeżeli koordynator chce od początku natywne kanały UDP (brak HoL między lockstepem, kontrolą i transferem zapisu) oraz otwartą ścieżkę pod przyszły UDP hole punching, przy minimalnym koszcie CI (~120 KB, MIT, 0 zależności).
   - *Koszt:* zmiana zapisu w `AGENTS.md` §2.2; przy oficjalnym `lsalzman/enet` utrata IPv6 (chyba że dopuścimy `SirLynix/enet6` przez FetchContent/vendoring).
3. **Opcja C — GameNetworkingSockets:**
   - *Kiedy wybrać:* wyłącznie jeżeli projekt planuje własny serwer sygnalizacyjny + STUN/TURN i potrzebuje szyfrowania + ICE od razu w v1. Koszt CI i rozmiaru binarki (`mf3_bridge.dll` + OpenSSL + Protobuf + Abseil) jest niewspółmiernie duży dla scenariusza IP-only.
4. **Odradzane na ten etap:** MsQuic (brak wsparcia dla `windows-mingw`, wymóg osobnej DLL w vcpkg, złożoność certyfikatów self-signed pod Schannel) oraz pisanie własnego reliable-UDP od zera (wysokie ryzyko błędów w retransmisji i kontroli przeciążenia).

---

## 2. Projekt protokołu lockstep

### 2.1. Topologia i założenia ogólne

- **Topologia gwiazdy (Host = autorytatywny sekwencer).** Klienci łączą się wyłącznie z hostem. Host ustala globalną kolejność komend (krytyczne przy kolizjach budowy w TF3), jest źródłem zapisu gry przy dołączaniu/resyncu i nie wymaga pełnej siatki połączeń NAT między graczami.
- **Kodowanie binarne:** little-endian, typy stałej szerokości, **brak liczb zmiennoprzecinkowych**. Każdy rozmiar tablicy/napisu/bloba walidowany względem pozostałych bajtów ramki przed alokacją.
- **Nagłówek ramki (16 B):** `magic` (`0x33464D21`, `"!MF3"`), `proto_ver` (`u16`, obecnie `1`), `msg_type` (`u16`), `flags` (`u32`, musi być `0`), `payload_len` (`u32`).
  - Limit ładunku przed zakończeniem handshake'u: `4 KiB` (ochrona hosta przed zalewaniem pamięci).
  - Limit ładunku po handshake'u: `1 MiB` (`SaveTransferChunk` ≤ `256 KiB`, `OpaqueCommand.payload` ≤ `16 KiB`, `TickBundle` ≤ `4096` komend i `512 KiB` danych komend).
- **Kanały logiczne (`Channel`):**
  - `Control (0)` — handshake, heartbeat, pauza/prędkość, join/leave, `DesyncNotice`, `Disconnect`.
  - `Lockstep (1)` — `CmdSubmit`, `CmdAck`, `TickBundle`, `TickAck`, `StateChecksum`.
  - `Bulk (2)` — transfer zapisu (`SaveTransferStart/Chunk/End`).

### 2.2. Handshake (weryfikacja zgodności przed wejściem do gry)

Klient wysyła `HelloReq` na `Channel::Control` natychmiast po nawiązaniu połączenia (limit czasu hosta: domyślnie `5000 ms`).

| Pole `HelloReq` | Cel |
| :--- | :--- |
| `proto_ver` (w nagłówku) | Zgodność wersji protokołu. Przy niezgodności host odpowiada zamrożonym układem `HelloReject(ProtoMismatch, host_proto_ver)` i zamyka połączenie |
| `game_build` (`u32`) | Wartość z `api.util.getBuildVersion` (np. `40444`). Zapobiega łączeniu różnych patchów gry |
| `mf3_version` (`u32`) | Wersja moda (`major<<16 \| minor<<8 \| patch`) |
| `bridge_sha256` (`32 B`) | Skrót SHA-256 binarki `mf3_bridge.dll` / kanonicznego zestawu aktywnych hooków (fail-closed) |
| `mod_set_sha256` (`32 B`) | Skrót kanonicznej listy aktywnych modów i ich parametrów |
| `has_local_save` (`u8`) + `save_sha256` (`32 B`) | Skrót lokalnego pliku zapisu posiadanego przez klienta. Pozwala pominąć transfer dużego zapisu, jeśli klient ma już identyczny plik |
| `player_name` (`≤ 64 B`) | Nazwa gracza (UTF-8, bez znaków sterujących) |
| `client_caps` (`u32`) | Maska możliwości (v1 = `0`, nieznane bity ignorowane) |

**Kolejność walidacji po stronie hosta:**
1. Host w stanie `fail_closed` ⇒ `HelloReject(FailClosed)`.
2. Nieprawidłowa nazwa / uszkodzony ładunek ⇒ `HelloReject(BadHandshake)`.
3. Brak wolnych slotów (`active + pending >= max_clients`) ⇒ `HelloReject(ServerFull)`.
4. Niezgodny `game_build` ⇒ `HelloReject(BuildMismatch)`.
5. Niezgodny `bridge_sha256` ⇒ `HelloReject(BridgeHashMismatch)`.
6. Niezgodny `mod_set_sha256` ⇒ `HelloReject(ModMismatch)`.
7. Jeśli polityka hosta wymaga wcześniejszego posiadania zapisu (`require_matching_save = true`) i zapis klienta się nie zgadza ⇒ `HelloReject(SaveMismatch)`. W przeciwnym razie host ustawia `need_save_transfer = !(has_local_save && save_sha256 == host_save_sha256)`.

W przypadku akceptacji host odsyła `HelloAccept`:
`client_id`, `assigned_company_id`, `world_session_nonce`, `lua_seed`, `start_tick`, `input_delay_ticks`, `checksum_interval_ticks`, `tick_rate_hz`, `sim_speed`, `paused`, `save_sha256`, `need_save_transfer`, `peers[]`.

### 2.3. Ticki, opóźnienie wejścia i kolejka komend

- **Wspólna oś czasu:** każdy tick lockstepu ma jednoznaczny numer `Tick` (`u64`), a każda sesja świata ma unikalny `WorldNonce` (`u64`, zmieniany po każdym załadowaniu zapisu / resyncu). Wiadomości ze starym `world_session_nonce` są odrzucane (`InvalidNonce` / błąd protokołu).
- **Opóźnienie wejścia (`input_delay_ticks`):** komenda przyjęta przez hosta, gdy następnym niewysłanym tickiem jest `T`, trafia na tick `scheduled_tick = T + input_delay_ticks`.
  - Wstępna wartość domyślna: `input_delay_ticks = 2` (do kalibracji pomiarem po ustaleniu rzeczywistej częstotliwości ticków TF3; przy ~5 Hz daje ~400 ms bufora na RTT).
  - Opcja v2: adaptacyjne `input_delay_ticks` wyliczane z mediany RTT (`HeartbeatPong`).
- **Nieprzezroczysty ładunek komendy (`OpaqueCommand`):**
  - Ze `spike_40444.md` §8: natywny obiekt `Command` ma `0x38 B` i zawiera `std::variant` 63 typów `CmdData::*`, a format serializacji (`serdataValue` lub własny) bada inny wątek.
  - Protokół przenosi `OpaqueCommand { u16 cmd_type_tag; Bytes payload; }` (limit `16 KiB`). Warstwa `net/` nie interpretuje `payload`.
- **Sortowanie deterministyczne:** w ramach jednego ticku host sortuje komendy stabilnie po kluczu `(acting_company_id, client_id, client_seq)` rosnąco. Wszystkie peery (włącznie z hostem) wykonują komendy z `TickBundle` na początku `target_tick` w tej samej kolejności.
- **Sekwencjonowanie i potwierdzenia:**
  - Klient nadaje komendom ściśle rosnące `client_seq` (od `1`). Duplikat lub cofnięty `client_seq` jest odrzucany z `CmdRejectReason::OutOfOrderSeq`.
  - Host natychmiast odpowiada `CmdAck { client_seq, accepted, reject_reason, scheduled_tick }` — pozwala to obsłużyć informację zwrotną w UI i zwolnić kolejkę komend oczekujących.
  - Klient buforuje przychodzące `TickBundle` w barierze (`TickBarrier`). Symulacja może wykonać tick `t` dopiero po odebraniu ciągłych bundli do `t` włącznie. Po wykonaniu ticku klient odsyła `TickAck { world_session_nonce, completed_tick }`.
  - Host pilnuje `max_lead_ticks` (pacer): nie emituje ticku `T`, jeśli istnieje aktywny klient, dla którego `T >= client_next_tick + max_lead_ticks`. Zapobiega to nieograniczonemu rozjechaniu buforów przy wolnym komputerze lub łączu.

### 2.4. Wykrywanie desync (checksum stanu co N ticków)

- Co `checksum_interval_ticks` (gdy `interval != 0 && tick % interval == 0`) każdy peer po zakończeniu ticku oblicza:
  - `combined_hash` (`u64`) — zagregowana suma stanu,
  - opcjonalną listę składowych `components[] = { u16 component_id, u64 value }` (np. `updateCount`, saldo firm w zwykłym trybie, liczba encji/pojazdów/linii, stan generatora losowego — konkretny zestaw do domknięcia po badaniach w grze).
- Klient wysyła `StateChecksum` na `Channel::Lockstep`; host rejestruje własną sumę przez `record_local_checksum`.
- Porównanie zachodzi natychmiast, gdy dla ticku `T` dostępne są obie strony (niezależnie od kolejności nadejścia). Zduplikowany `component_id` jest błędem protokołu.
- **Reakcja na rozbieżność:**
  1. Host identyfikuje pierwszą rozbieżną składową (`first_diverging_component_id`, albo `0` jeśli różni się tylko `combined_hash`), zapisuje wartości hosta i klienta.
  2. Host rozsyła `DesyncNotice` do wszystkich aktywnych klientów na `Channel::Control`.
  3. Lockstep przechodzi w stan zatrzymania (`desync_detected = true` — host nie emituje kolejnych ticków), a aplikacja zapisuje zrzut diagnostyczny (ostatnie N ticków komend + rozbieżne składowe).
  4. Dalszy krok (decyzja koordynatora / etap resyncu): albo zakończenie sesji (v0/diagnostyka), albo automatyczny pełny resync zapisem hosta z nowym `world_session_nonce`.

### 2.5. Dołączanie i rozłączanie (cykl życia peera)

```text
Klient:
  Idle -> Connecting -> HandshakeSent
    -> Rejected (HelloReject)
    -> AwaitingSaveTransfer (need_save_transfer=1: SaveTransferStart/Chunk/End)
       -> LoadingSave -> WaitingStart (wysyła JoinReady)
    -> WaitingStart (need_save_transfer=0: wysyła JoinReady po weryfikacji lokalnego zapisu)
    -> Running (po SessionStart: TickBundle <-> TickAck, CmdSubmit <-> CmdAck, StateChecksum)
    -> Desynced (DesyncNotice)
    -> Disconnected (Disconnect / zamknięcie transportu / timeout)
```

- **Dołączanie w trakcie gry (hot-join):**
  1. Klient przechodzi handshake (`HelloReq` → `HelloAccept`). Dopóki nie jest `Running`, **nie jest uwzględniany w `HostPacer`** (nie blokuje trwającej rozgrywki w trakcie pobierania zapisu).
  2. Dla hot-join w pełnej integracji z grą host wstrzymuje symulację na ustalonym ticku snapshotu, zapisuje stan, wylicza `save_sha256` i przekazuje chunki po `Channel::Bulk` (lub pomija transfer, jeśli klient ma ten sam hash).
  3. Klient ładuje zapis, weryfikuje `save_sha256` i wysyła `JoinReady(ok=1)`.
  4. Host dodaje klienta do `HostPacer` na bieżącym `next_tick`, wysyła mu `SessionStart(start_tick, paused, sim_speed)` i rozsyła wszystkim `PeerJoined`.
- **Rozłączanie:**
  - *Planowe:* `Disconnect(reason, message)` na `Channel::Control` i zamknięcie połączenia.
  - *Awaryjne:* zdarzenie `Disconnected` z transportu lub przekroczenie `idle_timeout_ms` (domyślnie `10000 ms`, przy `HeartbeatPing` co `1000 ms`) lub `handshake_timeout_ms` (`5000 ms`).
  - *Skutek u hosta:* natychmiastowe usunięcie klienta z `HostPacer` (żeby nie blokował bariery pozostałych graczy!), oczyszczenie buforów i rozesłanie `PeerLeft(client_id, reason, leave_tick)`. Opcjonalnie host może automatycznie zapauzować grę po rozłączeniu gracza (parametr konfiguracyjny).
  - *Skutek utraty hosta:* klient przechodzi do `Disconnected` (brak migracji hosta w v1).

### 2.6. Pauza i prędkość gry

Wynik ze `spike_40444.md` §6 jest kluczowy: **w pauzie gry TF3 licznik `tickCount` nadal rośnie, a `updateCount` stoi**, a gracze w Transport Fever mogą w pauzie budować, kupować pojazdy i konfigurować linie. Dlatego protokół rozdziela dwa stany:

1. **Pauza logiczna gry (`paused = true/false`) i prędkość (`sim_speed` ∈ `{0, 1, 2, 4}`):**
   - Są częścią deterministycznego stanu lockstepu — każdy `TickBundle` niesie aktualne pola `paused` oraz `sim_speed`.
   - Gdy `paused == true`, **lockstep nadal emituje ticki i aplikuje komendy** (gracze mogą budować w pauzie), natomiast silnik symulacji gry nie posuwa czasu świata (`updateCount` stoi).
   - Zmianę inicjuje host (`set_pause` / `set_speed`) albo klient przez `SimControlReq` (lub zmapowane `CmdData::GameSetSpeed` przechwycone z `CommandList::Add`).
   - Host weryfikuje politykę uprawnień (`SimControlPolicy`: `HostOnly`, `AnyCanPause`, `Anyone`). Zaakceptowana zmiana zostaje zaplanowana na `next_tick` (pauza) lub `next_tick + input_delay_ticks` (prędkość/wznowienie) i trafia do `TickBundle`, więc wszyscy gracze przełączają prędkość/pauzę dokładnie w tym samym ticku.
   - Zapisujemy osobno `paused` i `sim_speed` (np. `sim_speed = 2, paused = true`), dzięki czemu po zdjęciu pauzy gra wraca deterministycznie do poprzedniej prędkości.
2. **Pauza sieciowa (stall / bariera / resync):**
   - Lokalny mechanizm wstrzymania wykonywania ticków, gdy klient nie ma jeszcze `TickBundle` dla `next_tick` (`can_execute_next_tick() == false`) lub host osiągnął `max_lead_ticks` (`can_advance_tick() == false`). Nie zmienia logicznego stanu `paused` sesji — po nadejściu danych gra wznawia płynnie poprzedni stan.

---

## 3. Otwarte pytania dla koordynatora

1. **Wybór transportu dla v1:** czy zostajemy przy TCP (WinSock2/BSD, zgodne z `AGENTS.md` §2.2), czy zmieniamy `AGENTS.md` na ENet (`1.3.18` IPv4-only vs `SirLynix/enet6` z IPv6) albo GNS?
2. **NAT traversal w v1 vs v2:** czy w v1 wystarcza direct-IP / LAN / VPN (Tailscale/ZeroTier), czy wymagamy w v1 UPnP (`miniupnpc`) albo własnego serwera sygnalizacyjnego + STUN/TURN?
3. **Polityka `save_sha256` i hot-join:** czy w MVP dopuszczamy tylko dołączanie w lobby (wszyscy startują z tego samego zapisu po weryfikacji `save_sha256`), czy od razu hot-join z transferem zapisu chunkami?
4. **Częstotliwość ticków lockstepu w pauzie gry:** przy jakiej częstotliwości emitować `TickBundle`, gdy `paused == true` (np. stałe 5 Hz jak w 1x, czy spowolnione 2–5 Hz, żeby nie generować zbędnego ruchu przy bezczynności)?
5. **Integracja `CmdData::GameSetSpeed`:** czy komenda prędkości z `CommandList::Add` ma być przechwytywana i zamieniana na `SimControlReq`, czy przechodzić jako zwykły `OpaqueCommand` (z dodatkową synchronizacją tempa pacera)?
6. **Docelowa integracja `net/` z `core/`:** obecne `core/net/protocol.hpp` realizuje wcześniejszy szkic `docs/PROTOCOL.md` (bez `save_sha256`, `bridge_sha256`, `SimControl`, `PeerJoined/Left`). Po akceptacji projektu z `net/` należy zdecydować, czy scalać oba kodeki w jeden kanoniczny protokół w `core/`, czy utrzymać podział na `core/` (prymitywy) i `net/` (transport + sesja lockstep).
