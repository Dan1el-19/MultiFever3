> ARCHIWUM (2026-12-01): prompt historyczny, jego treść weszła do `../session_prompt.md` albo test jest już wykonany. Ścieżki typu `spike/`, `os_time/`, `/mnt/project-files/` odnoszą się do dawnych plików projektu; odpowiedniki w repo: `docs/testing/mods/`, `docs/testing/archive/`.

# Prompt dla lokalnego agenta: spike'i zszycia gry z siecią (PR 11)

Repo: Dan1el-19/MultiFever3, PR 11 (`docs/SYNC_DESIGN.md`, gałąź `claude/project-thread-mvu7hn`). Gra: `C:\GOG Games\Transport Fever 3`, build 40444. Innych instalacji nie ruszaj. Pracuj na KOPII zapisu, w grze wychodź zawsze BEZ zapisu. Ghidra: tylko odczyt, na kopii exe. Test licznika reseedu (PR 10) i fakty `os.*` NIE należą do tego promptu.

Zasada: nie zgaduj. Czego nie ustalisz, zapisz jako "nie ustalono" z opisem, co sprawdziłeś. Oznaczaj [STAT] (Ghidra) i [GRA] (zaobserwowane w grze).

## 0. Przygotowanie (agent, bez Daniela)
1. PR 11 nie zmienia `game_bridge`. Zbuduj `mf3_bridge.dll` z `main` (ma logger komend z PR 7) i wgraj jak dotąd (proxy `version.dll` + `mf3_bridge.dll`). Jeśli ta sama dll jest już wgrana z testu PR 10, możesz jej użyć: wystarczy, że logger komend działa.
2. `%APPDATA%\Transport Fever 3\mf3\config.txt` (tylko to, `reseed` zostaw wyłączony):
   ```
   log_commands=1
   log_scripts=1
   ```
3. Zachowaj stare `mf3\commands.log` i `bridge.log` w kopii i zacznij od czystych plików.
4. Kopia zapisu testowego. Zapisz godzinę startu (zegar systemowy).

## 1. Sesja w grze (Daniel, ok. 8 minut, bez zapisu)
Agent mówi Danielowi kolejno, Daniel odpowiada "gotowe", agent zapisuje godzinę kroku.
1. Wczytaj kopię zapisu. Nic nie klikaj przez 2 minuty, prędkość normalna (czy wątki symulacji wołają `CommandList::Add`).
2. Zbuduj odcinek drogi.
3. Zburz coś (buldożer).
4. Kup pojazd w zajezdni, utwórz linię, przypisz pojazd do linii.
5. Prędkość: 1x → 2x → pauza → 1x. W pauzie postaw jeszcze jeden odcinek drogi, zostaw pauzę na 30 s.
6. Otwórz i zamknij okno jakiegokolwiek moda/UI, jeśli jest.
7. Wyjdź z gry BEZ zapisu.

## 2. Zbieranie z logów (agent)
Z `commands.log` i zrzutu liczników przy wyjściu:
1. Tabela: dla każdej pary (wątek, caller RVA) liczba wywołań `Add` i typy komend, osobno dla kroku 1 (2 min bez akcji, także wczytywanie zapisu) i dla kroków 2-6. Pytanie: czy jakiś wątek poza wątkiem UI wołał `Add` bez akcji gracza?
2. Który identyfikator wątku to wątek UI/główny, a które to wątki `GameScriptSystem::Update` (wątek jest w liniach logu skryptów). Podaj, jak to ustaliłeś.
3. Czy w logu jest typ 27 (`ScriptingSendEvent`) i przy jakich akcjach (budowa drogi wywołuje zdarzenia GUI `builder.proposalCreate/Apply`). Jeśli typu 27 nie ma mimo zdarzeń GUI, to `sendScriptEvent` z GUI idzie inną ścieżką niż `Add`: zapisz to wprost.
4. Czy zmiana prędkości i pauza to `GameSetSpeed` (typ 17) i jakie wartości `speedup` występują dla 1x, 2x, 4x (jeśli jest) i pauzy. To rozstrzyga mapowanie `speedup 0 = pauza` i listę prędkości (protokół zna tylko 1, 2, 4).
5. Jeśli gra się wywróciła: ostatnie 30 linii obu logów i czas.

