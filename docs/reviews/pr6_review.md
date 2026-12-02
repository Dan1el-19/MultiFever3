# Review PR #6 (net: warstwa sieciowa, protokół lockstep, szkielet net/)

Commit: d9dbbe2. Baza: ecc23cf (= aktualny main). CI: format, linux-clang (z clang-tidy), linux-gcc, windows-msvc wszystkie success. Lokalnie (gcc): 80/80 testów przechodzi (w tym mf3_net_tests).
Wniosek z lektury kodu/docs; testów własnych nie dopisywałem.

## 1. Co zrobił agent
- docs/NET_DESIGN.md: porównanie transportów (TCP/WinSock, ENet 1.3.18/enet6, GNS 1.6.1, MsQuic 2.4.8, UDP/KCP), projekt protokołu, 6 otwartych pytań.
- net/ (mf3_net, 4.8k linii): ITransport (message-oriented, kanały Control/Lockstep/Bulk), InMemoryNetwork, własny kodek (20 typów), LockstepHost/LockstepClient.
- Testy: test_codec, test_memory_transport, test_peer_loop (12 przypadków).
- Zmiany poza net/: CMakeLists, tests/CMakeLists, .clang-tidy, ENTRY.md. core/, game_bridge/, proxy/ nietknięte.

## 2. Rekomendacja i biblioteka
Agent NIE wybiera biblioteki (decyzja zostawiona koordynatorowi). Ranking wprost w §1.3: A) TCP WinSock2/BSD za ITransport (zgodne z AGENTS §2.2, najprostsze, najlepsze dla save 20-400 MB), B) ENet 1.3.18 (wymaga zmiany AGENTS §2.2; brak IPv6 w upstream, enet6 poza vcpkg), C) GNS (tylko przy własnym STUN/TURN), odradza MsQuic i własny reliable-UDP. Uzasadnienie A: lockstep i tak wymaga dostarczenia każdej komendy po kolei, więc UDP nie daje przewagi; HoL Bulk vs Control rozwiązuje priorytetowa kolejka w adapterze. Żadna biblioteka nie rozwiązuje NAT bez zewn. infrastruktury (direct IP/VPN w v1).
Moja ocena: A jest zgodna z istniejącymi decyzjami i nie wymaga niczego zmieniać. Twierdzenia o wersjach/licencjach/vcpkg nie zweryfikowałem niezależnie (wyszukiwanie zwróciło tylko listy linków; potwierdzone tylko, że dystrybucje pakują enet 1.3.18). Przed wpisaniem do THIRD_PARTY_LICENSES sprawdzić w źródle.

## 3. Protokół (skrót)
Gwiazda, host = sekwencer. Nagłówek 16 B (magic !MF3, proto_ver=1, type, flags=0, len). Limity 4 KiB przed / 1 MiB po handshake. Handshake: HelloReq(game_build, mf3_version, bridge_sha256, mod_set_sha256, has_local_save+save_sha256, nazwa, caps) -> HelloAccept(client_id, company, nonce, lua_seed, start_tick, input_delay=2, checksum_interval=30, tick_rate=5, speed, paused, save_sha256, need_save_transfer, peers) lub HelloReject (kolejność: fail-closed, nazwa, pełny, build, bridge, mod, save). Komendy: CmdSubmit(OpaqueCommand{u16 tag, payload<=16KiB}) -> CmdAck; host planuje na next_tick+input_delay, sort stabilny (company, client, seq); TickBundle(+paused, sim_speed) -> TickAck; pacing max_lead_ticks=8. Desync: StateChecksum co N ticków (combined + komponenty), DesyncNotice, host się zatrzymuje. Join: SaveTransfer* chunkami (<=256 KiB) po Bulk, JoinReady, SessionStart, PeerJoined/Left. Heartbeat 1 s, idle timeout 10 s, handshake 5 s. Pauza/prędkość: SimControlReq + pola w TickBundle, lockstep tyka w pauzie.

