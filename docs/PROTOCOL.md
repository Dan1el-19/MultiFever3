# Protokół sieciowy `MultiFever3` v1

Status: szkic v1 do implementacji (przed wydaniem — `proto_ver = 1` nie jest jeszcze zamrożone; layouty `HELLO_REQ`, `HELLO_ACCEPT` i `TICK_BUNDLE` uległy zmianie w ramach `proto_ver = 1`, patrz §9). Wartości oznaczone **[DO WERYFIKACJI]** zależą od spike'u (`docs/SPIKE.md`) lub pomiarów i mogą się zmienić przed zamrożeniem `proto_ver = 1`.

## 1. Założenia

- Transport: jedno połączenie TCP (IPv4/IPv6, listener dual-stack `[::]` z `IPV6_V6ONLY = 0` i fallbackiem na IPv4) na jednym porcie hosta, domyślnie `27050`. Gniazda BSD / WinSock2 (`net/`) za cienką warstwą `ITransport` (`core/`). Brak drugiego kanału, brak `BULK_ATTACH`, brak `session_token`.
- `TCP_NODELAY = 1`.
- Topologia: host jest sekwencerem. Klienci nie łączą się między sobą.
- Kolejność bajtów: little-endian. Wszystkie pola mają stałą szerokość. **Żadnych floatów w protokole** (współrzędne i wartości ułamkowe jako liczby stałoprzecinkowe całkowite).
- Napisy: `uint16 len` + bajty UTF-8 (bez `\0`). Tablice: `uint32 count` + elementy. Bloby: `uint32 len` + bajty. Każdy `count`/`len` jest sprawdzany względem `payload_len` przed alokacją.
- Szyfrowanie i uwierzytelnianie: brak w v1 (świadomy koszt braku OpenSSL). Sesje przez zaufaną sieć/VPN. Hasło sesji i szyfrowanie: v2.
- Kompresja: tylko dla transferu save'a (sekcja 6). Ramki kontrolne nie są kompresowane, więc nie ma podwójnej kompresji.

## 2. Nagłówek ramki (16 B)

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u32 | `magic` | `0x33464D21` (bajty `21 4D 46 33`, "!MF3") |
| 0x04 | u16 | `proto_ver` | `1` |
| 0x06 | u16 | `msg_type` | `MsgType` (sekcja 3) |
| 0x08 | u32 | `flags` | zarezerwowane, w v1 zawsze `0`; niezerowe = błąd protokołu |
| 0x0C | u32 | `payload_len` | bajty ładunku |

### Limity (naruszenie = `DISCONNECT(PROTO_ERROR)` i zamknięcie gniazda)

| Faza połączenia | Maks. `payload_len` |
| :--- | :--- |
| Przed `HELLO_ACCEPT` (host) | 4 KiB |
| Po `HELLO_ACCEPT` | 1 MiB |
| `RESYNC_CHUNK` | `chunk_len` ≤ 256 KiB (wlicza się w limit 1 MiB) |

Pierwsza ramka od klienta musi być `HELLO_REQ`, w ciągu 5 s od akceptacji TCP **[DO WERYFIKACJI: wartości timeoutów kalibrowane pomiarem]**.

### Niezgodność wersji (`PROTO_MISMATCH`)

- Zły `magic` na pierwszej ramce: host zamyka gniazdo bez odpowiedzi.
- Poprawny `magic`, `msg_type = HELLO_REQ`, inny `proto_ver`: host odpowiada `HELLO_REJECT(PROTO_MISMATCH)` z **własnym** `proto_ver` w nagłówku i zamyka gniazdo. Układ `HELLO_REJECT` jest zamrożony między wersjami protokołu. Klient, który dostaje `HELLO_REJECT` z innym `proto_ver` w nagłówku, traktuje to jako `PROTO_MISMATCH` i pokazuje obie wersje.
- Po udanym handshake `proto_ver` w każdej ramce musi być równy uzgodnionemu.

## 3. Typy wiadomości

Limity zawartości (naruszenie = błąd dekodowania, `DISCONNECT(PROTO_ERROR)`): `player_name` ≤ 64 B, tekst w `HELLO_REJECT`/`DISCONNECT` ≤ 512 B, `peers` w `HELLO_ACCEPT` ≤ 54 (maksymalna liczba 74-bajtowych wpisów `PeerInfo` mieszcząca się razem z 82 B stałych pól w limicie 4 KiB pre-handshake), `cmd_data` ≤ `MAX_CMD_DATA = 512 KiB` (stała protokołu używana przy dekodowaniu po obu stronach — mieści m.in. duże `WorldBuildProposal` ulicy; host może dodatkowo ograniczyć akceptowany rozmiar komendy polityką `SequencerConfig::max_cmd_bytes`, odrzucając nadmiarowe komendy kodem `CMD_ACK(PAYLOAD_TOO_LARGE)` bez zrywania połączenia), `TICK_BUNDLE` ≤ 4096 komend i ≤ 512 KiB danych komend, `STATE_SUM` ≤ 1024 wpisów, `RESYNC_CHUNK.data` ≤ 256 KiB. Host nie przyjmuje komend ponad limit komend/bajtów na tick (`QUEUE_FULL`), więc bundle zawsze mieści się w limicie ramki 1 MiB. `CMD_ACK`: `accepted = 1` wtedy i tylko wtedy, gdy `reject_reason = 0` (przy `accepted = 0` `scheduled_tick = 0`). Wartości bool to dokładnie `0` lub `1`. Dozwolone wartości `sim_speed`: `0`, `1`, `2`, `4`.

### 3.1. Sesja (`0x00xx`)

