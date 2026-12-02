# Typy komend poza kodekiem i pula wątków skryptów Lua (build 40444)

Analiza z notatek i kodu repo, bez uruchamiania gry (2026-12-01, tylko chmura). Źródła: `docs/CMD_CODEC.md`, `mod/mf3_codec/schema.lua`, `docs/re_notes/command_layer_40444.md` (dalej `CL`), `docs/re_notes/sync_spike_40444.md` (`SS`), `docs/spike_40444.md` (`SP`), `docs/SYNC_DESIGN.md`, oraz surowe logi z archiwów spike'a w plikach projektu (`mf3_spike_gog_wyniki*.zip`, część B).

Znaczniki: **[GRA]** zaobserwowane w grze (wg notatek), **[STAT]** analiza statyczna (wg notatek), **[HIPOTEZA]** wniosek z nazwy lub semantyki, niezaobserwowany, **nieustalone** = notatki nie mają odpowiedzi. Oficjalnej dokumentacji TF3 (`wiki.transportfever3.com`) nie udało się odczytać: strona startowa nie linkuje do script-doc, a jedyny link do sekcji modowania (`doku.php?id=modding`) zwraca błąd 4xx. Wyszukiwanie nie dało żadnego źródła o wątkach skryptów. Niczego z tego, czego notatki nie mają, nie uzupełniono z pamięci.

## 1. Dwanaście typów, których kodek nie obsługuje

`schema.lua` oznacza `unsupported` dokładnie 12 z 63 typów: **1, 5, 6, 7, 13, 21, 23, 33, 35, 52, 54, 56** (51 obsługiwanych, zgodnie z `CMD_CODEC.md` §5).

Wspólny kontekst z notatek:

- Na `CommandList::Add` zaobserwowano tylko typy 10, 17, 24, 26, 27, 42, 45, 47, 52 (`SS` §2.1, `CL` §1). Z dwunastu brakujących **tylko 52** pojawił się na `Add`. Pozostałe jedenaście nie wystąpiło w żadnej zapisanej sesji **[GRA]**.
- Komendy `sendCommand` ze skryptów silnika omijają `Add` i wykonują się natychmiast (`CL` §1 **[GRA]**), więc u każdego klienta powstają z deterministycznej symulacji i nie idą siecią. Dotyczy to wszystkich typów klasy `script` w tabeli kodeka, jeśli wołane są ze stanu silnika.
- Konsekwencja dla v1: typ spoza kodeka, który jednak trafi na `Add` z wątku gracza, jest w trybie `Intercept` **wstrzymany i zgłoszony** (`CommandDropped`, fail-closed, `SYNC_DESIGN.md` §3). Dla typów rzadko używanych to akceptowalne; dla typu, który gracz wywołuje zwykłą akcją (zapis gry, budowa), nie.
- Ograniczenie dowodów: `SS` to jedna sesja, po jednym użyciu każdej akcji; zapisu gry, kampanii ani edytora nie ćwiczono.

### Tabela