## 4. Zgodność z kontekstem
OK: komendy jako nieprzezroczysty ładunek (pasuje do decyzji "typy proste przez api.cmd.make*Cmd"); game_build w handshake; detekcja desync; brak floatów; limity przed alokacją; nonce świata; acting_company_id w komendzie; brak zależności od Win32.
Braki / niezgodności:
- WorldBuildProposal (ulice przez Proposal w Lua, konstrukcje przez SimpleProposal) nie jest wspomniany; cmd_type_tag "przyszły indeks wariantu" nie mapuje typów prostych vs proposal. Limit 16 KiB na komendę może nie wystarczyć dla proposal ulicy (nieznane).
- Rewizje encji (Command+8) w ogóle nie występują w protokole (słusznie liczone lokalnie), ale dokument nie mówi, co host robi, gdy komenda straci ważność (odrzucenie u wszystkich deterministycznie?).
- Losowość: tylko jeden lua_seed w HelloAccept. Brak per-skryptowego reseedu/szeregowego update; SaveTransferStart niesie new_world_session_nonce, ale nie nowy lua_seed.
- "Tick" niezdefiniowany względem gry: spike §6 mówi, że w pauzie rośnie tickCount a updateCount stoi. Dokument zakłada tick = tickCount (implicite) i że komendy działają w pauzie ("gracze mogą budować w pauzie") - tego spike NIE potwierdza ([DO WERYFIKACJI]).
- Wartości niepotwierdzone, podane jako domyślne: tick_rate 5 Hz, input_delay 2, sim_speed in {0,1,2,4}, źródło game_build `api.util.getBuildVersion` (nie występuje w spike/repo poza NET_DESIGN).
- docs/PROTOCOL.md NIE zaktualizowany mimo AGENTS §5.6 (nowy typ wiadomości => PROTOCOL.md + ENTRY.md w tym samym commicie). To realny brak.

## 5. Duplikaty z core/ i niezgodności pól (najważniejsze)
net/ nie używa żadnego z: core::Sequencer, TickBarrier, HostPacer, DesyncDetector, check_hello, classify_first_frame, FrameDecoder, protocol.hpp. Używa tylko Result/Errc/Hash256/Bytes/types z core. AGENTS §2.1 mówi, że protokół, ramki, kolejka lockstepu, bariera, sumy stanu żyją w core/ z testami w tests/core/ - PR tworzy równoległą implementację w net/. Sam PR to zauważa (pytanie 6), ale scalenie przerzuca na później.

Duplikaty funkcjonalności:
| core/ | net/ |
| Sequencer (submit, emit_next, sort company/client/seq, limity) | LockstepHost::handle_cmd_submit/advance_tick + pending_cmds_ |
| TickBarrier (on_bundle, may_simulate, complete_tick) | LockstepClient::handle_tick_bundle/can_execute_next_tick/consume_next_tick |
| HostPacer (can_emit, on_tick_done) | can_advance_tick, next_expected_tick, handle_tick_ack |
| DesyncDetector (record_host/record_client, okno 64) | check_checksum_pair, waiting_client_checksums_, prune_checksums (stała 64) |
| check_hello + classify_first_frame | handle_hello + blok pre-handshake w handle_raw_message |
| FrameDecoder (strumień TCP, ramki) + core::ITransport (strumień bajtów) | decode_packet na gotowej wiadomości + net::ITransport (wiadomości) |
| ByteWriter/Reader | używa core byte_io (OK, brak duplikatu) |

