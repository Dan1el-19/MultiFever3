# Prompt dla lokalnej sesji Ghidry: pule wątków skryptów i zwierząt (jeden worker)

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/thread_pools_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

Ryzyko 3 z `STATUS.md` §5 i `prior_art_mpfever_feverlink.md` §3.6, §3.9: skrypty gry (miasta, przemysł, pożyczki) i ruch zwierząt biegną na puli wątków, a **liczba wątków zależy od PC**, więc kolejność i podział pracy różnią się między graczami (dla zwierząt zmienia się numeracja ID węzłów octree, więc wszystkich późniejszych ID). MPFever [ICH DOCS/KOD] twierdzi: funkcja zwracająca pulę dla `GameScriptSystem` daje skryptom własną pulę `max(1, n/2)` **tylko gdy PC ma mniej niż 8 wątków sprzętowych**, przy 8 i więcej biegną równolegle na wspólnej puli; łatka wymusza gałąź "własna pula" z jednym workerem (tylko aktualizacja skryptów staje się szeregowa). Zwierzęta: ruch `ecs::AnimalMoveSystem` w kawałkach po 128 przez `ThreadPool::LoopImpl`, MPFever zmienia rozmiar kawałka, żeby silnik poszedł ścieżką jednowątkową (ok. 8 % szybkości przy x4). Nasze logi spike'a pokazują stany Lua `Sim Pool 1-10` **[GRA, do potwierdzenia, czy to liczba workerów na PC Daniela]**. Do ustalenia w 40444: czy to samo wynika z exe i jak to bezpiecznie sprowadzić do 1.

## Kotwice (nie adresy)

- Import/wywołania liczby wątków sprzętowych (`std::thread::hardware_concurrency` → `GetSystemInfo`/`GetLogicalProcessorInformation*`), porównanie z 8 w pobliżu (funkcja tworząca pulę dla `GameScriptSystem`).
- RTTI i stringi: `GameScriptSystem`, `ThreadPool`, `ThreadPool::LoopImpl`, `ecs::AnimalMoveSystem` (nazwy z opisu prior art, **do potwierdzenia w exe**), nazwy wątków/stanów z logów (`Sim Pool`).

## Kryterium "gotowe"

Dwa cele (pula skryptów, kawałki zwierząt) z metodą runtime dającą dokładnie jeden wynik każdy i kontraktem łatki; lista pozostałych równoległych pętli z werdyktem; nic nie sprowadzone do hipotezy bez oznaczenia.

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/thread_pools_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Skrypty: funkcja tworząca/zwracająca pulę wątków dla `GameScriptSystem`. Pokaż warunek wyboru "własna pula" kontra "wspólna" (próg 8?), wzór na liczbę workerów (`max(1, n/2)`?), skąd bierze n. Czy próg i wzór potwierdzają opis prior art.
2. Jak wymusić jeden worker skryptów: który operand/skok/wynik funkcji podmienić (jedna instrukcja lub zwrot funkcji), ile bajtów, relokacje; czy da się zrobić to MidHookiem w runtime przed utworzeniem puli (kiedy pula powstaje: przy ładowaniu świata, przy starcie procesu?) i czy wystarcza po wczytaniu drugiego świata w tym samym procesie.
3. Zwierzęta: lista wszystkich wołających `ThreadPool::LoopImpl` (RTTI/stringi), z oceną każdego: czy podział pracy wpływa na stan symulacji (kolejność zapisów, tworzenie encji, ID), czy to tylko obliczenie bez efektu ubocznego. Dla `ecs::AnimalMoveSystem` (lub odpowiednika): stała rozmiaru kawałka (128?), gdzie jest używana, jak zmusić ścieżkę jednowątkową.
4. Inne równoległe systemy z efektem na stan (kolejność, ID): lista z werdyktem deterministyczny / niedeterministyczny / nie ustalono.
5. Na jakim wątku i kiedy pula jest tworzona względem naszego hooka na `os.*`, `makeseed` i reseedu (`docs/re_notes/command_layer_40444.md` §5, stan `mt19937` na stan Lua): czy redukcja puli zmienia liczbę stanów Lua (~14) i nazwy `Sim Pool 1-10`.
6. Metoda odnalezienia obu celów (skrypty, zwierzęta) po stringach/RTTI/imporcie, unikatowość wyniku, koszt wydajnościowy (co przestaje być równoległe, co zostaje).
7. Pomiar do późniejszej gry (tylko opisz, nie wykonuj): jak sprawdzić, że łatka coś zmienia (liczba wątków w stanie `Sim Pool`, czas `Update`).
```
