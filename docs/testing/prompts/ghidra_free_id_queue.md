# Prompt dla lokalnej sesji Ghidry: kolejka wolnych ID encji (deque)

Stan: 2026-12-05. Wklejasz blok poniżej lokalnemu agentowi (Windows, Ghidra 12.2 + JDK 25, kopia `TransportFever3.exe` build 40444, tylko odczyt). Wynik wraca do repo jako notatka RE `docs/re_notes/free_id_queue_40444.md` (osobna gałąź, bez zmian kodu). Indeks i zasady wspólne: [`README.md`](README.md).

## Po co

Ryzyko 2 z `STATUS.md` §5 i `prior_art_mpfever_feverlink.md` §2.5, §3.9: silnik ECS trzyma kolejkę wolnych ID (`std::deque<int>`); `AddEntity` bierze z przodu, a dokładanie zwolnionych ID zależy od historii silnika (kolejność usunięć, wątki). Przy tych samych komendach dwie gry dają **różne ID nowych encji po kilku budowach** (desync). MPFever [ICH DOCS] sortuje kolejkę przy dokładaniu zwolnionych ID (jedyne dołożenie na końcu modyfikacji) i dla nowych pojazdów i linii używa świeżych, nigdy niezwolnionych ID. U nas nie ma ani celu, ani opisu układu. Do ustalenia w exe: gdzie jest ta kolejka, które funkcje ją zmieniają i gdzie wstawić sortowanie. Dodatkowo: wczytanie zapisu **renumeruje** kolejkę (MPFever, `RESEARCH:443`), więc trzeba ustalić, czy po wczytaniu tego samego zapisu kolejka jest identyczna w obu grach.

## Kotwice (nie adresy)

- Stringi nazw funkcji z `docs/spike_40444.md` §9: `ecs::Engine::AddEntity`, `ecs::Engine::RemoveEntity` (po 1 funkcji; unikać nazw używanych w wielu miejscach, np. `AddComponent` ma 151 funkcji). Opcjonalnie szukaj stringów asercji z `ecs::Engine::` w pobliżu zakończenia modyfikacji (funkcja zamykająca modyfikację silnika: **nie zakładaj nazwy**, znajdź ją z exe).
- Układ MSVC `std::deque` (mapa bloków, `myoff`, `mysize`) w obiekcie silnika.
- Asercje o rewizjach encji (dyspozytor porównuje rewizje; ID niesie numer i rewizję **[HIPOTEZA]**).

## Kryterium "gotowe"

Opis kolejki i wszystkich miejsc jej zmiany, wskazane jedno miejsce wstawienia sortowania (albo jawne "nie ustalono" z powodem), kontrakt hooka i odpowiedź, czy kolejka po wczytaniu jest deterministyczna. Metoda runtime z jednym wynikiem.

## Prompt (do wklejenia)

```
Pracujesz na KOPII TransportFever3.exe, build 40444 (GOG), w Ghidrze 12.2, tylko odczyt. Nie uruchamiaj gry, nie modyfikuj exe. Komunikacja po polsku, krótko, bez wstępów. Fakty oznaczaj: [STAT] (z dekompilacji/asemblera), [HIPOTEZA], [DO WERYFIKACJI], "nie ustalono" (z opisem, co sprawdziłeś). Nie zgaduj. Kontekst: repo Dan1el-19/MultiFever3, docs/spike_40444.md §7-9 (jak odnajdywaliśmy cele), docs/re_notes/prior_art_mpfever_feverlink.md (opis mechanizmów MPFever jako MAPA, ich adresy dotyczą innych buildów; z FeverLink3 i SwiftFever nic nie przenoś).
Zasady naszego repo: żadnych twardych adresów, offsetów i AOB w kodzie; cele opisujemy stringami asercji, nazwami RTTI, importami i kształtem funkcji, rozwiązywanymi w runtime, a każdy krok metody musi dać DOKŁADNIE JEDEN wynik w exe (inaczej fail-closed). RVA podajesz tylko jako dokumentację builda 40444.
Wynik: jeden plik Markdown docs/re_notes/free_id_queue_40444.md w stylu docs/re_notes/command_layer_40444.md: tabela "pytanie / wynik / oznaczenie", sekcja "Metoda odnalezienia celu w runtime" (krok po kroku, bez RVA w kodzie), sekcja "Kontrakt" (co jest argumentem i wynikiem, co się podmienia, ile bajtów nadpisuje hook, czy są relokacje rip-relative), sekcja "Nie ustalono". Bez bajtów exe i dużych fragmentów dekompilacji (krótkie cytaty kształtu funkcji wystarczą). Gałąź: nowa od main, tylko ten plik; PR z krótkim opisem po polsku. NIE pisz kodu hooka.

1. Silnik ECS (`ecs::Engine`): pole z kolejką wolnych ID: typ (`std::deque<int>`?), układ, rozmiar elementu; gdzie obiekt jest alokowany; czy jest jedna kolejka na silnik. Jak wygląda numer encji (indeks + rewizja?) i kiedy rewizja rośnie.
2. `AddEntity`: skąd bierze ID (pop_front? gdy kolejka pusta: nowy numer z licznika), czy blokada, jaki wątek wywołuje (symulacja, UI, wątki robocze). `RemoveEntity`: co dzieje się ze zwolnionym ID natychmiast (natychmiast do kolejki czy bufor do końca modyfikacji).
3. **Wszystkie** miejsca dokładania ID do kolejki (push_back/insert): lista z funkcją nadrzędną. Czy istnieje jedno miejsce zbiorcze (zakończenie modyfikacji silnika), w którym dokłada się cały bufor naraz (prior art tak twierdzi **[ICH DOCS]**). Z jakiej struktury bierze (kolejność w buforze: kolejność wywołań `RemoveEntity` czy inna) i które wątki piszą do bufora.
4. Gdzie wstawić sortowanie: w miejscu zbiorczym, przed dołożeniem zakresu do deque. Kontrakt: co jest argumentem (zakres), co się sortuje (rosnąco po numerze), ile bajtów nadpisuje hook, czy da się to zrobić MidHookiem bez zmiany układu deque. Czy sortować tylko nowo dokładany zakres, czy całą kolejkę (to drugie utrzymałoby tę samą kolejność po wczytaniu).
5. Wczytanie zapisu: gdzie kolejka jest odbudowana (renumeracja), czy deterministycznie z zapisu (ta sama po wczytaniu tego samego pliku w dwóch grach), czy zależy od historii wcześniejszego świata w procesie (drugie wczytanie w jednym procesie!).
6. Jakie encje nie mogą dostać "świeżego" ID (węzły octree, części; prior art: crashują) i jak je odróżnić po stronie wywołującego (kto woła `AddEntity` dla pojazdu/linii: `VehicleBuilder`/`LineBuilder` lub podobne; wymień nazwy z RTTI/asercji, nie zgaduj).
7. Metoda odnalezienia celów (AddEntity, RemoveEntity, miejsce zbiorcze) po stringach/RTTI, unikatowość wyniku; ryzyka (wątki, asercje na kolejności).
```
