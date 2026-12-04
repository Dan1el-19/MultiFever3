# Warstwa komend i skryptów, build 40444

Własne wyniki analizy (clean-room) z 2026-12-01. **[GRA]** zaobserwowane w uruchomionej grze, **[STAT]** analiza statyczna. Adresy RVA dotyczą builda 40444 i służą tylko do opisu; kod ich nie zawiera (cele znajduje `symbol_resolver`).

## 1. CommandList::Add

- Cel: jedyna funkcja z łańcucha string asercji lambdy `CommandList::Add::<lambda_1>::operator ()` -> lambda -> jedyny skok -> wskaźnik na thunk w vtable `boost::function` -> funkcja biorąca adres vtable -> jedyny caller -> jedyny caller. Dodatkowo >= 20 callerów i caller z asercją `Bulldozer.cpp`. Trafia w `0x9db1c0` (43 callery). **[GRA]** hook MidHook na wejściu loguje wywołania.
- Argumenty: rcx = lista, r8 = `Command&`, r9 = `std::function<void(const Command&)>&` (impl @+0x38), 5. argument = `weak_ptr<CmdProgress>*` **[STAT]**.
- Przez Add przechodzą: narzędzia budowy i wyburzania z C++ oraz `sendCommand` z interfejsu (React). **Nie** przechodzą komendy `sendCommand` ze skryptów silnika (dziesiątki wywołań w jednym uruchomieniu, żadne w Add) **[GRA]**.
- Callery z gry **[GRA]**: StreetBuilder (`UpdateEngine`), Bulldozer (`Apply`), ConstructionBuilder (`MousePressed`), StreetTerminalBuilder (`MousePressed`) i lambda `sendCommand` z interfejsu (`SetupCommandInterface`).

## 2. Command (0x38 B)

| Offset | Pole |
| :--- | :--- |
| +0x00 | `unique_ptr` na `std::variant` danych (0x9C0 B); indeks typu = bajt @dane+0x9B8, 63 alternatywy |
| +0x08 | `std::vector` elementów 16 B: `{entity i32, Engine.Revision num[3]}`; dispatcher przed wykonaniem porównuje rewizje (niezgodność => komenda nie wykonana, +0x30 = 0), po wykonaniu zapisuje aktualne **[STAT]** |
| +0x20 | `weak_ptr<CmdProgress>` |
| +0x30 | bajt: powodzenie wykonania |

Lista rewizji jest budowana lokalnie z listy encji przy tworzeniu komendy przez `make*Cmd`, więc odtwarzanie komendy u drugiego gracza oficjalnym API nie wymaga przesyłania rewizji.

## 3. Typy komend (63) i pola

Kolejność = indeks wariantu (z rejestracji Lua, zgodna ze wzorem destruktorów wariantu; dziewięć indeksów potwierdzonych w grze). Pola i offsety z `RegisterUsertypesCmd` (rejestr Lua gry) i oficjalnego `api/tealdef/api/cmd.d.tl`. Pola puste w kolumnie "offsety" nie mają gettera Lua.