| Kod | Nazwa | Kier. | Ładunek |
| :--- | :--- | :--- | :--- |
| `0x0001` | `HELLO_REQ` | C→H | `u32 game_build`, `u32 mf3_version` (`major<<16 \| minor<<8 \| patch`), `u8 hook_set_sha256[32]`, `u8 mod_set_sha256[32]`, `u8 save_sha256[32]`, `string player_name` (≤ 64 B), `u32 client_caps` |
| `0x0002` | `HELLO_ACCEPT` | H→C | `u32 client_id`, `u32 assigned_company_id`, `u64 world_session_nonce`, `u64 lua_seed`, `u32 state_sum_interval_ticks`, `u32 tick_rate_hz`, `u8 save_sha256[32]`, `u64 start_tick`, `u32 input_delay_ticks`, `u8 paused`, `u8 sim_speed`, `u32 peer_count`, tablica `{u32 client_id, u32 company_id, string player_name}` |
| `0x0003` | `HELLO_REJECT` | H→C | `u16 reason_code`, `string message` |
| `0x0004` | `HEARTBEAT_PING` | H↔C | `u64 timestamp_us` |
| `0x0005` | `HEARTBEAT_PONG` | H↔C | `u64 echo_timestamp_us`, `u64 completed_tick` |
| `0x0006` | `DISCONNECT` | H↔C | `u16 reason_code`, `string message` |
| `0x0007` | `PEER_JOINED` | H→C | `{u32 client_id, u32 company_id, string player_name}`, `u64 join_tick` |
| `0x0008` | `PEER_LEFT` | H→C | `u32 client_id`, `u16 reason_code` (jak `DISCONNECT`), `u64 leave_tick` |
| `0x0009` | `JOIN_READY` | C→H | `u64 world_session_nonce`, `u8 loaded_save_sha256[32]`, `u8 ok` |
| `0x000A` | `SESSION_START` | H→C | `u64 world_session_nonce`, `u64 start_tick`, `u8 paused`, `u8 sim_speed` |
| `0x000B` | `MOD_MANIFEST` | H→C | bajty `encode_manifest` (`core/include/mf3/core/modset/mod_sync_codec.hpp`, układ w `docs/MOD_SYNC.md` §5); tylko po `HELLO_ACCEPT`, do 1 MiB; w fazie lobby host może wysłać go ponownie, gdy wybierze inny zapis (D-131): nowy manifest zastępuje poprzedni, a zaraz po nim idzie `LOBBY_STATE` z nowym zapisem; po `LOBBY_START` to błąd protokołu |
| `0x000C` | `MOD_SYNC_STATUS` | C→H | bajty `encode_status` (stan, postęp, aktywny mod, lista problemów); tylko w fazie lobby |
| `0x000D` | `LOBBY_START` | H→C | pusty ładunek: wszyscy klienci lobby zgłosili `READY`, wczytaj zapis i odpowiedz `JOIN_READY` |
| `0x000E` | `LOBBY_STATE` | H→C | `save_name` (string ≤ 256), `save_sha256`, `u32 count` (≤ 55 = `kMaxPeersInHello` + 1) graczy: `u32 client_id` (host = 0, pierwszy), `string player_name`, `u8 ready` (0/1), `u32 issue_count` (pełna liczba problemów), `blob status` (bajty `encode_status`, ≤ 16 problemów, ≤ 64 KiB). Tylko w fazie lobby: pierwszy zaraz po `MOD_MANIFEST`, potem po każdej zmianie (dołączenie, odejście, zmiana statusu lub znacznika gotowości, zmiana danych hosta), nie częściej niż co 200 ms, nie po `LOBBY_START`. Dane ekranu lobby joina (D-124) |
| `0x000F` | `LOBBY_READY` | C→H | `u8 ready` (0/1): znacznik gotowości gracza w lobby; tylko w fazie lobby, liczony do tego samego limitu częstości co `MOD_SYNC_STATUS` (D-124) |
| `0x0010` | `LOBBY_SAVE_REQ` | C→H | `save_sha256`: prośba o zapis lobby (hash z `LOBBY_STATE`); tylko w fazie lobby, po `MOD_MANIFEST`, liczona do limitu częstości `MOD_SYNC_STATUS`. Nowa prośba zastępuje trwające przesyłanie tego klienta. Odmowa: `LOBBY_SAVE_ABORT` z `transfer_id` = 0 (D-128) |
| `0x0011` | `LOBBY_SAVE_START` | H→C | `u64 transfer_id` (≠ 0), `u8 codec` (1 = jedna ramka zstd, jak `RESYNC_START`), `u64 uncompressed_bytes`, `save_sha256`. Klient, który nie czeka na zapis, odpowiada `LOBBY_SAVE_ABORT(CANCELLED)` (D-128) |
| `0x0012` | `LOBBY_SAVE_CHUNK` | H→C | `u64 transfer_id`, `u64 byte_offset` (ciągłe, rosnące), `blob data` (1..256 KiB skompresowanych bajtów); priorytet `Bulk`, budżet ramek na `poll()` jak w resyncu (D-128) |
| `0x0013` | `LOBBY_SAVE_END` | H→C | `u64 transfer_id`, `u64 compressed_bytes`, `save_sha256`. Klient sprawdza rozmiar, koniec ramki zstd i SHA-256, potem zatwierdza plik (D-128) |
| `0x0014` | `LOBBY_SAVE_ABORT` | oba | `u64 transfer_id`, `u8 error` (1 `UNAVAILABLE`, 2 `TOO_LARGE`, 3 `READ_FAILED`, 4 `HASH_MISMATCH`, 5 `WRITE_FAILED`, 6 `TIMEOUT`, 7 `CANCELLED`, 8 `BAD_STREAM`): koniec przesyłania bez zapisu, połączenie zostaje. `LOBBY_START` kończy trwające przesyłania (`CANCELLED`). Nieaktualny `transfer_id` jest ignorowany (D-128) |

