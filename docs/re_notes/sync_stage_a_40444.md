# Zszycie `sync/` w grze, etap A (PR 14), build 40444

Test w grze 2026-12-02, DLL z CI run `46775243188`, commit `e753d1b`, GOG, Windows. Kopia zapisu, mody `mf3_*` wyłączone. B i C: dwie instancje na localhost. Godziny w UTC. Oznaczenia: **[GRA]**, **[STAT]**, **[HIPOTEZA]**. Ten sam wynik w skrócie: [komentarz w PR 14](https://github.com/Dan1el-19/MultiFever3/pull/14#issuecomment-7355603534).

**Wynik: A PASS · B PASS · C FAIL.** Crasha nie było.

## A. loopback, jedna instancja: PASS

- [GRA] Droga, buldożer, pojazd + linia + przydział, 2x / pauza / 1x, droga w pauzie (wykonała się), pięć zmian narzędzia zaraz po kliknięciu, wyjście. Opóźnienie lekko widoczne, akceptowalne.
- [GRA] Końcowo `intercepted=21 released=21 pending=0 dropped=0 other_thread=0`; brak `STOPPED`, `WARNING`, `rejected`, `suppressed`, `DESYNC`.

## B. sesja cieniowa: PASS

- [GRA] Obie instancje: `session running, gate=passthrough`. Brak `STOPPED` i `DESYNC`.
- [GRA] Przy 1x po 5 aktualizacji/s w obu (`steps_per_tick=1`). Dryf: join `-65` (ok. 13 s postoju po wczytaniu), host `0` -> `-215` po ok. 43 s pauzy, `-218` od chwili autozapisu ([HIPOTEZA] to autozapis).
- `mf3_logdiff`: `WYNIK: OK` (2701 wspólnych ticków, 218 porównań sum, brak różnic). **OK nie dowodzi zgodności stanu**: [GRA] ten sam pojazd był w innym miejscu trasy (stan nie jest synchronizowany, sumy go nie obejmują).
- [GRA] Ok. 2,0 GB RAM i 2,15 GB VRAM na instancję. CPU: nie zmierzone.

## C. `sync_intercept=1`: FAIL

Działa:
- [GRA] Pauza i wznowienie od joina oraz pauza / 2x / 1x od hosta docierają do obu; w `flight_*` przejścia są identyczne.
- [GRA] Tempo gry się nie zmienia (gra nie wykonuje stanu sesji, `SYNC_DESIGN.md` §11.5).
- [GRA] 2x i 1x od joina: `command rejected token=0 by host`. [STAT] domyślna polityka hosta to `AnyCanPause`, a `testing/session_prompt.md` I §3 oczekuje tu prędkości od joina (rozbieżność dokumentu z kodem).
- [GRA] Droga: `command suppressed and not sent: encode_failed type=52`, nie powstaje.

Nie działa:
1. **Autozapis zawiesza hosta.** [GRA] „Autozapis…” nie znika, menu zablokowane, proces zabity ręcznie; plik zapisu nie powstał. Log hosta: `encode_failed type=13` (`GameSave`, bez kodera). [HIPOTEZA] to wstrzymanie typu 13 wiesza autozapis. Odtworzenie: dwie instancje z `sync_intercept=1`, ten sam zapis, ok. 10 min do autozapisu hosta. Nie sprawdzono: zapis ręczny, autozapis w joinie, jedna instancja.
2. **Narzędzie drogi po wstrzymanej komendzie** [GRA]: da się klikać bez podglądu, Esc nie pomaga.

## Inne obserwacje (nie poprawione w trakcie testu)

- [GRA] Czarna skrzynka zapisuje się tylko z powodem `periodic`; `game closing` nie pojawił się ani razu (do ok. 1 min ticków poza plikiem).
- `bridge.log` przy dwóch instancjach gubi linie. [STAT] `append_log` otwiera plik z samym `FILE_SHARE_READ`. Brak linii w logu nie jest więc pełnym dowodem.
- `commands.log` zapisuje tylko pierwsza instancja. [STAT] `rotating_log.cpp` bez `FILE_SHARE_WRITE`.
- [GRA] Host nie loguje rozłączenia joina. [STAT] po stronie hosta `pump_running` obsługuje tylko `DESYNC`.
- [GRA] Sesja nie kończy się po wyjściu do menu głównego (zaobserwowane w teście PR 25, `testing/wyniki_2026-12-02.md` §4).
- `mf3_dev.ps1 collect` nie zbiera `flight_*`.
- `Ignoring Set() on expired ReactRefWrap` (`selector_react_util.tl:103`) w `stdout.txt`; związku z błędami nie ustalono.
