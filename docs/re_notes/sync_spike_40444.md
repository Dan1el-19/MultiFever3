# Spike synchronizacji: wątki `CommandList::Add`, `speedup`, wstrzymanie `Add`, dwie instancje (build 40444)

Wyniki do `docs/SYNC_DESIGN.md` (PR 11). Gra: Transport Fever 3, build 40444, `C:\GOG Games\Transport Fever 3`. Tylko notatki, bez zmian w kodzie produkcyjnym.

Znaczniki: **[GRA]** zaobserwowane w grze, **[STAT]** odczytane statycznie w Ghidrze (kopia exe, tryb read-only, RVA względem bazy obrazu). **nie ustalono** = nie sprawdzono do końca, z opisem, co sprawdzono. Niczego nie zgadywano.

## 0. Warunki pomiaru (ważne dla wiarygodności)

- Kod: `main@fb4fe80` (PR 7 logger komend) **plus lokalna łata diagnostyczna, niecommitowana** (`+81` linii w `game_bridge/src/command_log.cpp`, `+1` w `event_queue.hpp`). Łata dodaje do loggera: (a) wiersz `addcall tid= caller= type= data0=` na każde `Add` (caller = adres powrotu, RVA), (b) liczniki `tcount tid/caller/type` co 10 s, (c) znaczniki `LOCAL marker hook` na `0x9db520` (Swap), `0x9ea530` (dispatcher), `0x11e9a0` (tick) tylko do ustalenia wątków. Łata nie zmienia zachowania gry (nie zwraca bez wywołania oryginału). Surowy diff: `C:\Users\Daniel\mf3_re\sync_spike\local_diagnostic.patch`.
- SHA-256 użytej biblioteki (strip debug): `AD6D5A1D443183683C754E2CC88A05E0470DB1F87864B66470A354A7DDBAAA5F`. Dll sprzed testu (przywrócona po teście): `F07059C4…05DD7E`.
- `mf3\config.txt` na czas testu: dokładnie `log_commands=1`, `log_scripts=1` (reseed wyłączony). Stary katalog logów i `config.txt` zachowane w `sync_spike\backup_before\`.
- **Zakłócenie:** w grze był aktywny mod diagnostyczny `mods\mf3_spike` (mój, lokalny). Jedyne `Add` w kroku 1 (typ 27) pochodzi z jego skryptu GUI, nie od gracza. Reszta tabeli nie ma tego zakłócenia.
- Zapis testowy: kopia `Sonda_sync_spike.sav`. Gra zawsze zamykana BEZ zapisu. Po testach `settings.lua`, `profile.lua`, `settings_keys_v3.lua` mają identyczne sumy SHA-256 jak przed testem; wszystkie `Sonda*.sav/.jpg` bez zmian (ta sama data modyfikacji).
- Czasy w logach są UTC (czas lokalny = UTC+1). Sesja: start procesu 22:12:05Z, koniec 22:20:14Z, pid 18740.
- Surowe logi: `C:\Users\Daniel\mf3_re\sync_spike\raw\` (`commands.log`, `bridge.log`, `session_stdout.txt`, `markers_*`, `two_inst_*`).

## 1. Sesja w grze [GRA]

| Krok | Co zrobił Daniel | `Add` w logu (UTC) |
| :--- | :--- | :--- |
| 1 | wczytanie zapisu, 2 min bez akcji, 1x (22:12:05–22:15:25) | tylko ping moda 22:13:13 (typ 27) |
| 2 | odcinek drogi | 22:15:56 typ 52 |
| 3 | wyburzenie | 22:16:21 typ 52 |
| 4 | pojazd, linia, przypisanie | 22:16:46 typ 42, 22:16:54 typ 24, 22:16:56–57 typ 26 ×2, 22:17:10 typ 47 |
| 5 | 1x → 2x → 4x → pauza → 1x, budowa w pauzie | 22:17:50–22:18:55 typ 17 ×5, 22:18:20 typ 52 (w pauzie) |
| 6 | okno UI otwarte i zamknięte (dwa razy) | brak `Add` |
| 7 | wyjście bez zapisu (22:20:14) | brak |

Granica 22:15:25 między krokiem 1 a 2–6 wynika z odpowiedzi „gotowe" (czas zanotowany w sesji).

## 2. Analiza logów

### 2.1 Tabela (wątek, caller RVA, typ) → liczba `Add` [GRA]

Wszystkie wywołania `Add` w sesji (tid wątku UI = **19892**):

**Krok 1 (2 min bez akcji):**

| tid | caller (RVA) | typ | n |
| :--- | :--- | :--- | :--- |
| 19892 | 0x120a02 | 27 ScriptingSendEvent | 1 (ping z mojego moda `mf3_spike`, 22:13:13) |

**Kroki 2–6 (akcje gracza):**

| tid | caller (RVA) | typ | n | akcja |
| :--- | :--- | :--- | :--- | :--- |
| 19892 | 0x58a7b4 | 52 WorldBuildProposal | 2 | budowa drogi (StreetBuilder), w tym budowa w pauzie |
| 19892 | 0x4d4f0f | 52 WorldBuildProposal | 1 | wyburzenie (Bulldozer) |
| 19892 | 0x27ee752 | 42 VehicleBuy | 1 | zakup pojazdu |
| 19892 | 0x27ee752 | 24 LineCreate | 1 | nowa linia |
| 19892 | 0x27ee752 | 26 LineUpdate | 2 | edycja linii |
| 19892 | 0x27ee752 | 47 VehicleSetLine | 1 | przypisanie pojazdu |
| 19892 | 0x27ee752 | 17 GameSetSpeed | 5 | zmiany prędkości/pauzy |

Wniosek: **żaden wątek poza UI nie wołał `Add`** (jeden tid w całej sesji). Żadnego `Add` bez akcji gracza (poza pingiem mojego moda), także przez 2 min bezczynności w kroku 1. W tej sesji nie zaobserwowano `Add` z wątku symulacji ani z żadnego wątku pomocniczego.

Ograniczenia: próbka to jedna sesja, po jednym użyciu każdej akcji, bez sprzedaży pojazdów, innych narzędzi budowy ani menu kampanii. „Brak `Add` z wątku symulacji" dotyczy zaobserwowanych akcji; że żadna inna ścieżka (np. zdarzenia czasu gry, skrypty `GameScriptSystem::Update`) nie wywoła `Add` z innego wątku, **nie ustalono** wyczerpująco (ścieżki skryptowe nie były wzbudzane inaczej niż przez mój mod, a ten ping poszedł z GUI).

### 2.2 Który tid to UI, a który symulacja [GRA]

- **UI/główny:** `19892`. Ustalone przez `GetWindowThreadProcessId(okno gry)` w tej sesji; zgodny z tid wszystkich `Add`. Na tym wątku chodzi też `Swap` (`0x9db520`).
- **Wątek symulacji / `GameScriptSystem::Update`:** `17212` (zrzut `updatecount tid=17212 n=2244` pod koniec sesji, licznik rośnie 1 na tick). Na nim (w uruchomieniu ze znacznikami, `markers_commands.log`) chodzą też dispatcher komend `0x9ea530` i pętla ticka `0x11e9a0`.
- Skrypty (hook `script update`, `0xf52370`) uruchamiało 10 różnych wątków (UI, symulacja i wątki pomocnicze), więc „tid skryptu" nie wskazuje wątku symulacji jednoznacznie; wątek symulacji identyfikuje licznik `updatecount`.
- Czy któryś tid wołający `Add` jest wątkiem `Update`: **nie** (19892 ≠ 17212).

### 2.3 Typ 27 (ScriptingSendEvent) [GRA]

- Typ 27 pojawił się **raz**, z callerem `0x120a02` (lambda w `0x120930`, GUI `sendScriptEvent`), i był to ping mojego moda (`data0` = nazwa pliku `mf3_spike`).
- Zdarzenia GUI narzędzi budowy (StreetBuilder, Bulldozer) **nie dają** typu 27 na `Add`. Użyte narzędzie budowy wysyła typ 52 (`WorldBuildProposal`, callery `0x58a7b4`, `0x4d4f0f`), a zdarzenia GUI narzędzi trafiają tylko do `gs_guiHandleEvent` (skrypt), nie do `Add`. Czyli: **`sendScriptEvent` z GUI dla zdarzeń buildera idzie inną ścieżką niż `Add`**; `Add` z typem 27 widać tylko dla jawnie wywołanego `sendScriptEvent`/`api.cmd.sendCommand(sendScriptEvent(...))` z GUI.
- Nie sprawdzono (**nie ustalono**), czy każde wywołanie `api.cmd.sendScriptEvent` z innych okien modów daje typ 27: sprawdzono jedno okno (moje).

### 2.4 Prędkość i pauza = `GameSetSpeed` (typ 17) [GRA]

Typ 17, pole `speedup` (offset 0, dolne 4 bajty `data0`; górne 4 bajty `0xfffffff0` nieznanego znaczenia, nie interpretowane):

| Akcja | `speedup` |
| :--- | :--- |
| 1x | 1 |
| 2x | 2 |
| 4x | 4 |
| pauza | 0 |

Kolejność w sesji: 1, 2, 4, 0, 1 (22:17:50–22:18:55). Pauza to `speedup=0`, nie osobny typ. Zgodne z `docs/SYNC_DESIGN.md` (`sim_control`).

### 2.5 Awarie

Gra nie zawiesiła się ani nie padła w żadnej z sesji (wyjścia normalne, bez zapisu). Nie ma co wklejać.

## 3. Ghidra: czy detour może wrócić bez wołania oryginału [STAT]

### 3.1 Sygnatura `Add` (RVA 0x9db1c0)

MSVC x64, funkcja składowa. Użycie rejestrów w prologu:

| Rejestr/stos | Znaczenie |
| :--- | :--- |
| `rcx` | `this` = `CommandList*` (wskaźnik na strukturę z wektorem elementów) |
| `rdx` | ukryty wskaźnik wyniku (sret), funkcja zwraca go w `rax` |
| `r8` | `Command&` (element 0x38 B: `unique_ptr` do wariantu 63 alternatyw, indeks alternatywy w bajcie `data+0x9B8`, `weak_ptr<CmdProgress>` @+0x20, bajt `success` @+0x30) |
| `r9` | wskaźnik na `std::function` (callback; obiekt implementacji pod `+0x38`) |
| `[rbp+0xd0]` (5. arg na stosie) | wskaźnik na `weak_ptr<CmdProgress>`, **przenoszony** do `Command@+0x20` (źródło zerowane) |

**Wynik:** w `*rdx` trafia **8-bajtowy wskaźnik na blok 16 B** `{ptr, ctrl*}` (alokacja `0x1431d0330(0x10)`): kopia licznikowa uchwytu (`0x3084580`, `ctrl->+0xC` inkrementowany `lock`) albo pusty blok `{0,0}` (`0x30845e0`), gdy callback jest pusty. Destruktor wyniku `0x3084630` **toleruje null** (`if (*p == 0) return;`), a dla niepustego zmniejsza licznik i zwalnia blok 0x10. Dokładna nazwa typu boost nie ustalona (**nie ustalono**; kształt wynika z kodu, nie z RTTI).

### 3.2 Jak wołający używają wyniku

Liniowy skan 45 miejsc wywołania `Add` (funkcje o rozmiarze z `out/graph.pkl`; m.in. `0x120930`, `0x4d4b30` Bulldozer, `0x58a260` StreetBuilder, lambdy `0x27ee670`, `0x28c6a10`, `0x28c7260`; wyniki: `ghidra\g2_callsites.txt`). W każdym z 45 miejsc w oknie 22 instrukcji po `call` **jedynym użyciem bufora sret jest `call 0x3084630` (destruktor wyniku)**; żaden wołający nie czyta zawartości wyniku (sprawdzone skryptem: 45 z 45 ma dokładnie jedno użycie slotu). Przykład: Bulldozer `0x4d4f0a` → `0x4d4f14 call 0x3084630`. Wniosek: **pusty wynik (null w `*rdx`) jest bezpieczny dla wszystkich 45 miejsc**. `ConstructionBuilder::MousePressed` i `StreetTerminalBuilder::MousePressed` nie były wskazane osobno po nazwie (**nie ustalono**, które z 45 miejsc to te funkcje; nazw nie przypisano, bo analiza nie była robiona z RTTI), ale jako wołający `Add` wchodzą w ten sam skan.

### 3.3 Callback i `weak_ptr<CmdProgress>`

- `Add` przenosi `weak_ptr` do `Command@+0x20/+0x28` (zeruje źródło) i **wstawia kopię `Command` do wektora** listy (`0x9d75b0` lub `0x116de0` przy realokacji; `+0x38` na element).
- Jeśli callback jest pusty (`[r9+0x38]==0`): zwraca pusty wynik, niszczy kopię przekazanego `Command`.
- Jeśli niepusty: łączy lambdę-slot `0x9dabc0` z sygnałem listy (funkcja `0x9db700`, pod `EnterCriticalSection`) z indeksem elementu `size/0x38 - 1` i bajtem `flag @list+0x18`. Slot `0x9dabc0` odpala się, gdy sygnał zostanie wyemitowany po wykonaniu komendy, **sprawdza indeks względem aktualnego rozmiaru wektora (asercja `0x29` przy wyjściu poza zakres)** i dopiero wtedy woła callback użytkownika (`vtable+0x10`).
- Callback narzędzia budowy (przykład `0x58d6b0`, StreetBuilder; vtable `0x37089f8`) odczytuje bajt `success` (`Command@+0x30`), a na końcu zeruje flagę `builder@+0x9e0`. Gdzie ta flaga jest ustawiana na 1: **nie ustalono**.
- Skutek, gdy komenda nie wykona się lokalnie, a callback nie zostanie wywołany: narzędzie budowy najpewniej zostaje w stanie „czeka na wynik" (flaga `+0x9e0` nie jest zerowana). To hipoteza ze statyki, **nie potwierdzona w grze** (nie zablokowano żadnego `Add`).
- Na jakim wątku emituje się sygnał: **nie ustalono** bezpośrednio (nie prześledzono emitera). Callback do GUI czeka więc na wykonanie komendy w wątku symulacji; w `120ba0` jest kolejka TLS, której semantyki nie rozpracowano (**nie ustalono**).

### 3.4 Wniosek: czy detour może wrócić bez oryginału

**Tak, ale nie wystarczy wyzerować wynik.** Bezpieczny wariant: zapisać do `*rdx` wskaźnik zerowy (destruktor `0x3084630` to toleruje), zwrócić `rdx` w `rax`, **zwolnić** to, co oryginał by przejął (`Command`, `std::function`, `weak_ptr` — sama kopia w wektorze nie powstaje), albo lepiej **przenieść** (move) `Command` + `std::function` + `weak_ptr` do własnej struktury i **wywołać oryginalny `Add` później**, w ticku docelowym (deferred execution z `docs/SYNC_DESIGN.md`). Wtedy callback i `weak_ptr` zostają zachowane, a narzędzie budowy nie wisi. Zwykłe porzucenie komendy (bez zwolnienia) grozi wyciekiem; zwolnienie bez wywołania callbacku grozi wiszącym narzędziem budowy.

### 3.5 Blokada, wątki `Swap` i dispatcher, wspólny wątek `Add`/`Swap`

- `Add` **sam nie bierze blokady** na wektor: jedyny `EnterCriticalSection` w jego ścieżce jest w `0x9db700` (łączenie slotu sygnału, `CRITICAL_SECTION` sygnału). Dostęp do wektora listy jest więc chroniony kontraktem wątkowym, nie mutexem.
- `Swap` (`0x9db520`) i `Add` chodzą na **tym samym wątku UI** [GRA, 19892]. Dispatcher `0x9ea530` (jedyni wołający: `0x120ac4`, `0x120c4f`, lambdy 0x120a60/0x120ba0) i pętla ticka `0x11e9a0` chodzą na **wątku symulacji** [GRA, markers]. Czyli UI dopisuje do bufora, `Swap` na UI oddaje bufor, a symulacja go wykonuje: podwójne buforowanie z przekazaniem. Kod Add/Swap na tym samym wątku to wniosek z marker-runu i tabeli §2.1; wątek `Swap` nie był wołany z innego tid w żadnym zapisanym przebiegu.

### 3.6 Układ `CommandList` (plan awaryjny „usuń ostatni element")

Odczytane z `Add` i slotu `0x9dabc0`:

| Offset | Pole |
| :--- | :--- |
| `list->0` | wskaźnik do wewnętrznego wektora (`begin@0`, `end@8`, `cap@0x10`) |
| `vec+0x18` | bajt `flag` (przełącznik bufora) |
| `vec+0x20` | uchwyt sygnału (`boost::signals2`, ze `CRITICAL_SECTION`) |
| element | rozmiar `0x38` |

Awaryjne usunięcie ostatniego elementu (cofnięcie `end -= 0x38` z destrukcją `Command`) **jest ryzykowne**: slot `0x9dabc0` ma asercję na indeks poza zakresem (`index >= size`), więc po usunięciu elementu trzeba też rozłączyć połączenie sygnału (nie analizowano rozłączania: **nie ustalono**). Preferowany jest wariant z §3.4 (nie dopuszczać do wstawienia).

## 4. Dwie instancje TF3 na jednym PC [GRA]

- **Start:** druga instancja z tego samego katalogu **startuje bez błędu i bez blokady** (brak mutexu singletonowego, brak komunikatu). PID 21196 (22:30:17Z) i 8136 (22:30:42Z).
- **Wspólny profil:** obie instancje używają `%APPDATA%\Transport Fever 3` (potwierdzone przez wspólny `mf3\bridge.log` z wierszami `pid=21196` i `pid=8136`). Zapis testowy `Sonda_sync_spike` wczytany w obu, wyjście bez zapisu; `settings.lua`, `profile.lua`, `settings_keys_v3.lua` identyczne jak przed testem (SHA-256).
- **Renderowanie:** obie instancje renderują i liczą symulację równolegle; żadna nie zamarza w tle (tło: ~200% rdzenia, GPU 3D ~45%; pierwszy plan: ~175–190% rdzenia, GPU 3D ~44%; `Responding=True` obie).
- **Zasoby (RX 9060 XT 16 GB, 16 wątków, 32 GB RAM)**, świat wczytany, 1x:

| | PID 21196 (w tle) | PID 8136 (pierwszy plan) |
| :--- | :--- | :--- |
| CPU | ~200% jednego rdzenia | ~175–190% jednego rdzenia |
| RAM (working set) | 2,09 GB | 2,09 GB |
| RAM (private) | 4,1 GB | 4,1 GB |
| VRAM (dedykowana) | 2,2 GB | 2,2 GB |
| GPU 3D | ~45% | ~44% |

  W menu głównym: ok. 0,58 GB working set i 0,79 GB private na instancję. Razem w grze ok. 4,4 GB VRAM i 12,9 GB wolnego RAM z 32 GB.
- **Pułapka loggera (nie gry; naprawiona 2026-12-05, D-52: `FILE_SHARE_WRITE` + jeden `WriteFile` na wiersz w `rotating_log.cpp`):** `commands.log` był otwierany z `FILE_SHARE_READ` bez `FILE_SHARE_WRITE` (`rotating_log.cpp`), więc **druga instancja po cichu nie zapisuje** `commands.log` (naruszenie współdzielenia; w tej sesji 4075 wierszy tylko od pid 21196, 0 od 8136). `bridge.log` działa, bo `dllmain.cpp` otwiera go przy każdym zapisie. Do testu dwóch instancji z lockstepem logi muszą mieć nazwy per `pid` (lub `FILE_SHARE_WRITE`).
- Zmiana kodu loggera nie jest częścią tego PR (zakres: tylko notatki).

## 5. Do przeniesienia do `SYNC_DESIGN.md` (gdy właściciel zdecyduje)

1. `Add` wołany wyłącznie z wątku UI w przebadanych akcjach; `Swap` na UI, dispatcher i tick na wątku symulacji.
2. `GameSetSpeed.speedup`: pauza 0, prędkości 1, 2, 4.
3. Zdarzenia GUI buildera nie przechodzą przez `Add` jako typ 27; jedyna bramka dla nich (`gs_guiHandleEvent`) wymaga osobnej decyzji.
4. Detour `Suppress` zwraca null w `*rdx` lub, lepiej, przenosi `Command`+callback+`weak_ptr` i woła oryginał później.
5. Dwie instancje na jednym PC działają (CPU/GPU/VRAM wyżej); logger musi pisać do plików per `pid`.
