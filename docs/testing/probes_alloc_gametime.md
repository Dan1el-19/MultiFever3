# Sondy w grze: alokator odpowiedzi IPC i licznik w `GameTimeChanged`

Dwie sondy, które tylko obserwują i piszą do logów (nic nie zmieniają w grze). Włączane w `mf3\config.txt`, domyślnie wyłączone. Powstały, bo dwa założenia z `docs/re_notes/mpfever_blockers_40444.md` (§1, §4, §5) są **[HIPOTEZA]**, a poprawki kodu na nich nie powinny się opierać bez pomiaru.

| Sonda | Klucz | Pytanie |
| :--- | :--- | :--- |
| A. alokator | `probe_alloc=1` | Czy `std::string` zwracany przez wrapper `getenv` gry leży na stercie procesu? Od tego zależy, czy odpowiedzi IPC dłuższe niż 15 znaków (`HeapAlloc` w `os_hooks.cpp`) może zwolnić destruktor gry. |
| B. licznik | `probe_gametime=1` | Jak często gra woła `CGameTime::GameTimeChanged`, z jakich wątków, i czy `updateCount` odczytany w tym hooku jest już zwiększony, w porównaniu z odczytem w `GameScriptSystem::Update`? Czy `engine` z `CGameTime` (+8) to ten sam wskaźnik co z `Update`? |

Zasady jak w `docs/testing/README.md` §1: KOPIA zapisu, wyjście z gry BEZ zapisu, instalacja i `restore` przez `tools/mf3_dev.ps1`, kodu w trakcie testu nie poprawiać. **Każda sonda w osobnym uruchomieniu gry** (sonda A woła funkcję gry z własnego wątku skryptu i może, jeśli hipoteza jest zła, uszkodzić stertę; wtedy wynik B byłby podejrzany). Każda zajmuje ok. 5 do 10 minut.

## Przygotowanie (obie sondy)

```powershell
.\tools\mf3_dev.ps1 install -Pr 32
.\tools\mf3_dev.ps1 clean-logs
```

Mod `mf3_spike` i inne mody-sondy wyłączone w grze (nie zakłócają liczników).

## Sonda A: alokator

1. `.\tools\mf3_dev.ps1 install -Mod .\docs\testing\mods\mf3_allocprobe` i włączyć mod "MF3 Allocator Probe" w MODS.
2. `.\tools\mf3_dev.ps1 config -Preset off -Set probe_alloc=1`
3. Uruchomić grę, wczytać kopię zapisu, zostawić grę **ok. 2 minut na zwykłej prędkości** (mod robi po 1500 wywołań w `gs_update` i w `gs_guiUpdate`, po 6 pytań na wywołanie).
4. Wyjść z gry bez zapisu. `.\tools\mf3_dev.ps1 collect -Label sonda_A`.

**Co szukać:**

- `bridge.log`: `alloc probe ACTIVE`, potem po starcie moda `alloc probe: direct run begins`, linia `ucrtbase=... crt_heap_is_process_heap=yes|NO|unknown`, trzy linie `alloc probe case=long|mid|huge ... verdict=...` i **`alloc probe RESULT ...`**.
- `stdout.txt`: linie `MF3ALLOCPROBE state=<znacznik>`. Oczekiwane: `ping ok` i linie `DONE ... bad=0 missing=0` **po jednej na każdy kontekst, który zdążył** (stan Lua x `gs_update` / `gs_guiUpdate`; skrypt ładuje się w ok. 14 do 16 stanach, każdy ma własne liczniki, więc liczba linii `DONE` nie jest stała). Kontekst kończy się po 1500 wywołaniach albo po 60 s od swojego pierwszego wywołania (pole `seconds=`). Kryterium: **żadnej linii z `bad>0` ani `missing>0`**, a suma `ok` duża (tysiące).
- Czy gra dotrwała do końca bez awarii (kod wyjścia, `crash_dump`).

**Co z wynikiem robić:**

| Wynik | Znaczenie | Dalej |
| :--- | :--- | :--- |
| `RESULT process_heap` i `bad=0`, brak awarii | bloki gry są na stercie procesu, nasze `HeapAlloc` pasuje | zostawiamy `HeapAlloc`, zmieniamy `[HIPOTEZA]` w `os_hooks.cpp` na **[GRA]**; MidHook na `getenv` nie jest potrzebny |
| `RESULT NOT_process_heap` albo awaria przy długich odpowiedziach | gra alokuje gdzie indziej | NIE odpowiadać `HeapAlloc`: MidHook na `call [getenv]` wewnątrz wrappera (zwraca `char*`) albo odpowiedzi do 15 znaków w kawałkach |
| `RESULT layout_differs` | duży blok (od 4096 B) ma inny układ niż kopiujemy | odpowiedzi poniżej 4096 B (limit w kodzie), reszta jak wyżej |
| `RESULT inconclusive` | sonda nie zobaczyła napisów gry (np. `ucrtbase.dll` bez `_putenv_s`, zmienna niewidoczna) | pokazać linie `case=`; możliwe, że gra ma statyczny CRT (to samo jest wtedy powodem, by nie zakładać sterty procesu) |

Wynik końcowy to połączenie dwóch dowodów: `HeapSize` bloków wyprodukowanych przez grę **i** brak awarii po tysiącach odpowiedzi zwolnionych destruktorem gry (w tym ścieżka od 4096 B).

## Sonda B: licznik w `GameTimeChanged`