- `client_caps`: maska bitowa. Bit 0 = `kCapModhubSync` (faza lobby i synchronizacja modów, `docs/MOD_SYNC.md` §9, D-114): host z manifestem przyjmuje takiego klienta bez porównywania `mod_set_sha256` i `save_sha256`, odpowiada `HELLO_ACCEPT` i `MOD_MANIFEST` i nie daje mu `SESSION_START`, dopóki każdy klient lobby nie zgłosi `READY` i host nie wyśle `LOBBY_START`; host bez manifestu odrzuca go kodem `FAIL_CLOSED`, a po `LOBBY_START` kodem `SESSION_IN_PROGRESS`. Pozostałe bity zarezerwowane, wysyłać `0`, nieznane bity ignorować.
- `lua_seed`: w protokole `u64`; Lua 5.2 oczekuje `unsigned int` w `luai_makeseed`, więc hook używa dolnych 32 bitów (potwierdzone dla builda 40444 w `docs/spike_40444.md`).
- `assigned_company_id`: w v1 (wspólna firma) wszyscy dostają ten sam identyfikator. Pole istnieje od początku pod Separate Companies.
- `world_session_nonce`: licznik generacji sesji świata. Zmienia się przy każdym załadowaniu save'a (start, resync). Jest też nonce'em reseedu `math.random` w `game_bridge` (`set_reseed_world_nonce`): warstwa sesji ustawia go z `HELLO_ACCEPT`/`SESSION_START`/`RESYNC_START` przed symulacją po każdym wczytaniu świata, więc u wszystkich peerów jest równy.
- `save_sha256`: v1 startuje wyłącznie ze wspólnego zapisu posiadanego przez hosta i klientów; niezgodność odrzuca handshake kodem `SAVE_MISMATCH`. Hot-join i transfer zapisu przy dołączaniu odłożono do v2 (`RESYNC_*` w §3.3 służy wyłącznie do resyncu po desyncu).

`HELLO_REJECT.reason_code`:

| Kod | Nazwa |
| :--- | :--- |
| 1 | `PROTO_MISMATCH` |
| 2 | `BUILD_MISMATCH` |
| 3 | `HOOK_HASH_MISMATCH` |
| 4 | `MOD_MISMATCH` |
| 5 | `SERVER_FULL` |
| 6 | `FAIL_CLOSED` (host jest w trybie fail-closed) |
| 7 | `BAD_HANDSHAKE` (ładunek niepoprawny) |
| 8 | `SAVE_MISMATCH` (niezgodny `save_sha256` wspólnego zapisu) |
| 9 | `SESSION_IN_PROGRESS` (sesja już wystartowała, `next_tick > start_tick`; w v1 brak hot-join) |

`DISCONNECT.reason_code`:

| Kod | Nazwa |
| :--- | :--- |
| 1 | `NORMAL` |
| 2 | `PROTO_ERROR` |
| 3 | `TIMEOUT` |
| 4 | `RESYNC_FAILED` |
| 5 | `HOST_SHUTDOWN` |
| 6 | `KICKED` |
| 7 | `FAIL_CLOSED_LOCAL` |
| 8 | `RESYNC_TIMEOUT` (przekroczony limit czasu transferu lub wczytywania zapisu podczas resyncu) |
| 9 | `RESYNC_HASH_MISMATCH` (niezgodny `save_sha256` pobranego lub wczytanego zapisu) |
| 10 | `RESYNC_TOO_LARGE` (zapis przekracza dopuszczalny limit rozmiaru) |

### 3.2. Lockstep (`0x01xx`)

| Kod | Nazwa | Kier. | Ładunek |
| :--- | :--- | :--- | :--- |
| `0x0101` | `CMD_SUBMIT` | C→H | `u64 world_session_nonce`, `u64 client_seq`, `u32 acting_company_id`, `u16 cmd_kind`, `u8 has_bbox`, `i32 bbox_q8[6]` (tylko gdy `has_bbox=1`), `u32 cmd_len`, `u8 cmd_data[cmd_len]` |
| `0x0102` | `CMD_ACK` | H→C | `u64 client_seq`, `u8 accepted`, `u16 reject_reason`, `u64 scheduled_tick` |
| `0x0103` | `TICK_BUNDLE` | H→C | `u64 world_session_nonce`, `u64 target_tick`, `u64 granted_tick`, `u8 paused`, `u8 sim_speed`, `u32 cmd_count`, tablica `{u32 acting_company_id, u32 client_id, u64 client_seq, u16 cmd_kind, u32 cmd_len, u8 cmd_data[cmd_len]}` |
| `0x0104` | `TICK_DONE` | C→H | `u64 world_session_nonce`, `u64 completed_tick` |
| `0x0106` | `SIM_CONTROL_REQ` | C→H | `u64 world_session_nonce`, `u64 client_seq`, `u8 action` (`1 = SET_PAUSE`, `2 = SET_SPEED`), `u8 value` |

- `bbox_q8`: osie-wyrównany prostopadłościan `{min_x, min_y, min_z, max_x, max_y, max_z}`, liczby `i32` w jednostkach 1/256 m (Q24.8). Zakres ±8 388 607 m **[DO WERYFIKACJI: zakres i jednostka współrzędnych świata TF3]**. W v1 host używa bbox tylko do odrzucania kolizji (`BBOX_CONFLICT`), kolejność hosta rozstrzyga.
- `cmd_kind`: `0` zarezerwowane (nieprawidłowe);
  - `1 = API_CMD`: komendy wykonywane przez warstwę Lua (`api.cmd.*`),
  - `2 = NATIVE_CMD`: natywne komendy przechwycone na `CommandList::Add` (warianty `CmdData::*`, w tym `WorldBuildProposal`, `VehicleBuy`, `LineCreate`). **Format binarny ładunku `cmd_data` (w szczególności `WorldBuildProposal`) jest TBD** — badany równolegle pod kątem natywnej serializacji `CmdData::U<Nazwa>::serdataValue`.
  - `3 = SAVE_NOW`: zamówienie zsynchronizowanego zapisu (autozapis P1, `docs/AUTOSAVE_DESIGN.md` §6). **Tylko host** (`CMD_ACK` `PERMISSION_DENIED` dla klienta), `cmd_data` = 6 bajtów: `u8 slot` (1 albo 2), `u8 flags` (bit 0: z timera autozapisu gry, reszta 0), `u32 save_seq`; zły ładunek: `UNKNOWN_CMD`. Każdy peer zapisuje własny plik na `target_tick`, po wykonaniu komend ticku i przed krokami gry.
