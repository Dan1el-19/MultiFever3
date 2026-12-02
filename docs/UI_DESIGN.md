# UI sesji w grze (v1): projekt

Status: szkic przed testem w grze. Oznaczenia: **[GRA]** zaobserwowane w grze, **[STAT]** z plików gry (odczyt statyczny), **[HIPOTEZA]** do sprawdzenia. Nie zmienia protokołu `net/`; potrzebne API strony sieci: `docs/UI_NET_API.md`.

## 1. Fakty o punkcie wejścia (wyniki części A próbki, 2026-12-01)

- `ModEntryPointExtension` jest montowany w `gui/main/game.tl` (ok. linii 624-637) wewnątrz `EntryPoints` z `meta = { class = "invisible" }` (`visibility = "none"`). **[STAT]**
- Rozszerzenie nie rysuje się samo: otwiera okno przez `game_react_globals.getDefaultWindowApi().addSingletonWindow(...)`. **[STAT]**
- W `gui/menu/main_menu.tl` tego punktu nie ma: wtyczka działa tylko po wejściu do gry, nie w menu głównym. **[STAT]**
- Zasób wtyczki: `type = "react-plugin ::ModEntryPointExtension"`; okno to `builtin.Window`. Próbka `mf3_ui_probe`: części A i B (odczyt plików gry, zbudowanie moda) wykonane, mod zainstalowany w grze Daniela; **część C (panel w grze) nie uruchomiona** (plan: `docs/testing/README.md`).

## 2. Skutek: gdzie jest UI

Menu Hostuj/Dołącz nie może być w menu głównym. Przyjęty układ v1:

1. Obaj gracze wczytują ten sam zapis zwykłym "Wczytaj" (v1 startuje ze wspólnego zapisu, `save_sha256`, `docs/PROTOCOL.md`, opis `save_sha256`).
2. Po wejściu do gry rozszerzenie otwiera okno `MF3` (singleton) w stanie `idle`.
3. Host: `Hostuj` (port). Klient: `Dołącz` (IP, port). Dalej lobby, `Start`, gra.
4. Fallback i automatyzacja testów: `mf3\config.txt` (`sync=loopback|host|join`, PR 14), bez UI.

Alternatywy odrzucone: osobny launcher poza grą (druga aplikacja, wykracza poza "UI przez `ModEntryPointExtension`", AGENTS.md pkt 6); wybór trybu tylko z config.txt (nie jest UI, zostaje jako fallback).

## 3. Ekrany (minimum v1)

Jedno okno z trzema widokami, przełączanymi stanem sesji.

| Widok | Kiedy | Zawartość |
| :--- | :--- | :--- |
| Start | `idle` | pole nazwy gracza, `Hostuj` (port), `Dołącz` (IP, port), ostatni błąd (jeśli był) |
| Lobby | `listening`/`lobby`/`loading_save`/`waiting_start` | lista graczy (nazwa, firma, status, ping), tabela zgodności, `Start` (tylko host), `Rozłącz` |
| W grze | `running`/`desynced`/`loading` | zwinięte okienko: ping, tick, opóźnienie wejścia (ticki), stan: `OK` / `ROZJAZD` / `RESYNC`; po rozwinięciu `Rozłącz` |

Tabela zgodności (jeden wiersz na pole, kolumny: host, ja, zgodne): wersja gry (`game_build`), wersja MF3 (`mf3_version`), zestaw hooków (`hook_set_sha256`), zestaw modów i DLC (`mod_set_sha256`), zapis (`save_sha256`). Skróty hashy pokazujemy jako pierwsze 8 znaków hex.

Czat, ustawienia sesji (polityka `SimControlPolicy`, itp.): później, poza v1.

## 4. Komunikaty błędów

Mapowanie kodów z `docs/PROTOCOL.md` na tekst dla gracza (treść do dopracowania po teście; klucze stałe):

