# Ponowny review PR #6 (commit 6ed0061)

Stan: open, nie draft, mergeable/clean. CI na 6ed0061: format, linux-clang (+tidy), linux-gcc, windows-msvc wszystkie success (ctest uruchamiany na każdym presecie, więc test TCP loopback przeszedł też na Windows). Lokalnie gcc: 84/84. Zakres: 33 pliki, +4565/-53.

## 1. Punkty z opisu agenta vs kod
| Punkt | Wynik |
| core: jeden protokół, tylko nowe typy | TAK. MsgType: dodane 0x0007-0x000A, 0x0106 (0x0105 zostawione). Nic nie usunięte |
| HelloReq/HelloAccept save_sha256, start_tick, input_delay, paused, sim_speed, peers | TAK (protocol.cpp). Peers ≤ 64, sim_speed walidowane (0,1,2,4) |
| RejectReason SaveMismatch=8 | TAK, 1..7 bez zmian |
| TickBundle paused/sim_speed, SimControlReq | TAK |
| CmdRejectReason 7..10 dopisane | TAK, 0..6 bez zmian |
| bbox i Resync* zachowane | TAK (0x0203-0x0207 bez zmian) |
| Konfigurowalny limit cmd_data (16 KiB, sufit 512 KiB) | TAK w CmdSubmit/TickBundle::decode i SequencerConfig; ALE patrz błąd B2 |
| check_hello z save_sha256 | TAK (ostatni w kolejności) |
| Sequencer pauza/prędkość, TickBarrier/HostPacer reset, paused_for_next | TAK |
| Duplikaty usunięte (codec, transport.hpp, types.hpp, test_codec) | TAK, plików nie ma |
| Hot-join i SaveTransfer* usunięte | TAK w kodzie i testach (zero trafień poza docs) |
| FramedConnection (FrameDecoder, priorytety, close_gracefully) | TAK. Kolejki Control>Lockstep>Bulk, ramka nie jest rozrywana |
| TcpStream/TcpListener, TCP_NODELAY | TAK, test sprawdza getsockopt |
| LockstepHost/Client na core::Sequencer/TickBarrier/HostPacer/DesyncDetector/check_hello/classify_first_frame/effective_reject_reason/FrameDecoder | TAK, bez własnych odpowiedników |
| Wyścig DesyncNotice vs TickBundle | NAPRAWIONE (Desynced ignoruje bundle/ack z tym samym nonce) + test |
| max_pending_handshakes | TAK (accept_connection zamyka nadmiar, Errc::TooLarge) + test |
| client_seq tylko po akceptacji | TAK dla CmdSubmit i SimControlReq + test |
| notify_save_loaded(false) | TAK: JoinReady(ok=false), graceful close, ClientDisconnected(ResyncFailed) |
| loading_timeout_ms 300 s | TAK dla AwaitingReady (host) i LoadingSave/WaitingStart (klient) |
| bridge_sha256 -> hook_set_sha256 | TAK |
| PROTOCOL.md/NET_DESIGN.md/ENTRY.md | zaktualizowane (patrz §5) |

## 2. Zmiany numerów istniejących typów w core vs main
Żadnych. MsgType, RejectReason 1-7, CmdRejectReason 0-6, CmdKind 0-1, DisconnectReason, ResyncCodec bez zmian; tylko dopisania. Uwaga: ZMIENIŁY SIĘ układy ładunków istniejących wiadomości (HelloReq +32 B, HelloAccept +pola, TickBundle +2 B), a proto_ver nadal = 1. Przed jakimkolwiek wydaniem OK (brak wdrożonych peerów), ale to zmiana drutu bez podbicia wersji. Nowa walidacja CmdAck (accepted=0 => scheduled_tick=0) też zmienia dekodowanie.

## 3. Duplikaty prymitywów core w net/
Brak duplikatów logiki: sekwencer, bariera, pacer, detektor desyncu, check_hello, ramkowanie, Hash256/Result/Errc/ByteWriter wszystkie z core. Drobne:
- net::OpaqueCommand (cmd_kind + payload + bbox) to cienka kopia pól CmdSubmit/BundleCmd - akceptowalne jako API aplikacji.
- session.hpp includuje memory_transport.hpp tylko dla TimeMs (sprzężenie z implementacją testową).
- core/net/transport.hpp nadal mówi "WinSock2 in game_bridge/", a ENTRY.md wiersz game_bridge nadal wymienia "Planowane: WinSock2", gdy TCP jest teraz w net/. Rozjazd dokumentacji.

## 4. JoinReady/SessionStart/PeerJoined/PeerLeft bez hot-joinu
- Jako per-klientowy handshake (JoinReady = "załadowałem zapis o tym hashu", SessionStart = start od start_tick) mają sens także w lobby.
- Martwe ścieżki SaveTransfer: brak (stany AwaitingSaveTransfer/need_save_transfer/Bulk usunięte). Priority::Bulk istnieje, ale nikt go nie używa (rezerwa pod Resync*, których net/ nie implementuje).
- PROBLEM (potwierdzony testem, B1): nie ma pojęcia "lobby zamknięte". SessionStart jest wysyłany każdemu klientowi osobno, a host dopuszcza nowego klienta o zgodnym save_sha256 w dowolnym momencie. Nowy klient dostaje start_tick = bieżący next_tick hosta, choć jego zapis jest ze startu. To jest ukryty hot-join bez doigrania ticków.
- Resync: PROTOCOL.md opisuje DESYNCED -> LOADING -> RESYNC_*, ale net/ resyncu nie ma (host po desync tylko staje, a Resync* od klienta/hosta daje ProtoError). Przepływ opisany w doku jest nieobecny w kodzie.

