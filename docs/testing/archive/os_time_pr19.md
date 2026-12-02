> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Prompt dla lokalnego agenta: deterministyczne os.* (test resolvera na exe, test w grze, getLocalTime)

Repo: Dan1el-19/MultiFever3, gałąź `claude/project-thread-rnqozp` (PR do main; numer w wątku). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji nie ruszaj. W grze pracuj na KOPII zapisu. Opis tego, co robi kod: `docs/re_notes/lua_os_time_40444.md`. Nie zgaduj: czego nie da się ustalić, zapisz jako "nie ustalono" z opisem, co sprawdziłeś.

## A. Resolver na prawdziwym exe (bez uruchamiania gry)
1. Zbuduj z gałęzi `mf3_resolve_check` (preset `windows-msvc` albo `windows-mingw`, cel `mf3_resolve_check`).
2. Uruchom na KOPII `TransportFever3.exe`: `mf3_resolve_check.exe "<kopia>\TransportFever3.exe"`. Wklej całe wyjście.
3. Szukam linii `os time: ...` i `site rva=...`. Oczekiwane wartości z analizy statycznej (RVA): `os.clock` 0x304f940, `os.time` 0x304fd40, `os.date` 0x304f980, `os.getenv` 0x304f800, local calendar (`ThreadSafeLocalTime`) 0x308e4a0. Jeśli jest `os time failed at: <krok>`: wklej krok i opisz w Ghidrze (tylko odczyt, na kopii), czego w tej funkcji brakuje względem opisu w `lua_os_time_40444.md` §3.
4. Dla każdego `site rva` (clock, _time64 w os.time, _mktime64, _time64 w os.date, strftime, _localtime64, getenv wrapper) podaj z Ghidry: bajty instrukcji (ma być `FF 15 ..` albo dla getenv `E8 ..`) i 2-3 instrukcje przed i po. Odpowiedz na pytania:
   - clock: czy po wywołaniu kod czyta `eax`/`rax` jako wynik (np. `cvtsi2sd`)?
   - _time64 (oba): czy `rcx` to `0`, czy wskaźnik na zmienną lokalną?
   - _mktime64: czy `rcx` to wskaźnik na `struct tm` (9 intów, 36 B) w ramce, i czy kod po wywołaniu porównuje `rax` z -1 i odświeża tabelę z `tm`?
   - strftime: czy `r8` to format (jaka długość: jedna konwersja `%X`, czy cały format)?
   - _localtime64: skąd `rcx` (wskaźnik na `time_t`), co `ThreadSafeLocalTime` robi z wynikiem (kopia do bufora wołającego?).
   - getenv wrapper: sygnatura (argument w `rcx`: `const char*`?), typ wyniku w `rax` (`const char*` lub NULL?) i jak wynik trafia do `lua_pushstring`.

## B. Test w grze (po A; jeśli A pokazuje błąd, przerwij i opisz)
1. Zbuduj `mf3_bridge.dll` z gałęzi, wgraj jak dotąd (version.dll proxy + mf3_bridge.dll).
2. Zainstaluj mod-sondę `os_time/mf3_ostime` (folder z `/mnt/project-files/os_time/`, `mod.json` bezpośrednio w `mods\mf3_ostime\`) i włącz w grze.
3. `%APPDATA%\Transport Fever 3\mf3\config.txt`:
   ```
   log_scripts=1
   reseed=1
   ```
4. Uruchom grę, wczytaj zapis testowy, 2-3 minuty na normalnej prędkości, 30 s w pauzie, zamknij.
5. Zbierz i wklej:
   - z `mf3\bridge.log`: linie `os time ACTIVE` albo `os time DISABLED`, `reseed ACTIVE` albo `reseed DISABLED` (jeśli DISABLED: tylko to i koniec),
   - z `mf3\commands.log`: ostatnią linię `ostime clock=... failed=...` i `reseed callbacks=...`,
   - z `stdout.txt`: co najmniej 30 linii `MF3OSTIME` (`gs_update` i `gs_guiUpdate`).
6. Kryteria (sprawdź i napisz tak/nie z przykładową linią):
   - `time` = 1704067200 + podłoga(`updateCount` / 20); `clock` = `updateCount` * 0.05 (s).
   - `time` = `time2` i `clock` = `clock2` w tym samym wywołaniu (prawdziwy zegar by rósł).
   - W pauzie `updateCount`, `time` i `clock` stoją.
   - `utc` zgodne z `time`; `local` identyczne z `utc`; `zone` = `UTC|+0000`; `star_t` zgodne z `utc`.
   - `table`: `os.time{year=2024,month=1,day=32,hour=12}` = 1706788800 i `norm=2024-2-1 wday=5 yday=32` (Lua: niedziela=1, czwartek=5, yday liczone od 1).
   - `getenv_PATH` i `getenv_USERNAME` = `nil`.
   - `getLocalTime`: wartość z prawdziwego zegara (zapisz, czy zmienia się między liniami). To NIE jest objęte hookami.
   - Counters: `ostime ... failed=0`, `clock/time/mktime/zone/local/getenv` > 0, `outside` > 0 jest OK (to wywołania spoza callbacków).
   - Poza callbackiem (konsola gry: `print(os.time(), os.clock(), os.getenv("PATH"))`) wartości zegarowe, nie z gry.
   - Gra się nie wywróciła, UI działa (menu, nowa gra, wczytanie, animacje, podwójne kliknięcie).
7. Jeśli gra się wywróciła: ostatnie 30 linii `bridge.log` i `commands.log` i czas awarii. Podejrzane w pierwszej kolejności: `getenv` (wynik `0` z wrappera) i `strftime` (podmieniony format).
8. Dwie instancje (jeśli się da): ten sam zapis, `reseed=1` w obu, mod-sonda w obu, logi per `pid`. Dla tego samego `updateCount` wartości `time`, `clock`, `utc`, `table` identyczne w obu `stdout.txt`.

## C. `api.util.getLocalTime` (Ghidra, tylko odczyt, na kopii)
Skrypt `game_mechanics/game_time/game_time.script.tl:193` (tryb `timeOfDayMode == "Local"`) woła `os.date("*t", api.util.getLocalTime())` i wysyła `makeGameSetTimeOfDayCmd`. Ustal:
1. Sygnatura w tealdef (`api/tealdef`, grep `getLocalTime`): typ zwracany, jednostka (sekundy, ms?).
2. Adres funkcji C i skąd bierze czas: import CRT (`_time64`, `_localtime64`, `_mktime64`), `GetLocalTime`/`GetSystemTime`/`GetSystemTimeAsFileTime`, `std::chrono` (`QueryPerformanceCounter`, `system_clock`)? Podaj import i adres wywołania (RVA), czy przez IAT.
3. Czy zwraca czas lokalny (strefa, DST) czy UTC.
4. Które skrypty gry go używają (grep po `base/` i `dlcs/`, `.lua`/`.tl`, także w `.zip`): w logice symulacji czy tylko w GUI.
5. Czy `game_time.script.tl` w trybie `Local` działa w skrypcie symulacji (`update`), czy w GUI (`guiUpdate`), i skąd bierze `timeOfDayMode` (ustawienie zapisu/gry czy lokalne).
Wynik zapisz w `docs/re_notes/lua_os_time_40444.md` (nowy §6) z oznaczeniem [STAT]/[GRA].
