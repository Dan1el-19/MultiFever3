# CMD_CODEC: kodek komend `api.cmd` (`mod/mf3_codec/`)

Status: kod i testy gotowe (`lua5.2 tests/lua/run.lua`), **nie sprawdzone w grze**. Wszystko oznaczone **[DO WERYFIKACJI]** to założenie z tealdef lub z analizy statycznej, którego żadna uruchomiona instancja gry jeszcze nie potwierdziła. Pola, indeksy i offsety typów komend: `docs/re_notes/command_layer_40444.md` (§3; plik wchodzi z PR #7, do czasu jego merge nie ma go na `main`). Stan formatu: `CODEC_VERSION = 4`.

## 1. Rola

Zamienia komendę gracza z `api.cmd` na bajty (`cmd_data` w `CMD_SUBMIT`, `cmd_kind = 1 = API_CMD`, `docs/PROTOCOL.md`) i odtwarza ją u każdego klienta: dekodowanie, budowa obiektu fabryką `api.cmd.make*Cmd`, `api.cmd.sendCommand`. Rewizje encji (`Command +0x08`) liczy gra lokalnie przy `make*Cmd`, więc nie są przesyłane (`command_layer_40444.md` §2).

Obsługiwane jest także `WorldBuildProposal` (id 52) przez dedykowany adapter `mod/mf3_codec/proposal.lua` (normalizacja natywnego `Proposal` oraz `SimpleProposal` do kanonicznej postaci binarnej i odbudowa na `api.type.SimpleProposal*`) **[DO WERYFIKACJI]**. Poza kodekiem pozostają wyłącznie typy `native` bez wsparcia (`GameSave`).

Moduły: `wire.lua` (prymitywy, f64 przez bity), `schema.lua` (63 typy, struktury, enumy, odcisk), `proposal.lua` (normalizacja, walidacja i odbudowa `WorldBuildProposal` z obsługą pułapek silnika TF3), `codec.lua` (`encode`, `decode`, `build_args`, `replay`). Bez stanu globalnego, bez zależności od gry poza przekazanym `api`.

## 2. Format ładunku

Wszystko little-endian, pola stałej szerokości, brak floatów w rozumieniu protokołu (f64 jako surowe 8 bajtów).

```text
u8   codec_version        (= schema.CODEC_VERSION)
u16  type_id              (indeks wariantu CmdData, 0..62)
...  pola komendy w kolejności schema.commands[type_id].fields
```

| Typ | Zapis |
| :--- | :--- |
| `entity` | `i32` (Engine.Entity) |
| `int` | `i64` dopełnienie do dwóch; po stronie zapisu i odczytu tylko `\|v\| <= 2^53` (Lua 5.2 liczy na doublach) |
| `num` | `f64`: surowe bity IEEE-754; NaN tylko kanoniczny `7FF8000000000000` (`encode` zawsze go kanonizuje, także dla -NaN); dekoder odrzuca każdy inny wzorzec NaN (znak, ładunek, sygnalizujący) jako błąd (fail-closed), więc udane `decode` -> `encode` zwraca dokładnie te same bajty |
| `bool` | `u8`, dokładnie 0 lub 1 |
| `str` | `u32 len` + bajty (dowolne, także 0x00) |
| `list<T>` | `u32 count` + elementy; `count * min_rozmiar_elementu <= pozostałe bajty` (sprawdzane przed alokacją) |
| `opt<T>` | `u8` 0 = brak, 1 = wartość + `T` |
| `enum(N)` | `u8` indeks nazwy w kolejności z `schema.enums[N]` |
| `flags(N)` | `u32` maska bitowa po nazwach enuma N (bit i = i-ta nazwa), nieznane bity = błąd |
| `struct(N)` | pola struktury N po kolei, bez znaczników |
| `any` | znakowana wartość Lua: tag `u8` (0 nil, 1 false, 2 true, 3 `f64`, 4 `str`, 5 tabela). Tabela: `u32 n`, `n` elementów części tablicowej (bez nil), `u32 h`, `h` par klucz/wartość; klucze liczbowe rosnąco, potem tekstowe bajtowo rosnąco |

Limity i ochrona dekodera (każda naruszona = błąd, nigdy wyjątek ani duża alokacja):

- cały ładunek `<= MAX_CMD_DATA = 512 KiB` (stała z `PROTOCOL.md`), dekoder wymaga zużycia dokładnie całego bufora;
- `any`: głębokość `<= 16` tabel, `<= 65536` węzłów, klucze w kolejności kanonicznej bez powtórzeń, NaN jako klucz odrzucony, `nil` w części tablicowej i jako wartość odrzucone;
- ten sam obiekt zawsze koduje się do tych samych bajtów (kolejność kluczy `any` nie zależy od `pairs()`), a udane `decode` -> `encode` zwraca dokładnie te same bajty (sprawdza fuzz na zmutowanych ładunkach).

## 3. Wersjonowanie schematu

- `CODEC_VERSION` (bajt 0 ładunku): zmiana = nowy format; dekoder odrzuca inną wersję.
- `schema.fingerprint()`: FNV-1a 32-bit z `schema.canonical_text()` (wersja, enumy, struktury, wszystkie komendy z polami i flagą `!` dla nieobsługiwanych). Obecna wartość: **58489932** (od 2026-12-09 zawiera znacznik trybu drzewa, D-113; schemat bez zmian). Docelowo do handshake (zestaw modów), żeby dwa klienty z różnym schematem nie weszły do jednej sesji. Test `test_schema` przypina wartość: każda zmiana kolejności lub typu pola, enuma, struktury albo zakresu obsługiwanych typów wymaga świadomego podbicia `CODEC_VERSION` i aktualizacji tego dokumentu.
- Zmiana kolejności nazw enuma lub pól łamie format bez zmiany `type_id`, dlatego odcisk obejmuje wszystko, nie tylko listę typów.

## 4. Klasyfikacja komend

| Klasa (`kind`) | Znaczenie | Typy |
| :--- | :--- | :--- |
| `observed` (W grze) | przechwycone w uruchomionej grze na `CommandList::Add` (`command_layer_40444.md` §1/§3) | 10 EntitySetName, 17 GameSetSpeed, 24 LineCreate, 26 LineUpdate, 27 ScriptingSendEvent, 42 VehicleBuy, 45 VehicleSell, 47 VehicleSetLine, 52 WorldBuildProposal |
| `plausible` | akcje UI gracza wg semantyki, **hipoteza, niezaobserwowane** | 14, 20, 25, 41, 43, 44, 46, 48, 50, 51 |
| `script` | wołane przez skrypty gry i edytor map; skrypty silnika **nie** przechodzą przez `CommandList::Add` (zaobserwowane w grze, `command_layer_40444.md` §1), więc nie trafiają do synchronizacji tą ścieżką; kodek je obsługuje tylko dla pełności | 0-9, 11, 12, 15, 16, 18, 19, 21-23, 28-40, 49, 53-55 (nieobsługiwane z nich: 1, 5-7, 21, 23, 33, 35, 54) |
| `debug` | `api.cmd.debug.*` (fabryki w osobnej tabeli) | 56-62 |
| `native` | poza kodekiem | 13 GameSave (`local_only`: każdy peer wykonuje zapis u siebie, bramka `LocalPassThrough`; `schema.disposition(13) == "local"`, komunikat kodeka mówi „wykonywana lokalnie, nie przesyłana”, D-82) |

W protokole `GameSetSpeed` (17) jest mapowane na `SIM_CONTROL_REQ`, nie na `CMD_SUBMIT`; kodek obsługuje je dla pełności.

Komendy `plausible` i `script` są zakodowane na podstawie tealdef i rejestru Lua (`command_layer_40444.md` §3), a nie na podstawie obserwacji; do czasu przechwycenia w grze nie wiadomo, czy UI faktycznie je wysyła w tym kształcie.

## 5. Tabela typów

`Obsł.` = kodek koduje i odtwarza typ. Typy nieobsługiwane mają stabilny `type_id`, a `encode` i `decode` zwracają błąd z powodem.

| id | Typ | Klasa | Obsł. | Pola (kolejność na drucie) / powód |
| ---: | :--- | :--- | :---: | :--- |
| 0 | AnimalSetState | skrypt/edytor | tak | animalEntity:entity, movementType:int, targetChangedElapsed:num, invalidTileElapsed:num, movementSpeed:num, angularSpeed:num |
| 1 | AnimalSpawnAt | skrypt/edytor | nie | dane mają modelId, fabryka wymaga fileName (brak potwierdzonego modelId -> nazwa) |
| 2 | CreateIndustryExtendProposal | skrypt/edytor | tak | extendConstruction:entity, numTrySlots:int, numKeepSlots:int — pola result* tylko wyjściowe, pomijane |
| 3 | CustomEntityDestroy | skrypt/edytor | tak | entity:entity |
| 4 | CustomEntityCreate | skrypt/edytor | tak | modelId:int |
| 5 | CustomEntityUpdateState | skrypt/edytor | nie | customState wymaga owijki ComponentCustomState (tabela Lua dowolnego kształtu) |
| 6 | CustomEntityUpdateTransformation | skrypt/edytor | nie | Mat4f: indeksowanie 0/1 niepotwierdzone |
| 7 | CustomVehicleCreateOrUpdate | skrypt/edytor | nie | MovePathAircraft (duża struktura), tylko skrypty |
| 8 | EntitySetColor | skrypt/edytor | tak | entity:entity, color:struct(Vec3f) |
| 9 | EntitySetEmissions | skrypt/edytor | tak | entity:entity, noisePower:num, pollutionPower:num, radius:num, pollutionRadius:num |
| 10 | EntitySetName | W grze | tak | entity:entity, name:str, forceSameEntity:bool |
| 11 | EntitySetPlayer | skrypt/edytor | tak | entity:entity, playerEntity:entity |
| 12 | GameAddPlayer | skrypt/edytor | tak | name:str, color:struct(Vec3f) |
| 13 | GameSave | natywny | nie (lokalny) | brak fabryki make*Cmd; zapis robi host (resync), nie synchronizujemy komendą; `local_only`, nie wchodzi do odcisku schematu |
| 14 | GameSetCalendarSpeed | hipoteza UI | tak | millisPerDay:int |
| 15 | GameSetDate | skrypt/edytor | tak | date:struct(Date) |
| 16 | GameSetCloudCoverage | skrypt/edytor | tak | cloudCoverage:num |
| 17 | GameSetSpeed | W grze | tak | speedup:int — w protokole mapowane na SIM_CONTROL_REQ, nie na CMD_SUBMIT; kodek je obsługuje dla pełności |
| 18 | GameSetTimeOfDay | skrypt/edytor | tak | timeOfDaySec:int |
| 19 | IndustrySetDespawnTime | skrypt/edytor | tak | entity:entity, timeStamp:int |
| 20 | IndustrySetManualDevelopment | hipoteza UI | tak | entity:entity, manual:bool |
| 21 | JournalBookAsset | skrypt/edytor | nie | JournalEntry bez opisu pól w tealdef |
| 22 | JournalClearAll | skrypt/edytor | tak | (brak pól) |
| 23 | JournalLogEntry | skrypt/edytor | nie | getter logEntries bez opisu elementów; tealdef (logName/value) niezgodny z rejestrem Lua |
| 24 | LineCreate | W grze | tak | name:str, color:struct(Vec3f), player:entity, line:struct(Line) — fabryka (name, color, player, line); data trzyma komponenty, nie wartości |
| 25 | LineDestroy | hipoteza UI | tak | lineEntity:entity |
| 26 | LineUpdate | W grze | tak | lineEntity:entity, line:struct(Line) |
| 27 | ScriptingSendEvent | W grze | tak | src:str, id:str, name:str, param:any |
| 28 | StockListDiscardCargo | skrypt/edytor | tak | stockListEntity:entity, stockIds:list<int>, remainingTimeToDelivery:num |
| 29 | StockListSetModifiers | skrypt/edytor | tak | entity:entity, modifiers:struct(StockListModifiers) |
| 30 | StockListSetStocksCargoType | skrypt/edytor | tak | stockListEntity:entity, stockIds:list<int>, cargoType:opt<int> |
| 31 | TownAutoDetectConnections | skrypt/edytor | tak | townEntities:list<entity> |
| 32 | TownConnectWithIndustries | skrypt/edytor | tak | townEntities:list<entity>, connections:list<list<int>>, keep:bool |
| 33 | TownCreate | skrypt/edytor | nie | TownInfo (mapa LandUseType -> lista napisów); edytor/skrypty |
| 34 | TownDestroy | skrypt/edytor | tak | townEntity:entity |
| 35 | TownDevelopAt | skrypt/edytor | nie | brak getterów developStreets / upgradeBuildings (tylko position), a fabryka je wymaga |
| 36 | TownCustomDistributionWeights | skrypt/edytor | tak | townEntity:entity, levelToCapacityDistributionWeights:list<list<num>> |
| 37 | TownSetDevelopmentActive | skrypt/edytor | tak | townEntity:entity, developmentActive:bool |
| 38 | TownSetInitialLandUseCapacities | skrypt/edytor | tak | townEntity:entity, initialLandUseCapacities:list<int> |
| 39 | TownUpdateCargoNeeds | skrypt/edytor | tak | townEntity:entity, cargoNeeds:list<list<int>>, updateTownBuildings:bool |
| 40 | TownUpdateSize | skrypt/edytor | tak | townEntity:entity, landUseSizeFactors:list<num>, updateAllBuildings:bool |
| 41 | TownBuildingSetBlockedDevelopment | hipoteza UI | tak | townBuildingEntity:entity, blockedDevelopment:bool |
| 42 | VehicleBuy | W grze | tak | playerEntity:entity, depotEntity:entity, config:struct(TransportVehicleConfig) |
| 43 | VehicleReplace | hipoteza UI | tak | vehicleEntity:entity, config:struct(TransportVehicleConfig), applyPurchaseCost:bool — applyPurchaseCost kodowane, ale fabryka go nie przyjmuje: replay używa wartości domyślnej gry |
| 44 | VehicleReverse | hipoteza UI | tak | vehicleEntity:entity |
| 45 | VehicleSell | W grze | tak | vehicleEntities:list<entity> |
| 46 | VehicleSendToDepot | hipoteza UI | tak | vehicleEntity:entity, sellOnArrival:bool, jumpToDepotEntity:opt<entity> |
| 47 | VehicleSetLine | W grze | tak | vehicleEntity:entity, lineEntity:entity, stopIndex:int |
| 48 | VehicleSetManualDeparture | hipoteza UI | tak | entity:entity, manual:bool |
| 49 | VehicleSetModifiers | skrypt/edytor | tak | entity:entity, modifiers:struct(TransportVehicleModifiers) |
| 50 | VehicleSetStoppedByUser | hipoteza UI | tak | vehicleEntity:entity, userStopped:bool |
| 51 | VehicleTryToDepart | hipoteza UI | tak | vehicleEntity:entity |
| 52 | WorldBuildProposal | W grze | tak | proposal:struct(SimpleProposal), context:opt<struct(BuildContext)>, ignoreErrors:bool, playerInitiated:bool — TF3 build 40444 `RoadType` (`TRACK=0, STREET=1`), `BaseEdge.laneConfigs`/`distance`/`position0/1`/`edgeDecorations`, `ProposalNodeConfig` (`BaseNodeLaneConnectionAndEntity`), `Context.new()` defaults, Main-Thread `guiUpdate` replay, disjoint negative renumbering (`D-101`, `D-116`, `D-117`) |
| 53 | WorldChangeWind | skrypt/edytor | tak | emissionGridEntity:entity, wind:struct(Vec2f) |
| 54 | WorldReplaceTerrain | skrypt/edytor | nie | GameMap + BaseConfig.Terrain (edytor map) |
| 55 | WorldSetBulldozable | skrypt/edytor | tak | entity:entity, bulldozable:bool |
| 56 | ComponentExchange | debug | nie | dowolny komponent silnika (debug) |
| 57 | GamePerformSimulationSteps | debug | tak | amount:int |
| 58 | MaintenanceCostUpdate | debug | tak | maintenanceCostEntity:entity, amount:int, resetAccumulatedCost:bool |
| 59 | SimPersonSetState | debug | tak | entity:entity, simPersonState:int |
| 60 | SimPersonSetHappiness | debug | tak | entity:entity, happiness:num — fabryka bez sufiksu Cmd (tak w tealdef) |
| 61 | StockSetCargoAmount | debug | tak | stockListEntity:entity, stock:int, amount:int, cargoType:opt<str> |
| 62 | ClearLogbooks | debug | tak | towns:bool |

### Struktury

Konstruktor: `api.type.<ścieżka>`. `new(pola po kolei)` = fabryka z argumentami pozycyjnymi, `new() + przypisania` = pusty obiekt i przypisanie pól (hook `ctx.assign` w `replay`). Źródło: tealdef; ścieżki oznaczone **[DO WERYFIKACJI]** nie występują w tealdef `api.type` pod tą nazwą i trzeba je sprawdzić w grze.

| Struktura | Konstruktor | Tworzenie | Źródło | Pola |
| :--- | :--- | :--- | :--- | :--- |
| Vec2f | `api.type.Vec2f` | new(pola po kolei) | tealdef, nie sprawdzone w grze | x:num, y:num |
| Vec3f | `api.type.Vec3f` | new(pola po kolei) | tealdef, nie sprawdzone w grze | x:num, y:num, z:num |
| Date | `api.type.Date` | new(pola po kolei) | tealdef, nie sprawdzone w grze | year:int, month:int, day:int |
| StationTerminal | `api.type.StationTerminal` | new(pola po kolei) | tealdef, nie sprawdzone w grze | station:int, terminal:int |
| EdgeId | `api.type.EdgeId` | new(pola po kolei) | tealdef, nie sprawdzone w grze | entity:entity, index:int |
| EdgePos | `api.type.EdgePos` | new() + przypisania | tealdef, nie sprawdzone w grze | edgeId:struct(EdgeId), param:num |
| Waypoint | `api.type.Waypoint` | new() + przypisania | tealdef, nie sprawdzone w grze | edgePos:struct(EdgePos), pos:struct(Vec3f), tag:int |
| LoadConfig | `api.type.LoadConfig` | new() + przypisania | tealdef, nie sprawdzone w grze | loadConfigIndex:int, cargoTypeId:int |
| VehiclePart | `api.type.VehiclePart` | new() + przypisania | [DO WERYFIKACJI] | modelId:int, reversed:bool, compartment2loadConfig:list<struct(LoadConfig)>, color:struct(Vec3f) |
| TransportVehiclePart | `api.type.TransportVehiclePart` | new() + przypisania | tealdef, nie sprawdzone w grze | part:struct(VehiclePart), purchaseTime:int, maintenanceChange:num, maintenanceState:num, autoLoadConfig:list<bool> |
| TransportVehicleConfig | `api.type.TransportVehicleConfig` | new() + przypisania | tealdef, nie sprawdzone w grze | vehicles:list<struct(TransportVehiclePart)>, vehicleGroups:list<int>, muFileNames:list<str> |
| StopConfig | `api.type.Line.StopConfig` | new() + przypisania | [DO WERYFIKACJI] | load:list<bool>, maxLoad:list<num>, forceUnload:bool, destroyForConfigChange:bool, destroyForRefresh:bool |
| Stop | `api.type.Line.Stop` | new() + przypisania | [DO WERYFIKACJI] | stationGroup:entity, station:int, terminal:int, alternativeTerminals:list<struct(StationTerminal)>, loadMode:enum(LoadMode), minWaitingTime:num, maxWaitingTime:num, maxAdditionalWaitingTime:num, waypoints:list<struct(Waypoint)>, stopConfig:struct(StopConfig) |
| LineVehicleInfo | `api.type.LineVehicleInfo` | new() + przypisania | [DO WERYFIKACJI] | transportModes:flags(TransportMode) |
| Line | `api.type.Line` | new() + przypisania | tealdef, nie sprawdzone w grze | stops:list<struct(Stop)>, vehicleInfo:struct(LineVehicleInfo), customFilters:bool, reservationPriority:num |
| StockListModifiers | `api.type.StockList.Modifiers` | new() + przypisania | [DO WERYFIKACJI] | productivity:num |
| TransportVehicleModifiers | `api.type.TransportVehicle.Modifiers` | new() + przypisania | [DO WERYFIKACJI] | topSpeedScale:num, noiseScale:num, pollutionScale:num, comfortScale:num |
| EntityPair | `proposal.lua` | para klucz/wartość | [DO WERYFIKACJI] | key:entity, value:int |
| IdMapEntry | `proposal.lua` | wpis mapy list | [DO WERYFIKACJI] | key:entity, values:list<entity> |
| EdgeObjectRef | `proposal.lua` | `{entity, side}` | [DO WERYFIKACJI] | entity:entity, side:int |
| ProposalConstruction | `api.type.SimpleProposal.ConstructionEntity` | new() + przypisania | [DO WERYFIKACJI] | fileName:str, params:any, transf:list<num>, playerEntity:entity, name:str, setAsHeadquarterHack:bool |
| ProposalNodeComp | `api.type.BaseNode` | new() + przypisania | [DO WERYFIKACJI] | position:struct(Vec3f), doubleSlipSwitch:bool, trafficLightPreference:int |
| ProposalNode | `api.type.NodeAndEntity` | new() + przypisania | [DO WERYFIKACJI] | entity:entity, comp:struct(ProposalNodeComp) |
| ProposalEdgeComp | `api.type.BaseEdge` | new() + assign | TF3 40444 `api/tealdef` + probe | node0:entity, node1:entity, tangent0:struct(Vec3f), tangent1:struct(Vec3f), type:int, typeIndex:int, roadType:int, roadTemplate:str, roadStyle:str, roadDevelopmentLocked:bool, objects:list<struct(EdgeObjectRef)> |
| ProposalSegment | `api.type.SegmentAndEntity` | new() + assign | TF3 40444 `api/tealdef` + probe | entity:entity, type:int, comp:struct(ProposalEdgeComp), precedenceNode0:int, precedenceNode1:int, playerOwned:entity |
| ProposalEdgeObject | `api.type.SimpleStreetProposal.EdgeObject` | new() + przypisania | [DO WERYFIKACJI] | edgeEntity:entity, name:str, param:num, left:bool, playerEntity:entity, model:str |
| SimpleStreetProposal | `api.type.SimpleStreetProposal` | new() + przypisania + writeback | [DO WERYFIKACJI] | nodesToAdd:list<struct(ProposalNode)>, edgesToAdd:list<struct(ProposalSegment)>, nodesToRemove:list<entity>, edgesToRemove:list<entity>, edgeObjectsToAdd:list<struct(ProposalEdgeObject)>, edgeObjectsToRemove:list<entity>, nodeConfigsToAdd:list<any>, nodeConfigsToRemove:list<entity>, new2oldSegments:list<struct(IdMapEntry)>, old2newSegments:list<struct(IdMapEntry)>, new2oldNodes:list<struct(IdMapEntry)>, old2newNodes:list<struct(IdMapEntry)>, frozenNodes:list<int> |
| SimpleProposal | `api.type.SimpleProposal` | new() + przypisania | [DO WERYFIKACJI] | constructionsToAdd:list<struct(ProposalConstruction)>, constructionsToRemove:list<entity>, old2new:list<struct(EntityPair)>, old2newByRank:list<struct(EntityPair)>, streetProposal:opt<struct(SimpleStreetProposal)> |
| BuildContext | `api.type.Context` | new() + przypisania | [DO WERYFIKACJI] | player:entity, checkTerrainAlignment:bool, cleanupStreetGraph:bool, gatherBuildings:bool, gatherFields:bool |

### Enumy

| Enum | Ścieżka w `api.type` | Nazwy (kolejność = indeks na drucie) |
| :--- | :--- | :--- |
| LoadMode | `Line.LoadMode` **[DO WERYFIKACJI]** | LOAD_IF_AVAILABLE, FULL_LOAD_ANY, FULL_LOAD_ALL, LEGACY_UNLOAD_ONLY |
| TransportMode | `enum.TransportMode` | PERSON, CARGO, CAR, BUS, TRUCK, TRAM, ELECTRIC_TRAM, TRAIN, ELECTRIC_TRAIN, AIRCRAFT, SHIP, SMALL_AIRCRAFT, SMALL_SHIP, HELICOPTER, TRAM_TRACK, ELECTRIC_TRAM_TRACK |

## 6. Odczyt i odtwarzanie

**Odczyt (`encode`)**: `data` to obiekt z getterami komendy (userdata) albo zwykła tabela. Nazwy getterów w rejestrze Lua gry bywają inne niż w tealdef, dlatego pole ma listę aliasów sprawdzanych po kolei: `LineCreate.player` czytane z `playerOwned` (komponent `Engine.Component.PlayerOwned`, wartość w `.player`), `name` i `color` z komponentów (`.name`, `.color`), `ScriptingSendEvent.src` z `fileName`, `VehicleSell.vehicleEntities` z `vehicleEntity` (wektor), `GamePerformSimulationSteps.amount` z `speedup`, `SimPersonSetState.simPersonState` z `type`, `WorldSetBulldozable.bulldozable` z `value`. Nazwy getterów pochodzą z rejestru Lua gry (`command_layer_40444.md` §3); **[DO WERYFIKACJI]** każdy alias w grze.

`ctx` (opcjonalny): `api` (rozwiązywanie enumów i flag z wartości gry), `list_len(l)` i `list_get(l, i)` (`i` od 1) dla list LuaBridge, `max_len`. Domyślnie listy to tabele Lua. **[DO WERYFIKACJI]** w grze: indeksowanie list LuaBridge (0 czy 1), operator długości, dostęp do pól struktur przez getter (`safe_get` łapie wyjątek i traktuje go jak brak pola, więc brakujące pole kończy się błędem kodowania, nie wyjątkiem).

**Odtwarzanie (`replay`)**: `decode` -> `build_args` -> `api.cmd[.debug].make<Typ>Cmd(...)` -> `api.cmd.sendCommand(cmd)` (jeden argument, bez callbacku: `sendCommand` z callbackiem w stanie silnika kończy się błędem, `spike_40444.md`). Kolejność argumentów fabryki = kolejność pól, z wyjątkiem `VehicleReplace`: `args = {vehicleEntity, config}`, bo fabryka nie przyjmuje `applyPurchaseCost` (kodowane, ale odtwarzane z wartością domyślną gry). `opt` None przekazywane jako `nil` z zachowaną liczbą argumentów (`select('#')`). Błędy braku fabryki, konstruktora (`api.type.X.new`), wartości enuma, wyjątku fabryki lub `sendCommand` zwracane są jako `nil, opis` (nic nie jest wysłane przy błędzie budowy).

## 7. Do weryfikacji w grze

1. **Konstruktory** `api.type.Line.Stop`, `Line.StopConfig`, `VehiclePart`, `LineVehicleInfo`, `StockList.Modifiers`, `TransportVehicle.Modifiers` (ścieżka, `new()`, możliwość przypisania pól).
2. **Enumy** `api.type.Line.LoadMode.*` i `api.type.enum.TransportMode.*`: ścieżka i porównywalność wartości z getterem (`enum_name` porównuje przez `==`), reprezentacja `flags` jako tabeli `{[wartość enuma]=bool}`.
3. **Listy LuaBridge**: indeksowanie, długość, iteracja, możliwość utworzenia i przypisania listy przy odtwarzaniu (`build` zwraca tabele Lua; czy fabryki `make*Cmd` je przyjmują dla `std::vector`).
4. **Aliasy getterów** (§6) i kształt komponentów w `LineCreate` (`name`, `color`, `playerOwned`).
5. **Fabryki**: sygnatura i kolejność argumentów każdej z 52 obsługiwanych (tealdef jest jedynym źródłem poza `LineCreate`); `VehicleReplace` bez `applyPurchaseCost`.
6. **Zaobserwowane typy**: powtórzyć przechwyt dla `plausible` (14, 20, 25, 41, 43, 44, 46, 48, 50, 51), żeby potwierdzić albo skreślić hipotezę.
7. **`ScriptingSendEvent.param`** (`any`): rzeczywisty typ gettera (tabela Lua, userdata, wartość prosta) i czy iteracja `pairs()` na nim jest możliwa.
8. **Zakres liczb**: `int` w grze bywa 64-bitowy (np. `timeStamp`, `purchaseTime`); wartości `> 2^53` zostaną odrzucone przy kodowaniu (jawny błąd, nie utrata precyzji).
9. **Determinizm odtwarzania**: u obu klientów `replay` tego samego ładunku w tym samym ticku daje ten sam stan (wymaga dwóch instancji; w testach jednostkowych sprawdzone tylko na atrapie `api`).
10. **Samotest `wire.selftest()`** w stanie Lua gry (`math.frexp`, `math.ldexp`, arytmetyka na doublach); niepowodzenie = fail-closed.
11. **`WorldBuildProposal` (typ 52) i `mf3_build_capture`**: nazwy zdarzeń `guiHandleEventScript` (`builder.proposalPrepareForApply`, `builder.proposalCreate`, `builder.proposalApply`), `errorState.critical`, ścieżki konstruktorów `api.type.SimpleProposal*` / `NodeAndEntity` / `SegmentAndEntity` / `Context`, zapis powrotny copy-on-read (`sp.streetProposal = ssp`, `ne.comp = comp`, `se.comp = comp`) oraz `playerEntity == -1` **[DO WERYFIKACJI]**.

## 8. Testy

`lua5.2 tests/lua/run.lua` (z katalogu głównego repo; kod wyjścia 1 przy porażce; CI: job `lua-tests`).

| Plik | Zakres |
| :--- | :--- |
| `test_wire.lua` | prymitywy, wektory f64 z Pythona (bity i `%.17g`), NaN, granice całkowitych, limity napisów i `count` |
| `test_schema.lua` | spójność schematu (63 typy, 52 obsługiwanych, klasy, `args`, odwołania, cykle), odcisk i jego przypięta wartość |
| `test_codec.lua` | wektory bajtowe, round-trip każdego obsługiwanego typu na losowych danych, kanoniczność, aliasy getterów, `any`, limity, błędy dekodera, `ctx.api` i listy 0-indeksowane |
| `test_proposal.lua` | `WorldBuildProposal` (typ 52): `SimpleProposal`, normalizacja natywnego `Proposal`, pułapki TF3 (copy-on-read, `playerEntity == -1`, seed, nazwa), czysty `terrain`, limity/sortowanie map, `mf3_build_capture` i benchmark |
| `test_replay.lua` | atrapa `api.cmd`/`api.type` (`tests/lua/mock_api.lua`): właściwa fabryka (także `debug`), argumenty, kolejność, `opt`, brak fabryki/konstruktora/enuma, wyjątki |
| `test_fuzz.lua` | każdy prefiks jest błędem, mutacje (zmiana, usunięcie, wstawienie, 0xFF) nie rzucają, losowe bajty, fałszywe `count`/`len`, `any` głębokie i szerokie |

Atrapa `api` implementuje tylko to, co kodek wywołuje, na podstawie tealdef, więc zielone testy nie dowodzą zgodności z grą (§7).

## 9. Tree mode of type 52 (D-113, `build_wire=1`)

The text of this section is English (repository rule, `AGENTS.md` §6); the rest of the file is still Polish.

`WorldBuildProposal` can be sent as a complete reflective dump instead of the schema fields of section 2. The schema path stays the default and stays decodable; the receiving side tells the two apart without a switch.

Payload: `u8 CODEC_VERSION`, `u16 type 52` (the header `core/` validates), the 4 bytes `MF3T` (`schema.TREE_MAGIC`; in a schema payload the next 4 bytes are the count of `constructionsToAdd`, at most 64, so the magic never occurs there), then the tree body of `mod/mf3_codec/tree.lua`:

- `varint definition_count`, then `definition_count` times `varint id, varint byte_len, bytes` (session string dictionary);
- one value: tag `1` false, `2` true, `3` int (zigzag varint, `|v| < 2^52`, not `-0`), `4` f64 (8 raw bytes, canonical NaN), `5` string (`varint id`), `6` array (`varint n`, values), `7` map (`varint n`, then key and value; keys are ints ascending, then strings in byte order, strictly increasing, so equal trees give equal bytes).

Limits (every violation is an error, never an exception or a large allocation): depth 32, 400000 nodes, strings 4096 B, dictionary 262144 entries, `count` checked against the remaining bytes, whole payload `<= MAX_CMD_DATA`.

Dictionary: a sender message defines every string it uses that is not *committed*; `build_wire:commit(info)` marks the strings of a message as known and is called when the build was really executed (`builder.proposalApply` in `mf3_build_capture`). The receiver registry accepts definitions idempotently (last writer wins) and rejects a reference to an unknown id. A restarted receiver therefore fails loudly (`unknown dictionary id`) instead of building something wrong. State is per Lua VM (sender dictionary in the capturing VM, receiver registry in the replaying VM).

Sender: `reflect.dump` (member lists from `__members`, per-class cache of data members, methods and failing members, native maps only by `pairs`) -> validation with the existing extraction on the plain tree -> `tree` encoding. Receiver: `tree` decoding -> existing normalization (`proposal.normalize_command`, `validate_decoded`) -> unchanged `rebuild_args_staged`. The fingerprint (`schema.fingerprint()`) folds in the marker, so peers without the tree mode do not pair.

Measurements per build are logged (`MF3BRIDGE build wire apply:` / `build wire replay:`, see D-113). Tests: `tests/lua/test_build_wire.lua`.

Root-level extras of the tree, next to the command fields: `mf3refs` (entity references by description, D-119) and `mf3money = { costs = <finite number, |x| <= 1e13>, src = <string, at most 16 bytes> }` (the builder's cost, D-123, `mod/mf3_codec/money.lua`). Both are validated on decode; an invalid value fails the decode, a missing one is allowed. A replaying game with `build_costs=1` books the difference between its own cost and `mf3money.costs`. Tests: `tests/lua/test_money.lua`.