| Indeks | Typ | W grze | Pola@offset w danych |
| :--- | :--- | :--- | :--- |
| 0 | AnimalSetState |  | animalEntity@0x0, movementType@0x4, targetChangedElapsed@0x8, invalidTileElapsed@0xc, movementSpeed@0x10, angularSpeed@0x14 |
| 1 | AnimalSpawnAt |  | modelId@0x0, position@0x4, lookAt@0xc, resultEntity@0x14 |
| 2 | CreateIndustryExtendProposal |  | extendConstruction@0x0, numTrySlots@0x4, numKeepSlots@0x8, resultProposal@0x10, resultCollidingSubconstructions@0x370 |
| 3 | CustomEntityDestroy |  | entity@0x0 |
| 4 | CustomEntityCreate |  | modelId@0x0, resultEntity@0x4 |
| 5 | CustomEntityUpdateState |  | entity@0x0, customState@0x8 |
| 6 | CustomEntityUpdateTransformation |  | entity@0x0, transf@0x4 |
| 7 | CustomVehicleCreateOrUpdate |  | vehicleEntity@0x0, carrier@0x4, vehicles@0x8, movePathAircraft@0x20, resultEntity@0x260 |
| 8 | EntitySetColor |  | entity@0x0, color@0x4 |
| 9 | EntitySetEmissions |  | entity@0x0, noisePower@0x4, pollutionPower@0xc, radius@0x14, pollutionRadius@0x1c |
| 10 | EntitySetName | tak | entity@0x0, name@0x8, forceSameEntity@0x28 |
| 11 | EntitySetPlayer |  | entity@0x0, playerEntity@0x4 |
| 12 | GameAddPlayer |  | name@0x0, color@0x20, resultEntity@0x2c |
| 13 | GameSave |  | modDescs@0x0, configData@0x18, guiSaveData@0x138, fileName@0x2b0, isAutosave@0x2d0, isMapsave@0x2d1, screenshot@0x2d8, error@0x2f8 |
| 14 | GameSetCalendarSpeed |  | millisPerDay@0x0 |
| 15 | GameSetDate |  | date@0x0 |
| 16 | GameSetCloudCoverage |  | cloudCoverage@0x0 |
| 17 | GameSetSpeed | tak | speedup@0x0 |
| 18 | GameSetTimeOfDay |  | timeOfDaySec@0x0 |
| 19 | IndustrySetDespawnTime |  | entity@0x0, timeStamp@0x8 |
| 20 | IndustrySetManualDevelopment |  | entity@0x0, manual@0x4 |
| 21 | JournalBookAsset |  | playerEntity@0x0, journalEntry@0x8, position@0x20 |
| 22 | JournalClearAll |  | - |
| 23 | JournalLogEntry |  | entity@0x0, logEntries@0x8, time@0x20 |
| 24 | LineCreate | tak | line@0x0, name@0x28, color@0x48, playerOwned@0x54, resultEntity@0x58 |
| 25 | LineDestroy |  | lineEntity@0x0 |
| 26 | LineUpdate | tak | lineEntity@0x0, line@0x8 |
| 27 | ScriptingSendEvent | tak | fileName@0x0, id@0x20, name@0x40, param@0x60 |
| 28 | StockListDiscardCargo |  | stockListEntity@0x0, stockIds@0x8, remainingTimeToDelivery@0x20 |
| 29 | StockListSetModifiers |  | entity@0x0, modifiers@0x4 |
| 30 | StockListSetStocksCargoType |  | stockListEntity@0x0, stockIds@0x8, cargoType@0x20 |
| 31 | TownAutoDetectConnections |  | townEntities@0x0 |
| 32 | TownConnectWithIndustries |  | townEntities@0x0, connections@0x18, keep@0x30 |
| 33 | TownCreate |  | towns@0x0, updateInitialLandUseCapacities@0x18 |
| 34 | TownDestroy |  | townEntity@0x0 |
| 35 | TownDevelopAt |  | position@0x0 |
| 36 | TownCustomDistributionWeights |  | townEntity@0x0, levelToCapacityDistributionWeights@0x4 |
| 37 | TownSetDevelopmentActive |  | townEntity@0x0, developmentActive@0x4 |
| 38 | TownSetInitialLandUseCapacities |  | townEntity@0x0, initialLandUseCapacities@0x4 |
| 39 | TownUpdateCargoNeeds |  | townEntity@0x0, cargoNeeds@0x8, updateTownBuildings@0x50 |
| 40 | TownUpdateSize |  | townEntity@0x0, landUseSizeFactors@0x4, updateAllBuildings@0x10 |
| 41 | TownBuildingSetBlockedDevelopment |  | townBuildingEntity@0x0, blockedDevelopment@0x4 |
| 42 | VehicleBuy | tak | playerEntity@0x0, depotEntity@0x4, config@0x8, resultVehicleEntity@0x50 |
| 43 | VehicleReplace |  | vehicleEntity@0x0, config@0x8, applyPurchaseCost@0x50 |
| 44 | VehicleReverse |  | vehicleEntity@0x0 |
| 45 | VehicleSell | tak | vehicleEntity@0x0 |
| 46 | VehicleSendToDepot |  | vehicleEntity@0x0, sellOnArrival@0x4, jumpToDepotEntity@0x8 |
| 47 | VehicleSetLine | tak | vehicleEntity@0x0, lineEntity@0x4, stopIndex@0x8 |
| 48 | VehicleSetManualDeparture |  | entity@0x0, manual@0x4 |
| 49 | VehicleSetModifiers |  | entity@0x0, modifiers@0x4 |
| 50 | VehicleSetStoppedByUser |  | vehicleEntity@0x0, userStopped@0x4 |
| 51 | VehicleTryToDepart |  | vehicleEntity@0x0 |
| 52 | WorldBuildProposal | tak | proposal@0x0, context@0x358, withCostRep@0x3d0, ignoreErrors@0x3d1, resultProposalData@0x3d8, resultEntities@0x998, doDust@0x9b0 |
| 53 | WorldChangeWind |  | emissionGridEntity@0x0, wind@0x4 |
| 54 | WorldReplaceTerrain |  | map@0x0, terrainConfig@0x208, seedText@0x210, worldEntity@0x230, keepAssets@0x234 |
| 55 | WorldSetBulldozable |  | entity@0x0, value@0x4 |
| 56 | ComponentExchange |  | entity@0x0, component@0x8 |
| 57 | GamePerformSimulationSteps |  | speedup@0x0 |
| 58 | MaintenanceCostUpdate |  | maintenanceCostEntity@0x0, amount@0x4, resetAccumulatedCost@0x8 |
| 59 | SimPersonSetState |  | entity@0x0, type@0x4 |
| 60 | SimPersonSetHappiness |  | entity@0x0, happiness@0x4 |
| 61 | StockSetCargoAmount |  | stockListEntity@0x0, stock@0x4, amount@0x8, cargoType@0x10 |
| 62 | ClearLogbooks |  | towns@0x0 |

