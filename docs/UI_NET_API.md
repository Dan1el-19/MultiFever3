# API strony sieci dla UI (potrzeby, bez zmian protokołu)

Dla agenta prowadzącego `net/` i `sync/`. UI (`docs/UI_DESIGN.md`) nie zmienia protokołu; potrzebuje odczytu stanu sesji i czterech poleceń. Pola poniżej istnieją już w protokole; proszę o ich wystawienie w jednym miejscu, bez zależności od gry (`core/` lub `sync/`, testowalne).

## Polecenia (UI -> sesja)

| Polecenie | Parametry | Uwagi |
| :--- | :--- | :--- |
| `host` | `port`, `player_name` | start nasłuchu; wynik: błąd bindu jako kod w snapshocie |
| `join` | `ip`, `port`, `player_name` | start klienta (`CONNECTING`) |
| `start` | brak | tylko host; wysyła `SESSION_START` gdy wszyscy `JOIN_READY` |
| `leave` | brak | rozłączenie i powrót do `idle` |

## Snapshot (sesja -> UI)

Jedna struktura, kopiowana atomowo, z numerem `schema` (zacznijmy od 1) i licznikiem `rev` rosnącym przy każdej zmianie.

| Pole | Typ | Źródło |
| :--- | :--- | :--- |
| `schema`, `rev` | u32 | stałe |
| `role` | `none`/`host`/`client` | |
| `phase` | `idle`, `listening`, `connecting`, `loading_save`, `waiting_start`, `running`, `desynced`, `loading`, `closed` | maszyna stanów klienta (`PROTOCOL.md` §4) + `listening` hosta |
| `last_error` | `{kind: reject/disconnect/transport, code: u16, text}` | `HELLO_REJECT`, `DISCONNECT`, timeout; wyczyszczone przy nowym `host`/`join` |
| `compat` | po jednym wpisie na pole: `{host, local, match}` dla `game_build`, `mf3_version`, `hook_set`, `mod_set`, `save` | z `HELLO_REQ`/`HELLO_ACCEPT`; po odrzuceniu host wypełnia tylko to, co zna (reject niesie tylko `reason_code` + `message`, więc wartości hosta mogą być puste) |
| `peers[]` | `{client_id, company_id, name, phase, rtt_ms}` | `peers` z `HELLO_ACCEPT`, `PEER_JOINED`/`PEER_LEFT`, `HEARTBEAT_PING` |
| `tick` | u64 | bieżący tick lockstepu |
| `input_delay_ticks` | u32 | `HELLO_ACCEPT` |
| `desync` | `none`/`halted`/`resync` + `sum_id` pierwszej różnicy | `DESYNC_NOTICE`, `STATE_SUM` |

Pytania do net (nie blokują UI):
1. Czy `rtt_ms` per peer jest dostępny po stronie hosta (z `HEARTBEAT_PING`)? Klient widzi tylko własny.
2. Czy host w v1 może pokazać zgodność pól przed odrzuceniem (np. wartości swoje i klienta w `HELLO_REJECT`)? Dziś reject niesie tylko kod i tekst ≤ 512 B; wystarczy sformatowany tekst z obiema wartościami.
3. Skąd `save_sha256` wczytanego zapisu w grze (bridge nie ma jeszcze takiego źródła)? Potrzebne do wiersza `save` i do `SAVE_MISMATCH`.