1. `.\tools\mf3_dev.ps1 config -Preset off -Set probe_gametime=1` (sonda sama włącza hooki licznika; z `reseed=1` albo `sync=...` też działa, bez tych kluczy nie są potrzebne).
2. Uruchomić grę, wczytać kopię zapisu. Plan ok. 4 minut:
   - 60 s jazdy na 1x (nic nie robić w UI),
   - po 20 s na 2x i 4x (zmiana prędkości z UI),
   - 30 s pauzy,
   - **menu główne, ponowne wczytanie tej samej kopii zapisu w tym samym procesie** (bez restartu gry), 60 s jazdy.
3. Wyjść bez zapisu. `.\tools\mf3_dev.ps1 collect -Label sonda_B`. Odczekać po ostatnim kroku ponad 10 s przed wyjściem (podsumowania lecą co 10 s).

**Gdzie:** wszystko w `commands.log` (linie `gametime ...`), komunikat o włączeniu w `bridge.log` (`gametime probe ACTIVE` albo `DISABLED`).

- `gametime hook n=... tid=... gap_us=... ticks= updates= vs_last_update=+1|0|-1|? engine_same_as_update=0|1`: pierwsze 60 wywołań hooka jedno po drugim.
- `gametime update n=...`: pierwsze 40 wywołań `Update`.
- `gametime probe GameTimeChanged: calls= ... rate_per_s= gap_us_min/avg/max= threads(tid:calls)=`: częstość i wątki hooka (wszystkie obiekty razem); to samo dla `Update`.
- `gametime probe hook objects=N ...` i dla **każdego obiektu `CGameTime` osobno** (`rcx` hooka) bloki `object#K(0x...)`: własne `calls`, `rate_per_s`, liczniki, `hook minus last Update`, `last call before an Update minus that Update`, `engine equals the Update's` i `engine changes`. Test w grze 2026-12-04 pokazał, że hook woła się dla dwóch obiektów na przemian (dwa razy częściej niż `Update`), więc statystyki łączne mieszały dwa strumienie; wnioski wyciągać z bloków `object#K`.
- `... counters: updateCount back/same/+1/more=... tickCount ... ticks_grew_while_updates_stood=`: jak liczniki zmieniają się między kolejnymi wywołaniami (pauza: `tickCount` rośnie, `updateCount` stoi).
- `gametime probe hook minus last Update ... <=-2/-1/0/+1/>=+2: ...`: wartość z hooka minus wartość z ostatniego `Update` przed nim.
- `gametime probe last hook before an Update minus that Update ...`: ostatni hook przed `Update` minus ten `Update`.
- `... engine equals the Update's: X of Y calls; engine changes=N` (w bloku obiektu): czy `engine` z `CGameTime` (+8) tego obiektu zgadza się z `rdx` z `Update`; `N` (zmiany `engine` **tego samego obiektu**) powinno wzrosnąć po drugim wczytaniu świata (osobna linia `engine read in GameTimeChanged changed ... (object 0x...)`).

**Jak czytać** (każdy wiersz stosować do bloku jednego obiektu, nie do wartości łącznych):

| Obserwacja | Wniosek |
| :--- | :--- |
| `hook minus last Update` skupione na `+1`, `last hook before Update minus that Update` na `0` | w hooku licznik jest już zwiększony i równa się wartości następnego `Update`: czytać w hooku, to właściwy moment |
| skupione na `0` / `-1` | w hooku licznik jest jeszcze stary (hook jest przed zwiększeniem): odczyt w hooku daje wartość o 1 mniejszą; do skorygowania |
| rozrzut po wielu kubełkach | hook i `Update` biegną na różnych wątkach bez zależności: odczyt w hooku nie zastępuje odczytu w `Update`; potrzebne krokowanie |
| `rate_per_s` hooka rzędu `Update` (a wątek jeden) | hook woła się co krok, jego atomic może być źródłem licznika |
| `rate_per_s` hooka niski albo `calls` małe | `GameTimeChanged` nie woła się co krok (wołanie przy zmianie czasu/daty): nie nadaje się na źródło licznika |
| `engine ... equals the Update's: X of X`, a po drugim wczytaniu `changes=1` | `+8` w `CGameTime` to ten sam `engine`; można czytać `engine`/encję z jednego obiektu |
| `engine ... differs` | układ `CGameTime` inny niż zakładamy (`+8`): [HIPOTEZA] odpada |
| `unreadable` dużo większe od zera w hooku | getter w hooku nie daje komponentu (wątek/moment): odczyt w hooku odpada |

**Ryzyko:** sonda woła getter komponentu także w hooku `GameTimeChanged` (na wątku, który go woła; wcześniej wołaliśmy go tylko z `Update`). Zabezpieczenia (SEH, `catch (...)`) są jak w PR 19/24, ale awaria w tym kroku jest sama w sobie wynikiem: zanotować godzinę i ostatnie 30 linii `bridge.log` i `commands.log`.

## Raport

Krótki, po polsku, do `docs/re_notes/probes_alloc_gametime_40444.md` (osobna gałąź, bez zmian kodu): wynik `RESULT` sondy A z liniami `case=`, wynik `MF3ALLOCPROBE DONE`, dla sondy B liczby z ostatniego podsumowania przed pauzą i po drugim wczytaniu, oraz odpowiedź na pytania z tabeli. Potem `docs/STATUS.md` (tabela PR, sekcja 4), a przy zmianie założeń `docs/DECISIONS.md`.

Na końcu `.\tools\mf3_dev.ps1 restore`.