Braki względem `cmd.d.tl`: `TownDevelopAt` nie wystawia `developStreets`, `upgradeBuildings`; `VehicleSell` ma pole `vehicleEntity` (wektor), `JournalLogEntry` pole `logEntries`. Fabryk `make*Cmd` jest 61 (brak dla `GameSave` i `SimPersonSetHappiness`), 6 w `api.cmd.debug`.

## 4. WorldBuildProposal (52)

`proposal`@0 (0x358 B), `context`@0x358, `withCostRep`@0x3d0, `ignoreErrors`@0x3d1, bajt @0x3d2 bez gettera (przekazywany do zdarzeń `onPre/PostBuildProposal`, najpewniej `playerInitiated`), `resultProposalData`@0x3d8, `resultEntities`@0x998, `doDust`@0x9b0. `resultProposalData` jest przeliczane przy wykonaniu.

`Proposal` to głęboko zagnieżdżony graf (vectory elementów 64, 848, 128, 416 i 3656 B, `std::unordered_*`, absl flat hash, `std::map`, `std::string`, wskaźniki do obiektu wołającego). Serializacja bajtami nie wchodzi w grę. Gra nie ma serializera Proposal ani blueprintów; jest natywna kopia głęboka (copy-ctory `WorldBuildProposal` -> `Proposal` -> `StreetProposal`).

## 5. Skrypty i losowość