| Źródło | Kod | Tekst (szkic) |
| :--- | :--- | :--- |
| `HELLO_REJECT` | 1 `PROTO_MISMATCH` | Inna wersja MultiFever3 (host X, ty Y) |
| | 2 `BUILD_MISMATCH` | Inna wersja gry (host X, ty Y) |
| | 3 `HOOK_HASH_MISMATCH` | Inny zestaw hooków MF3 |
| | 4 `MOD_MISMATCH` | Inny zestaw modów lub DLC |
| | 5 `SERVER_FULL` | Sesja pełna |
| | 6 `FAIL_CLOSED` | Host ma wyłączone hooki (tryb bezpieczny) |
| | 7 `BAD_HANDSHAKE` | Błąd połączenia |
| | 8 `SAVE_MISMATCH` | Inny zapis niż u hosta: wczytaj ten sam zapis |
| | 9 `SESSION_IN_PROGRESS` | Sesja już trwa (dołączanie w trakcie: v2) |
| `CMD_ACK` | 10 `DESYNC_HALTED`, 5 `RESYNC_IN_PROGRESS` | Trwa resynchronizacja |
| transport | timeout, rozłączenie | Utracono połączenie z hostem |

Brak wymaganego moda u klienta: to `MOD_MISMATCH`; szczegóły (który mod) wymagają listy modów w `HELLO_*`, której v1 nie ma. Do v2 UI pokazuje tylko "inny zestaw".

## 5. Kontrakt UI <-> bridge

UI ma tylko dwa rodzaje danych, żeby transport dało się wymienić po teście:

- **Intent (UI -> bridge):** `host{port, name}`, `join{ip, port, name}`, `start`, `leave`.
- **Snapshot (bridge -> UI):** `docs/UI_NET_API.md`, wersjonowana struktura, odświeżana ok. 5 Hz (mniej często, gdy okno zwinięte).

Transport (wszystko **[HIPOTEZA]** do potwierdzenia w części C próbki):

| Kierunek | Droga | Podstawa |
| :--- | :--- | :--- |
| UI -> bridge | `makeScriptingSendEventCmd` (`id="mf3_ui"`) przez `api.cmd.sendCommand` w stanie GUI; bridge czyta go w hooku `CommandList::Add` (typ 27) | wysłanie ze stanu GUI dociera do `handleEvent` silnika **[GRA]**; typ 27 widoczny w `Add` tylko dla jawnego `sendScriptEvent` (`re_notes/sync_spike_40444.md`) |
| bridge -> UI | plik przez `app.saveUserdata`/`loadUserdata`, odpytywany ze stanu GUI | tylko sygnatury w tealdef; nie sprawdzano, gdzie ląduje plik ani czy bridge może go czytać/pisać |

Jeśli droga plikowa nie działa: pozostaje most bridge -> Lua w procesie gry (bridge woła funkcję Lua w stanie GUI). Nie ma go dziś w `game_bridge/`; to osobna praca z RE.

UWAGA: komendę z UI (typ 27 `mf3_ui`) bridge MUSI zjeść w hooku `Add` (nie przekazywać do symulacji ani do sieci). Inaczej intent trafiłby do lockstepu jako komenda gracza. Do ustalenia razem z `sync/`.

## 6. Ryzyka i nieustalone

1. Sposób otwarcia okna: rozszerzenie jest niewidoczne, nie da się umieścić w nim stałego przycisku. Do sprawdzenia: czy okno otwarte przy montowaniu można zamknąć i otworzyć ponownie (skrót klawiszowy? zdarzenie?). Bez tego okno otwiera się raz po wejściu do gry.
2. Pole tekstowe w `builtin.Window` (IP, port, nazwa): nie ustalono, czy komponent istnieje. Fallback: `join_addr`/`port` z `config.txt` i wybór z listy ostatnich adresów.
3. Lokalizacja tekstów: v1 po polsku/angielsku na sztywno, bez systemu tłumaczeń gry.
4. UI w menu głównym niemożliwe, więc nie ma "wczytaj zapis hosta" z poziomu MF3 (v1 i tak zakłada wspólny zapis).
5. Wszystko tu wymaga potwierdzenia w grze (część C: panel, kliknięcie, typ 27 w `commands.log`, userdata).
