# Rejestr decyzji

Jedno miejsce na decyzje projektowe: co, kiedy, dlaczego, gdzie to zapisano. Wpisy są pogrupowane tematycznie. Wszystkie pochodzą z pierwszego dnia pracy (**2026-12-01**), chyba że napisano inaczej; dokładnych godzin nie odtwarzano. "Źródło" wskazuje dokument lub PR, w którym decyzja jest utrwalona; kolumna "Uzasadnienie" jest tam, gdzie repo je zawiera, a gdzie go nie ma, napisano to wprost (nie dopisuję powodów, których nie znam).

Status: **obowiązuje**, **odrzucone** (nie wracać bez nowego argumentu), **odłożone** (v2 lub później), **otwarte** (brak decyzji).
Nowa decyzja: dopisz wiersz z datą, nie przenumerowuj istniejących identyfikatorów, stare zastąpione oznacz "zastąpione przez D-xx".

## 1. Zasady i proces

| ID | Decyzja | Uzasadnienie | Źródło | Status |
| :--- | :--- | :--- | :--- | :--- |
| D-01 | **Clean-room**: zakaz kopiowania, parafrazowania i adaptowania kodu MPFever (GPL-3.0), SwiftFever, FeverLink3, w całości, bez wyjątku wersji. Dozwolone: kod z repo, oficjalne `base/tealdef` i `api/tealdef`, oficjalna dokumentacja, własne wyniki spike'u | niezależność prawna projektu; pierwotna spec miała próg "powyżej v0.4.5", właściciel zaostrzył do "w całości" | `AGENTS.md` §1, `HANDOFF.md` §1, §3.4 | obowiązuje |
| D-02 | Język natywny **C++23**. Rust rozważony i odrzucony | decyzja właściciela; nie proponować ponownie | `AGENTS.md` §1, `ARCHITECTURE.md` §1 | obowiązuje |
| D-03 | Licencja repo: **GPL-3.0** (`LICENSE`). Zależności tylko permisywne (BSL-1.0, MIT, BSD, Apache-2.0); przy podwójnej licencji wybór permisywnej (zstd: BSD-3-Clause) | `HANDOFF.md` §1 mówi, że GPL-3.0 wybrał właściciel; `AGENTS.md` §1 i `ARCHITECTURE.md` §1 mówią "decyzja otwarta". **Rozbieżność w dokumentach**: do potwierdzenia przez Daniela. Do tego czasu nie zmieniać `LICENSE` | `AGENTS.md` §1, `THIRD_PARTY_LICENSES.txt` | obowiązuje, finalność **do potwierdzenia** |
| D-04 | **Modyfikacja pamięci gry w procesie jest dozwolona**, bez ograniczeń zakresu. Pliki exe/dll gry na dysku nie są modyfikowane. Fail-closed jako zasada inżynierska: bez kompletu rozwiązanych celów żadnych zapisów ani hooków zmieniających zachowanie | potrzebne do wstrzymywania i wstrzykiwania komend oraz losowości skryptów | `AGENTS.md` §2 pkt 4 (decyzja właściciela z 2026-12-01) | obowiązuje |
| D-05 | Wszystko eksperymentalne w `game_bridge` jest **domyślnie WYŁĄCZONE** i włączane `mf3\config.txt`; brak lub błąd pliku = wyłączone | przegląd PR 7: reseed pisał do pamięci gry u każdego, kto ma DLL; eksperymenty nie mogą trafiać do produkcji domyślnie | `docs/reviews/pr7_review.md`, PR 8, `ENTRY.md` | obowiązuje |
| D-06 | **Fail-closed**: błąd któregokolwiek krytycznego celu = cały moduł w trybie bezpiecznym (blokada Host/Join, log, komunikat). Zakaz cichego wyłączania pojedynczych hooków; hook aktywowany częściowo musi być wycofany. Hash aktywnych hooków w handshake | sesja asymetryczna (jeden gracz z hookiem, drugi bez) jest wykluczona | `AGENTS.md` §2.3, `ARCHITECTURE.md` §3.1, PR 19 ("wszystko albo nic") | obowiązuje |
| D-07 | Cele hooków **bez offsetów i AOB**: nazwy klas RTTI, stringi asercji, nazwy funkcji Lua, importy z kształtem funkcji, rozwiązywane w runtime przez `symbol_resolver`; każdy krok musi dać dokładnie jeden wynik. Adresy RVA w notatkach to tylko dokumentacja builda 40444 | odporność na patche gry, wykrywalność niezgodności | `ARCHITECTURE.md` §3.1, `spike_40444.md` §9 | obowiązuje |
| D-08 | Fakty o binarce **nie są zgadywane**; oznaczenia [STAT]/[GRA]/[HIPOTEZA]/[DO WERYFIKACJI], "nieustalone" z opisem co sprawdzono | wielokrotnie okazywało się, że wstępne wyniki sondy były błędne (np. "api.cmd chroniony") | `AGENTS.md` §2 pkt 7, §5 | obowiązuje |
| D-09 | Własny `mf3::core::Result<T>` zamiast `std::expected`, bez wyjątków przez granice hooków | Clang 18 z libstdc++ 13 (najnowszy na runnerach) nie udostępnia `std::expected` | `AGENTS.md` §3 | obowiązuje |
| D-10 | Praca i buildy w chmurze; CI: Linux (clang, gcc), Windows (MSVC), joby pomocnicze (format, Lua, Python, PowerShell). Runnery przypięte do `ubuntu-24.04` i `windows-2025` | `ubuntu-latest` migruje na 26.04 | `AGENTS.md` §4 | obowiązuje |
| D-11 | **Testy w grze robi Daniel**, łączone w jedną sesję z krótkim promptem dla lokalnego agenta; na KOPII zapisu, wyjście bez zapisu; instalacja i przywracanie przez `tools/mf3_dev.ps1`. Gra to GOG `C:\GOG Games\Transport Fever 3`; innych instalacji (`F:\`) nie ruszać | jedna platforma testowa; minimalizacja zakłóceń u właściciela i ryzyka dla jego zapisów | `docs/testing/README.md`, `MF3_DEV.md` | obowiązuje |
| D-12 | **Jedyna platforma testowa: 1 PC AMD.** v1 oficjalnie tylko AMD; mieszane CPU (np. AMD + Intel) to "nieprzetestowane". Test dryfu zmiennoprzecinkowego na dwóch CPU dopiero na końcu v1 | brak dostępu do drugiej architektury | `SYNC_DESIGN.md` §8 | obowiązuje |
| D-13 | **Od końca pierwszego dnia pracy (2026-12-01) Daniel pracuje wyłącznie w lokalnych sesjach Claude Code**, nie w projekcie w chmurze. Repo ma być samowystarczalne dla świeżej sesji (stąd `STATUS.md`, `DECISIONS.md`, `docs/testing/`). Zmiany w `net/` robi osobny zewnętrzny agent Daniela (zmiany dla niego jako prompt). Merge'e robi Daniel lub na jego polecenie | decyzja właściciela | `STATUS.md` §6 | obowiązuje |

## 2. Architektura i protokół (v1)

| ID | Decyzja | Uzasadnienie | Źródło | Status |
| :--- | :--- | :--- | :--- | :--- |
| D-20 | **Lockstep, host jako sekwencer**, bariera ticków, komendy wykonują się u wszystkich (nadawca też) na `target_tick` w kolejności z bundla | spójny stan bez przesyłania stanu | `ARCHITECTURE.md` §3.3, `SYNC_DESIGN.md` §1 | obowiązuje |
| D-21 | **Jedno połączenie TCP** (WinSock2/gniazda BSD) za interfejsem `ITransport`; `TCP_NODELAY`, priorytety `Control > Lockstep > Bulk`, graceful close. Zakaz ENet, GameNetworkingSockets, OpenSSL, Protobuf, Steamworks, MsQuic. Wcześniej planowane dwa gniazda z `BULK_ATTACH` | prostota; zgodność z `AGENTS.md` §2.2; porównanie bibliotek w `NET_DESIGN.md` §1 | `NET_DESIGN.md` §0, `PROTOCOL.md` §9 | obowiązuje |
| D-22 | **Brak NAT traversal w v1**: direct IP / LAN / VPN (Tailscale, ZeroTier). Bez serwera sygnalizacyjnego i relayów | v1 ma być prosty; test przez VPN jest planowany | `NET_DESIGN.md` §0 | obowiązuje; NAT odłożony do v2 |
| D-23 | **Start ze wspólnego zapisu** z weryfikacją `save_sha256` w handshake (`RejectReason::SaveMismatch = 8`). Dołączanie w trakcie sesji odrzucane (`SessionInProgress = 9`). Hot-join i `SaveTransfer*` odłożone | v1 zakłada, że obaj gracze wczytują ten sam zapis zwykłym "Wczytaj" | `NET_DESIGN.md` §0, `PROTOCOL.md` | obowiązuje; hot-join odłożony |
| D-24 | **Jeden kanoniczny protokół w `core/`** (`protocol.hpp`, `frame.hpp`, `handshake.hpp`, `docs/PROTOCOL.md`); `net/` nie ma własnych definicji. **Bez przenumerowywania** istniejących kodów i typów wiadomości (nowe tylko dopisywane). Aktualne: `RejectReason` `SaveMismatch=8`, `SessionInProgress=9`; `CmdRejectReason` do `PayloadTooLarge=11`; `DisconnectReason` rozszerzone o kody resyncu 8-10 (PR 16) | przegląd PR 6 sprawdzał brak kolizji i przenumerowań; trzy różne enumy w trzech różnych polach | `NET_DESIGN.md`, `docs/reviews/pr6_review2.md`, `pr16_review.md` | obowiązuje |
| D-25 | `proto_ver = 1` nie jest wydane ani zamrożone: layouty ramek rozszerzano bez podbijania wersji, z wpisem w historii zmian `PROTOCOL.md` §9. `kProtoVersion` nie zmieniać w PR 16 | żadna wersja nie była jeszcze w obiegu | `PROTOCOL.md` §9, `pr16_fix_prompt.md` | obowiązuje do pierwszego wydania |
| D-26 | `MAX_CMD_DATA` = **512 KiB** (stała protokołu przy dekodowaniu po obu stronach); polityka hosta `SequencerConfig::max_cmd_bytes` odrzuca zbyt duże komendy przez `CmdAck(PayloadTooLarge = 11)`, bez `ProtoError` | rozbieżne konfiguracje nie mogą kończyć się błędem protokołu | `NET_DESIGN.md` §0 i §2 | obowiązuje |
| D-27 | Ładunek komendy: `cmd_kind` (`API_CMD` / `NATIVE_CMD`) + nieprzezroczysty `cmd_data`; wszystkie liczby stałoprzecinkowe, **bez floatów** w sieci; `count`/`len` sprawdzane przed alokacją | odporność na złośliwe dane, determinizm | `AGENTS.md` §3, `PROTOCOL.md` | obowiązuje |
| D-28 | Pauza i prędkość: `GameSetSpeed` (typ 17, `speedup` 0/1/2/4) mapowane na `SIM_CONTROL_REQ`; `paused` i `sim_speed` w każdym `TICK_BUNDLE`. Ticki sieci lecą w pauzie z **5 Hz** | pauza nie jest tickiem gry; komendy w pauzie muszą się wykonywać | `NET_DESIGN.md` §0, `sync_spike_40444.md` §2.4, `SYNC_DESIGN.md` §5 | obowiązuje; 5 Hz **[DO WERYFIKACJI]** |
| D-29 | Semantyka `granted_tick` w `TICK_BUNDLE` poprawiona (klient nie może symulować ticku bez jego komend) | poprzednia wersja była sprzeczna | `HANDOFF.md` §3.4, PR 3 | obowiązuje |
| D-30 | **Desync v1**: tanie sumy z API Lua (`STATE_SUM`), per lane (finanse, encje, tick, pojazdy, linie, budowa, Lua, `exec_digest`); po rozbieżności zatrzymanie i **resync = pełny reload zapisu hosta** (zstd). Merkle po ECS, delty, `IStatePatcher` z implementacjami: v2 | prostota; interfejsy `IStateHasher`/`IStatePatcher` zostają jako puste | `ARCHITECTURE.md` §3.5, `SYNC_DESIGN.md` §7 | obowiązuje |
| D-31 | **PID pacing odłożony**; v1 używa bariery ticków i `HostPacer`. `input_delay` stały w v1; adaptacyjny `input_delay` i pacing w v2 | uproszczenie MVP | `ARCHITECTURE.md` §2, STATUS | odłożone |
| D-32 | SHA-256 przez **BCrypt** w `game_bridge/` (`mf3::bcrypt`, także strumieniowo dla plików); `core/` zna tylko `Hash256` i `ISha256` | zakaz OpenSSL | `AGENTS.md` §2.2 | obowiązuje |
| D-33 | **zstd 1.6.0, licencja BSD-3-Clause** (wybrana z podwójnej BSD-3 OR GPL-2.0), tylko dla transferu zapisu | permisywność zależności | `THIRD_PARTY_LICENSES.txt`, PR 16 | obowiązuje (po merge PR 16) |
| D-34 | `build_lock` z bbox zastąpiony prostszą regułą: **kolejność hosta rozstrzyga kolizje**, silnik odrzuca drugi build; deduplikacja wyburzeń i bbox przestrzenne w v2 | uproszczenie | `ARCHITECTURE.md` §3.3 | obowiązuje |

## 3. Zszycie gry z siecią i determinizm

| ID | Decyzja | Uzasadnienie | Źródło | Status |
| :--- | :--- | :--- | :--- | :--- |
| D-40 | **Przechwyt komend gracza natywnie na `CommandList::Add`** (nie w Lua). Odtwarzanie budowy ze zdarzenia `builder.proposalApply` odrzucone | w Lua budowa i wyburzenie drogi nie przechodzą przez owinięty `sendCommand` **[GRA]** | `spike_40444.md` §1, §4 | obowiązuje; odtwarzanie ze zdarzeń **odrzucone** |
| D-41 | Komenda gracza **nigdy nie wykonuje się w chwili akcji**: hook ją wstrzymuje, koduje i wysyła; wykonanie z `TICK_BUNDLE` na `target_tick`. Komendy generowane przez symulację (skrypty silnika) idą bezpośrednio do dyspozytora, omijają `Add`, są deterministyczne i **nie idą siecią** | wykryte w grze: `Add` woła wyłącznie wątek UI | `SYNC_DESIGN.md` §1, §4, `sync_spike_40444.md` | obowiązuje |
| D-42 | Detour `Add` **odracza wywołanie oryginału** (przenosi `Command` + `std::function` + `weak_ptr<CmdProgress>` do magazynu, woła oryginał w ticku z bundla na wątku UI), zamiast zwracać pusty wynik w `*rdx`. Wygasły `weak_ptr` = callback nie jest wołany | `Add` wolno wołać tylko z wątku UI; narzędzia budowy czekają na callback | spike PR 12, PR 14, `sync_spike_40444.md` §3 | obowiązuje; **niesprawdzone w grze** |
| D-43 | `Tick` sieci to licznik rund sesji, **niezależny od `updateCount` gry**. Model: gra zamrożona przez mf3, w ticku komendy, potem dokładnie `steps_for_tick` aktualizacji. Mapowanie na `updateCount` na razie tylko jako pomiar dryfu | w pauzie `tickCount` rośnie, `updateCount` stoi | `NET_DESIGN.md` §0, `SYNC_DESIGN.md` §5 | obowiązuje; krokowanie **otwarte** |
| D-44 | `GameSetSpeed`: wartości spoza 0/1/2/4 odrzucane z diagnostyką; typ 27 przechwytywany tylko jako jawny `sendScriptEvent` (osobna bramka `gate.intercept(ScriptEvent)`); komendy zarządzane przez UI MF3 (`mf3_ui`) muszą być "zjedzone" w hooku, nie trafić do sieci | spike PR 12 | `sync_spike_40444.md`, `UI_DESIGN.md` §5 | obowiązuje |
| D-45 | Przechwycona komenda, której nie da się zakodować (nieobsługiwany typ, limit, pełna kolejka), jest **wstrzymana i zgłoszona**, nigdy wykonana lokalnie (fail-closed) | lokalne wykonanie = desync | `SYNC_DESIGN.md` §3 | obowiązuje |
| D-46 | **Odrzucony: natywny (bajtowy) kodek `Proposal` / `WorldBuildProposal` (typ 52).** Sposób przesłania budowy pozostaje otwarty: typ 52 nie ma kodera i jest "największą niewiadomą" v1. Ulice idą osobną ścieżką (Proposal w Lua, konstrukcje przez `SimpleProposal`) | `Proposal` to głęboko zagnieżdżony graf C++ (vectory elementów 64-3656 B, `std::unordered_*`, absl flat hash, `std::map`, wskaźniki do obiektu wołającego); gra nie ma serializera Proposal ani blueprintów, serializacja bajtami nie wchodzi w grę | `CMD_CODEC.md` §1, `command_layer_40444.md` §4, `missing_cmd_types_40444.md` §1 | odrzucone; zamiennik **otwarty** |
| D-47 | **Odrzucona: korekta salda w miejscu** (pomysł właściciela, decyzja koordynatora z 2026-12-01 ok. 21:41). Zamiast tego: wykryć rozbieżność i zrobić pełny resync (D-30) | korekta maskuje prawdziwą przyczynę desyncu, a reszta stanu (encje, ID, historia finansów) i tak zostaje różna | pamięć projektu | odrzucone (powód nieznany z repo) |
| D-48 | `luai_makeseed` hookowany w v1: stała kolejność `pairs()` dla kluczy tekstowych (458 próbek, 1 kolejność). Klucze-tabele/userdata (hash od adresu) nieobjęte | `pairs()` bez hooka różni się między uruchomieniami | `spike_40444.md` §5.1 | obowiązuje |
| D-49 | **Reseed `math.random` per skrypt**: seed = nonce świata + `GameTime.updateCount` czytany z gry (nie licznik zastępczy `update_calls`) + referencja skryptu; nonce ustawia sesja (`set_reseed_world_nonce`) | silnik używa osobnego `mt19937` na stan Lua; skrypty seedują go własnymi wartościami | PR 10, `command_layer_40444.md` §5 | obowiązuje; w grze sprawdzony licznik (PR 10) |
| D-50 | **`os.clock/time/date/getenv` deterministyczne w skryptach** (za `reseed=1`): czas = 2024-01-01T00:00:00Z + `updateCount*50 ms`, UTC, strefa przypięta, `getenv` = `nil`. Hook na **instrukcjach wywołania CRT wewnątrz funkcji `os_*`** (nie na IAT, nie na wejściu funkcji), wszystko albo nic. Poza callbackiem skryptu bez zmian. `api.util.getLocalTime` nie jest objęte | brak potrzeby adresów i sygnatur Lua C API | PR 19, `lua_os_time_40444.md` (na gałęzi PR 19) | **w PR 19, niezmergowane, nietestowane w grze** |
| D-51 | CORE-MATH i przekierowanie importów matematycznych **dopiero po pomiarze dryfu** na 2 instancjach i 2 CPU | nie ma dowodu na dryf od `sin/cos/exp/log/pow` | `ARCHITECTURE.md` §3.4 | odłożone |
| D-52 | Logi per `pid`: `commands.log` musi pisać z obu instancji (obecnie druga instancja po cichu nie zapisuje) | odkryte w spike'u, nie naprawione | `sync_spike_40444.md` §4 | **otwarte** (kod) |

## 4. Mody, DLC, UI

| ID | Decyzja | Uzasadnienie | Źródło | Status |
| :--- | :--- | :--- | :--- | :--- |
| D-60 | **v1 wymaga identycznego zestawu modów, ich kolejności, zawartości i aktywnych DLC** (`mod_set_sha256` v2: `"MF3MSET\0"`, format kanoniczny, pliki posortowane po ścieżce, SHA-256 każdego). Format ramki bez zmian (`u8[32]`). Różnica = `MOD_MISMATCH`, diagnostyka tylko w logu lokalnym | proste, fail-closed; v2: `allModParams`, runtime probe, `mf3_sdk` | `MOD_SET.md`, PR 15, 21 | obowiązuje; kolektor **niepodpięty** |
| D-61 | **Źródłem prawdy dla sesji jest lista aktywnych modów wczytanego zapisu** (`GameModDesc` + `modParams`), nie `settings.lua` (tam jest tylko wybór gracza w menu). DLC `autoActivate` = aktywne. Liczyć `mod.json` + `content/`, bez `_content.json`, `texture_metadata_cache.lua`, `texture_cache` (pliki generowane lokalnie) | analiza statyczna lokalnego agenta | `MOD_SET.md` §4 | obowiązuje; odczyt listy w działającej grze **otwarty (N1)** |
| D-62 | Statyczny skan Lua modów (`tools/mod_scan`: ostrzeżenia `io/os/loadfile/userdata`) to **ostrzeżenie, nie blokada** | mody mogą legalnie używać tych funkcji; skan to sygnał ryzyka | `MOD_SET.md` §5, `ARCHITECTURE.md` §3.7 | obowiązuje; niepodpięty |
| D-63 | Stara `mod_set_hash` v1 (`core/net/handshake`) zostaje do decyzji agenta `net/` po podpięciu v2 | agent `net/` prowadzi ten katalog | `docs/testing/archive/modset_net_agent.md` | otwarte |
| D-64 | **UI wyłącznie przez `ModEntryPointExtension`**, w Teal; bez hookowania Vulkana, ImGui, bundlerów JS/TS. Rozszerzenie działa tylko w grze (nie w menu głównym), więc **UI pojawia się po wczytaniu zapisu**; obaj gracze wczytują ten sam zapis zwykłym "Wczytaj". Osobny launcher poza grą odrzucony; `config.txt` (`sync=...`) zostaje jako fallback i do automatyzacji testów | `ModEntryPointExtension` jest w `gui/main/game.tl`, nie w `main_menu.tl` **[STAT]** | `UI_DESIGN.md` §1-2, `AGENTS.md` §2.6 | obowiązuje; **nietestowane w grze (część C)** |
| D-65 | Kontrakt UI ↔ bridge: dwa rodzaje danych: *intent* (`host/join/start/leave`, UI → bridge przez `makeScriptingSendEventCmd` `id="mf3_ui"`, typ 27 w `Add`) i *snapshot* (bridge → UI, wersjonowana struktura ~5 Hz, droga plikowa `saveUserdata`/`loadUserdata`: [HIPOTEZA]). Protokół sieci bez zmian | transport UI ma dać się wymienić po teście | `UI_DESIGN.md` §5, `UI_NET_API.md` | obowiązuje jako projekt; **hipotezy do potwierdzenia w części C** |
| D-66 | Skrypty i UI piszemy w Teal (`tl check`); zakaz zmiennych globalnych w modach (wyjątek `function data()`) | gra loguje `ERROR Global variable in mod` | `AGENTS.md` §2.6, `spike_40444.md` §3 | obowiązuje |

## 5. Wyniki spike'a, które ukształtowały decyzje (build 40444, GOG)

Szczegóły i oznaczenia [GRA]/[STAT]: `docs/spike_40444.md`.

| ID | Fakt / decyzja | Źródło |
| :--- | :--- | :--- |
| D-70 | Spike wykonany na **czystej instalacji z GOG** (build 40444); pierwsze uruchomienie na kopii o niejasnym pochodzeniu odrzucono (clean-room) | `HANDOFF.md` §5.2, `spike_40444.md` §2 |
| D-71 | EULA zaszyta w grze: brak zapisu o reverse engineeringu; **właściciel zezwolił na analizę** (nie jest to porada prawna). Analiza tylko odczyt, na kopii exe, Ghidra 12.2 | `spike_40444.md` §7 |
| D-72 | Lua 5.2.2 statycznie w exe; brak `io`, `socket`, `loadfile`; brak sieci w Lua (**sieć jest natywna w `game_bridge`**) | `spike_40444.md` §3 |
| D-73 | `ecs::Engine` i `ecs::ComponentManager` bez własnego RTTI; kotwicą są stringi asercji | `spike_40444.md` §7, §9 |
| D-74 | TF3 da się uruchomić dwa razy na jednym PC (osobne `pid`, `MF3_CONFIG`) | `sync_spike_40444.md` §4 |

## 6. Ocena produktowa

| ID | Decyzja | Uzasadnienie | Status |
| :--- | :--- | :--- | :--- |
| D-80 | W porównaniu z MPFever / FeverLink3 **w v1 różnice w rozgrywce będą małe** (GOG, brak launchera, docelowo brak przycięć). Realna przewaga dopiero w v2 (szybki resync). Zaraz po v1: **próbka wykonalności szybkiego resyncu** | ocena koordynatora (bez badania konkurencji w repo) | obowiązuje jako rekomendacja |

## 7. Decyzje otwarte (do rozstrzygnięcia)

1. **Licencja repo** (D-03): potwierdzić GPL-3.0 jako ostateczną i ujednolicić `AGENTS.md`/`ARCHITECTURE.md`/`HANDOFF.md`.
2. **Polityka błędów hosta przy resyncu** (PR 16, B2): propozycja z przeglądu: `HostResyncAborted`, `resync_max_attempts` (domyślnie 2), po wyczerpaniu `DISCONNECT(ResyncFailed)`, jawny stan `Halted`. Do zatwierdzenia przez agenta `net/` / Daniela.
3. **Gdzie liczyć hashe handshake'u** (`save_sha256`, `mod_set_sha256`, `hook_set_sha256`): w trybach `host/join` PR 14 przekazuje zera.
4. **Co z `mod_set_hash` v1** (D-63) i z `kProtoVersion` po podpięciu (D-25).
5. **Sposób przesłania budowy (typ 52)**: nic nie wybrano; do zbadania, co niesie `param` zdarzeń `builder.proposalCreate/proposalApply/proposalPrepareForApply` (`missing_cmd_types_40444.md` §3 pkt 1). Odrzucenie odtwarzania ze zdarzeń GUI (D-40) trzeba wtedy ponownie ocenić.
6. **Naprawa `commands.log` dla 2 instancji** (D-52): zmiana kodu loggera.
