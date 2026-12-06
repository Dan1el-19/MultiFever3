# Prompt dla lokalnej sesji Ghidry: EntityExists, HasComponent i cienki getter GameTime

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/entity_exists_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

`mpfever_blockers_40444.md` §1: crash `0xc0000005` przy odczycie `updateCount` w naszym hooku (stary `engine` po drugim wczytaniu świata). MPFever [ICH KOD] woła przed użyciem `EntityExists(engine, id)` i `HasComponent(engine, id, &typeindex)` (rozwiązane z asercji w `ModuleBuilder.cpp:268`) oraz **cienki getter** `GameTime::updateCount()` zamiast wewnętrznego gettera komponentu. Nasz cel w 40444: bezpieczny odczyt licznika bez założeń o czasie życia `engine`. Najmniejszy z promptów; wynik wchodzi do `symbol_resolver`.

## Kotwice (nie adresy)

- String asercji z `ModuleBuilder.cpp` (linia 268 wg MPFever, **inny build**: znajdź w 40444 asercję o istnieniu encji/komponentu w tym pliku), funkcje `ecs::Engine::` o nazwach unikatowych (nie `AddComponent`: 151 funkcji).
- Kształt cienkiego gettera `GameTime::updateCount()` wg MPFever: wczytanie wskaźnika silnika i encji z obiektu, wywołanie gettera komponentu, odczyt pola; osobna druga funkcja dla `tickCount` różniąca się tylko offsetem pola (**[ICH KOD]**, na 40444 do potwierdzenia).

## Kryterium "gotowe"

Sygnatury `EntityExists`/`HasComponent` i gettera licznika, metoda runtime z jednym wynikiem, odpowiedź o bezpieczeństwie wątkowym i na nieaktualnym `engine`.

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/entity_exists_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Asercja w `ModuleBuilder.cpp` o istnieniu encji i komponentu: pełny tekst warunku, funkcje `EntityExists` i `HasComponent`, które ją poprzedzają (sygnatury: argumenty, rejestry, wynik, `const`/wątek). Czy `HasComponent` bierze `typeindex` przez wskaźnik; skąd wziąć `typeindex` `GameTime` bez adresu (RTTI/rejestr typów?).
2. Czy te funkcje są bezpieczne na dowolnym wątku (blokady, odczyt bez modyfikacji) i na nieaktualnym `engine` (zwracają `false` czy odwołują się do zwolnionej pamięci). To rozstrzyga, czy sprawdzenie zastępuje osłonę SEH.
3. Cienki getter `GameTime::updateCount()` i `tickCount()`: czy istnieją jako osobne funkcje; kształt ciała; kto je woła (`GameTimeChanged`, `GameScriptSystem::Update`); jak odnaleźć je w runtime po wywołaniu z tych dwóch funkcji, **dokładnie jeden wynik** dla każdego z dwóch (updateCount i tickCount).
4. Układ `CGameTime` (wskaźnik silnika, wskaźnik encji) potwierdzony z dekompilacji `GameTimeChanged` (`engine = [rcx+8]`, `entity = **(rcx+0x10)` wg naszych notatek, **[HIPOTEZA]**): czy się zgadza i czy `rcx` to ten sam obiekt co w `Update`.
5. Metoda odnalezienia celów w runtime (stringi, wywołania), unikatowość, kontrakt wywołania (kto wołający, z jakiego wątku wolno).
```
