# Review PR #7 (claude/command-list-log, head 6a6f31d)

Zakres: 24 plików, +2514/-49. Tylko czytanie kodu i logów CI; nic nie uruchamiano w grze. Bez zmian w kodzie i bez komentarzy na GitHubie.

## Stan CI
- linux-clang, linux-gcc, format: zielone.
- **windows-msvc: czerwone.** `game_bridge/src/dllmain.cpp:84,87` `std::wcsncpy` -> C4996 przy `/WX` (C2220). Build staje, `ctest` nie rusza, więc testy Windows (`test_command_log`, `test_activate`) nie zostały uruchomione w CI.

## Problemy (ważność)

### Blokujące
1. **CI MSVC** (wyżej). Fix: `wcscpy_s` / `std::wstring` zamiast `wcsncpy`.
2. **Blokowanie wątków gry.** `command_log.cpp` `writer` -> `write_counts` trzyma `state.data` i dla każdej linii woła `sink` = `append_commands` (CreateFileW + 2x WriteFile + CloseHandle na linię). Setki linii co 10 s, gdy tylko coś się zmieniło (w działającej grze zawsze). Ten sam mutex biorą `on_add`, `on_script_update` (każdy skrypt, każdy tick, ~10 wątków puli), `on_update`, `queue_line`. Wątki gry stoją na I/O co 10 s. To samo `flush_command_log`. Fix: skopiować liczniki pod lockiem, I/O poza lockiem (lub liczniki atomowe).
3. **Domyślnie włączone.** `reseed_enabled()` zwraca true, gdy brak configu, błąd odczytu albo pusta ścieżka logu; wyłącza go tylko `reseed=0`. Reseed pisze do pamięci gry u każdego, kto ma DLL, także w singlu. Loggery komend i skryptów w ogóle nie mają wyłącznika. Sprzeczne z celem "eksperymenty nie trafiają do produkcji domyślnie". Fix: opt-in (`reseed=1`), jedna flaga na loggery, domyślnie wyłączone w buildzie produkcyjnym.

### Wysokie / średnie
4. **Reseed: `t_pending` nie jest czyszczone po callbacku** (hook tylko na wejściu). Callback bez `math.random` zostawia pending; pierwsze `math.random` na tym wątku w innym kodzie Lua (GUI, handleEvent, nielistowany punkt wejścia) dostaje stary seed. Zagnieżdżone callbacki nadpisują pending. Skutek: niedeterminizm i nadpisany generator poza zakresem. Fix: wyjście z callbacku (drugi hook/RAII) albo ważność pending ograniczona do jednego callbacku.
5. **Słaba walidacja zapisu do generatora** (`on_random_draw`): wskaźnik >= 0x10000, wyrównany, qword @+0x9C0 <= 624 (zero też przechodzi), potem `WriteProcessMemory` 2496 B + 8 B bez sprawdzenia `done`, bez read-backu. Zmiana układu obiektu = korupcja sterty zamiast odmowy; pół-zapis (słowa tak, indeks nie) możliwy. Brak bramki na wersję builda (w kodzie brak 40444; stałe 0x9C0, rcx+8, 0x38, rsp+0x28 zaszyte). Fix: bramka wersji exe dla ścieżek zapisu, odczyt całego obiektu i sanity stanu przed zapisem, read-back po.
6. **Resolver callbacków luźny** (`resolve_reseed_targets`): "marker + >= 2 wywołania ScriptRep.cpp" akceptuje 1..16 funkcji, bez oczekiwanej liczby i bez krzyżowej kontroli. Inny build może dać dodatkowe trafienia, które dostaną hook. Dla ścieżki zapisującej fail-closed powinno wymagać dokładnej liczby/dodatkowego dowodu.
7. **Brak testów reseedu.** W `tests/` zero trafień na `resolve_reseed_targets`, `activate_reseed`, `on_script_callback`, `on_random_draw` (zapis, odmowa przy złym generatorze, ścieżka explicit seed, pending). Testowane tylko `mt19937_state` i `reseed_value`. Jedyna kontrola resolvera reseedu to `tools/resolve_check` ręcznie.
8. **Fail-closed niespójne z AGENTS §2.3/§2.4.** `activate_reseed` i `activate_script_log`: gdy `enable()` padnie w środku, wcześniej włączone hooki zostają, a funkcja zwraca "DISABLED". Efekt: częściowy reseed (część skryptów reseedowana, część nie), bez wycofania. `dllmain` ignoruje wynik `activate_reseed`. Logger jako "niekrytyczny" jest zgodny z duchem, ale nie z literą §2.3 (zakaz wyłączania pojedynczych hooków); reseed docelowo musi być krytyczny (blokada Host/Join). Fix: wycofanie (disable) hooków przy błędzie; doprecyzować AGENTS.
9. **Licznik reseedu to liczba wywołań `Update` od startu procesu** (`update_calls`), a `world_nonce` = 0 na stałe w `dllmain`. Dwie instancje z innym czasem wczytania lub menu rozjadą się, więc obecnie reseed nie daje determinizmu między instancjami. Dowód z gry (95 wspólnych `updateCount`) dotyczy jednej instancji. PR to przyznaje (gałąź game-time-counter), ale flaga jest domyślnie włączona.
10. **Gorąca ścieżka.** `on_script_callback`: >= 5 `ReadProcessMemory` (syscall) + 2 alokacje `std::string` + hash na każdy callback. `on_script_update`: 2 RPM + globalny mutex + liniowe szukanie do 1024 wpisów (`PairCounter`) na każde uruchomienie skryptu. Koszt nie zmierzony (PR sam to wymienia). Fix: cache po wskaźniku referencji, krótszy lock.
11. **Nieograniczony rozrost `commands.log`:** co 10 s pełny zrzut wszystkich liczników, gdy cokolwiek się zmieniło; bez rotacji i limitu (rząd MB/godz.).

