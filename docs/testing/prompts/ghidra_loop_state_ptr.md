# Prompt dla lokalnej sesji Ghidry: hook pętli symulacji, wskaźnik stanu gry, koniec świata

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/sim_loop_state_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

Trzy rzeczy z `docs/re_notes/mpfever_blockers_40444.md` §1, §6 nie mają dziś celu w naszym exe: (1) **koniec sesji i reseed** po wyjściu do menu lub wczytaniu innego świata (u nas sesja "stoi tylko przy cofnięciu licznika", `STATUS.md` §4.2); (2) źródło licznika `updateCount` bez wołania gettera komponentu z wielu wątków (crash `0xc0000005` z nieaktualnym `engine`); (3) wybór właściwego obiektu `CGameTime`: sonda B pokazała **[GRA]**, że hook `CGameTime::GameTimeChanged` woła się dla **dwóch obiektów na przemian**, czyli dwóch kopii stanu. MPFever [ICH KOD] rozwiązuje to jednym hookiem pętli symulacji, który łapie wskaźnik stanu gry z argumentu (czyta z niego czas i `engine`) i wykrywa nowy świat po **zmianie tego wskaźnika**; dodatkowo hookuje kopiowanie stanu przy wczytaniu (`ReplDetour`). Tu trzeba znaleźć odpowiedniki w 40444. Zakres pokrywa się z funkcją kroku z `ghidra_steps_for_batch.md`: jeśli to ta sama funkcja, zrób oba w jednej sesji.

## Kotwice (nie adresy)

- Pętla w `Game.cpp`: wołana jest przez nią funkcja dyspozytora komend (`apply_command.cpp`, wołana z jednego miejsca w pętli) oraz `CommandList::Swap` (string `CommandList::Swap`); asercje z nazwą pliku `Game.cpp` (`docs/spike_40444.md` §8; RVA tam tylko opisowo).
- `CGame::Sync`, `GameSim::Step`, `GameScriptSystem::Update`, `CGameTime::GameTimeChanged` (RTTI i stringi; dwa ostatnie już hookujemy).
- Kopiowanie stanu: string `ecs::ComponentManager::Replicate` (1 funkcja w exe wg `spike_40444.md` §9), `GameState::Replicate` (nazwa z opisu prior art; **nieznane, czy jest w 40444**).
- Zwolnienie świata: destruktory/RTTI `CGame`, `GameState`, `GameScriptSystem`; funkcje wołane przy wczytaniu zapisu i wyjściu do menu.

## Kryterium "gotowe"

Dla pętli, kopiowania stanu i zwolnienia świata: metoda runtime dająca dokładnie jeden wynik, jasny kontrakt hooka (argumenty, wątek), wskazany właściwy obiekt `CGameTime` oraz wybrana metoda sygnału końca świata (A albo B) z uzasadnieniem. Punkty bez rozstrzygnięcia: sekcja "Nie ustalono".

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/sim_loop_state_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Pętla symulacji w `Game.cpp`: sygnatura (argumenty, który to wskaźnik stanu gry), wątek, częstotliwość, relacja do `CGame::Sync` i do funkcji kroku (`StepsForBatch`): ta sama funkcja czy wywołuje ją?
2. Z wskaźnika stanu gry: ścieżka do `CGameTime` i do `engine` (wskaźniki, które pola; opisz w notatce jako dokumentację, w kodzie ma być kształt, nie offset). Które pola zależą od wersji i czym zastąpić je getterem gry. Co oznacza hipoteza MPFever "czas = pole stanu +0x28, +0x18 czytelne" na 40444 [DO WERYFIKACJI].
3. **Dwa obiekty `CGameTime`** (sonda B): czym są (dwie kopie stanu: UI i symulacja? `GameState::Replicate`?), który należy do symulacji, a który do UI, który wywołuje `GameTimeChanged` z jakiego wątku. Jak z argumentu pętli symulacji rozpoznać "ten właściwy" bez adresu.
4. Wczytanie świata: kto tworzy nowy stan i czy wskaźnik stanu pętli się zmienia (nowy obiekt, nowa wartość), czy ten sam obiekt jest przebudowany w miejscu; funkcja kopiowania stanu przy wczytaniu (odpowiednik `ReplDetour`): czy istnieje, gdzie wołana.
5. Koniec świata (wyjście do menu, wczytanie innego zapisu): czy istnieje funkcja wołana **dokładnie raz** (destruktor `CGame`/stanu, zamknięcie `GameScriptSystem`), nadająca się na sygnał końca sesji i resetu reseedu. Porównaj dwie metody: (A) zdarzenie zwolnienia, (B) zmiana wskaźnika stanu lub brak wywołań pętli dłużej niż N ms; oceń niezawodność każdej (kolejność, wątek, fałszywe alarmy przy pauzie i przy zapisie gry, która zatrzymuje wątki na 12-16 s).
6. Metoda odnalezienia (po stringach asercji i RTTI), unikatowość wyniku dla każdego z celów: pętla, kopiowanie stanu, zwolnienie świata.
7. Ryzyka: asercje na pominiętym wywołaniu pętli, wątek wywołania względem naszych hooków (`on_game_time_changed`, `GameScriptSystem::Update`), czy hook pętli może zastąpić odczyt gettera z `Update`.
```
