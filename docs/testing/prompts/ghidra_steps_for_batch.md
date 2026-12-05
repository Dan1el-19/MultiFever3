# Prompt dla lokalnej sesji Ghidry: krokowanie gry pod tick (`StepsForBatch`)

Stan: 2026-12-05. Wklejasz poniższy blok lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako **notatka RE** (`docs/re_notes/stepping_40444.md`, osobna gałąź, bez zmian kodu). Bez gry nie da się tego zrobić, bo to analiza exe; weryfikację w grze (część 6) można zostawić na później.

## Po co

`sync/` mierzy dziś tylko dryf (`GameTime.updateCount` vs tick sieci); gra biega swobodnie, a `GameClock::begin_steps` nic nie robi (`docs/SYNC_DESIGN.md` §5, §11.5 pkt 2). Bez krokowania pod tick: brak determinizmu, `mf3_logdiff OK` nic nie dowodzi, autozapis P1 (`docs/AUTOSAVE_DESIGN.md`) jest nieokreślony. Prior art (**[ICH DOCS/KOD]**, nie nasz build): MPFever, FeverLink3 i TPF3-MP robią to tak samo: detour funkcji kroku symulacji (`GameSim::Step`, wołana z wątku głównego przez `CGame::Sync` co ok. 200 ms czasu rzeczywistego), w której **jeden odczyt prędkości** (`GetSpeed`: 0 w pauzie, 1/2/4) podmienia się na zadaną liczbę kroków; 1 krok = 200 jednostek czasu gry; wywołania funkcji kroku **nigdy nie wolno pominąć** (asercja `emitCount` w `particle_manager_util::UpdateParticleSystemInstance` po kilku sekundach). Opis: `docs/re_notes/prior_art_mpfever_feverlink.md` §3.3.

**Dane z sondy A2 (wg koordynatora, raport `probes_alloc_gametime_40444.md` §2.3 leży poza repo; [GRA])**: `GameScriptSystem::Update` woła się 50 razy na 10 s przy 1x, 100 przy 2x i 200 przy 4x, czyli 5 razy na sekundę na jednostkę prędkości. Przy ticku sieci 5 Hz sugeruje to `steps_per_tick_1x = 1` **[HIPOTEZA]**: jedna paczka na ok. 200 ms to 1 krok przy 1x, 2 przy 2x, 4 przy 4x. Prompt poniżej każe to potwierdzić z kodu (punkt 2a).

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Oznaczaj fakty: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak wcześniej odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md §3.3 (opis cudzego mechanizmu, tylko jako mapa: ich adresy i offsety dotyczą innych buildów).

Cel: ustalić w exe 40444 funkcję kroku symulacji (nazwa robocza: StepsForBatch / GameSim::Step) i JEDEN odczyt prędkości w niej, tak by móc w runtime podmienić liczbę kroków paczki na zadaną. Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy kształtem funkcji, stringami asercji, nazwami RTTI i importami, rozwiązywanymi w runtime, każdy krok musi dać dokładnie jeden wynik (fail-closed). RVA w notatce są tylko dokumentacją builda 40444.

Zrób po kolei:
1. Znajdź funkcję kroku symulacji wołaną z wątku głównego przez CGame::Sync (przez RTTI CGame, stringi asercji z plikami/nazwami, odwołania do GameTime/GameSpeed/updateCount). Podaj: RVA, caller(s), na którym wątku biegnie (wątek UI/główny), częstotliwość (co ok. 200 ms czasu rzeczywistego?), co robi jedna paczka (batch), ile jednostek czasu gry to jeden krok.
2. W tej funkcji znajdź WSZYSTKIE odczyty prędkości gry (GameSpeed::speedup / GetSpeed lub odpowiednik) i wskaż JEDEN, który określa liczbę kroków w paczce (0 w pauzie, 1/2/4). Podaj dla niego: instrukcję/call (RVA, bajty kontekstu tylko opisowo), jak wynik trafia do pętli kroków, czy istnieje dodatkowy licznik oczekujących kroków (komenda GamePerformSimulationSteps, typ 57; czy jest limit na wywołanie, np. 64). Wymień też pozostałe odczyty prędkości (UI, kamera, cząsteczki, dźwięk, CGame::Sync) i potwierdź, że nie powinny być podmieniane.
2a. Potwierdź skalę: czy `GameScriptSystem::Update` (i przyrost `updateCount`) przypada na **jeden krok**, a nie na paczkę; ile kroków wykonuje paczka przy speedup 1/2/4 (hipoteza z sondy A2: 1/2/4 przy paczce co ok. 200 ms) i czy liczba kroków w paczce jest ograniczona z góry (stała, limit).
3. Ustal, na czym oprzeć rozwiązanie celu w runtime (bez offsetów): stringi asercji, nazwa RTTI, kształt wywołania GetSpeed; sprawdź, że kandydat daje DOKŁADNIE JEDEN wynik w exe. Opisz metodę krok po kroku tak, by dało się ją zaimplementować w game_bridge/src/symbol_resolver.cpp (wzór: resolve_command_list_add w docs/spike_40444.md §9).
4. Ustal kontrakt podmiany: jaki rejestr/zwrot niesie wynik odczytu prędkości (typ, rozmiar), czy da się go podmienić MidHookiem (SafetyHook) na samym `call`/po nim, czy lepiej hookować wrapper GetSpeed; ile bajtów instrukcji nadpisuje hook i czy wchodzą w to relokacje (rip-relative). Jak podmiana wpływa na updateCount / tickCount w GameTime (updateCount rośnie o 1 na krok; w pauzie stoi, a tickCount rośnie) i na GameSpeed.speedup wyświetlany w UI.
5. Wątek i kolejność: czy komendy (CommandList::Swap na wątku UI, dyspozytor na wątku symulacji) wykonują się na początku paczki n+1, gdy zostały dodane między Swap n a n+1 (prior art tak twierdzi: [ICH DOCS]); potwierdź z kodu (Swap -> kiedy dyspozytor je wykonuje względem funkcji kroku).
6. Ryzyka: co się stanie przy kroku 0 gdy funkcja jest wołana (ścieżka pauzy), asercje wrażliwe na pominięty ruch świata (emitCount), zależność od liczby wątków (pula wątków skryptów, zwierzęta na puli: docs/STATUS.md §5 "Ryzyka determinizmu"), czy GetSpeed jest wołane też z innych wątków.
7. (Tylko jeśli zostanie czas) pozostałe punkty z docs/re_notes/mpfever_blockers_40444.md §Wymagają gry/Ghidry: hook pętli symulacji dla końca sesji, EntityExists/HasComponent.

Wynik: jeden plik Markdown docs/re_notes/stepping_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt podmiany", sekcja "Nie ustalono". Nie dołączaj bajtów exe ani dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.
```

## Co dalej (po notatce, bez Ghidry)

1. Cel w `symbol_resolver` + test na atrapie obrazu; hook odczytu prędkości za kluczem `step_hook=1` (domyślnie WYŁĄCZONE, fail-closed).
2. `GameClock::begin_steps`/`steps_finished` naprawdę (dziś no-op), `steps_for_tick = paused ? 0 : steps_per_tick_1x * speed`; sondy z PR 32 (`probe_gametime`) do kalibracji.
3. Test w grze: dwie instancje, równe `updateCount` na granicach ticków (`mf3_logdiff`), pauza i prędkość z PR 30, budowa z PR 33.
