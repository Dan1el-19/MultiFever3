# Porównanie logów dwóch instancji (`tools/mf3_logdiff`)

Narzędzie CLI (Python 3.9+, tylko biblioteka standardowa) po teście z dwiema instancjami TF3 (albo po nagraniu i replayu) mówi jednym wynikiem: **OK**, **DESYNC** albo **INCONCLUSIVE**, i wskazuje pierwszy tick i lane rozbieżności. Nie dotyka gry ani `net/`; czyta pliki. Testy: `tests/tools/test_logdiff.py` (dane syntetyczne, w CI), wzorce formatu: `tests/tools/data/`.

```bash
python3 tools/mf3_logdiff/mf3_logdiff.py bridge.log commands.log       # dwa procesy w logach = A i B
python3 tools/mf3_logdiff/mf3_logdiff.py a.mf3l b.mf3l                  # dwa zapisy (instancje albo nagranie vs replay)
python3 tools/mf3_logdiff/mf3_logdiff.py a.mf3l b.mf3l bridge.log       # zapisy + logi
python3 tools/mf3_logdiff/mf3_logdiff.py -a a.mf3l bridge.log --pid-a 4120 -b b.mf3l bridge.log --pid-b 5188
python3 tools/mf3_logdiff/mf3_logdiff.py ... --json --max-drift 50 --max-show 10
```

Kod wyjścia: `0` OK, `1` DESYNC, `2` błąd wejścia (zły/obcięty plik, nieznana wersja), `3` INCONCLUSIVE (za mało danych). `-a`/`-b` przyjmują wiele plików (np. `bridge.log.1` + `bridge.log`); strona ma najwyżej jeden zapis i najwyżej jeden pid.

## 1. Wejścia (rozpoznawane po zawartości)

| Format | Skąd | Co daje |
| :--- | :--- | :--- |
| **MF3L v1** (binarny) | `FlightRecorder::serialize()` (`sync/src/flight_recorder.cpp`) | pełne bundle: tick, `granted_tick`, pauza, prędkość, komendy z danymi, sumy per lane, notatka DESYNC, nonce |
| **zrzut tekstowy** | `FlightRecorder::format_text()` | to samo bez danych komend (długość + FNV-1a) i bez `granted_tick` |
| **log mostu** | `%APPDATA%\Transport Fever 3\mf3\bridge.log`, `commands_<pid>.log` (od D-52 jeden na proces; wcześniej `commands.log`) (+ `.1`) | wiersze `<ISO>Z pid=<N> <tekst>`; narzędzie dzieli je na procesy po `pid`; tickmap, status sesji, DESYNC/STOPPED, reseed, liczniki |

Dwie instancje dzielą `%APPDATA%`, więc jeden `bridge.log` zawiera oba `pid`: tryb automatyczny przypisuje je do A i B wg czasu pierwszego wpisu; przy innej liczbie procesów trzeba wskazać `--pid-a`/`--pid-b`.

### Wiersze logu rozumiane przez narzędzie (kontrakt)

To są dziś realne formaty z kodu (`main` + PR 14). Parser czyta pary `klucz=wartość`, więc dodanie pola nic nie psuje; zmiana nazwy klucza lub początku wiersza wymaga zmiany narzędzia (testy w `tests/tools` to zatrzymają tylko dla danych syntetycznych, dlatego zmieniając logi, zmień też `mf3_logdiff.py`).

| Początek wiersza | Pola | Użycie |
| :--- | :--- | :--- |
| `tickmap ` | `stepped_ticks expected_updates observed_updates drift` | dryf tick↔updateCount; porównanie A vs B przy równym `stepped_ticks` |
| `sync status:` | `tick drift intercepted dropped passed_sim other_thread taken released pending remote_refused` | ostatni tick, stan bramki |
| `sync: session running` | | start sesji (dowód, że sesja ruszyła) |
| `sync: DESYNC` | `tick lane` | DESYNC |
| `sync: STOPPED:` | tekst; `session halted at tick N lane L` | halted = DESYNC, inne powody = ostrzeżenie |
| `sync: world sums` | `tick accounts edges nodes` albo `unsampled` (`sync/src/world_sums.cpp`, `world_sums=1`, D-112) | liczniki odczytu świata w pauzie; na ticku odczytanym po obu stronach różne liczby kont, krawędzi albo węzłów = DESYNC (pokazuje, po której stronie brakuje drogi); ostatni odczyt każdej strony w raporcie, `logs.world_sums` w `--json` |
| `sync: command rejected` / `command suppressed` / `exec failed` | `host_reason=<powód>` (odrzucone przez hosta, nazwy z `CmdRejectReason`, np. `out_of_order_seq`, `not_ready`, `permission_denied`) albo `error=<Errc>` (lokalnie); przy `suppressed` z `encode_failed` także `error=` | liczniki zdarzeń odrzuconych i rozbicie powodów odrzucenia w statystykach |
| `reseed pending` | `counter seed ref` | sekwencja seedów, porównanie A vs B po indeksie; **zdarzenia z `ref` zawierającym `gs_guiUpdate` są pominięte** (licznik czytany na wątku GUI w dowolnej fazie względem kroków: ±1 to wyścig, nie rozjazd; losowania GUI nie wpływają na symulację, `re_notes/mpfever_blockers_40444.md` §4), liczba pominiętych jest w statystykach |
| `reseed nonce=` / `reseed callbacks=` | `applied refused explicit unnamed stale nocounter` | statystyki reseedu |
| `gametime sample` | `n known tickCount updateCount` | rozjazd `updateCount` względem pierwszej próbki przy równym `n` |
| `counts total=` + `count caller= type= n=` | `events_dropped` | liczniki typów komend (tylko `sync=off` z `log_commands=1`); `events_dropped>0` = ostrzeżenie |