| id | Typ | Co robi (źródło) | Na `Add` | Ważność v1 | Proponowana ścieżka | Co sprawdzić w grze |
| ---: | :--- | :--- | :--- | :--- | :--- | :--- |
| 52 | WorldBuildProposal | Budowa i wyburzenie z narzędzi (droga, wyburzenie, konstrukcje, przystanki/zajezdnie przez `ConstructionBuilder`, `StreetTerminalBuilder`); jedyny typ z listy widziany na `Add` **[GRA]** (`SS` §2.1: callery 0x58a7b4 StreetBuilder, 0x4d4f0f Bulldozer; `CL` §1: także ConstructionBuilder i StreetTerminalBuilder). Pola: `proposal`@0 (0x358 B), `context`@0x358, `withCostRep`, `ignoreErrors`, bajt @0x3d2 bez gettera, `resultProposalData` (przeliczane przy wykonaniu), `resultEntities`, `doDust` (`CL` §4) | tak, wątek UI | **krytyczny** (cała budowa, stacje, zajezdnie, wyburzenia) | Natywna serializacja odrzucona (graf: vectory 64/848/128/416/3656 B, `unordered_*`, absl hash, wskaźniki; `CL` §4). Zapisana decyzja: ulice przez `Proposal` w Lua, konstrukcje przez `SimpleProposal` (`CMD_CODEC.md` §1) **niezweryfikowane**. Uwaga: `SP` §1 odrzuca odtwarzanie ze zdarzenia `builder.proposalApply`, więc **skąd brać dane Proposal po stronie nadawcy, nie ustalono** (natywny `Command` jest grafem C++; zdarzenia GUI niosą nieznany ładunek) | (a) czy `proposal` z `Command&` da się zamienić na tabelę/obiekt Lua `api.type.Proposal`/`SimpleProposal`, i czym (próba `mf3_rt` czeka na sesję, `CL` §6); (b) round-trip: ten sam Proposal zbudowany u drugiego klienta daje te same encje (`resultEntities`, id) i ten sam koszt; (c) co niesie `context` i bajt @0x3d2 (`playerInitiated`?) i czy replay musi je odtworzyć; (d) czy `ignoreErrors`/`withCostRep` są stałe dla narzędzi; (e) rozmiary ładunku względem `MAX_CMD_DATA` 512 KiB na dużych budowach; (f) których narzędzi (tory, stacje, lotniska, porty, moduły, `LaneModifier`, `TrackModifier`, `ModuleBuilder` z listy callerów, `SP` §8.1) dotyczy każda ścieżka |
| 13 | GameSave | Zapis gry. Pola: `modDescs`, `configData`, `guiSaveData`, `fileName`, `isAutosave`, `isMapsave`, `screenshot`, `error`@0x2f8 (`CL` §3). Brak fabryki `make*Cmd` (`CL` §3) | **nieustalone** (żadna sesja nie zapisywała gry; `SS` §0 wychodzi bez zapisu) | **ważny jako polityka**, nieważny jako dane do synchronizacji | Nie synchronizować (zapis nie zmienia świata, **[HIPOTEZA]**). Dodać do bramki jawny werdykt „lokalny, przepuść” zamiast fail-closed. Jeśli zapis NIE idzie przez `Add`, niczego nie trzeba | (a) przy `log_commands=1`: zapis ręczny, szybki zapis i autozapis, czy pojawia się typ 13 na `Add`, z którego wątku i callera; (b) czy autozapis jest zwykłą akcją w czasie sesji (przerwa w grze, gdy bramka go wstrzyma); (c) czy wykonanie komendy zapisu zmienia stan symulacji (liczniki, dziennik) i czy dwóch graczy zapisujących w różnych tickach rozjeżdża sumy; (d) czy wynik `error` wraca przez callback do UI (wstrzymanie bez callbacku może zawiesić okno zapisu, analogicznie do narzędzi budowy, `SS` §3.3) |
| 54 | WorldReplaceTerrain | Podmiana terenu: `map`@0 (GameMap), `terrainConfig`, `seedText`, `worldEntity`, `keepAssets` (`CL` §3) | nie | **pomijalny** (generowanie/edytor mapy; sesja startuje ze wspólnego zapisu) | Pominąć. W sesji traktować jak „zabronione, zgłoś” (fail-closed) | czy jakakolwiek akcja w trakcie zwykłej gry (nie edytora) wysyła ten typ; **nieustalone**, czy jest dostępny poza edytorem map |
| 33 | TownCreate | Utworzenie miast: `towns`@0 (TownInfo: mapa LandUseType → napisy), `updateInitialLandUseCapacities` (`CL` §3, `CMD_CODEC.md`) | nie | **pomijalny** | Pominąć | czy UI zwykłej gry tworzy miasta (nieustalone; w notatkach wiadomo tylko, że typ jest „skrypt/edytor” wg tealdef) |
| 35 | TownDevelopAt | Rozbudowa miasta w punkcie: rejestr Lua ma tylko `position`@0; fabryka (tealdef) wymaga też `developStreets` i `upgradeBuildings`, których brak getterów (`CL` §3) | nie | **pomijalny** (wygląda na narzędzie edytora/debug, **[HIPOTEZA]**) | Pominąć. Gdyby jednak potrzebne: dwa brakujące pola trzeba by odczytać natywnie, offsety **nieustalone** | czy jest wołane z UI; jeśli tak, offsety i znaczenie `developStreets`/`upgradeBuildings` (statyka) |
| 21 | JournalBookAsset | Pola: `playerEntity`@0, `journalEntry`@0x8, `position`@0x20; `JournalEntry` bez opisu pól w tealdef (`CL` §3, `schema.lua`). Co robi w rozgrywce: **nieustalone**; nazwa sugeruje wpis o majątku w dzienniku gracza **[HIPOTEZA z nazwy]** | nie | **pomijalny do czasu sprawdzenia**; jeśli dziennik wpływa na finanse/`STATE_SUM`, podnieść | Pominąć w v1. Jeśli wołany tylko ze skryptów silnika, jest deterministyczny i nie wymaga sieci | (a) przeszukać skrypty gry w katalogu gry (grep `makeJournalBookAssetCmd`): które stany (silnik/GUI) go wołają; (b) czy dziennik wchodzi do sum stanu (finanse) |
| 23 | JournalLogEntry | `entity`@0, `logEntries`@0x8, `time`@0x20; getter `logEntries` bez opisu elementów, tealdef (`logName`/`value`) niezgodny z rejestrem Lua (`CMD_CODEC.md` §5). Co robi: **nieustalone**; z nazwy: wpis dziennika **[HIPOTEZA]** | nie | **pomijalny** | Pominąć; ewentualnie najpierw ustalić kształt elementów | jak dla 21; dodatkowo kształt `logEntries` (typ elementu) |
| 56 | ComponentExchange | Debug: wymiana dowolnego komponentu silnika encji (`entity`@0, `component`@0x8) (`CL` §3; fabryka w `api.cmd.debug`) | nie | **pomijalny**, wręcz niepożądany (obejście każdej reguły) | Nie wspierać; w sesji blokować i zgłaszać. Pozostałe debug (57-62) kodek obsługuje | czy konsola gry wysyła komendy debug przez `Add` (`SS` §2.1 nie ćwiczył konsoli); jeśli tak, polityka dla debug w sesji |
| 1 | AnimalSpawnAt | Pojawienie się zwierzęcia: `modelId`@0, `position`, `lookAt`, `resultEntity`; fabryka wymaga `fileName`, a danych o mapowaniu `modelId` → nazwa brak (`CMD_CODEC.md` §5) | nie | **pomijalny** (fauna, klasa `script`) | Pominąć | czy jest wołane z UI (nieustalone); mapowanie `modelId` → `fileName` w razie potrzeby |
| 5 | CustomEntityUpdateState | Aktualizacja stanu encji własnej modów: `entity`@0, `customState`@0x8; `customState` to owijka `ComponentCustomState` z tabelą Lua dowolnego kształtu (`CMD_CODEC.md` §5) | nie | **pomijalny w v1** (wyłącznie mody; v1 wymaga identycznego zestawu modów) | Pominąć. Ewentualnie przez kodowanie `any` (istnieje w kodeku) po potwierdzeniu, co zwraca getter | czy mody z GUI wołają to przez `Add`; jaki typ ma getter `customState` |
| 6 | CustomEntityUpdateTransformation | `entity`@0, `transf`@0x4 (Mat4f; indeksowanie 0/1 niepotwierdzone) | nie | **pomijalny w v1** (mody) | Pominąć | indeksowanie Mat4f, jeśli kiedykolwiek potrzebne |
| 7 | CustomVehicleCreateOrUpdate | `vehicleEntity`, `carrier`, `vehicles`, `movePathAircraft`@0x20 (duża struktura), `resultEntity`@0x260; tylko skrypty (`CL` §3) | nie | **pomijalny w v1** (mody lotnicze) | Pominąć | czy to w ogóle ścieżka z UI (nieustalone) |

