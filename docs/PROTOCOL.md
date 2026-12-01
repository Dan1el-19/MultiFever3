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

- `client_caps`: maska bitowa. W v1 wszystkie bity zarezerwowane, wysyłać `0`, nieznane bity ignorować.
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
| `0x0203` | `RESYNC_START` | H→C | `u64 transfer_id`, `u8 codec`, `u64 compressed_bytes`, `u64 uncompressed_bytes`, `u64 new_world_session_nonce` |
| `0x0204` | `RESYNC_CHUNK` | H→C | `u64 transfer_id`, `u64 byte_offset`, `u32 chunk_len`, `u8 data[chunk_len]` |
| `0x0205` | `RESYNC_END` | H→C | `u64 transfer_id` |
| `0x0206` | `RESYNC_READY` | C→H | `u64 transfer_id`, `u8 status` (`1 = LOADED_OK`, `0 = LOAD_FAILED`) |
| `0x0207` | `RESYNC_ABORT` | H↔C | `u64 transfer_id`, `u16 reason_code` (jak `DISCONNECT`) |

- `STATE_SUM`: tanie sumy stanu odczytywane z API Lua co `state_sum_interval_ticks` (z `HELLO_ACCEPT`). Host porównuje własne sumy z sumami klientów dla tego samego ticku. Lista `sum_id` i źródła w API gry: **[DO WERYFIKACJI w spike'u, pkt A.4]**. Wstępnie: `1 = company_money`, `2 = entity_count`, `3 = sim_tick`, `4 = vehicles`, `5 = lines`, `6 = construction`, `7 = lua`, `0x100 = exec_digest` (skrót wykonanych komend, liczony przez `sync/`; `docs/SYNC_DESIGN.md` §7). Zmiana tylko wartości `sum_id`, format ramki bez zmian.
- Rozbieżność ⇒ host wysyła `DESYNC_NOTICE`, zatrzymuje emisję kolejnych ticków, zapisuje diagnostykę (dziennik komend i sum, `ARCHITECTURE.md` §5.3) i docelowo startuje resync całej sesji (sekcja 6). **Uwaga implementacyjna:** kodeki `RESYNC_*` istnieją w `core/`, ale **maszyna stanu resyncu po desyncu nie jest jeszcze zaimplementowana w `net/`** — obecnie po wykryciu desyncu host zatrzymuje symulację (`desync_detected = true`) i rozsyła `DESYNC_NOTICE`, a klient przechodzi w stan `DESYNCED` z otwartym połączeniem.
- Zakres `0x03xx` zarezerwowany na v2 (Merkle), `0x0105` na v2 (PID).

## 4. Maszyna stanów (klient)

```text
CONNECTING → HELLO_SENT → (HELLO_REJECT → CLOSED)
HELLO_ACCEPT → LOADING_SAVE (weryfikacja/ładowanie wspólnego zapisu o zgodnym save_sha256 → JOIN_READY)
  → WAITING_START (oczekiwanie na SESSION_START)
  → RUNNING (TICK_BUNDLE ↔ TICK_DONE, CMD_SUBMIT ↔ CMD_ACK, SIM_CONTROL_REQ, STATE_SUM, HEARTBEAT)
RUNNING → DESYNCED (DESYNC_NOTICE) → LOADING (RESYNC_START … RESYNC_END → ładowanie save'a → RESYNC_READY)
dowolny stan → CLOSED (DISCONNECT, błąd protokołu, timeout)
```

W stanie `LOADING_SAVE`/`WAITING_START` oraz `LOADING` host odrzuca `CMD_SUBMIT` (`NOT_READY` / `RESYNC_IN_PROGRESS`). W stanie `DESYNCED` klient ignoruje opóźnione `TICK_BUNDLE` i `CMD_ACK` z bieżącym `world_session_nonce`, aby utrzymać połączenie otwarte pod `RESYNC_*`.

## 5. Heartbeat i timeouty

Wartości startowe, kalibrowane pomiarem **[DO WERYFIKACJI]**:

| Parametr | Wartość |
| :--- | :--- |
| Czas na `HELLO_REQ` po `accept()` | 5 s |
| `HEARTBEAT_PING` co | 1 s |
| Timeout ciszy w `RUNNING` | 10 s |
| Timeout postępu w `LOADING` (transfer chunków) | 30 s bez żadnej ramki |
| Ładowanie save'a przez klienta (`LOADING_SAVE` / resync) | 300 s do `JOIN_READY` / `RESYNC_READY` |

Każda poprawna ramka odświeża licznik ciszy. Host ogranicza liczbę połączeń w fazie oczekiwania na `HELLO_REQ` (`max_pending_handshakes`). Podczas transferu save'a warstwa ramkowania (`FramedConnection`) priorytetyzuje kolejki `Control > Lockstep > Bulk`, więc `HEARTBEAT_PING`, `DISCONNECT` i `DESYNC_NOTICE` wyprzedzają kolejne chunki `RESYNC_CHUNK` (≤ 256 KiB).

## 6. Transfer save'a (resync całej sesji)

> **Status implementacji:** kodeki ramek `RESYNC_*` (`0x0203`–`0x0207`) są zaimplementowane w `core/`, ale **sam przepływ resyncu po desyncu nie jest jeszcze zaimplementowany w `net/`** — obecnie po wykryciu rozbieżności `STATE_SUM` host wysyła `DESYNC_NOTICE` i zatrzymuje symulację.

1. Host wstrzymuje symulację, zapisuje save przez oficjalne API, kompresuje go jako jedną ramkę zstd z włączoną sumą kontrolną ramki (`codec = 1`), liczy `compressed_bytes` i `uncompressed_bytes`.
2. Host wysyła `RESYNC_START` do wszystkich klientów, następnie `RESYNC_CHUNK` kolejno po `byte_offset` (chunk ≤ 256 KiB) i `RESYNC_END`.
3. Klient dekompresuje strumieniowo. Integralność: zgodność rozmiarów i suma kontrolna ramki zstd (brak osobnego SHA-256 save'a). Błąd ⇒ `RESYNC_READY(0)`, host ponawia do 3 razy, potem `DISCONNECT(RESYNC_FAILED)`.
4. Klient ładuje save, ustawia `new_world_session_nonce`, odsyła `RESYNC_READY(1)`.
5. Host również ładuje ten sam save przed wznowieniem **[DO WERYFIKACJI: czy załadowanie własnego save'a przez hosta jest konieczne dla zgodności stanu; domyślnie tak]**. Po `RESYNC_READY(1)` od wszystkich host wznawia `TICK_BUNDLE` od nowego ticku.
6. Rozmiary save'ów (160–394 MB wg oryginalnej specyfikacji) są niepotwierdzone **[DO WERYFIKACJI]**.

## 7. Handshake: definicje skrótów

SHA-256 liczony przez BCrypt (Windows, `game_bridge/`); `core/` zna tylko typ `Hash256` i interfejs hashowania.

- `hook_set_sha256`: skrót kanonicznej listy aktywnych hooków posortowanej po identyfikatorze hooka (ASCII). Minimalna treść v1: identyfikatory hooków, `game_build`, `mf3_version`. Czy do skrótu wchodzą odciski celów rozwiązanych w runtime (bez offsetów): **[DO WERYFIKACJI po spike'u]**. Host odrzuca `HOOK_HASH_MISMATCH`. Hosta w stanie fail-closed nie ma co weryfikować: odrzuca `FAIL_CLOSED`.
- `mod_set_sha256`: skrót posortowanej bajtowo listy `{ścieżka względna (UTF-8, `/`), rozmiar, SHA-256 zawartości}` wszystkich aktywnych modów oraz ich parametrów. v1 wymaga identycznego zestawu modów i parametrów u wszystkich. Format serializacji parametrów: **[DO WERYFIKACJI]**.
- `save_sha256`: SHA-256 pliku wspólnego zapisu startowego. v1 nie wspiera hot-join ani przesyłania zapisu przy dołączaniu; niezgodny skrót kończy handshake kodem `SAVE_MISMATCH`.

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
  - dopisano komunikaty `PEER_JOINED` (`0x0007`), `PEER_LEFT` (`0x0008`), `JOIN_READY` (`0x0009`), `SESSION_START` (`0x000A`), `SIM_CONTROL_REQ` (`0x0106`), kody `SAVE_MISMATCH = 8`, `SESSION_IN_PROGRESS = 9` w `HELLO_REJECT` oraz `OUT_OF_ORDER_SEQ = 7` .. `PAYLOAD_TOO_LARGE = 11` w `CMD_ACK` (bez przenumerowywania istniejących kodów).