## 5. PROTOCOL.md vs kod
Zgodne: układy HELLO_REQ/ACCEPT, PEER_*, JOIN_READY, SESSION_START, TICK_BUNDLE, SIM_CONTROL_REQ, kody RejectReason/CmdRejectReason, NATIVE_CMD=2, limity. Niezgodności/uwagi:
- Dokument sugeruje wykonywanie "RESYNC_*" po desync - brak w kodzie (j.w.).
- "TICK_BUNDLE także w pauzie przy 5 Hz" podane jako ustalenie w PROTOCOL.md bez znacznika [DO WERYFIKACJI] (znacznik jest tylko w NET_DESIGN). tick_rate_hz=5 i komendy w pauzie nadal niepotwierdzone w spike_40444.
- cmd_kind: NATIVE_CMD wprowadzone, ale dokument nie mówi, czym API_CMD różni się od NATIVE_CMD ani gdzie idzie WorldBuildProposal (Proposal w Lua vs SimpleProposal).
- max_cmd_data nie jest nigdzie w drucie (patrz B2), a doc nie mówi, że oba końce muszą mieć ten sam limit.
- Brak znacznika, że proto_ver=1 zmienił layouty.

## 6. Błędy i ryzyka (B1-B3 odtworzone w scratchowym teście poza repo, niczego w repo nie zmieniałem)
B1 (ważny). Spóźnione dołączenie jest po cichu akceptowane. Test: klient A Running, host tyka 5 ticków, klient B z tym samym save_sha256 handshake'uje się => B Running z next_tick()==5. B ma zapis z ticku 0, więc pierwsza komenda/tick daje desync. Dokumenty mówią "hot-join odłożony do v2", ale kod tego nie blokuje. Potrzebny guard (np. nowy RejectReason typu SessionInProgress albo odrzucenie JoinReady gdy next_tick > start_tick).
B2 (ważny dla zamierzonej funkcji). max_cmd_data_bytes nie jest negocjowany. Test: host z limitem 64 KiB, klient z domyślnym 16 KiB; host wysyła bundle z komendą 24 KiB => klient dekoduje z cap 16 KiB, ProtoError i rozłącza się. Cała idea "duże WorldBuildProposal" załamuje się przy rozjechanych konfigach. Limit powinien iść w HelloAccept albo być stały.
B3 (średni, znany). acting_company_id nie jest sprawdzany względem firmy gracza; OwnershipDenied (1) nie jest nigdzie używane w core ani net. Test: klient z firmą 1 wysyła komendę jako firma 99 => accepted. OK dla wspólnej firmy v1, luka przed Separate Companies.
B4. Zamknięcie TCP z nieprzeczytanymi danymi przychodzącymi wysyła RST; HelloReject/Disconnect z close_gracefully mogą zostać zgubione u peera mimo drenażu po stronie nadawcy (brak shutdown(SHUT_WR) i dociągnięcia do EOF). To mój wniosek z lektury (tcp_transport.cpp close()), nie odtworzony.
B5. TcpStream::connect jest blokujące (connect przed set_nonblocking): w wątku gry zawiesi grę do timeoutu systemowego przy niedostępnym hoście.
B6. TcpListener::bind: AF_UNSPEC + AI_PASSIVE bierze pierwszy wynik; brak IPV6_V6ONLY=0 / próby dual-stack, więc deklarowane "IPv4/IPv6" zależy od kolejności getaddrinfo i systemu (nieprzetestowane poza 127.0.0.1). TcpListener::accept zwraca Closed także przy błędzie jednego połączenia (set_tcp_nodelay), co wygląda jak śmierć listenera.
B7 (drobne). Host przekazuje slot.last_activity_ms (a nie bieżący czas) jako started_ms drenażu przy kick/shutdown/dropach z handlerów; przy starym last_activity limit drenażu 2 s liczy się od dawnej chwili, więc przy zablokowanym send połączenie zostanie zamknięte wcześniej (flush przed zamknięciem nadal się wykona). Sequencer odrzuca zbyt dużą komendę kodem QueueFull (wprowadza w błąd). HelloAccept z ≥ ~55 peerami przekroczyłby pre-handshake limit 4 KiB u klienta (max_clients domyślnie 8, brak walidacji konfiguracji). Klient w LoadingSave nie wysyła heartbeatów; host w AwaitingReady ich nie wymaga (OK), ale ClientState::Rejected/Disconnected nie ma ścieżki ponownego connect.
B8. Test TCP korzysta z prawdziwego loopbacka (port 0, sleep 5 ms x100) - w CI przeszedł; ryzyko flaky na wolnych runnerach niskie, ale niezerowe.

## 7. Wnioski
Kierunek poprawny i zgodny z decyzjami: jeden protokół w core/, brak duplikatów, numery stabilne, CI zielone, poprawki z pierwszego review wprowadzone i przetestowane.
REKOMENDACJA: nie mergować jeszcze; merge po dwóch małych poprawkach: (1) guard na spóźnione dołączenie (B1), (2) przekazanie/ujednolicenie limitu cmd_data (B2). B3 (ownership) i B4-B7 do osobnych zgłoszeń/follow-upu, ale B3 koniecznie przed Separate Companies. Dodatkowo doprecyzować w PROTOCOL.md: brak resync w net/, różnica API_CMD/NATIVE_CMD, zmiana layoutów przy proto_ver=1, znacznik [DO WERYFIKACJI] przy 5 Hz w pauzie.