Niezgodności na drucie (ten sam magic, ten sam proto_ver=1, te same numery MsgType, różne ładunki - peer core i peer net źle się zdekodują, bez wykrycia wersji):
- 0x0001 HelloReq: core ma hook_set_sha256, bez has_local_save/save_sha256; net ma bridge_sha256 + has_local_save + save_sha256.
- 0x0002 HelloAccept: core {client_id, company, nonce, lua_seed, state_sum_interval_ticks, tick_rate_hz}; net dodaje start_tick, input_delay_ticks, sim_speed, paused, save_sha256, need_save_transfer, peers[], a state_sum_interval -> checksum_interval_ticks.
- 0x0003 HelloReject: net dodaje host_proto_ver; RejectReason inne liczby: core ServerFull=5, FailClosed=6, BadHandshake=7; net SaveMismatch=5, ServerFull=6, FailClosed=7, BadHandshake=8; core HookHashMismatch=3 vs net BridgeHashMismatch=3.
- 0x0004/0x0005 Heartbeat: core {timestamp_us}/{echo_timestamp_us, completed_tick}; net {ping_id, sender_time_ms}/{ping_id, echo, completed_tick}.
- 0x0006 Disconnect: DisconnectReason: core ResyncFailed=4, HostShutdown=5, Kicked=6, FailClosedLocal=7; net Desync=4, SyncFailed=5, HostShutdown=6, Kicked=7, FailClosedLocal=8.
- 0x0101 CmdSubmit: core {nonce, seq, company, cmd_kind u16, optional bbox, cmd_data}; net {nonce, seq, company, OpaqueCommand{tag, payload}} - bez bbox.
- 0x0102 CmdAck: core bez nonce; net z nonce. CmdRejectReason inne (core OwnershipDenied=1, BboxConflict=2, InvalidNonce=3, UnknownCmd=4, ResyncInProgress=5, QueueFull=6; net InvalidNonce=1, NotReady=2, QueueFull=3, OutOfOrderSeq=4, PayloadTooLarge=5, PermissionDenied=6, DesyncHalted=7).
- 0x0103 TickBundle: net dodaje paused, sim_speed; BundleCmd vs ScheduledCommand (cmd_kind vs tag).
- 0x0104: core TickDone vs net TickAck (te same pola, inna nazwa/typ w kodzie).
- 0x0201: core StateSum{tick, sums[sum_id,value]} vs net StateChecksum{tick, combined_hash, components}.
- 0x0202 DesyncNotice: core {nonce, tick, sum_id}; net {nonce, tick, diverging_client_id, component_id, host_value, client_value}.
- 0x0203-0x0205: core ResyncStart/Chunk/End (zstd, compressed/uncompressed bytes, codec) vs net SaveTransferStart/Chunk/End (bez zstd, z sha256, start_tick). core ma też ResyncReady (0x0206) i ResyncAbort (0x0207); net ma w tych miejscach JoinReady (0x0009), PeerJoined/Left, SessionStart, SimControlReq (0x0105) - różne przestrzenie numerów.
- Brak w net: resync w trakcie sesji (nowy nonce po desync), zstd, bbox/BboxConflict, OwnershipDenied.
- Brak w core: hot-join, PeerJoined/Left, SessionStart, SimControl, pauza w bundlu, save_sha256.
Zalecenie do decyzji koordynatora: jeden kanoniczny protokół (core/), net/ jako warstwa sesji nad nim, albo jawnie podbić proto_ver / zmienić numery typów tak, by dwa kodeki nie kolidowały.