- `math.random` / `math.randomseed`: osobny `std::mt19937` (shared_ptr w domknięciach) na każdy stan Lua, ziarno domyślne 5489; instaluje je jedna funkcja (stringi `random`, `randomseed`).
- Stan Lua wybierany jest po id **wątku** (mapa w `ScriptRep`). `GameScriptSystem::Update` biegnie na jednym wątku i rozdziela skrypty na pulę (10 wątków w pomiarze); każdy skrypt biegał na każdym wątku **[GRA]**. Skrypty silnika wołają `math.random` bez własnego seeda (reforestation, loan, subventions, fun_elements): wynik zależy od historii stanu wątku.
- Wszystkie 83 "dziwne" wartości z `gs_update` w 10 uruchomieniach to wyniki po `math.randomseed(x)` ze skryptów gry (x = id miasta lub `gameTime`) **[GRA]**.
- Eksperymentalny reseed (domyślnie **wyłączony**, `mf3\config.txt`: `reseed=1`): przed callbackiem skryptu seed = hash(nonce, tekst referencji skryptu, `GameTime.updateCount`, §6), użyty przy pierwszym losowaniu (o ile skrypt nie woła `randomseed`). W 3 uruchomieniach `--script` te same `updateCount` dały identyczne losowania, bez reseedu 86 z 95 różnych **[GRA]** (pomiar sprzed zmian z review PR #7). Zapis stanu generatora to transkrypcja seedowania gry (pozycja 64-bitowa @+0x9C0), sprawdzona testem względem `std::mt19937`.
- Zabezpieczenia reseedu (review PR #7): zapisy tylko na buildzie 40444 (odcisk nagłówków PE: TimeDateStamp, SizeOfImage, CheckSum, liczba sekcji; plik o SHA-256 `FDD723F5...86AB`), resolver wymaga dokładnie 9 funkcji callbacków (sprawdzone na exe 40444), generator musi mieć pozycję 1..624 i niezerowe pierwsze słowo, po zapisie stan jest odczytywany i porównywany, a seed jest ważny tylko, dopóki callback jest na stosie wątku (adres miejsca z adresem powrotu i jego zawartość; hook jest tylko na wejściu callbacku). Błąd któregokolwiek `enable()` zdejmuje już założone hooki reseedu.
- Konfiguracja (`mf3\config.txt`, `klucz=wartość`, włączone tylko dla `1`; brak pliku, błąd odczytu lub plik > 4 KiB = wszystko wyłączone): `log_commands` (hook `CommandList::Add`, `commands.log`), `log_scripts` (hooki skryptów), `reseed`. `commands.log` ma limit ok. 8 MiB i rotację do `commands.log.1`. Hooki na wątkach gry tylko wrzucają rekordy do kolejki; liczniki i zapis na wątku writera.

## 6. Nie sprawdzone i znane ograniczenia

Zachowanie licznika w pauzie, koszt reseedu, dwie instancje, round-trip Proposal przez Lua (próba `mf3_rt` czeka na sesję).

- **Licznik i nonce reseedu (licznik **[GRA]**, test z PR 10, zapis testowy z `mf3_spike`, ok. 2,5 min jazdy + 30 s pauzy, bez awarii):** `reseed ACTIVE` na prawdziwym exe; encja świata = 2; 36 próbek `gametime sample` wiarygodnych i monotonicznych; zgodność z Lua (`mf3_spike`): `updateCount` identyczny (start 681, różnica `tickCount`-`updateCount` = 43 w C++ i w Lua), w pauzie oba stoją na 1440, a `tickCount` rośnie. Końcowe liczniki: `callbacks=169344 applied=2598 refused=0 explicit=1700 unnamed=0 stale=1 nocounter=29` (`nocounter` tylko na starcie, przed pierwszym `GameTimeChanged`, potem bez wzrostu). **Otwarte:** test na dwóch instancjach (równość seedów dla tego samego `updateCount` i nonce), wpływ 29 callbacków bez reseedu na starcie (przy sesji nonce ustawia się przed symulacją, więc do potwierdzenia na integracji), koszt reseedu.
- **Fail-closed, bez licznika zastępczego:** brak celów `GameTimeChanged`/getter, błąd hooka albo nieczytelny licznik (encja jeszcze nie poznana, wartości nieprawdopodobne) = callback bez reseedu, zliczany jako `nocounter` w `commands.log`. Stary licznik (liczba `Update` od startu procesu) usunięty: różnił się między instancjami.
- **Nonce:** `set_reseed_world_nonce(world_session_nonce)` (`command_log.hpp`) wołane przez warstwę sesji (HELLO_ACCEPT/SESSION_START/RESYNC_START) przed pierwszą symulacją po każdym wczytaniu świata. Ustawienie nonce unieważnia też encję GameTime (uczy się jej od nowa z `GameTimeChanged`) i licznik (czyta go następny `Update`). Bez sesji nonce = 0. Zszycie z `net/` jeszcze nie istnieje (woła je kod gra-sieć).
- **Czy `updateCount` jest w zapisie:** nie sprawdzone. Dla zgodności instancji nie ma to znaczenia, o ile obie startują z tego samego zapisu (oba liczniki startują z tej samej wartości: z zapisu albo od zera).
- **Callbacki GUI** (`gs_guiUpdate`) dostają seed z licznika odczytanego na wejściu ostatniego `Update`; ich losowania nie wpływają na symulację.
- **Drugi świat w jednym procesie (crash 2026-12-02, [GRA]: `0xc0000005` w getterze GameTime):** callback przed pierwszym `Update` nowego świata wołał getter z zapamiętanym `engine` zwolnionego świata. Teraz getter woła wyłącznie wejście `GameScriptSystem::Update`, z `engine` z tego wywołania; callbacki używają liczby z tego odczytu. [STAT, logi 2026-12-02] callbacki `Update` nr k widzą tę samą wartość, co odczyt na wejściu (nowa gra: `counter=1` w pierwszym, próbka `n=25` = 25). Poprawka w grze nie sprawdzona; założenie "jeden `engine` i jeden `CGameTime` na świat" sprawdza wiersz `gametime engines=... objects=...` w `commands.log`.
- **Potrzebne ze spike'u:** natywny cel dla zwalniania świata albo początku wczytywania. W `api/tealdef` i `base/tealdef` nie znaleziono takiego zdarzenia (`GameScript` ma tylko `update`, `postUpdate`, `handleEvent`, `guiUpdate`, `guiHandleEvent`). Bez niego: (1) callbacki między wyjściem ze świata a pierwszym `Update` następnego dostają seed ze starą liczbą (bez odczytu pamięci), o ile sesja nie zawoła `set_reseed_world_nonce`; (2) gdyby nowy `engine` miał adres starego, a `Update` wyprzedził `GameTimeChanged` (w grze obserwowana kolejność odwrotna), getter dostałby encję starego świata.

## 7. Źródła niedeterminizmu w Lua (stan na build 40444)

Fakty z zapisanych sond (`run_1_probe`, spike): `_VERSION` = Lua 5.2; `os` ma tylko `clock`, `date`, `difftime`, `getenv`, `time`; `io`, `dofile`, `getfenv`, `setfenv`, `ffi` i `collectgarbage` są `nil`; są `debug` (m.in. `getinfo`, `getupvalue`, `getlocal`), `package`, `coroutine`, `bit32`, `string`, `math`, `table`. Reszta poniżej to **[HIPOTEZY]** z semantyki Lua 5.2 i znanych cech gry, niezweryfikowane.

| Źródło | Stan |
| :--- | :--- |
| `math.random` (osobny `mt19937` na stan Lua i wątek) | reseed (§5, §6) |
| kolejność `pairs()` (`makeseed`) | stały seed, 1 kolejność w 458 próbkach **[GRA]**; nie obejmuje kluczy hashowanych po adresie (tabele, funkcje, userdata) **[HIPOTEZA]** |
| `os.time`, `os.clock`, `os.date` | **NIE ZROBIONE**, patrz niżej |
| `os.getenv` (zmienne środowiskowe, np. `TZ`, `USERNAME`) | niedeterministyczne między komputerami **[HIPOTEZA]**; do zastąpienia stałą wartością (np. `nil`) razem z `os.*` |
| `os.date` bez UTC (`localtime`, strefa i locale) | zależy od komputera, także przy deterministycznym czasie wejściowym **[HIPOTEZA]**; wymusić `!` (UTC) |
| `tostring(table/function/userdata)`, `%p`, `print` adresu | adres w wyniku; wynik zależy od układu pamięci **[HIPOTEZA]** (sondy pokazują `table: 0000...`) |
| `debug.getinfo`, `debug.getlocal`, `debug.getupvalue` | dostępne; mogą ujawniać adresy/stan wykonania **[HIPOTEZA]** |
| wielowątkowość skryptów | `Update` rozdziela skrypty na pulę (10 wątków) **[GRA]**; kolejność efektów zależy od planowania wątków **[HIPOTEZA]**; FeverLink3 wymusza jednego workera (idea z zewnątrz, nie kopiujemy kodu); do zmierzenia, czy kolejność efektów skryptów jest zdeterminowana |
| zmiennoprzecinkowe (`math.sin`, `exp`, `pow`, format `%g`) | wyniki bibliotek CRT zależą od CPU/wersji **[HIPOTEZA]**; dwa różne CPU w teście |
| GC (`__gc`, tabele słabe) | `collectgarbage` jest `nil`, ale GC działa sam; zawartość tabel słabych i czas `__gc` zależą od pamięci **[HIPOTEZA]** |
| pliki użytkownika (`loadUserdata`/`saveUserdata`, `getAllUserdata`) i kolejność plików | zależą od lokalnego dysku **[HIPOTEZA]** (w sondzie `app` było `boolean`, nie tabelą, w tym kontekście) |
| kolejność iteracji kontenerów silnika zwracanych przez `api.*` | ten sam build, więc kolejność powinna być taka sama; jeśli klucz to wskaźnik, nie **[HIPOTEZA]** |

### os.time / os.clock / os.date (nie wdrożone)

Zadanie koordynatora: podmienić te funkcje globalnie na deterministyczny czas gry za tym samym przełącznikiem w `config.txt`. Nie wdrożone w chmurze, bo wymaga faktów z `TransportFever3.exe`, których nie mamy (AGENTS §2.2, nie zgadujemy). Potrzebne ze spike'u (lokalny agent z Ghidrą):

1. Czy `os` w VM jest standardową biblioteką z usuniętymi funkcjami, czy własną tabelą gry; adresy C-funkcji `clock`, `date`, `time`, `difftime`, `getenv` (kotwica: tablica `{nazwa, funkcja}` w `.rdata` z napisami `"clock"`, `"date"`, `"time"`, `"difftime"`, `"getenv"` w sąsiedztwie).
2. Skąd czytają czas: importy CRT (`_time64`, `clock`/`QueryPerformanceCounter`, `localtime`/`gmtime`/`strftime`) i czy `os.time` z tabelą (`mktime`) też.
3. Adresy `lua_pushnumber`/`lua_pushinteger`/`lua_pushstring` (potrzebne, jeśli zastępujemy całą funkcję) albo wybór hooka na wywołaniu CRT z wnętrza funkcji `os_*` (zwrot wartości przez rejestr, bez Lua API).
4. Znaczenie: co ma zwracać `os.time` (proponowane: stała epoka sesji + `gameTime`/1000, z `world_session_nonce` w roli stałej bazy, nie czas zegarowy), `os.clock` (sekundy czasu gry), `os.date` (zawsze UTC, formatowane z czasu gry).
5. Czy skrypty gry (poza modami) używają tych funkcji do logiki (np. `os.time()` jako seed), czy tylko do logów: statyczny przegląd `base/` w katalogu gry (grep).