### Wnioski

1. **Jeden typ krytyczny: 52.** Reszta nie blokuje v1. Otwarte pozostaje to, co już jest w podsumowaniu stanu (dziś `docs/STATUS.md` §4.2): sposób przesyłania budowy. Nowy punkt wynikający z tej analizy: **nie wiadomo, skąd nadawca weźmie Proposal w postaci dostępnej z Lua**, bo natywny `Command` to graf C++, a odtwarzanie ze zdarzeń GUI odrzucono (`SP` §1). Warto przed implementacją zbadać, co niesie `param` zdarzeń `builder.proposalCreate`/`proposalApply`/`proposalPrepareForApply` (`SP` §4.2 podaje tylko nazwy zdarzeń).
2. **Typ 13 jest ryzykiem polityki, nie kodeka.** Przy obecnym fail-closed, jeśli zapis albo autozapis przechodzi przez `Add`, bramka go wstrzyma. Jedna sesja logowania z zapisem ręcznym i autozapisem rozstrzyga to w minutach.
3. **Najtańszy test dla pozostałych typów:** grep skryptów gry w katalogu gry po nazwach `makeJournalBookAssetCmd`, `makeJournalLogEntryCmd`, `makeTownCreateCmd`, `makeTownDevelopAtCmd`, `makeWorldReplaceTerrainCmd`, `makeAnimalSpawnAtCmd`, `makeCustomEntity*`, `makeCustomVehicle*`, `makeComponentExchangeCmd`, plus stan (silnik/GUI) wołającego pliku. Wołane tylko ze stanu silnika = bez znaczenia dla sieci. Nie wykonano (nie sięgamy po pliki na urządzeniu).
4. **Uwaga poza zakresem (do koordynatora):** w 63 typach nie ma komendy pożyczki ani innej akcji finansowej; skrypt `loan` istnieje (`CL` §5), a mechanizm wywołania przez gracza jest **nieustalony**. Kandydat to `ScriptingSendEvent` (27) do skryptu silnika **[HIPOTEZA]**; warto sprawdzić przy okazji testu `sendScriptEvent`. Ponadto typy 14, 20, 25, 41, 43, 44, 46, 48, 50, 51 w kodeku są tylko `plausible` (niezaobserwowane, `CMD_CODEC.md` §4), w tym ważne akcje UI, np. 25 LineDestroy i 44 VehicleReverse.

