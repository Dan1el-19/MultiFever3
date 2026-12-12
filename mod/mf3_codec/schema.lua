-- mf3_codec.schema: opis typów komend TF3 (build 40444) dla kodeka.
--
-- Źródła (clean-room, AGENTS.md §1): oficjalne api/tealdef/api/cmd.d.tl i type.d.tl oraz
-- własna analiza docs/re_notes/command_layer_40444.md (indeksy wariantów, nazwy getterów
-- zarejestrowanych w Lua, offsety pól). Nic z MPFever / SwiftFever / FeverLink3.
--
-- Typ pola (spec):
--   "entity"  i32 (Engine.Entity)       "int"   i64 (|v| <= 2^53)     "num"  f64 (surowe bity)
--   "bool"    u8 0/1                    "str"   u32 len + bajty       "any"  znakowana wartość Lua
--   { "list", T }   u32 count + elementy        { "opt", T }   u8 0/1 + T
--   { "struct", N } pola struktury N po kolei   { "enum", N }  u8 indeks nazwy (kolejność z `enums`)
--   { "flags", N }  u32 maska bitowa po nazwach enuma N (mapa {Enum:boolean})
--
-- Pole komendy: nazwa kanoniczna (tealdef), opcjonalnie `get` (lista nazw getterów do
-- sprawdzenia po kolei, bo nazwy w rejestrze Lua gry bywają inne niż w tealdef) i `sub`
-- (pole zagnieżdżone po pobraniu, np. data.name.name dla Engine.Component.Name).
-- `args` komendy = kolejność pól przekazywanych do fabryki api.cmd.make*Cmd.
--
-- `unsupported` = typ jest w tabeli (stabilne id), ale kodek go nie koduje; powód w tekście.
-- `local_only` = (tylko z `unsupported`) typ NIE idzie siecią z założenia: każdy peer wykonuje
-- go lokalnie u siebie (natywna bramka daje mu LocalPassThrough, `game_bridge`, typ 13).
-- Nie wchodzi do odcisku schematu (nie zmienia formatu bajtów).

local M = {}

M.CODEC_VERSION = 4
-- Tree mode of type 52 (build_wire.lua, D-113): the payload keeps the usual header
-- (u8 CODEC_VERSION, u16 type id, which core/ validates) and continues with TREE_MAGIC instead of the
-- schema fields. The magic can never open a schema payload (there the next 4 bytes are the count of
-- constructionsToAdd, at most 64, i.e. low byte <= 64 and three zero bytes). Folded into the
-- fingerprint so both peers must agree that the tree mode exists; the schema format is unchanged.
M.TREE_MAGIC = "MF3T"
M.TREE_FORMAT = 1

-- ------------------------------------------------------------------- enumy

M.enums = {
  -- kolejność = kolejność w tealdef; zmiana kolejności łamie format (bump CODEC_VERSION)
  LoadMode = {
    path = "Line.LoadMode", -- api.type.Line.LoadMode.<NAZWA> [ścieżka do weryfikacji w grze]
    names = { "LOAD_IF_AVAILABLE", "FULL_LOAD_ANY", "FULL_LOAD_ALL", "LEGACY_UNLOAD_ONLY" },
  },
  RoadType = {
    path = "RoadType", -- [BIN] TF3 40444: TRACK = 0, STREET = 1
    names = { "TRACK", "STREET" },
  },
  TrafficLightPreference = {
    path = "enum.TrafficLightPreference", -- [BIN] TF3 40444: YES = 0, NO = 1, AUTO = 2
    names = { "YES", "NO", "AUTO" },
  },
  TransportMode = {
    path = "enum.TransportMode", -- api.type.enum.TransportMode.<NAZWA>
    names = {
      "PERSON", "CARGO", "CAR", "BUS", "TRUCK", "TRAM", "ELECTRIC_TRAM", "TRAIN",
      "ELECTRIC_TRAIN", "AIRCRAFT", "SHIP", "SMALL_AIRCRAFT", "SMALL_SHIP", "HELICOPTER",
      "TRAM_TRACK", "ELECTRIC_TRAM_TRACK",
    },
  },
}