### Niskie
12. `reseed_enabled`: `find("reseed=0")` łapie też `reseed=01`, komentarze, `xreseed=0`; wynik `ReadFile` nieużywany; odczyt pliku w DllMain.
13. Aktywacja w DllMain pod loader lockiem: kilka pełnych skanów obrazu (`resolve_script_targets` liczone dwa razy, `Functions` budowane od nowa w każdym resolverze). Czasu nie ma w PR ani docs (`resolve_check` drukuje ms). Fix: zwracać `ScriptTargets` z `activate_script_log`, zmierzyć.
14. `mt19937_state`: dobrze (6 ziaren, 1500 losowań, w tym po regeneracji, porównane ze `std::mt19937`; ziarno 0 pokryte). Uwaga: test porównuje z transkrypcją generatora gry, nie z grą. Brak sweepu losowych ziaren i brak logu in-game "pierwsze losowanie po reseedzie == std::mt19937(seed)".
15. `AGENTS.md §2.4` zmieniony w tym samym PR co kod: zgodne z decyzją właściciela (2026-12-01); warto osobny commit/PR albo wzmianka, że loggery i reseed są opcjonalne. ENTRY.md zaktualizowany (§5.6 OK).

## Co jest dobre
- Detoury `noexcept` + `try/catch`, zachowują `GetLastError`; odczyty przez `ReadProcessMemory` (brak faultów); hooki `StartDisabled`, `g_state` publikowany przed enable i nigdy niszczony; I/O próbek na osobnym wątku; limity (3 próbki/klucz, 256 w kolejce, 16 KB wektorów).
- Resolver `Add`: wymaga unikalności na każdym kroku, >= 20 callerów i krzyżowej kontroli `Bulldozer.cpp`; testy kolejnych kroków (Ambiguous/NotFound) są kompletne.
- Reseed nie zależy od wątku (seed = hash(nonce, referencja, licznik)); zapis tylko po rozwiązaniu wszystkich celów.

## Rekomendacja
**Nie merge w obecnym stanie.** Warunki minimalne: #1, #2, #3 (reseed opt-in), #8 (wycofanie hooków). Przed jakimkolwiek użyciem reseedu poza testem: #4, #5, #6, #7. Reszta jako follow-up. Alternatywa: zmergować sam logger (po #1, #2, #3), a reseed wydzielić do osobnego PR.
