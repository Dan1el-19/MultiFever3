local wire = require("mf3_codec.wire")
local schema = require("mf3_codec.schema")
local codec = require("mf3_codec.codec")
local samples = require("samples")
local mock = require("mock_api")

local function supported()
  local out = {}
  for _, c in ipairs(schema.commands) do
    if not c.unsupported then out[#out + 1] = c end
  end
  return out
end

return function(t)
  local test, eq = t.test, t.eq

  test("wektor bajtowy: EntitySetName", function()
    local b = codec.encode(10, { entity = 5, name = "ab", forceSameEntity = true })
    eq(t.hex(b), "04" .. "0A00" .. "05000000" .. "02000000" .. "6162" .. "01")
    local d = codec.decode(b)
    eq(d.name, "EntitySetName")
    eq(d.kind, "observed")
    t.deep_eq(d.values, { entity = 5, name = "ab", forceSameEntity = true })
  end)

  test("wektor bajtowy: GameSetSpeed (i64) i pusty JournalClearAll", function()
    eq(t.hex(codec.encode(17, { speedup = 2 })), "04" .. "1100" .. "0200000000000000")
    eq(t.hex(codec.encode(22, {})), "04" .. "1600")
  end)

  test("round-trip: każdy obsługiwany typ, 40 losowych próbek", function()
    local rng = t.rng(12345)
    for _, c in ipairs(supported()) do
      for i = 1, 40 do
        local data, values = samples.make(t, rng, c)
        local bytes, err = codec.encode(c.id, data)
        t.truthy(bytes, c.name .. " #" .. i .. ": " .. tostring(err))
        local d, derr = codec.decode(bytes)
        t.truthy(d, c.name .. " #" .. i .. " decode: " .. tostring(derr))
        eq(d.id, c.id)
        eq(d.name, c.name)
        t.deep_eq(d.values, values, c.name .. " #" .. i)
      end
    end
  end)

  test("kanoniczność: encode(decode(x)) == x dla każdego obsługiwanego typu", function()
    local rng = t.rng(777)
    for _, c in ipairs(supported()) do
      for i = 1, 20 do
        local data = samples.make(t, rng, c)
        local b1 = codec.encode(c.id, data)
        local d = codec.decode(b1)
        local b2 = codec.encode(c.id, samples.data_from_values(c, d.values))
        eq(t.hex(b2), t.hex(b1), c.name .. " #" .. i)
      end
    end
  end)

  test("aliasy getterów: każda nazwa z `get` daje ten sam ładunek", function()
    local rng = t.rng(99)
    local checked = 0
    for _, c in ipairs(supported()) do
      local maxalias = 1
      for _, f in ipairs(c.fields) do
        if f.get and #f.get > maxalias then maxalias = #f.get end
      end
      for alias = 2, maxalias do
        for _ = 1, 5 do
          local seed = rng.int(1, 1000000)
          local d1, v1 = samples.make(t, t.rng(seed), c, 1)
          local d2, v2 = samples.make(t, t.rng(seed), c, alias)
          t.deep_eq(v1, v2)
          eq(t.hex(codec.encode(c.id, d2)), t.hex(codec.encode(c.id, d1)), c.name .. " alias " .. alias)
          checked = checked + 1
        end
      end
    end
    t.truthy(checked > 0, "żaden typ nie ma aliasów?")
  end)

  test("kolejność kluczy tabeli `any` nie wpływa na ładunek (ScriptingSendEvent)", function()
    local a = { fileName = "s", id = "i", name = "n", param = { zeta = 1, alfa = 2, [3.5] = true, 10, 20 } }
    local b = { fileName = "s", id = "i", name = "n", param = { 10, 20, alfa = 2, [3.5] = true, zeta = 1 } }
    eq(t.hex(codec.encode(27, a)), t.hex(codec.encode(27, b)))
    local d = codec.decode(codec.encode(27, a))
    t.deep_eq(d.values.param, { 10, 20, alfa = 2, zeta = 1, [3.5] = true })
  end)

  test("`any`: cykl, głębokość, nieobsługiwane typy i klucze", function()
    local cyc = {}
    cyc.self = cyc
    local b, err = codec.encode(27, { fileName = "", id = "", name = "", param = cyc })
    t.is_nil_err(b, err, "zbyt głęboka")
    b, err = codec.encode(27, { fileName = "", id = "", name = "", param = { f = function() end } })
    t.is_nil_err(b, err, "function")
    b, err = codec.encode(27, { fileName = "", id = "", name = "", param = { [true] = 1 } })
    t.is_nil_err(b, err, "klucz")
    local deep = 1
    for _ = 1, codec.MAX_ANY_DEPTH do deep = { deep } end -- 16 zagnieżdżonych tabel
    t.truthy(codec.encode(27, { fileName = "", id = "", name = "", param = deep }), "głębokość na granicy")
    deep = { deep }
    b, err = codec.encode(27, { fileName = "", id = "", name = "", param = deep })
    t.is_nil_err(b, err, "zbyt głęboka")
  end)

  test("decode: niekanoniczny NaN w `num` i `any` odrzucony, kanoniczny przyjęty", function()
    local v = string.char(schema.CODEC_VERSION)
    -- GameSetCloudCoverage (id 16): jedno pole num
    local ok = codec.decode(v .. "\16\0" .. t.unhex("000000000000F87F"))
    t.truthy(ok and ok.values.cloudCoverage ~= ok.values.cloudCoverage, "NaN kanoniczny")
    eq(t.hex(codec.encode(16, { cloudCoverage = 0 / 0 })), t.hex(v .. "\16\0" .. t.unhex("000000000000F87F")))
    eq(t.hex(codec.encode(16, { cloudCoverage = -(0 / 0) })), t.hex(v .. "\16\0" .. t.unhex("000000000000F87F")))
    for _, hex in ipairs({ "010000000000F87F", "000000000000F8FF", "010000000000F07F" }) do
      local d, err = codec.decode(v .. "\16\0" .. t.unhex(hex))
      t.is_nil_err(d, err, "niekanoniczny NaN")
    end
    -- ScriptingSendEvent.param (any, tag 3 = f64)
    local body = v .. "\27\0" .. string.rep("\0\0\0\0", 3) .. "\3" .. t.unhex("010000000000F87F")
    local d, err = codec.decode(body)
    t.is_nil_err(d, err, "niekanoniczny NaN")
  end)

  test("encode: błędy danych wejściowych", function()
    local b, err = codec.encode(10, { entity = 1.5, name = "x", forceSameEntity = false })
    t.is_nil_err(b, err, "EntitySetName.entity")
    b, err = codec.encode(10, { entity = 1, name = 7, forceSameEntity = false })
    t.is_nil_err(b, err, "EntitySetName.name")
    b, err = codec.encode(10, { entity = 1, name = "x" })
    t.is_nil_err(b, err, "forceSameEntity")
    b, err = codec.encode(10, { entity = 2 ^ 40, name = "x", forceSameEntity = false })
    t.is_nil_err(b, err, "entity")
    b, err = codec.encode(26, { lineEntity = 1 })
    t.is_nil_err(b, err, "LineUpdate.line")
    b, err = codec.encode(999, {})
    t.is_nil_err(b, err, "nieznany typ")
    b, err = codec.encode(31, { townEntities = 3 })
    t.is_nil_err(b, err, "townEntities")
  end)

  test("encode: nieobsługiwane typy zwracają błąd z powodem", function()
    for _, c in ipairs(schema.commands) do
      if c.unsupported then
        local b, err = codec.encode(c.id, {})
        t.is_nil_err(b, err, c.name)
        t.is_nil_err(b, err, "nieobsługiwana")
      end
    end
  end)

  test("encode/decode: typ 13 (zapis) jest lokalny, nie przesyłany; komunikat to mówi", function()
    local b, err = codec.encode(13, { fileName = "x", isAutosave = true })
    t.is_nil_err(b, err, "GameSave")
    t.is_nil_err(b, err, "lokalnie")
    -- typ 54 (nie lokalny) zachowuje dotychczasowy komunikat
    local b2, err2 = codec.encode(54, {})
    t.is_nil_err(b2, err2, "nieobsługiwana")
    eq(codec.disposition(13), "local")
    -- dekoder odrzuca ramkę typu 13 z tym samym powodem
    local v = string.char(schema.CODEC_VERSION)
    local d, derr = codec.decode(v .. "\13\0")
    t.is_nil_err(d, derr, "lokalnie")
  end)

  test("limit ładunku: ctx.max_len i MAX_CMD_DATA", function()
    local big = string.rep("x", 100)
    local b, err = codec.encode(10, { entity = 1, name = big, forceSameEntity = false }, { max_len = 50 })
    t.is_nil_err(b, err, "przekracza limit")
    local ok = codec.encode(10, { entity = 1, name = big, forceSameEntity = false })
    local d, derr = codec.decode(ok, { max_len = 50 })
    t.is_nil_err(d, derr, "przekracza limit")
    eq(codec.MAX_CMD_DATA, 512 * 1024)
    local huge = string.rep("y", codec.MAX_CMD_DATA)
    b, err = codec.encode(10, { entity = 1, name = huge, forceSameEntity = false })
    t.is_nil_err(b, err, "limit")
  end)

  test("decode: wersja, nieznany typ, nieobsługiwany typ, nadmiarowe bajty", function()
    local v = string.char(schema.CODEC_VERSION)
    local bad_v = string.char(schema.CODEC_VERSION + 1)
    local good = codec.encode(17, { speedup = 1 })
    local d, err = codec.decode(bad_v .. good:sub(2))
    t.is_nil_err(d, err, "wersja kodeka")
    d, err = codec.decode(v .. "\63\0")
    t.is_nil_err(d, err, "nieznany typ")
    d, err = codec.decode(v .. "\1\0") -- AnimalSpawnAt
    t.is_nil_err(d, err, "nieobsługiwana")
    d, err = codec.decode(good .. "\0")
    t.is_nil_err(d, err, "zbędnych bajtów")
    d, err = codec.decode("")
    t.truthy(d == nil and err)
    d, err = codec.decode(nil)
    t.is_nil_err(d, err, "nie jest napisem")
  end)

  test("decode: nieprawidłowe bool, opt, enum i flagi", function()
    -- EntitySetName z forceSameEntity = 2
    local b = codec.encode(10, { entity = 1, name = "", forceSameEntity = true })
    local d, err = codec.decode(b:sub(1, -2) .. "\2")
    t.is_nil_err(d, err, "bool")
    -- StockListSetStocksCargoType: opt = 2
    b = codec.encode(30, { stockListEntity = 1, stockIds = {}, cargoType = 3 })
    d, err = codec.decode(b:sub(1, 11) .. "\2" .. b:sub(13))
    t.is_nil_err(d, err, "opt")
  end)

  test("enumy i flagi: indeks poza zakresem i nieznane bity", function()
    local line = {
      stops = { { stationGroup = 1, station = 2, terminal = 0, alternativeTerminals = {}, loadMode = "FULL_LOAD_ANY",
                  minWaitingTime = 0, maxWaitingTime = 0, maxAdditionalWaitingTime = 0, waypoints = {},
                  stopConfig = { load = {}, maxLoad = {}, forceUnload = false, destroyForConfigChange = false,
                                 destroyForRefresh = false } } },
      vehicleInfo = { transportModes = { BUS = true, TRAM = true } },
      customFilters = false, reservationPriority = 0.5,
    }
    local bytes = codec.encode(26, { lineEntity = 7, line = line })
    t.truthy(bytes)
    local d = codec.decode(bytes)
    eq(d.values.line.stops[1].loadMode, "FULL_LOAD_ANY")
    t.deep_eq(d.values.line.vehicleInfo.transportModes.BUS, true)
    eq(d.values.line.vehicleInfo.transportModes.CAR, false)
    -- zepsuty indeks enuma: loadMode jest 1 bajtem po `alternativeTerminals` (u32 count = 0)
    local good_mode = string.char(1) -- FULL_LOAD_ANY
    local i = 1
    local found
    while true do
      local s = bytes:find(good_mode .. string.rep("\0", 24), i, true)
      if not s then break end
      found = s
      i = s + 1
    end
    t.truthy(found, "nie znaleziono bajtu enuma")
    local bad = bytes:sub(1, found - 1) .. "\200" .. bytes:sub(found + 1)
    local d2, err = codec.decode(bad)
    t.is_nil_err(d2, err, "poza zakresem")
    -- flagi: maska z bitem nieistniejącej nazwy (TransportMode ma 16 nazw)
    -- maska flag vehicleInfo leży tuż przed customFilters (1 B) i reservationPriority (8 B)
    local mask_pos = #bytes - 8 - 1 - 4 + 1
    local badmask = bytes:sub(1, mask_pos - 1) .. "\0\0\1\0" .. bytes:sub(mask_pos + 4) -- bit 16
    local d3, err3 = codec.decode(badmask)
    t.is_nil_err(d3, err3, "nieznane bity")
  end)

  test("ctx.api: enumy/flagi jako wartości z gry, listy przez list_len/list_get", function()
    local api = mock.new()
    local E = api.type.Line.LoadMode
    local TM = api.type.enum.TransportMode
    local zero_based = function(l) return l.__n end
    -- lista 0-indeksowana (jak LuaBridge), bez operatora #
    local function mklist(items)
      local l = { __n = #items }
      for i, v in ipairs(items) do l[i - 1] = v end
      return l
    end
    local ctx = { api = api, list_len = zero_based, list_get = function(l, i) return l[i - 1] end }
    local stop = {
      stationGroup = 3, station = 4, terminal = 1, alternativeTerminals = mklist({ { station = 9, terminal = 2 } }),
      loadMode = E.FULL_LOAD_ALL, minWaitingTime = 1, maxWaitingTime = 2, maxAdditionalWaitingTime = 3,
      waypoints = mklist({}),
      stopConfig = { load = mklist({ true, false }), maxLoad = mklist({ 0.5 }), forceUnload = true,
                     destroyForConfigChange = false, destroyForRefresh = true },
    }
    local line = {
      stops = mklist({ stop }), vehicleInfo = { transportModes = { [TM.TRAIN] = true, [TM.BUS] = false } },
      customFilters = true, reservationPriority = 1.5,
    }
    local bytes, err = codec.encode(26, { lineEntity = 11, line = line }, ctx)
    t.truthy(bytes, err)
    local d = codec.decode(bytes)
    eq(d.values.line.stops[1].loadMode, "FULL_LOAD_ALL")
    t.deep_eq(d.values.line.stops[1].alternativeTerminals, { { station = 9, terminal = 2 } })
    t.deep_eq(d.values.line.stops[1].stopConfig.load, { true, false })
    eq(d.values.line.vehicleInfo.transportModes.TRAIN, true)
    eq(d.values.line.vehicleInfo.transportModes.BUS, false)
    -- obca wartość enuma
    stop.loadMode = {} -- obca wartość, nie z api.type.Line.LoadMode
    local b2, e2 = codec.encode(26, { lineEntity = 1, line = line }, ctx)
    t.is_nil_err(b2, e2, "wartość enuma")
    -- brak api.type.Line.LoadMode
    local bare = { type = {}, cmd = {} }
    stop.loadMode = E.FULL_LOAD_ALL
    local b3, e3 = codec.encode(26, { lineEntity = 1, line = line }, { api = bare, list_len = zero_based, list_get = ctx.list_get })
    t.is_nil_err(b3, e3, "brak api.type.Line.LoadMode")
  end)

  test("describe_result: infos output is gated behind build_native_forms", function()
    local res = {
      resultProposalData = {
        costs = 250,
        errorState = {
          critical = false,
          messages = {},
          infos = { "Place on Land" },
        },
        entities = { 10, 11 },
      },
    }
    local s_default = codec.describe_result(res, true, "balance=100>50")
    eq(s_default:find("infos=", 1, true), nil)
    eq(s_default:find("info=", 1, true), nil)
    t.truthy(s_default:find("messages=0 entities=2", 1, true), s_default)

    local s_off = codec.describe_result(res, true, "balance=100>50", { build_native_forms = false })
    eq(s_off:find("infos=", 1, true), nil)
    eq(s_off:find("info=", 1, true), nil)

    local s_on = codec.describe_result(res, true, "balance=100>50", { build_native_forms = true })
    t.truthy(s_on:find("messages=0 infos=1 info=Place on Land entities=2", 1, true), s_on)
  end)

  test("replay: prop pre logs rm_tool when build_native_forms is true and omits it when false", function()
    local function run_removal(flag)
      local api = mock.new({ native_api = true })
      local bytes = assert(codec.encode(52, {
        proposal = {
          toAdd = {}, toRemove = {},
          proposal = {
            addedNodes = {}, addedSegments = {},
            removedNodes = {}, removedSegments = { 7 },
            edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
            nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          },
        },
        context = nil, ignoreErrors = false, playerInitiated = true,
      }, { api = api }))
      local diags = {}
      local ok, err = codec.replay(api, bytes, {
        tick = 42,
        build_native_forms = flag,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, err)
      return table.concat(diags, "\n")
    end

    local off_diag = run_removal(false)
    eq(off_diag:find("rm_tool=", 1, true), nil)
    local on_diag = run_removal(true)
    t.truthy(on_diag:find("MF3BRIDGE prop pre .*rm_tool=street_remove"), on_diag)
  end)
end