-- ---------------------------------------------------------------- struktury
-- `ctor`: ścieżka w api.type; `new = "positional"`: api.type.X.new(pola po kolei),
-- inaczej X.new() i przypisanie pól. `verified = false`: ścieżka konstruktora nie jest
-- potwierdzona w tealdef (api.type) i wymaga sprawdzenia w grze.

local function L(t) return { "list", t } end
local function S(n) return { "struct", n } end
local function O(t) return { "opt", t } end

M.structs = {
  Vec2f = { ctor = "Vec2f", new = "positional", fields = { { "x", "num" }, { "y", "num" } } },
  Vec3f = { ctor = "Vec3f", new = "positional", fields = { { "x", "num" }, { "y", "num" }, { "z", "num" } } },
  Date = { ctor = "Date", new = "positional", fields = { { "year", "int" }, { "month", "int" }, { "day", "int" } } },
  StationTerminal = {
    ctor = "StationTerminal", new = "positional",
    fields = { { "station", "int" }, { "terminal", "int" } },
  },
  EdgeId = { ctor = "EdgeId", new = "positional", fields = { { "entity", "entity" }, { "index", "int" } } },
  EdgePos = { ctor = "EdgePos", fields = { { "edgeId", S("EdgeId") }, { "param", "num" } } },
  Waypoint = {
    ctor = "Waypoint",
    fields = { { "edgePos", S("EdgePos") }, { "pos", S("Vec3f") }, { "tag", "int" } },
  },
  LoadConfig = { ctor = "LoadConfig", fields = { { "loadConfigIndex", "int" }, { "cargoTypeId", "int" } } },
  VehiclePart = {
    ctor = "VehiclePart", verified = false,
    fields = {
      { "modelId", "int" }, { "reversed", "bool" },
      { "compartment2loadConfig", L(S("LoadConfig")) }, { "color", S("Vec3f") },
    },
  },
  TransportVehiclePart = {
    ctor = "TransportVehiclePart",
    fields = {
      { "part", S("VehiclePart") }, { "purchaseTime", "int" }, { "maintenanceChange", "num" },
      { "maintenanceState", "num" }, { "autoLoadConfig", L("bool") },
    },
  },
  TransportVehicleConfig = {
    ctor = "TransportVehicleConfig",
    fields = {
      { "vehicles", L(S("TransportVehiclePart")) }, { "vehicleGroups", L("int") },
      { "muFileNames", L("str") },
    },
  },
  StopConfig = {
    ctor = "Line.StopConfig", verified = false,
    fields = {
      { "load", L("bool") }, { "maxLoad", L("num") }, { "forceUnload", "bool" },
      { "destroyForConfigChange", "bool" }, { "destroyForRefresh", "bool" },
    },
  },
  Stop = {
    ctor = "Line.Stop", verified = false,
    fields = {
      { "stationGroup", "entity" }, { "station", "int" }, { "terminal", "int" },
      { "alternativeTerminals", L(S("StationTerminal")) }, { "loadMode", { "enum", "LoadMode" } },
      { "minWaitingTime", "num" }, { "maxWaitingTime", "num" }, { "maxAdditionalWaitingTime", "num" },
      { "waypoints", L(S("Waypoint")) }, { "stopConfig", S("StopConfig") },
    },
  },
  LineVehicleInfo = {
    ctor = "LineVehicleInfo", verified = false,
    fields = { { "transportModes", { "flags", "TransportMode" } } },
  },
  Line = {
    ctor = "Line",
    fields = {
      { "stops", L(S("Stop")) }, { "vehicleInfo", S("LineVehicleInfo") }, { "customFilters", "bool" },
      { "reservationPriority", "num" },
    },
  },
  StockListModifiers = {
    ctor = "StockList.Modifiers", verified = false,
    fields = { { "productivity", "num" } },
  },
  TransportVehicleModifiers = {
    ctor = "TransportVehicle.Modifiers", verified = false,
    fields = {
      { "topSpeedScale", "num" }, { "noiseScale", "num" }, { "pollutionScale", "num" },
      { "comfortScale", "num" },
    },
  },
  EntityPair = {
    ctor = "EntityPair", verified = false,
    fields = { { "key", "entity" }, { "value", "int" } },
  },
  IdMapEntry = {
    ctor = "IdMapEntry", verified = false,
    fields = { { "key", "entity" }, { "values", L("entity") } },
  },
  EdgeObjectRef = {
    ctor = "EdgeObjectRef", verified = false,
    fields = { { "entity", "entity" }, { "side", "int" } },
  },
  ProposalConstruction = {
    ctor = "SimpleProposal.ConstructionEntity", verified = false,
    fields = {
      { "fileName", "str" }, { "params", "any" }, { "transf", L("num") },
      { "playerEntity", "entity" }, { "name", "str" }, { "setAsHeadquarterHack", "bool" },
    },
  },
  ProposalNodeComp = {
    ctor = "BaseNode", verified = false,
    fields = {
      { "position", S("Vec3f") }, { "doubleSlipSwitch", "bool" }, { "trafficLightPreference", "int" },
    },
  },
  ProposalNode = {
    ctor = "NodeAndEntity", verified = false,
    fields = { { "entity", "entity" }, { "comp", S("ProposalNodeComp") } },
  },
  LaneConfig = {
    ctor = "LaneConfig", verified = false,
    fields = {
      { "speed", "num" },
      { "width", "num" },
      { "height", "num" },
      { "forward", "bool" },
      { "transportModes", { "flags", "TransportMode" } },
      { "offset", "num" },
    },
  },
  EdgeDecoration = {
    ctor = "EdgeDecoration", verified = false,
    fields = {
      { "id", "int" },
      { "flag", "bool" },
    },
  },
  ProposalEdgeComp = {
    ctor = "BaseEdge",
    fields = {
      { "node0", "entity" }, { "node1", "entity" },
      { "tangent0", S("Vec3f") }, { "tangent1", S("Vec3f") },
      { "type", "int" }, { "typeIndex", "int" },
      { "roadType", "int" }, { "roadTemplate", "str" }, { "roadStyle", "str" },
      { "roadDevelopmentLocked", "bool" },
      { "objects", L(S("EdgeObjectRef")) },
      { "position0", O(S("Vec3f")) },
      { "position1", O(S("Vec3f")) },
      { "distance", "num" },
      { "laneConfigs", L(S("LaneConfig")) },
      { "edgeDecorations", L(S("EdgeDecoration")) },
    },
  },
  ProposalSegment = {
    ctor = "SegmentAndEntity",
    fields = {
      { "entity", "entity" }, { "type", "int" },
      { "comp", S("ProposalEdgeComp") },
      { "precedenceNode0", "int" }, { "precedenceNode1", "int" },
      { "playerOwned", "entity" },
    },
  },
  ProposalEdgeObject = {
    ctor = "SimpleStreetProposal.EdgeObject", verified = false,
    fields = {
      { "edgeEntity", "entity" }, { "name", "str" }, { "param", "num" },
      { "left", "bool" }, { "playerEntity", "entity" }, { "model", "str" },
    },
  },
  LaneConnection = {
    ctor = "LaneConnection",
    fields = {
      { "segment0", "entity" },
      { "lane0", "int" },
      { "segment1", "entity" },
      { "lane1", "int" },
      { "withRoad", "bool" },
      { "withTram", "bool" },
    },
  },
  TrafficLightState = {
    ctor = "TrafficLightState", verified = false,
    fields = {
      { "lockedLanes", L("int") },
      { "duration", "num" },
      { "minDuration", "num" },
      { "canSkip", "bool" },
    },
  },
  TrafficLightConfig = {
    ctor = "TrafficLightConfig", verified = false,
    fields = {
      { "trafficLightType", "int" },
      { "states", L(S("TrafficLightState")) },
    },
  },
  BaseNodeConfig = {
    ctor = "BaseNodeConfig", verified = false,
    fields = {
      { "laneConnections", L(S("LaneConnection")) },
      { "crosswalks", L("entity") },
      { "trafficLightPreference", "int" },
      { "doubleSlipSwitch", "bool" },
      { "userModifiedLaneConnections", "bool" },
      { "userModifiedTrafficLightStates", "bool" },
      { "trafficLightConfig", O(S("TrafficLightConfig")) },
    },
  },
  ProposalNodeConfig = {
    ctor = "BaseNodeLaneConnectionAndEntity",
    fields = {
      { "entity", "entity" },
      { "comp", S("BaseNodeConfig") },
    },
  },
  SimpleStreetProposal = {
    ctor = "SimpleStreetProposal", verified = false,
    fields = {
      { "nodesToAdd", L(S("ProposalNode")) }, { "edgesToAdd", L(S("ProposalSegment")) },
      { "nodesToRemove", L("entity") }, { "edgesToRemove", L("entity") },
      { "edgeObjectsToAdd", L(S("ProposalEdgeObject")) }, { "edgeObjectsToRemove", L("entity") },
      { "nodeConfigsToAdd", L(S("ProposalNodeConfig")) }, { "nodeConfigsToRemove", L("entity") },
      { "new2oldSegments", L(S("IdMapEntry")) }, { "old2newSegments", L(S("IdMapEntry")) },
      { "new2oldNodes", L(S("IdMapEntry")) }, { "old2newNodes", L(S("IdMapEntry")) },
      { "frozenNodes", L("int") },
    },
  },
  SimpleProposal = {
    ctor = "SimpleProposal", verified = false,
    fields = {
      { "constructionsToAdd", L(S("ProposalConstruction")) },
      { "constructionsToRemove", L("entity") },
      { "old2new", L(S("EntityPair")) }, { "old2newByRank", L(S("EntityPair")) },
      { "streetProposal", O(S("SimpleStreetProposal")) },
    },
  },
  BuildContext = {
    ctor = "Context", verified = false,
    fields = {
      { "player", "entity" }, { "checkTerrainAlignment", "bool" },
      { "cleanupStreetGraph", "bool" }, { "gatherBuildings", "bool" },
      { "gatherFields", "bool" },
    },
  },
}