## 6. Znalezione błędy i ryzyka (z lektury kodu, nie uruchomione)
1. Hot-join: luka ticków. start_tick w HelloAccept/SaveTransferStart to next_tick_ w chwili wysłania, a SessionStart.start_tick = next_tick_ w chwili JoinReady (session.cpp handle_join_ready). Jeśli host tyka podczas transferu/ładowania, klient startuje od późniejszego ticku niż jego save, ticki i komendy pomiędzy są utracone => desync. Dokument raz mówi, że host nie blokuje gry w trakcie transferu (§2.5 pkt 1), a w pkt 2, że wstrzymuje symulację - sprzeczność; kod niczego nie wymusza (brak dziennika komend do doigrania ani wymuszonej pauzy). Test hot-join nie tyka hosta między akceptacją a gotowością, więc tego nie łapie.
2. Timeout podczas ładowania save: klient w LoadingSave nie wywołuje poll() jeśli ładowanie gry blokuje wątek; host ma idle_timeout 10 s dla wszystkich faz poza AwaitingHello => rozłączenie Timeout. Duży save (spike: 18,7 MB mała mapa, spec do ~400 MB) ładuje się dłużej. Potrzebny osobny, dłuższy timeout dla faz AwaitingSaveTransfer/AwaitingReady.
3. Wyścig kanałów przy desync: DesyncNotice idzie po Control, TickBundle po Lockstep. Klient po DesyncNotice ma stan Desynced; TickBundle w stanie != Running powoduje fail_protocol("TickBundle outside Running state") i rozłączenie ProtoError (handle_tick_bundle). Na transporcie z niezależnymi kanałami (ENet/GNS/QUIC) bundle wysłany przed zawiadomieniem może dojść po nim => fałszywy ProtoError zamiast Desync. Na jednym TCP nie wystąpi.
4. Brak walidacji acting_company_id względem firmy slotu (handle_cmd_submit); PermissionDenied używane tylko dla SimControl. OK w v1 (wspólna firma), ale przed Separate Companies luka; core miał OwnershipDenied.
5. Reject/Disconnect natychmiast po send: drop_peer/reject robi send i transport_.disconnect(peer) w tej samej chwili. W InMemory działa; w adapterze TCP/ENet zamknięcie może wyrzucić niewysłany HelloReject/Disconnect (potrzebny flush / disconnect_later). Do zapisania w kontrakcie ITransport.
6. Nieograniczona liczba slotów AwaitingHello (peers_ rośnie na każde PeerConnected; czyszczone tylko timeoutem 5 s) - potencjalny zalew; brak limitu w warstwie sesji.
7. client_seq: w handle_cmd_submit slot.last_client_seq jest podbijane zanim sprawdzi się rozmiar payloadu (odrzucona zbyt duża komenda i tak zużywa seq) - drobne. SimControlReq współdzieli sekwencję client_seq z komendami i odpowiada CmdAck na Control.
8. Klient po notify_save_loaded(ok=false) przechodzi w Disconnected bez zamknięcia transportu i bez zdarzenia ClientDisconnected.
9. Kodek zakłada transport wiadomościowy. Adapter TCP musi dodać własne ramkowanie (albo użyć core::FrameDecoder), więc przy A będzie podwójne ramkowanie lub nietrywialny adapter nad core::ITransport (strumień). Dokument opisuje to jako "adapter nad core::ITransport", ale core::ITransport jest strumieniowy, a net::ITransport wiadomościowy - nie jest to ten sam interfejs ani trywialne.
10. Dwa różne interfejsy o tej samej nazwie ITransport (mf3::core vs mf3::net) - ryzyko pomyłek.
11. Nazwa bridge_sha256 ("hash DLL / kanoniczny zestaw hooków") rozmywa wymaganie AGENTS §2.3 (hash aktywnych hooków, canonical_hook_set w core). Hash DLL różni się między buildami nawet przy tych samych hookach.

## 7. Otwarte pytania z PR + dodatkowe
Z PR: (1) transport v1; (2) NAT v1 vs v2; (3) tylko lobby czy hot-join; (4) częstotliwość ticków w pauzie; (5) GameSetSpeed jako SimControlReq czy zwykły OpaqueCommand; (6) scalenie net/ z core/.
Dodatkowe: który licznik gry to "tick" (tickCount vs updateCount); czy komendy wykonują się w pauzie; jak serializować Command/Proposal (spike §10: nie sprawdzone); per-skryptowy seed math.random; czy lua_seed ma się zmieniać po resyncu; polityka resync po desync (v1: pełny reload save hosta wg HANDOFF - net/ go nie ma).

## 8. Stan CI
Wszystkie 4 zadania zielone na d9dbbe2 (format, linux-clang+tidy, linux-gcc, windows-msvc). PR mergeable, nie draft. Poprawka d9dbbe2 dotyczyła MSVC C4456 i tidy 18.