## 2. Raport

Pierwsza linia `WYNIK: …` z powodami, potem: opis instancji i podstawa, **sumy per lane** (pierwszy tick, lane, wartości A/B, ile ticków różnych), **sekwencja komend** (pierwszy tick z różnicą bundle: pauza, prędkość, `granted_tick`, kolejność/klient/seq/rodzaj/długość/FNV komendy, pierwszy różny bajt danych gdy są dane), **dryf** (min/max/trend na 1000 ticków, pierwsze ≠0, Δ między instancjami), **statystyki** (reseed, odrzucone, bramka, zdarzenia). `--json` daje te same dane maszynowo.

Reguły wyniku:

- **DESYNC**: różna suma na wspólnym ticku; różny bundle lub komendy na wspólnym ticku; notatka DESYNC w zapisie albo wiersz `DESYNC` / `session halted` w logu; różna sekwencja seedów reseedu; dryf powyżej `--max-drift` (tylko gdy podano limit, domyślnie dryf jest raportem).
- **OK**: coś porównano (wspólne ticki zapisów) i nic się nie różni. Same logi bez sum też dają OK, ale z ostrzeżeniem (bez sum nie widać rozbieżności stanu).
- **INCONCLUSIVE**: zapisy bez wspólnych ticków, jeden zapis bez drugiego, albo logi bez działającej sesji lub z nienormalnym końcem sesji.
- Czarna skrzynka (pierścień) porównywana jest tylko na zakresie wspólnym; luki w tym zakresie, różny nonce, ticki z sumami po jednej stronie to ostrzeżenia, nie DESYNC.
- Lane porównywane są po `sum_id` (`finance 1`, `entities 2`, `sim_tick 3`, `vehicles 4`, `lines 5`, `construction 6`, `lua 7`, `road_edges 8`, `road_nodes 9`, `exec_digest 0x100`); nieznany numer dostaje nazwę `unknown`. Suma tylko po jednej stronie dla danego `sum_id` na wspólnym ticku liczy się jako różnica. Wartość `kSumUnsampled` (`0xFFFFFFFFFFFFFFFF`, sumy świata odczytywane tylko w pauzie, D-112, `docs/WORLD_SUMS.md`) po którejkolwiek stronie oznacza lane nieodczytany: narzędzie go pomija, jak `DesyncDetector`, i podaje ich liczbę w podstawie wyniku (`sums_unsampled` w `--json`).

## 3. Wersjonowanie formatu

- **MF3L** ma nagłówek `magic "M3FL" + version (u32)`; narzędzie zna **wersję 1** i odrzuca inne z komunikatem (kod 2). Zmiana układu = nowa wersja w `flight_recorder.cpp`, nowe pliki wzorcowe, rozszerzenie parsera i tego dokumentu. Zabezpieczenie: `mf3_sync_tests` (przypadek `log formats match the golden files…`) porównuje `serialize()` i `format_text()` bajt w bajt z `tests/tools/data/golden_v1.*`, a `test_logdiff.py` czyta te same pliki. Przypadkowa zmiana formatu zatrzyma jedną ze stron.
- **Zrzut tekstowy** nie ma numeru wersji; rozpoznaje go pierwszy wiersz `mf3 flight record:`. Nieznany wiersz = błąd wejścia (nie ignorujemy po cichu).
- **Logi mostu** nie mają wersji; to tekst diagnostyczny. Propozycja (do zrobienia w `game_bridge`, poza zakresem tego PR): pierwszy wiersz `mf3_bridge loaded` rozszerzyć o `logfmt=1`, a przy zmianie kluczy z tabeli wyżej podnosić numer. Narzędzie ignoruje brak tego pola.

## 4. Czego brakuje po stronie gry (potrzebne, żeby narzędzie miało sumy)

1. **Zapis rejestratora na dysk.** `FlightRecorder` jest tylko w pamięci (`SyncRuntime::recorder()`); nic nie woła `serialize()`/`format_text()`. Prośba do właściciela `game_bridge`: zapis przy `Halted`/`STOPPED` oraz przy zamknięciu gry, do `%APPDATA%\Transport Fever 3\mf3\flight_<pid>_s<N>.mf3l` (+ `.txt`), bo dwie instancje dzielą katalog, a jeden proces może mieć kilka sesji (`N` = numer sesji, 1, 2, ...; nowy świat = nowa sesja, D-85). Zapis jest zrobiony (`SYNC_DESIGN.md` §11.7). Narzędzie dostaje ścieżki jawnie i nie szuka plików wzorcem: porównując dwie instancje, bierz pliki **tej samej sesji** (`flight_<pidA>_s1.mf3l` z `flight_<pidB>_s1.mf3l`; numery sesji obu stron zgadzają się, gdy obie wczytały świat tyle samo razy, w przeciwnym razie dopasuj po wpisach `flight record written ... session=<N>` w `bridge.log`). Do tego czasu narzędzie porównuje tylko logi (bez sum stanu).
2. **Sumy lane z gry.** Na dziś `sim_tick` to liczba zamówionych kroków (`GameClock::sample`), taka sama u wszystkich z konstrukcji, więc same sumy nie wykryją rozbieżności stanu gry; wykryje je dryf, reseed i `exec_digest`. Prawdziwe sumy (finanse, encje, …) czekają na `IStateSampler` (`SYNC_DESIGN.md` §10 pkt 4).
3. **Replay.** Nagranie vs odtworzenie = dwa zapisy MF3L tego samego zapisu gry, porównywane tym samym poleceniem (`a.mf3l b.mf3l`).