- `CMD_ACK.reject_reason` (gdy `accepted = 0`): `1 = OWNERSHIP_DENIED`, `2 = BBOX_CONFLICT`, `3 = INVALID_NONCE`, `4 = UNKNOWN_CMD`, `5 = RESYNC_IN_PROGRESS`, `6 = QUEUE_FULL`, `7 = OUT_OF_ORDER_SEQ`, `8 = PERMISSION_DENIED`, `9 = NOT_READY`, `10 = DESYNC_HALTED`, `11 = PAYLOAD_TOO_LARGE` (komenda mieści się w stałej protokołu `MAX_CMD_DATA = 512 KiB`, ale przekracza politykę hosta `SequencerConfig::max_cmd_bytes`). Przy `accepted = 1` `reject_reason = 0`. Host podbija `last_client_seq` klienta wyłącznie po zaakceptowaniu komendy/żądania.
- `scheduled_tick`: przy odrzuceniu `0`.
- `TICK_BUNDLE` jest wysyłany dla każdego ticku lockstepu (także pusty, `cmd_count = 0`, oraz w pauzie gry przy docelowej częstotliwości `tick_rate_hz = 5` Hz **[DO WERYFIKACJI]**). Komendy w bundlu wykonują się na początku `target_tick`, a pola `paused` i `sim_speed` określają deterministyczny stan pauzy/prędkości na tym ticku. Ticki z przedziału `(target_tick, granted_tick]` nie mają komend, a klient może ukończyć tick `t` dopiero po odebraniu bundla z `target_tick ≤ t ≤ granted_tick`. Bundle muszą przychodzić bez luk: `target_tick` kolejnego bundla = `granted_tick + 1` poprzedniego. Host v1 wysyła `granted_tick = target_tick`; pole zarezerwowane pod grupowanie pustych ticków. Opóźnienie wejścia to parametr hosta: komenda przyjęta, gdy następny niewysłany tick to `T`, dostaje `scheduled_tick = T + input_delay_ticks`. Klient bez bundla dla następnego ticku wstrzymuje symulację i wznawia po następnym bundlu. Host nie wysyła bundla dalej niż `max_lead_ticks` przed najwolniejszym klientem (wg `TICK_DONE`). Brak PID: bariera ticków jest jedynym mechanizmem tempa w v1 (`0x0105` zarezerwowane pod v2).
- `SIM_CONTROL_REQ`: akcje `GameSetSpeed` i pauza gracza są mapowane na `SIM_CONTROL_REQ`. Host sprawdza politykę uprawnień (`HostOnly`, `AnyCanPause`, `Anyone`), planuje pauzę na `next_tick` lub zmianę prędkości/wznowienie na `next_tick + input_delay_ticks` i odpowiada `CMD_ACK`.
- Komendy w bundlu są sortowane deterministycznie: `(acting_company_id, client_id, client_seq)` rosnąco.
- Bundle o niezgodnym `world_session_nonce` klient odrzuca i zgłasza `DISCONNECT(PROTO_ERROR)`. W stanie `DESYNCED` (po `DESYNC_NOTICE`) opóźnione `TICK_BUNDLE` i `CMD_ACK` z bieżącym `world_session_nonce` są bezpiecznie ignorowane, aby utrzymać połączenie pod `RESYNC_*`.

### 3.3. Detekcja desyncu i resync (`0x02xx`)

| Kod | Nazwa | Kier. | Ładunek |
| :--- | :--- | :--- | :--- |
| `0x0201` | `STATE_SUM` | C→H | `u64 world_session_nonce`, `u64 tick`, `u32 sum_count`, tablica `{u16 sum_id, u64 value}` |
| `0x0202` | `DESYNC_NOTICE` | H→C | `u64 world_session_nonce`, `u64 tick`, `u16 sum_id` (pierwsza rozbieżna suma) |
| `0x0203` | `RESYNC_START` | H→C | `u64 transfer_id`, `u8 codec`, `u64 compressed_bytes`, `u64 uncompressed_bytes`, `u64 new_world_session_nonce`, `u64 new_start_tick`, `u8 save_sha256[32]` |
| `0x0204` | `RESYNC_CHUNK` | H→C | `u64 transfer_id`, `u64 byte_offset`, `u32 chunk_len`, `u8 data[chunk_len]` |
| `0x0205` | `RESYNC_END` | H→C | `u64 transfer_id`, `u64 compressed_bytes`, `u8 save_sha256[32]` |
| `0x0206` | `RESYNC_READY` | C→H | `u64 transfer_id`, `u8 status` (`1 = LOADED_OK`, `0 = LOAD_FAILED`), `u8 loaded_save_sha256[32]` |
| `0x0207` | `RESYNC_ABORT` | H↔C | `u64 transfer_id`, `u16 reason_code` (jak `DISCONNECT`) |

