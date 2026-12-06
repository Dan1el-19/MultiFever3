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

## 7. Wersja minimalna w repo (2026-12-05, nietestowana w grze)

Mod `mod/mf3_ui_1` (źródło Teal: `mod/teal/mf3_ui.script.tl`; `tl check` w CI i `lua5.4 tools/teal/tlcheck.lua --gen`). Zakres celowo mniejszy niż §3: **nie ma** Host/Join/lobby (bridge nie ma intentów, tryb wybiera `mf3\config.txt`: `sync=host|join`), jest tylko to, co da się zrobić istniejącym IPC:

- Wtyczka `react-plugin ::ModEntryPointExtension` (`mf3_ui.res.lua`, `filePath = "mf3_ui_1::/mf3_ui.script@MF3Entry"`) otwiera okno `MultiFever3` (singleton `window.mf3.session`) przy pierwszym kroku UI, **tylko gdy most odpowiada** (`resync.status` albo `cmd.status` przez `mf3_native`); bez mostu nic nie robi.
- Okno (odświeżane co 0,5 s): nagłówek stanu (`Connected: host/client`, `Connecting...`, `Resync in progress`, `Session stopped`, `Sync is off`), rola i stan (`resync.status`), liczniki resyncu, liczniki komend i pauza (`cmd.status`), przycisk `Manual resync` (tylko host w stanie `running`, z `resync_provider=1`, wysyła `resync.trigger:ui`).
- Teksty po angielsku (nieznane pokrycie czcionki). Okno zamknięte krzyżykiem **nie otwiera się ponownie** do następnego wejścia do gry (część C: brak ikony na pasku).
- Kształty wywołań API React pochodzą z kodu MPFever (THIRD_PARTY_LICENSES.txt), nie z plików gry: wszystko **[DO WERYFIKACJI W GRZE]**. Deklaracje typów żyją w pliku Teal (rekordy lokalne), więc `tl check` sprawdza tylko spójność z naszymi deklaracjami, nie z grą.

Do sprawdzenia w grze (build z tej gałęzi, mod `mf3_ui_1` razem z `mf3_bridge_1`, `lua_bridge=1`, `resync_provider=1`, `sync=host` albo `join`):
1. Czy mod się ładuje (brak `ERROR` w `stdout.txt`, linie `MF3UI` po wejściu do gry) i czy folder `mods\mf3_ui_1` jest właściwą nazwą (uwaga niżej).
2. Czy okno się pokazuje po wczytaniu zapisu, jak wygląda, czy czytelne, czy nie kradnie klawiatury.
3. Czy status się zmienia: `Waiting for the world` -> `Connecting...` -> `Connected: host/client`; po `force_desync` / ręcznym resyncu `Resync in progress`.
4. Czy przycisk `Manual resync` jest tylko u hosta i działa (`resync.trigger:ui` w `bridge.log`).
5. Czy okno da się zamknąć bez błędów i czy po wyjściu do menu i ponownym wejściu pojawia się znowu.
6. Bez mostu (`lua_bridge=0`): okno się nie pojawia i nic nie loguje błędów.

Uwaga o nazwie folderu moda: `mod/mf3_bridge` i `mod/mf3_resync` mają `modId` `..._1`, ale `tools/mf3_dev.ps1` kopiuje folder pod jego własną nazwą (`mods\mf3_bridge`, `mods\mf3_resync`), a skrypty odwołują się do `mf3_bridge_1::/...`. Dla `mf3_ui_1` folder w repo nazywa się już `mf3_ui_1`. Czy gra identyfikuje mod po nazwie folderu, czy po `modId`, nie ustalono; jeśli po folderze, tamte dwa mody nie ładują się z instalacji `mf3_dev` (możliwa przyczyna "Lua nie żyje" w testach B). Do sprawdzenia przy pierwszym uruchomieniu (`mods\` w `%APPDATA%\Transport Fever 3`, log ładowania modów w `stdout.txt`).