-- ------------------------------------------------------------------ komendy
-- kind: "observed"  = zaobserwowana w grze przechodząca przez CommandList::Add (docs/re_notes §1/§3)
--       "plausible" = akcja UI gracza wg semantyki (HIPOTEZA, nie zaobserwowana)
--       "script"    = wołana ze skryptów gry / edytora (nie przechodzi przez Add, nie wymaga sync)
--       "debug"     = api.cmd.debug.*
--       "native"    = poza kodekiem (osobna ścieżka lub brak fabryki)

local C = {}
M.commands = C

local function F(name, ty, o)
  local f = { name = name, type = ty }
  if o then
    f.get = o.get
    f.sub = o.sub
  end
  return f
end

local function cmd(id, name, maker, kind, fields, o)
  local c = { id = id, name = name, maker = maker, kind = kind, fields = fields or {} }
  if o then
    c.args = o.args
    c.debug = o.debug
    c.unsupported = o.unsupported
    c.local_only = o.local_only
    c.custom_proposal = o.custom_proposal
    c.note = o.note
  end
  C[#C + 1] = c
  return c
end

local E = "entity"

cmd(0, "AnimalSetState", "makeAnimalSetStateCmd", "script", {
  F("animalEntity", E), F("movementType", "int"), F("targetChangedElapsed", "num"),
  F("invalidTileElapsed", "num"), F("movementSpeed", "num"), F("angularSpeed", "num"),
})
cmd(1, "AnimalSpawnAt", "makeAnimalSpawnAtCmd", "script", nil, {
  unsupported = "dane mają modelId, fabryka wymaga fileName (brak potwierdzonego modelId -> nazwa)",
})
cmd(2, "CreateIndustryExtendProposal", "makeCreateIndustryExtendProposalCmd", "script", {
  F("extendConstruction", E), F("numTrySlots", "int"), F("numKeepSlots", "int"),
}, { note = "pola result* tylko wyjściowe, pomijane" })
cmd(3, "CustomEntityDestroy", "makeCustomEntityDestroyCmd", "script", { F("entity", E) })
cmd(4, "CustomEntityCreate", "makeCustomEntityCreateCmd", "script", { F("modelId", "int") })
cmd(5, "CustomEntityUpdateState", "makeCustomEntityUpdateStateCmd", "script", nil, {
  unsupported = "customState wymaga owijki ComponentCustomState (tabela Lua dowolnego kształtu)",
})
cmd(6, "CustomEntityUpdateTransformation", "makeCustomEntityUpdateTransformationCmd", "script", nil, {
  unsupported = "Mat4f: indeksowanie 0/1 niepotwierdzone",
})
cmd(7, "CustomVehicleCreateOrUpdate", "makeCustomVehicleCreateOrUpdateCmd", "script", nil, {
  unsupported = "MovePathAircraft (duża struktura), tylko skrypty",
})
cmd(8, "EntitySetColor", "makeEntitySetColorCmd", "script", { F("entity", E), F("color", S("Vec3f")) })
cmd(9, "EntitySetEmissions", "makeEntitySetEmissionsCmd", "script", {
  F("entity", E), F("noisePower", "num"), F("pollutionPower", "num"), F("radius", "num"),
  F("pollutionRadius", "num"),
})
cmd(10, "EntitySetName", "makeEntitySetNameCmd", "observed", {
  F("entity", E), F("name", "str"), F("forceSameEntity", "bool"),
})
cmd(11, "EntitySetPlayer", "makeEntitySetPlayerCmd", "script", { F("entity", E), F("playerEntity", E) })
cmd(12, "GameAddPlayer", "makeGameAddPlayerCmd", "script", { F("name", "str"), F("color", S("Vec3f")) })
cmd(13, "GameSave", nil, "native", nil, {
  unsupported = "brak fabryki make*Cmd; zapis robi host (resync), nie synchronizujemy komendą",
  local_only = true,
})
cmd(14, "GameSetCalendarSpeed", "makeGameSetCalendarSpeedCmd", "plausible", { F("millisPerDay", "int") })
cmd(15, "GameSetDate", "makeGameSetDateCmd", "script", { F("date", S("Date")) })
cmd(16, "GameSetCloudCoverage", "makeGameSetCloudCoverageCmd", "script", { F("cloudCoverage", "num") })
cmd(17, "GameSetSpeed", "makeGameSetSpeedCmd", "observed", { F("speedup", "int") }, {
  note = "w protokole mapowane na SIM_CONTROL_REQ, nie na CMD_SUBMIT; kodek je obsługuje dla pełności",
})
cmd(18, "GameSetTimeOfDay", "makeGameSetTimeOfDayCmd", "script", { F("timeOfDaySec", "int") })
cmd(19, "IndustrySetDespawnTime", "makeIndustrySetDespawnTimeCmd", "script", {
  F("entity", E), F("timeStamp", "int"),
})
cmd(20, "IndustrySetManualDevelopment", "makeIndustrySetManualDevelopmentCmd", "plausible", {
  F("entity", E), F("manual", "bool"),
})
cmd(21, "JournalBookAsset", "makeJournalBookAssetCmd", "script", nil, {
  unsupported = "JournalEntry bez opisu pól w tealdef",
})
cmd(22, "JournalClearAll", "makeJournalClearAllCmd", "script", {})
cmd(23, "JournalLogEntry", "makeJournalLogEntryCmd", "script", nil, {
  unsupported = "getter logEntries bez opisu elementów; tealdef (logName/value) niezgodny z rejestrem Lua",
})
cmd(24, "LineCreate", "makeLineCreateCmd", "observed", {
  F("name", "str", { sub = "name" }), -- data.name to Engine.Component.Name
  F("color", S("Vec3f"), { sub = "color" }), -- Engine.Component.Color
  F("player", E, { get = { "playerOwned" }, sub = "player" }), -- Engine.Component.PlayerOwned
  F("line", S("Line")),
}, { note = "fabryka (name, color, player, line); data trzyma komponenty, nie wartości" })
cmd(25, "LineDestroy", "makeLineDestroyCmd", "plausible", { F("lineEntity", E) })
cmd(26, "LineUpdate", "makeLineUpdateCmd", "observed", {
  F("lineEntity", E), F("line", S("Line")),
})
cmd(27, "ScriptingSendEvent", "makeScriptingSendEventCmd", "observed", {
  F("src", "str", { get = { "fileName" } }), F("id", "str"), F("name", "str"), F("param", "any"),
})
cmd(28, "StockListDiscardCargo", "makeStockListDiscardCargoCmd", "script", {
  F("stockListEntity", E), F("stockIds", L("int")), F("remainingTimeToDelivery", "num"),
})
cmd(29, "StockListSetModifiers", "makeStockListSetModifiersCmd", "script", {
  F("entity", E), F("modifiers", S("StockListModifiers")),
})
cmd(30, "StockListSetStocksCargoType", "makeStockListSetStocksCargoTypeCmd", "script", {
  F("stockListEntity", E), F("stockIds", L("int")), F("cargoType", { "opt", "int" }),
})
cmd(31, "TownAutoDetectConnections", "makeTownAutoDetectConnectionsCmd", "script", {
  F("townEntities", L(E)),
})
cmd(32, "TownConnectWithIndustries", "makeTownConnectWithIndustriesCmd", "script", {
  F("townEntities", L(E)), F("connections", L(L("int"))), F("keep", "bool"),
})
cmd(33, "TownCreate", "makeTownCreateCmd", "script", nil, {
  unsupported = "TownInfo (mapa LandUseType -> lista napisów); edytor/skrypty",
})
cmd(34, "TownDestroy", "makeTownDestroyCmd", "script", { F("townEntity", E) })
cmd(35, "TownDevelopAt", "makeTownDevelopAtCmd", "script", nil, {
  unsupported = "brak getterów developStreets / upgradeBuildings (tylko position), a fabryka je wymaga",
})
cmd(36, "TownCustomDistributionWeights", "makeTownCustomDistributionWeightsCmd", "script", {
  F("townEntity", E), F("levelToCapacityDistributionWeights", L(L("num"))),
})
cmd(37, "TownSetDevelopmentActive", "makeTownSetDevelopmentActiveCmd", "script", {
  F("townEntity", E), F("developmentActive", "bool"),
})
cmd(38, "TownSetInitialLandUseCapacities", "makeTownSetInitialLandUseCapacitiesCmd", "script", {
  F("townEntity", E), F("initialLandUseCapacities", L("int")),
})
cmd(39, "TownUpdateCargoNeeds", "makeTownUpdateCargoNeedsCmd", "script", {
  F("townEntity", E), F("cargoNeeds", L(L("int"))), F("updateTownBuildings", "bool"),
})
cmd(40, "TownUpdateSize", "makeTownUpdateSizeCmd", "script", {
  F("townEntity", E), F("landUseSizeFactors", L("num")), F("updateAllBuildings", "bool"),
})
cmd(41, "TownBuildingSetBlockedDevelopment", "makeTownBuildingSetBlockedDevelopmentCmd", "plausible", {
  F("townBuildingEntity", E), F("blockedDevelopment", "bool"),
})
cmd(42, "VehicleBuy", "makeVehicleBuyCmd", "observed", {
  F("playerEntity", E), F("depotEntity", E), F("config", S("TransportVehicleConfig")),
})
cmd(43, "VehicleReplace", "makeVehicleReplaceCmd", "plausible", {
  F("vehicleEntity", E), F("config", S("TransportVehicleConfig")), F("applyPurchaseCost", "bool"),
}, {
  args = { "vehicleEntity", "config" },
  note = "applyPurchaseCost kodowane, ale fabryka go nie przyjmuje: replay używa wartości domyślnej gry",
})
cmd(44, "VehicleReverse", "makeVehicleReverseCmd", "plausible", { F("vehicleEntity", E) })
cmd(45, "VehicleSell", "makeVehicleSellCmd", "observed", {
  -- tealdef: vehicleEntities; rejestr Lua gry (command_layer §3): vehicleEntity (wektor)
  F("vehicleEntities", L(E), { get = { "vehicleEntity", "vehicleEntities" } }),
})
cmd(46, "VehicleSendToDepot", "makeVehicleSendToDepotCmd", "plausible", {
  F("vehicleEntity", E), F("sellOnArrival", "bool"), F("jumpToDepotEntity", { "opt", E }),
})
cmd(47, "VehicleSetLine", "makeVehicleSetLineCmd", "observed", {
  F("vehicleEntity", E), F("lineEntity", E), F("stopIndex", "int"),
})
cmd(48, "VehicleSetManualDeparture", "makeVehicleSetManualDepartureCmd", "plausible", {
  F("entity", E), F("manual", "bool"),
})
cmd(49, "VehicleSetModifiers", "makeVehicleSetModifiersCmd", "script", {
  F("entity", E), F("modifiers", S("TransportVehicleModifiers")),
})
cmd(50, "VehicleSetStoppedByUser", "makeVehicleSetStoppedByUserCmd", "plausible", {
  F("vehicleEntity", E), F("userStopped", "bool"),
})
cmd(51, "VehicleTryToDepart", "makeVehicleTryToDepartCmd", "plausible", { F("vehicleEntity", E) })
cmd(52, "WorldBuildProposal", "makeWorldBuildProposalCmd", "observed", {
  F("proposal", S("SimpleProposal")),
  F("context", O(S("BuildContext"))),
  F("ignoreErrors", "bool"),
  F("playerInitiated", "bool"),
}, {
  custom_proposal = true,
  note = "streets and constructions via mf3_codec.proposal (TF3 40444 api/tealdef layout)",
})
cmd(53, "WorldChangeWind", "makeWorldChangeWindCmd", "script", {
  F("emissionGridEntity", E), F("wind", S("Vec2f")),
})
cmd(54, "WorldReplaceTerrain", "makeWorldReplaceTerrainCmd", "script", nil, {
  unsupported = "GameMap + BaseConfig.Terrain (edytor map)",
})
cmd(55, "WorldSetBulldozable", "makeWorldSetBulldozableCmd", "script", {
  F("entity", E), F("bulldozable", "bool", { get = { "value" } }),
})
cmd(56, "ComponentExchange", "makeComponentExchangeCmd", "debug", nil, {
  debug = true, unsupported = "dowolny komponent silnika (debug)",
})
cmd(57, "GamePerformSimulationSteps", "makeGamePerformSimulationStepsCmd", "debug", {
  F("amount", "int", { get = { "speedup", "amount" } }), -- rejestr Lua: speedup@0x0, tealdef: amount
}, { debug = true })
cmd(58, "MaintenanceCostUpdate", "makeMaintenanceCostUpdateCmd", "debug", {
  F("maintenanceCostEntity", E), F("amount", "int"), F("resetAccumulatedCost", "bool"),
}, { debug = true })
cmd(59, "SimPersonSetState", "makeSimPersonSetStateCmd", "debug", {
  F("entity", E), F("simPersonState", "int", { get = { "type" } }),
}, { debug = true })
cmd(60, "SimPersonSetHappiness", "makeSimPersonSetHappiness", "debug", {
  F("entity", E), F("happiness", "num"),
}, { debug = true, note = "fabryka bez sufiksu Cmd (tak w tealdef)" })
cmd(61, "StockSetCargoAmount", "makeStockSetCargoAmountCmd", "debug", {
  F("stockListEntity", E), F("stock", "int"), F("amount", "int"), F("cargoType", { "opt", "str" }),
}, { debug = true })
cmd(62, "ClearLogbooks", "makeClearLogbooksCmd", "debug", {
  F("towns", "bool"),
}, { debug = true })

M.by_id = {}
M.by_name = {}
for i = 1, #C do
  local c = C[i]
  assert(M.by_id[c.id] == nil, "duplikat id komendy " .. c.id)
  M.by_id[c.id] = c
  M.by_name[c.name] = c
end
M.MAX_ID = 62

--- Co sesja robi z typem komendy `id`:
---   "encode"      kodek koduje, komenda idzie siecią i jest odtwarzana u pozostałych,
---   "local"       typ bez kodera z założenia, wykonywany lokalnie u każdego peera (13),
---   "debug"       komendy debug (kodek je obsługuje, ale sesja ich nie wspiera),
---   "unsupported" kodek go nie koduje (reszta typów, `unsupported` podaje powód),
--- albo nil dla nieznanego id.
function M.disposition(id)
  local c = M.by_id[id]
  if not c then return nil end
  if c.unsupported then return c.local_only and "local" or "unsupported" end
  if c.debug then return "debug" end
  return "encode"
end

-- ------------------------------------------------------- odcisk schematu

local function spec_text(t)
  if type(t) == "string" then return t end
  return t[1] .. "<" .. spec_text(t[2]) .. ">"
end

--- Kanoniczny tekst całego formatu (enumy, struktury, komendy). Zmiana = zmiana odcisku.
function M.canonical_text()
  local out = { "v" .. M.CODEC_VERSION, "tree " .. M.TREE_MAGIC .. M.TREE_FORMAT }
  local names = {}
  for n in pairs(M.enums) do names[#names + 1] = n end
  table.sort(names)
  for _, n in ipairs(names) do
    out[#out + 1] = "enum " .. n .. "=" .. table.concat(M.enums[n].names, ",")
  end
  names = {}
  for n in pairs(M.structs) do names[#names + 1] = n end
  table.sort(names)
  for _, n in ipairs(names) do
    local parts = {}
    for _, f in ipairs(M.structs[n].fields) do parts[#parts + 1] = f[1] .. ":" .. spec_text(f[2]) end
    out[#out + 1] = "struct " .. n .. "{" .. table.concat(parts, ",") .. "}"
  end
  for _, c in ipairs(C) do
    local parts = {}
    for _, f in ipairs(c.fields) do parts[#parts + 1] = f.name .. ":" .. spec_text(f.type) end
    out[#out + 1] = c.id .. " " .. c.name .. (c.unsupported and " !" or "") .. "{" .. table.concat(parts, ",") .. "}"
  end
  return table.concat(out, "\n")
end

--- FNV-1a 32-bit (arytmetyka na doublach bez przepełnień 2^53).
function M.fingerprint()
  local h = 2166136261
  local text = M.canonical_text()
  for i = 1, #text do
    local b = text:byte(i)
    -- xor bajtu z najniższym bajtem h
    local low = h % 256
    local x = 0
    local bit = 1
    local a, c = low, b
    for _ = 1, 8 do
      if (a % 2) ~= (c % 2) then x = x + bit end
      a = (a - a % 2) / 2
      c = (c - c % 2) / 2
      bit = bit * 2
    end
    h = h - low + x
    -- h * 16777619 mod 2^32, 16777619 = 2^24 + 403
    h = ((h % 256) * 16777216 + h * 403) % 4294967296
  end
  return h
end

return M
