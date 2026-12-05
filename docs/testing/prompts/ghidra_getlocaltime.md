# Prompt dla lokalnej sesji Ghidry: api.util.getLocalTime (źródło czasu)

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/getlocaltime_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

`docs/re_notes/lua_os_time_40444.md` §4: skrypt `game_mechanics/game_time/game_time.script.tl:193` (tryb pory dnia `timeOfDayMode == "Local"`) woła `os.date("*t", api.util.getLocalTime())` i wysyła `makeGameSetTimeOfDayCmd`. Hooki PR 19 (`clock`, `_time64`, `_localtime64`, `strftime`, `getenv`) **tego nie obejmują**: `getLocalTime` ma w exe własne źródło czasu. W trybie `Local` dwie gry wysłałyby różną porę dnia. Dziś obejście: w sesji nie używać trybu `Local`. **Sprzeczność do rozstrzygnięcia:** zrzut API u TPF3-MP [ICH DOCS] podaje `getLocalTime : table(6 keys)` (tabela), a skrypt gry przekazuje wynik jako drugi argument `os.date`, który oczekuje liczby; ustal z exe i tealdef, co faktycznie jest zwracane.

## Kotwice (nie adresy)

- String `getLocalTime` (rejestracja funkcji w tablicy API `util` dla stanu skryptu; sąsiednie nazwy z `api.util`), plik `api/tealdef` na dysku gry (typ zwracany, jednostka).
- Importy czasu w funkcji: `_time64`, `_localtime64`, `_mktime64`, `GetLocalTime`, `GetSystemTime`, `GetSystemTimeAsFileTime`, `GetSystemTimePreciseAsFileTime`, `GetTimeZoneInformation`, `std::chrono::system_clock::now` (przez `GetSystemTimePreciseAsFileTime`).

## Kryterium "gotowe"

Znany typ i jednostka zwracanej wartości, źródło czasu w exe, ocena trzech opcji (a/b/c), metoda runtime z jednym wynikiem.

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/getlocaltime_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Sygnatura w `api/tealdef` (grep `getLocalTime`, także w `.zip`): typ zwracany (liczba czy tabela z 6 polami?), jednostka (sekundy, ms). Rozstrzygnij sprzeczność z `os.date("*t", ...)` opisaną wyżej.
2. Funkcja C w exe: wpis w tablicy rejestracji API, skąd bierze czas (które importy, przez IAT czy `std::chrono`), czy zwraca czas lokalny (strefa, DST) czy UTC, czy zależy od ustawień gry.
3. Kto go woła (skrypty `base/`, `dlcs/`, mody, także w `.zip`): logika symulacji czy tylko GUI; czy `game_time.script.tl` w trybie `Local` biegnie w stanie symulacji (`update`) czy GUI (`guiUpdate`); skąd bierze `timeOfDayMode` (ustawienie zapisu, gry czy lokalne) i czy jest w zapisie.
4. Opcje zapewnienia determinizmu: (a) MidHook na wywołaniu importu wewnątrz tej funkcji (jak w PR 19), wynik z czasu gry; (b) pozostawić tryb `Local` jako ustawienie lokalne i zablokować wysyłkę `makeGameSetTimeOfDayCmd` w sesji; (c) wymusić tryb inny niż `Local` w sesji (gdzie to ustawienie). Oceń z kodu, która jest najmniej inwazyjna.
5. Metoda odnalezienia celu w runtime (string `getLocalTime` → wpis rejestracji → funkcja → wywołanie importu), unikatowość wyniku, kontrakt (rejestry, wynik, ile bajtów, relokacje).
```