- `STATE_SUM`: tanie sumy stanu odczytywane z API Lua co `state_sum_interval_ticks` (z `HELLO_ACCEPT`). Host porównuje własne sumy z sumami klientów dla tego samego ticku. Lista `sum_id` i źródła w API gry: **[DO WERYFIKACJI w spike'u, pkt A.4]**. Wstępnie: `1 = company_money`, `2 = entity_count`, `3 = sim_tick`, `4 = vehicles`, `5 = lines`, `6 = construction`, `7 = lua`, `0x100 = exec_digest` (skrót wykonanych komend, liczony przez `sync/`; `docs/SYNC_DESIGN.md` §7). Od D-112 (za `world_sums=1`, `docs/WORLD_SUMS.md`) dochodzą `8 = road_edges` i `9 = road_nodes`, a `1` niesie salda kont. Wartość `0xFFFFFFFFFFFFFFFF` (`kSumUnsampled`) oznacza „linia nie próbkowana w tym ticku”: host pomija taką linię przy porównaniu (po dowolnej stronie), a brak linii po jednej stronie nadal jest rozbieżnością. Od D-157 (za `world_sums_guard=1`) dochodzi `10 = world_clock`: licznik aktualizacji symulacji w próbkowanym stanie; gdy obie strony próbkowały linię `10` w tym ticku i liczniki się różnią, host pomija przy porównaniu linie `1`, `8`, `9` i `10` (obie gry stoją w innym momencie symulacji). Zmiana tylko wartości `sum_id`, format ramki bez zmian.
- Rozbieżność ⇒ host wysyła `DESYNC_NOTICE`, zatrzymuje emisję kolejnych ticków (`resync_in_progress`), zapisuje diagnostykę (dziennik komend i sum, `ARCHITECTURE.md` §5.3) i startuje resync całej sesji przez `ISaveProvider` (sekcja 6), jeśli provider jest podpięty.
- Zakres `0x03xx` zarezerwowany na v2 (Merkle), `0x0105` na v2 (PID).

#### Układ binarny wiadomości `RESYNC_*` (`0x0203`–`0x0207`)

Wszystkie pola całkowite są little-endian; `save_sha256` / `loaded_save_sha256` to surowe 32 bajty SHA-256.

**`0x0203` `RESYNC_START` (73 B):**

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u64 | `transfer_id` | unikalny identyfikator transferu w sesji hosta (`>= 1`) |
| 0x08 | u8 | `codec` | `1 = ZSTD_FRAME` (pojedyncza ramka zstd z sumą kontrolną ramki) |
| 0x09 | u64 | `compressed_bytes` | `0` przy kompresji strumieniowej w locie (finalny rozmiar niesie `RESYNC_END`), albo znany rozmiar skompresowany |
| 0x11 | u64 | `uncompressed_bytes` | dokładny rozmiar nieskompresowanego zapisu hosta (limit weryfikacji zip-bomb) |
| 0x19 | u64 | `new_world_session_nonce` | nowy nonce sesji świata po przeładowaniu zapisu |
| 0x21 | u64 | `new_start_tick` | początkowy tick lockstepu po wznowieniu sesji (`SESSION_START.start_tick`) |
| 0x29 | u8[32] | `save_sha256` | oczekiwany SHA-256 nieskompresowanych bajtów zapisu |

**`0x0204` `RESYNC_CHUNK` (20 B + `chunk_len` B):**

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u64 | `transfer_id` | identyfikator aktywnego transferu |
| 0x08 | u64 | `byte_offset` | przesunięcie bajtowe w strumieniu skompresowanym (rosnące, ciągłe od `0`) |
| 0x10 | u32 | `chunk_len` | liczba bajtów w `data` (`1 <= chunk_len <= 256 KiB`) |
| 0x14 | u8[`chunk_len`] | `data` | kolejny fragment skompresowanej ramki zstd |

**`0x0205` `RESYNC_END` (48 B):**

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u64 | `transfer_id` | identyfikator zakończonego transferu |
| 0x08 | u64 | `compressed_bytes` | całkowita liczba wysłanych bajtów skompresowanych |
| 0x10 | u8[32] | `save_sha256` | SHA-256 nieskompresowanego zapisu (zgodny z `RESYNC_START.save_sha256`) |

**`0x0206` `RESYNC_READY` (41 B):**

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u64 | `transfer_id` | identyfikator transferu |
| 0x08 | u8 | `status` | `1 = LOADED_OK`, `0 = LOAD_FAILED` (inna wartość = `PROTO_ERROR`) |
| 0x09 | u8[32] | `loaded_save_sha256` | SHA-256 zapisu zweryfikowanego i wczytanego lokalnie przez klienta |

**`0x0207` `RESYNC_ABORT` (10 B):**

| Offset | Typ | Pole | Opis |
| :--- | :--- | :--- | :--- |
| 0x00 | u64 | `transfer_id` | identyfikator przerywanego transferu |
| 0x08 | u16 | `reason_code` | kod przyczyny z `DISCONNECT.reason_code` (m.in. `RESYNC_FAILED`, `RESYNC_TIMEOUT`, `RESYNC_HASH_MISMATCH`, `RESYNC_TOO_LARGE`) |

## 4. Maszyna stanów (klient)

```text
CONNECTING → HELLO_SENT → (HELLO_REJECT → CLOSED)
HELLO_ACCEPT → LOADING_SAVE (weryfikacja/ładowanie wspólnego zapisu o zgodnym save_sha256 → JOIN_READY)
  → WAITING_START (oczekiwanie na SESSION_START)
  → RUNNING (TICK_BUNDLE ↔ TICK_DONE, CMD_SUBMIT ↔ CMD_ACK, SIM_CONTROL_REQ, STATE_SUM, HEARTBEAT)
RUNNING → DESYNCED (DESYNC_NOTICE)
DESYNCED / RUNNING → RESYNC_RECEIVING (RESYNC_START → RESYNC_CHUNK* → RESYNC_END + weryfikacja SHA-256)
  → RESYNC_LOADING (wczytanie zapisu przez ISaveWriter → RESYNC_READY)
  → WAITING_START (SESSION_START z new_world_session_nonce i new_start_tick → RUNNING)
dowolny stan → CLOSED (DISCONNECT, RESYNC_ABORT, błąd protokołu, timeout)
```

W stanie `LOADING_SAVE`/`WAITING_START` oraz w trakcie resyncu (`RESYNC_RECEIVING`/`RESYNC_LOADING`) host odrzuca `CMD_SUBMIT` (`NOT_READY` / `RESYNC_IN_PROGRESS`). W stanach `DESYNCED`, `RESYNC_RECEIVING`, `RESYNC_LOADING` i `WAITING_START` (po resyncu) klient ignoruje opóźnione `TICK_BUNDLE`, `CMD_ACK` i `DESYNC_NOTICE` ze starym `world_session_nonce`, aby utrzymać połączenie bez fałszywego `PROTO_ERROR`.

## 5. Heartbeat i timeouty

Wartości startowe, kalibrowane pomiarem **[DO WERYFIKACJI]**:

| Parametr | Wartość |
| :--- | :--- |
| Czas na `HELLO_REQ` po `accept()` | 5 s |
| `HEARTBEAT_PING` co | 1 s (także podczas transferu i ładowania resyncu) |
| Timeout ciszy w `RUNNING` | 10 s |
| Timeout ładowania startowego (`LOADING_SAVE` / `AwaitingReady`) | 300 s do `JOIN_READY` |
| Timeout przechwycenia zapisu hosta (`resync_capture_timeout_ms`) | 60 s |
| Timeout postępu transferu chunków (`resync_stall_timeout_ms`) | 30 s bez postępu |
| Timeout wczytania zapisu przy resyncu (`resync_load_timeout_ms`) | 300 s: klient od `RESYNC_END` do `RESYNC_READY`, host od `begin_host_load` do `poll_host_load` |
| Łączny limit czasu resyncu (`resync_total_timeout_ms`) | 600 s od startu transferu (host i klient); 0 = bez limitu |
| Próby hosta (`resync_max_attempts`, `resync_retry_delay_ms`) | 2 łącznie, zwłoka 1 s; ponowienie tylko przed `RESYNC_START` (§6) |
| Klient w `Desynced` | limit ciszy `max(idle_timeout_ms, resync_capture_timeout_ms + 5 s)` (host w tym czasie przechwytuje zapis) |
| Klient po `RESYNC_READY` (oczekiwanie na `SESSION_START`) | `resync_load_timeout_ms + 10 s` (host w tym czasie sam wczytuje zapis); limit całkowity klienta w tej fazie przedłużony o tę samą wartość |

Limit bezczynności klienta (`idle_timeout_ms`) host egzekwuje w fazach `ResyncCapturing`, `ResyncStreaming` i po `RESYNC_READY` (klient w `WaitingStart` pinguje, host czyta ramki przed sprawdzeniem limitów, więc długie ładowanie hosta nie odłącza klienta); pomija go tylko w `ResyncAwaitingReady`, gdzie klient wczytuje zapis i może milczeć (obowiązują wtedy `resync_load_timeout_ms` i limit całkowity). Limit całkowity hosta liczony jest od rozpoczęcia transferu (koniec przechwycenia), klienta od `RESYNC_START`; domyślnie oba 600 s.

**Wymaganie dla wołającego:** `LockstepHost::poll()` i `LockstepClient::poll()` muszą być wołane co najmniej 20 Hz przez cały resync (także gdy gra zapisuje lub wczytuje świat). Host wysyła w jednym `poll()` na klienta nie więcej bajtów chunków, niż mieści budżet do `resync_send_high_water_bytes` (górny limit `resync_max_chunks_per_poll`, domyślnie 16), więc wolniejsze `poll()` oznacza wolniejszy transfer, a nie większą kolejkę.

Każda poprawna ramka odświeża licznik ciszy. Host ogranicza liczbę połączeń w fazie oczekiwania na `HELLO_REQ` (`max_pending_handshakes`). Podczas transferu save'a warstwa ramkowania (`FramedConnection`) priorytetyzuje kolejki `Control > Lockstep > Bulk`, a host limituje kolejkę wyjściową per peer (`resync_send_high_water_bytes` i `resync_max_chunks_per_poll`), więc `HEARTBEAT_PING`, `HEARTBEAT_PONG`, `RESYNC_ABORT` i `DISCONNECT` wyprzedzają kolejne chunki `RESYNC_CHUNK` (≤ 256 KiB) bez blokowania pętli ticków.

## 6. Transfer save'a (resync całej sesji)

1. Po wykryciu rozbieżności `STATE_SUM` (lub ręcznym wywołaniu `start_resync`) host wstrzymuje sesję (`resync_in_progress = true`, zatrzymanie emisji `TICK_BUNDLE`, odrzucanie `CMD_SUBMIT` kodem `RESYNC_IN_PROGRESS`) i wywołuje `ISaveProvider::begin_capture()`. Limit: `resync_capture_timeout_ms`.
2. Gdy `ISaveProvider::poll_capture()` zwróci `SaveMetadata` (`start_tick`, `uncompressed_bytes`, `save_sha256`), host wysyła `RESYNC_START` na priorytecie `Control`, a następnie dla każdego klienta strumieniowo czyta zapis (`ISaveReader::read`), kompresuje go w locie pojedynczą ramką zstd z sumą kontrolną ramki (niski poziom, domyślnie `1`, `codec = 1`) i wysyła kolejne `RESYNC_CHUNK` (≤ 256 KiB) na priorytecie `Bulk`, kończąc ramką `RESYNC_END(transfer_id, compressed_bytes, save_sha256)`.
   - `start_tick` podaje provider: to pierwszy tick, którego gra hosta jeszcze nie wykonała w chwili zapisu. Trafia do `RESYNC_START.new_start_tick`, a potem do `SESSION_START.start_tick`; klient sprawdza zgodność obu wartości, rozbieżność = `PROTO_ERROR`.
   - `new_world_session_nonce` liczy host raz na resync (przy pierwszej próbie; ponowienia go zachowują): splitmix64 z `old_nonce ^ (transfer_id * 0x9E3779B97F4A7C15)`, wynik niezerowy i różny od `old_nonce` (`derive_resync_nonce` w `net/src/session.cpp`), zamiast `old_nonce + 1` (M14). Klient go nie wylicza, dostaje go w `RESYNC_START`.
   - Opcjonalnie host weryfikuje własny zapis: gdy podano `ISha256` (`LockstepHost(cfg, provider, sha)` lub `set_sha256`), liczy SHA-256 strumieniowo z bajtów pierwszego czytnika w danej próbie i po EOF porównuje z `save_sha256`. Rozbieżność przerywa resync hosta (`RESYNC_HASH_MISMATCH`) przed wysłaniem `RESYNC_END` komukolwiek. Gdy pierwszy czytnik odpadnie wcześniej, weryfikacji w tej próbie nie ma.
3. Klient dekompresuje strumieniowo przez `ZstdStreamDecompressor` (z twardym limitem `uncompressed_bytes` przeciw zip-bombom oraz walidacją sumy kontrolnej ramki zstd), liczy w locie SHA-256 przez `ISha256Stream` i zapisuje bajty do `ISaveWriter::write()`.
4. Po `RESYNC_END` klient weryfikuje zgodność `compressed_bytes`, `uncompressed_bytes` i obliczonego `save_sha256`. Niezgodność hasha lub przekroczenie limitu rozmiaru albo timeout przerywa resync po stronie klienta (`writer->abort()`, `RESYNC_ABORT` + `DISCONNECT` z kodem `RESYNC_HASH_MISMATCH` / `RESYNC_TOO_LARGE` / `RESYNC_TIMEOUT`).
5. Przy zgodnym SHA-256 klient wywołuje `ISaveWriter::begin_load()` i po zakończeniu `poll_load()` odsyła `RESYNC_READY(transfer_id, status, loaded_save_sha256)`. `loaded_save_sha256` jest skrótem wczytanego pliku, nie dowodem poprawnego wczytania świata (to sprawdza kolejny `STATE_SUM`).
6. Host weryfikuje `RESYNC_READY` (`status = 1` i `loaded_save_sha256 == save_sha256`). Klient, który nie zdąży (stall/load/total timeout), ma niezgodny hash lub zwróci `LOAD_FAILED`, zostaje odłączony z odpowiednim kodem (`RESYNC_TIMEOUT`, `RESYNC_HASH_MISMATCH`, `RESYNC_FAILED`), bez wznowienia po zerwaniu (v1). Błąd jednego klienta (rozłączenie, jego `RESYNC_ABORT`, błąd `open_reader` lub kompresora dla niego, stall) odłącza tylko jego; pozostali gotowi klienci przechodzą dalej.
7. **Host też wczytuje zapis.** Po `RESYNC_READY` od wszystkich pozostałych klientów host wywołuje `ISaveProvider::begin_host_load(transfer_id, meta, new_nonce)` i odpytuje `poll_host_load(transfer_id, meta)` (limit `resync_load_timeout_ms` od `begin_host_load`). Hash zwrócony z `poll_host_load` musi równać się `meta.save_sha256`, inaczej `RESYNC_HASH_MISMATCH`. W tym czasie host nadal wysyła `HEARTBEAT_PING`, a `can_advance_tick()` zwraca `false`. Bez tego kroku host zostałby w żywym świecie, a klienci wczytaliby zapis (B1 z przeglądu PR 16). Domyślna implementacja haka to no-op (od razu gotowe z `meta.save_sha256`); provider produkcyjny musi ją nadpisać.
8. Gdy host wczytał zapis, resetuje `Sequencer`, `DesyncDetector` i `HostPacer` na `(new_world_session_nonce, new_start_tick)`, rozsyła `SESSION_START(new_world_session_nonce, new_start_tick, paused, sim_speed)`, woła `release_snapshot` i emituje `HostResyncCompleted`. Pętla lockstepu wznawia wspólną symulację.
   - **`dropped_commands` (M6):** komendy zaakceptowane (`CMD_ACK accepted`), ale jeszcze niewyemitowane w `TICK_BUNDLE`, przepadają przy resecie `Sequencer`. Liczba trafia do `HostResyncCompleted::dropped_commands`; nadawcy nie są powiadamiani (semantyka v1).
9. **Polityka błędów hosta.** Jedna ścieżka (`abort_host_resync`) obsługuje: błąd `begin_capture`/`poll_capture` (`RESYNC_FAILED`), timeout przechwycenia (`RESYNC_TIMEOUT`), przekroczenie `max_resync_save_bytes` (`RESYNC_TOO_LARGE`), błąd `begin_host_load`/`poll_host_load` (`RESYNC_FAILED`), timeout ładowania hosta (`RESYNC_TIMEOUT`), rozbieżność SHA-256 hosta (`RESYNC_HASH_MISMATCH`), błąd `ISaveReader::read` albo czytnik krótszy niż `uncompressed_bytes` (`RESYNC_FAILED`) lub dłuższy (`RESYNC_TOO_LARGE`): błąd snapshotu dotyczy wszystkich klientów, więc jest błędem hosta. Każda nieudana próba daje zdarzenie `HostResyncAborted{transfer_id, reason, attempt, will_retry}`.
   - **Ponowienie** (`resync_max_attempts`, domyślnie 2 łącznie, zwłoka `resync_retry_delay_ms`) tylko wtedy, gdy żaden klient nie dostał jeszcze `RESYNC_START` w tej próbie, czyli przy błędach fazy przechwytywania. Kolejna próba to ponowne `begin_capture` z nowym `transfer_id` (ten sam `new_nonce`) i `release_snapshot` poprzedniej. W czasie zwłoki klienci zostają w swoim stanie. Powód: klient traktuje `RESYNC_ABORT` jako ostateczny.
   - Przekroczenie `max_resync_save_bytes` przez zapis z `poll_capture` następuje przed `RESYNC_START`, więc podlega ponowieniu jak inne błędy przechwytywania.
   - Błędy po powiadomieniu klientów (czytnik snapshotu, hash hosta, ładowanie hosta) oraz wyczerpanie prób są końcowe: `will_retry = false`, klienci w fazach resync dostają `RESYNC_ABORT` i `DISCONNECT(RESYNC_FAILED)` (zawsze `RESYNC_FAILED`, bo winny jest host; konkretny powód tylko w zdarzeniu), a host przechodzi w stan zatrzymania (`halted() == true`).
   - **Stan zatrzymania hosta:** `can_advance_tick()` = false, nowe `HELLO_REQ` odrzucane kodem `FAIL_CLOSED`, komendy lokalne i pauza odrzucane, automatyczny resync po desyncu się nie włącza. Wyjście: ręczne `start_resync()` albo zamknięcie hosta.
10. Rozmiary rzeczywistych zapisów gry (160–394 MB wg pierwotnej specyfikacji) i działanie `begin_host_load` w `game_bridge/` (wczytanie z wątku UI) pozostają **[DO WERYFIKACJI]** w grze. Abstrakcja po stronie gry: `docs/SAVE_PROVIDER.md`.
11. Wymaganie dla `game_bridge/`: po każdym `poll()` hosta zrobić `take_events()`, na `HostResyncCompleted` ustawić `set_reseed_world_nonce(new_world_session_nonce)`, dopiero potem `advance_tick()`.

Znane ograniczenia v1: host kompresuje zapis osobno dla każdego klienta (M11); brak wznowienia transferu po zerwaniu połączenia.

## 7. Handshake: definicje skrótów

SHA-256 liczony przez BCrypt (Windows, `game_bridge/`); `core/` zna tylko typ `Hash256` i interfejs hashowania.

- `hook_set_sha256`: skrót kanonicznej listy aktywnych hooków posortowanej po identyfikatorze hooka (ASCII). Minimalna treść v1: identyfikatory hooków, `game_build`, `mf3_version`. Czy do skrótu wchodzą odciski celów rozwiązanych w runtime (bez offsetów): **[DO WERYFIKACJI po spike'u]**. Host odrzuca `HOOK_HASH_MISMATCH`. **Podpięte w `game_bridge/` (D-83)**: lista = id hooków faktycznie założonych i zmieniających grę (`handshake_hashes.*`). Hosta w stanie fail-closed nie ma co weryfikować: odrzuca `FAIL_CLOSED`.
- `mod_set_sha256`: skrót posortowanej bajtowo listy `{ścieżka względna (UTF-8, `/`), rozmiar, SHA-256 zawartości}` wszystkich aktywnych modów oraz ich parametrów. v1 wymaga identycznego zestawu modów i parametrów u wszystkich. Format serializacji parametrów: **[DO WERYFIKACJI]**. **Podpięte (D-83)**: kolektor `mod_set_sha256` v2 (`docs/MOD_SET.md`); lista aktywnych modów = wszystkie zainstalowane (domyślnie) albo `sync_mods=`, parametry puste (N1/N2 otwarte).
- `save_sha256`: SHA-256 pliku wspólnego zapisu startowego. v1 nie wspiera hot-join ani przesyłania zapisu przy dołączaniu; niezgodny skrót kończy handshake kodem `SAVE_MISMATCH`. **Podpięte (D-83)**: plik z `sync_save=` w `config.txt`; bez niego hash to zera (zapis niezweryfikowany) i zgadza się tylko z drugim zerem. Klient w `JOIN_READY` odsyła ten sam hash.

## 8. Reconnect

Brak w v1. Utrata połączenia = `CLOSED`; ponowne dołączenie to nowy handshake (nowy `client_id`) i pełny resync.

## 9. Zmiany względem oryginalnego szkicu

- Jedno połączenie TCP; usunięto `BULK_ATTACH*`, `session_token`, `0x03xx` `BULK_*`.
- Usunięto flagę `ZSTD_COMPRESSED` i `all_mod_params_zstd` (podwójna kompresja). Zestaw modów jest identyczny z założenia (hash).
- Dodano `world_session_nonce` do `CMD_SUBMIT` (`INVALID_NONCE` miał nonce do sprawdzenia).
- `PROTO_MISMATCH` jest osiągalny (sekcja 2).
- Dodano `count`/`len` do tablic i blobów, limity przed handshake, timeouty, enumy `reason_code`, `cmd_kind`, `client_caps`.
- Floaty (`bbox`, `local_sim_fps`, `target_speed_multiplier`) zastąpiono liczbami stałoprzecinkowymi lub usunięto razem z PID.
- Usunięto Merkle (`0x02xx` Merkle), `SOFT_PATCH_CMD`, PID. Zastąpiono `STATE_SUM` i pełnym resyncem.
- **Zmiany przed wydaniem przy `proto_ver = 1`:** ponieważ `proto_ver = 1` nie jest jeszcze wydane ani zamrożone, rozszerzono layouty binarnych ramek bez podbijania numeru wersji:
  - `HELLO_REQ`: dodano `save_sha256[32]`,
  - `HELLO_ACCEPT`: dodano `save_sha256[32]`, `start_tick`, `input_delay_ticks`, `paused`, `sim_speed`, `peers[]` (limit `≤ 54`, aby cały payload zawsze mieścił się w limicie 4 KiB pre-handshake),
  - `TICK_BUNDLE`: dodano `paused` i `sim_speed`,
  - dopisano komunikaty `PEER_JOINED` (`0x0007`), `PEER_LEFT` (`0x0008`), `JOIN_READY` (`0x0009`), `SESSION_START` (`0x000A`), `SIM_CONTROL_REQ` (`0x0106`), kody `SAVE_MISMATCH = 8`, `SESSION_IN_PROGRESS = 9` w `HELLO_REJECT` oraz `OUT_OF_ORDER_SEQ = 7` .. `PAYLOAD_TOO_LARGE = 11` w `CMD_ACK` (bez przenumerowywania istniejących kodów),
  - zaktualizowano layouty `RESYNC_START` (`0x0203`: dodano `new_start_tick`, `save_sha256[32]`), `RESYNC_END` (`0x0205`: dodano `compressed_bytes`, `save_sha256[32]`), `RESYNC_READY` (`0x0206`: dodano `loaded_save_sha256[32]`) oraz dopisano kody `RESYNC_TIMEOUT = 8`, `RESYNC_HASH_MISMATCH = 9`, `RESYNC_TOO_LARGE = 10` w `DISCONNECT.reason_code` (bez zmiany numeracji istniejących kodów).

### Historia zmian 2026-12-02 (poprawki PR 16, bez zmiany `kProtoVersion`)

- Layouty wiadomości bez zmian (`git diff` po stronie `core/net/protocol.hpp` i `protocol.cpp`: tylko stała `kMaxDisconnectReason`; dekodery `DISCONNECT`, `PEER_LEFT`, `RESYNC_ABORT` akceptują `reason` w `1..kMaxDisconnectReason`).
- Usunięto "host ponawia do 3 razy": zastąpione polityką z §6 pkt 9 (2 próby, ponowienie tylko przed `RESYNC_START`, potem `DISCONNECT(RESYNC_FAILED)` i stan zatrzymania).
- Usunięto "integralność bez SHA-256": jest strumieniowy SHA-256 po stronie klienta i opcjonalnie hosta.
- Nowe limity w §5: `resync_total_timeout_ms` = 600 s, `resync_max_attempts`, `resync_retry_delay_ms`, `resync_load_timeout_ms` także dla ładowania hosta, limity klienta w `Desynced` i po `RESYNC_READY`, wymóg `poll()` >= 20 Hz i budżet bajtów na `poll()`.
- Nowy krok ładowania zapisu przez hosta (`begin_host_load`/`poll_host_load`) przed `SESSION_START` (§6 pkt 7).