## 3. Ghidra: co `CommandList::Add` zwraca przy wstrzymaniu (agent, równolegle z sesją)
Cel: czy detour może zwrócić bez wołania oryginału. Odpowiedz z adresami RVA (build 40444) i krótkim uzasadnieniem:
1. Sygnatura `Add`: potwierdź `rcx` = lista, `rdx` = bufor wyniku (sret), `r8` = `Command&`, `r9` = `std::function&`, 5. argument na stosie = `weak_ptr<CmdProgress>*`. Jaki typ i rozmiar ma wynik w `rdx` i co `Add` do niego zapisuje (np. `boost::signals2::connection`, `shared_ptr`, `bool`)?
2. Jak używają wyniku wołający: Bulldozer `Apply`, StreetBuilder `UpdateEngine`, ConstructionBuilder `MousePressed`, StreetTerminalBuilder `MousePressed` i lambda `sendCommand` (`SetupCommandInterface`): ignorują, zapisują, rozłączają, sprawdzają? Czy zerowy/pusty obiekt jest dla nich bezpieczny?
3. Co `Add` robi z `callback` (r9) i `weak_ptr<CmdProgress>`: kiedy callback jest wołany (po wykonaniu komendy przez sygnał) i co się stanie z narzędziem budowy, jeśli komenda nigdy się nie wykona lokalnie.
4. Czy `Add` bierze blokadę (mutex); na jakim wątku biegnie `CommandList::Swap` i dyspozytor (`0x9ea530`); czy `Add` z wątku UI i `Swap` z pętli `Game.cpp` biegną na tym samym wątku.
5. Układ `CommandList` na tyle, by po wywołaniu oryginału dało się usunąć ostatnio dodany element (plan awaryjny): offset i typ wektora komend. Bez zgadywania.

## 4. Czy TF3 uruchomi się dwa razy (Daniel + agent, na końcu, 5 minut)
Cel: dwie instancje na jednym komputerze (localhost) do testu replay/lockstep.
1. Uruchom dwie instancje `TransportFever3.exe` jednocześnie (z tego samego folderu gry). Zapisz: czy druga startuje, czy kończy się z komunikatem (jakim), czy jest blokada (mutex, plik lock).
2. Jeśli obie działają: czy obie używają tego samego `%APPDATA%\Transport Fever 3` (zapisy, `settings.lua`, `mf3\*.log`; `pid=` w liniach `bridge.log` je rozróżnia). W obu wczytaj KOPIE zapisu i wyjdź bez zapisu; nic nie zapisuj.
3. Zapisz: czy obie renderują, czy któraś zamarza w tle; w przybliżeniu CPU, RAM, VRAM (RX 9060 XT 16 GB).
4. Jeśli druga nie startuje, ustal tylko-do-odczytu co ją blokuje (Ghidra/Process Monitor), ale nie omijaj blokady bez pytania Daniela.

## 5. Raport
Jedna wiadomość do Daniela, po polsku, krótko, w kolejności: (1) czy wątki symulacji wołają `Add` + tabela wątek/caller; (2) typ 27 i wartości `speedup`; (3) wynik Ghidry z §3, jedno zdanie: czy da się wstrzymać `Add` bez wołania oryginału i jak; (4) czy TF3 działa dwa razy. Surowe logi trzymaj w `C:\Users\Daniel\mf3_re\sync_spike\`, do wiadomości wklej tylko wycinki. Wyniki zapisz w `docs/re_notes/sync_spike_40444.md` na osobnej gałęzi i otwórz PR do `main` (bez zmiany kodu).