## 2. Pula wątków skryptów Lua

### Co wiadomo

| Fakt | Źródło |
| :--- | :--- |
| Stan Lua jest wybierany po id **wątku** (mapa w `ScriptRep`) | `CL` §5 **[GRA]**/**[STAT]** |
| `GameScriptSystem::Update` biegnie na jednym wątku i rozdziela skrypty na pulę (10 wątków w pomiarze); każdy skrypt biegał na każdym wątku | `CL` §5 **[GRA]** |
| Hook `script update` (0xf52370) uruchamiało 10 różnych wątków (UI, symulacja, pomocnicze); wątek symulacji (tid 17212) identyfikuje licznik `updatecount`, nie tid skryptu | `SS` §2.2 **[GRA]** |
| Skrypty działają w wielu stanach Lua (`update` w 14 stanach na uruchomienie); zmienne modułów nie są wspólne między stanami | `SP` §4, §5.1 **[GRA]** |
| `math.random` ma osobny `mt19937` na stan Lua i wątek; efekt: wynik zależy od historii wątku (stąd reseed z `updateCount`) | `CL` §5 |
| Komendy ze skryptów silnika wykonują się natychmiast i omijają `Add` | `CL` §1 **[GRA]** |
| Dispatcher komend (0x9ea530) i pętla ticka (0x11e9a0) chodzą na wątku symulacji w uruchomieniu ze znacznikami | `SS` §3.5 **[GRA]** |
| Wywołania `Add` pochodziły wyłącznie z wątku UI | `SS` §2.1 **[GRA]** |

Dodatkowe dane z surowych logów w archiwach spike'a (`mf3_spike_gog_wyniki.zip`, `spike_out/run_1_probe.txt`; wiersze `Global variable in mod`, które gra loguje z nazwą wątku wykonującego kod moda): kod moda wykonywał się na wątkach o nazwach **`Sim Pool 1`–`Sim Pool 10`**, **`Main Pool 1`–`Main Pool 10`**, `Load Game Pool 1` i `2`, `Simulation Thread`, `Main Thread`, `React Worker Pool` i `StreamingModelPool`. To potwierdza, że kod Lua wykonuje się na wielu wątkach i że istnieje osobna pula `Sim Pool` (10 wątków przy `cpuCount=16`, zależność liczby wątków od liczby rdzeni **nieustalona**). Jest to odczyt nazw z logu przy ładowaniu moda, nie pomiar równoległości wykonania `update`.

### Czego nie wiadomo (nieustalone)

1. **Czy callbacki skryptów (`update`, `postUpdate`, `handleEvent`) wykonują się równolegle** (nakładanie się w czasie na różnych wątkach w obrębie jednego ticku), czy pula tylko rozkłada je sekwencyjnie.
2. **Czy przydział skrypt → wątek jest deterministyczny** między uruchomieniami i między instancjami.
3. **Na jakim wątku wykonuje się natychmiastowe `sendCommand` ze skryptu silnika.** Dispatcher był widziany na wątku symulacji w uruchomieniu ze znacznikami; czy lambdy wykonania natychmiastowego (wołające dispatcher) są wołane także z wątków `Sim Pool`, nie sprawdzono. Jeśli tak, a skrypty działają równolegle, **kolejność efektów w stanie świata zależy od planowania wątków** (desync). To **[HIPOTEZA]**, nie wynik pomiaru.
4. Czy API silnika wołane ze skryptów jest synchronizowane (blokady, odczyt migawki) czy bezpośrednio na wspólnym stanie.
5. Czy zasób wspólny (np. ten sam `Engine`) jest dostępny z wielu stanów jednocześnie.

Zewnętrzny punkt odniesienia z notatek: FeverLink3 podobno wymusza jednego workera (`CL` §7); to idea z zewnątrz, nie kopiujemy kodu, i nie sprawdziliśmy, czy w TF3 da się pulę zredukować (konfiguracja, hook rozmiaru puli): **nieustalone**.

### Jak sprawdzić (kolejność od najtańszej, wszystko na jednym PC, `log_scripts=1`)

1. **Równoległość.** W hooku `script update` (dziś tylko wejście) zapisać dwa znaczniki czasu `QueryPerformanceCounter` na wywołanie: wejście i wyjście (inline hook wołający oryginał, potem znacznik), z `tid`, id skryptu i `updateCount`. Offline: czy w tym samym `updateCount` przedziały różnych `tid` się nakładają. Nakładanie = równoległość.
2. **Gdzie wykonują się komendy skryptów.** Zalogować `tid` przy wejściu do dispatchera (0x9ea530) i do lambd wykonania natychmiastowego, w podziale `tid` × typ. Jeśli któryś tid ≠ wątek symulacji, komendy skryptów wykonują się na puli.
3. **Determinizm kolejności efektów.** Dwa uruchomienia tego samego zapisu (potem dwie instancje, `SS` §4; logi per `pid`, bo `commands.log` pisze tylko pierwsza instancja): na każdy `updateCount` skrót sekwencji `(typ komendy, encja)` z dispatchera, bez `tid`. Rozbieżność skrótów między uruchomieniami = niedeterminizm kolejności.
4. **Test siły rażenia.** Zmusić skrypty do pracy sekwencyjnej (jeśli to możliwe: ograniczyć pulę w hooku lub konfiguracji; **nieustalone, czy się da**) i powtórzyć 3. Brak rozbieżności po ograniczeniu, a rozbieżności przed nim, dowodzi, że to pula je powoduje.
5. Jeśli 1 i 3 pokażą, że kolejność jest stała mimo wielu wątków (np. gra barierą kończy skrypty przed następnym krokiem), problem się zamyka i niczego nie trzeba ograniczać.

Nie wykonano żadnego pomiaru; punkty 1-4 wymagają lokalnej sesji w grze i zmiany loggera (osobny PR).
