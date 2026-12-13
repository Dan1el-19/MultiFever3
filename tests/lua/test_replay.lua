local schema = require("mf3_codec.schema")
local codec = require("mf3_codec.codec")
local samples = require("samples")
local mock = require("mock_api")

local function order_of(c)
  if c.args then return c.args end
  local o = {}
  for i, f in ipairs(c.fields) do o[i] = f.name end
  return o
end

return function(t)
  local test, eq = t.test, t.eq

  test("replay: każdy obsługiwany typ woła właściwą fabrykę z właściwymi argumentami", function()
    local rng = t.rng(4242)
    local count = 0
    for _, c in ipairs(schema.commands) do
      if not c.unsupported then
        for i = 1, 15 do
          local api = mock.new()
          local data, values = samples.make(t, rng, c)
          local bytes = codec.encode(c.id, data)
          local ok, name = codec.replay(api, bytes)
          t.truthy(ok, c.name .. " #" .. i .. ": " .. tostring(name))
          eq(name, c.name)
          eq(#api.made, 1, c.name .. ": liczba wywołań fabryki")
          eq(#api.sent, 1, c.name .. ": liczba wysłanych komend")
          eq(api.sent[1], api.made[1], c.name .. ": wysłano to, co zbudowała fabryka")
          local obj = api.made[1]
          eq(obj.__cmd, c.name)
          local order = order_of(c)
          eq(obj.args.n, #order, c.name .. ": liczba argumentów fabryki")
          if c.id == 52 then
            local sp = obj.args[1]
            eq(sp.__struct, "SimpleProposal")
            local re = codec.encode(52, {
              proposal = obj.args[1],
              context = obj.args[2],
              ignoreErrors = obj.args[3],
              playerInitiated = obj.args[4],
            }, { api = api })
            t.truthy(re, c.name .. ": re-encode po replay")
            local d_re = assert(codec.decode(re))
            eq(d_re.id, 52)
            local api2 = mock.new()
            local ok2, name2 = codec.replay(api2, re)
            t.truthy(ok2, name2)
            local obj2 = api2.made[1]
            local re2 = codec.encode(52, {
              proposal = obj2.args[1],
              context = obj2.args[2],
              ignoreErrors = obj2.args[3],
              playerInitiated = obj2.args[4],
            }, { api = api2 })
            eq(re2, re, c.name .. ": idempotent round-trip po replay")
          else
            for ai, fname in ipairs(order) do
              t.deep_eq(mock.flatten(api, obj.args[ai]), values[fname], c.name .. "." .. fname)
            end
          end
          count = count + 1
        end
      end
    end
    eq(count, 52 * 15)
  end)

  test("replay: kolejność argumentów LineCreate i VehicleReplace (args)", function()
    local api = mock.new()
    local line = { stops = {}, vehicleInfo = { transportModes = {} }, customFilters = false, reservationPriority = 0 }
    local b = codec.encode(24, {
      name = { name = "L1" }, color = { color = { x = 1, y = 0.5, z = 0 } }, playerOwned = { player = 9 }, line = line,
    })
    t.truthy(b)
    t.truthy(codec.replay(api, b))
    local a = api.made[1].args
    eq(a.n, 4)
    eq(a[1], "L1")
    t.deep_eq(mock.flatten(api, a[2]), { x = 1, y = 0.5, z = 0 })
    eq(a[3], 9)
    eq(mock.flatten(api, a[4]).customFilters, false)

    api = mock.new()
    b = codec.encode(43, {
      vehicleEntity = 5, applyPurchaseCost = true,
      config = { vehicles = {}, vehicleGroups = { 1, 2 }, muFileNames = { "a" } },
    })
    t.truthy(codec.replay(api, b))
    a = api.made[1].args
    eq(a.n, 2, "applyPurchaseCost nie trafia do fabryki")
    eq(a[1], 5)
    t.deep_eq(mock.flatten(api, a[2]), { vehicles = {}, vehicleGroups = { 1, 2 }, muFileNames = { "a" } })
  end)

  test("replay: opt None przekazywane jako nil z zachowaną liczbą argumentów", function()
    local api = mock.new()
    local b = codec.encode(46, { vehicleEntity = 3, sellOnArrival = false })
    t.truthy(codec.replay(api, b))
    local a = api.made[1].args
    eq(a.n, 3)
    eq(a[1], 3)
    eq(a[2], false)
    eq(a[3], nil)
    api = mock.new()
    b = codec.encode(46, { vehicleEntity = 3, sellOnArrival = true, jumpToDepotEntity = 77 })
    t.truthy(codec.replay(api, b))
    eq(api.made[1].args[3], 77)
  end)

  test("replay: komendy debug idą przez api.cmd.debug", function()
    local api = mock.new()
    t.truthy(api.cmd.debug.makeClearLogbooksCmd)
    t.truthy(api.cmd.makeClearLogbooksCmd == nil)
    t.truthy(codec.replay(api, codec.encode(62, { towns = true })))
    eq(api.made[1].__cmd, "ClearLogbooks")
    -- SimPersonSetHappiness: fabryka bez sufiksu Cmd
    t.truthy(api.cmd.debug.makeSimPersonSetHappiness)
    t.truthy(codec.replay(api, codec.encode(60, { entity = 1, happiness = 0.25 })))
    eq(api.made[2].__cmd, "SimPersonSetHappiness")
  end)

  test("replay: sendCommand dostaje dokładnie jeden argument (bez callbacku)", function()
    local api = mock.new()
    local nargs
    local orig = api.cmd.sendCommand
    api.cmd.sendCommand = function(...)
      nargs = select("#", ...)
      return orig(...)
    end
    t.truthy(codec.replay(api, codec.encode(17, { speedup = 4 })))
    eq(nargs, 1)
  end)

  test("replay: powtórne odtworzenie tego samego ładunku jest deterministyczne", function()
    local rng = t.rng(31337)
    local c = schema.by_name.LineUpdate
    local data = samples.make(t, rng, c)
    local bytes = codec.encode(c.id, data)
    local api1, api2 = mock.new(), mock.new()
    t.truthy(codec.replay(api1, bytes))
    t.truthy(codec.replay(api2, bytes))
    t.deep_eq(mock.flatten(api1, api1.made[1].args), mock.flatten(api2, api2.made[1].args))
  end)

  test("replay: błędy zwracane, nic nie wysyłane", function()
    local api = mock.new()
    local v = string.char(schema.CODEC_VERSION)
    local ok, err = codec.replay(api, v .. "\17\0") -- ucięty
    t.is_nil_err(ok, err)
    ok, err = codec.replay(api, v .. "\1\0") -- nieobsługiwany
    t.is_nil_err(ok, err, "nieobsługiwana")
    eq(#api.made, 0)
    eq(#api.sent, 0)

    -- brak fabryki
    api = mock.new()
    api.cmd.makeEntitySetNameCmd = nil
    ok, err = codec.replay(api, codec.encode(10, { entity = 1, name = "a", forceSameEntity = false }))
    t.is_nil_err(ok, err, "brak api.cmd.makeEntitySetNameCmd")
    eq(#api.sent, 0)

    -- brak fabryki debug
    api = mock.new()
    api.cmd.debug = nil
    ok, err = codec.replay(api, codec.encode(62, { towns = false }))
    t.is_nil_err(ok, err, "api.cmd.debug.makeClearLogbooksCmd")

    -- fabryka rzuca
    api = mock.new()
    api.cmd.makeVehicleReverseCmd = function() error("boom") end
    ok, err = codec.replay(api, codec.encode(44, { vehicleEntity = 1 }))
    t.is_nil_err(ok, err, "fabryka rzuciła błąd")
    t.truthy(err:find("boom", 1, true))

    -- sendCommand rzuca
    api = mock.new({ send_error = "nie teraz" })
    ok, err = codec.replay(api, codec.encode(44, { vehicleEntity = 1 }))
    t.is_nil_err(ok, err, "sendCommand rzucił błąd")
    t.truthy(err:find("nie teraz", 1, true))
  end)

  test("replay: brak konstruktora struktury (niezweryfikowane ścieżki) to błąd, nie wyjątek", function()
    local line = {
      stops = { {
        stationGroup = 1, station = 1, terminal = 0, alternativeTerminals = {}, loadMode = "LOAD_IF_AVAILABLE",
        minWaitingTime = 0, maxWaitingTime = 0, maxAdditionalWaitingTime = 0, waypoints = {},
        stopConfig = { load = {}, maxLoad = {}, forceUnload = false, destroyForConfigChange = false, destroyForRefresh = false },
      } },
      vehicleInfo = { transportModes = {} }, customFilters = false, reservationPriority = 0,
    }
    local bytes = codec.encode(26, { lineEntity = 2, line = line })
    t.truthy(bytes)
    for _, missing in ipairs({ "Line.Stop", "Line.StopConfig", "LineVehicleInfo", "Line" }) do
      local api = mock.new({ missing = { [missing] = true } })
      local ok, err = codec.replay(api, bytes)
      t.is_nil_err(ok, err, "brak api.type." .. missing)
      eq(#api.sent, 0)
    end
    local api = mock.new()
    t.truthy(codec.replay(api, bytes))
  end)

  test("replay: brak enuma w api.type to błąd", function()
    local api = mock.new()
    api.type.Line.LoadMode.FULL_LOAD_ANY = nil
    local line = {
      stops = { {
        stationGroup = 1, station = 1, terminal = 0, alternativeTerminals = {}, loadMode = "FULL_LOAD_ANY",
        minWaitingTime = 0, maxWaitingTime = 0, maxAdditionalWaitingTime = 0, waypoints = {},
        stopConfig = { load = {}, maxLoad = {}, forceUnload = false, destroyForConfigChange = false, destroyForRefresh = false },
      } },
      vehicleInfo = { transportModes = {} }, customFilters = false, reservationPriority = 0,
    }
    local ok, err = codec.replay(api, codec.encode(26, { lineEntity = 2, line = line }))
    t.is_nil_err(ok, err, "FULL_LOAD_ANY")
    api = mock.new()
    api.type.enum.TransportMode.BUS = nil
    ok, err = codec.replay(api, codec.encode(26, { lineEntity = 2, line = {
      stops = {}, vehicleInfo = { transportModes = {} }, customFilters = false, reservationPriority = 0 } }))
    t.is_nil_err(ok, err, "TransportMode.BUS")
  end)

  test("replay: ctx.assign obsługuje pola przypisywane (obiekty userdata)", function()
    local api = mock.new()
    local assigned = 0
    local bytes = codec.encode(26, { lineEntity = 1, line = {
      stops = {}, vehicleInfo = { transportModes = {} }, customFilters = true, reservationPriority = 2 } })
    local ok, err = codec.replay(api, bytes, { assign = function(obj, k, v) assigned = assigned + 1; obj[k] = v end })
    t.truthy(ok, err)
    t.truthy(assigned >= 4, "assign wywołane dla pól Line i LineVehicleInfo")
  end)

  test("replay: end-to-end mf3_replay with build_native_forms=true executes construction removal", function()
    local wire = require("mf3_codec.wire")
    local mf3_replay = require("mf3_bridge.content.mf3_replay")
    local api = mock.new({ native_api = true })
    local rm_calls = {}
    api.engine.util.proposal.createProposalRemove = function(entity, ctx)
      rm_calls[#rm_calls + 1] = { entity = entity, cleanupStreetGraph = ctx.cleanupStreetGraph }
      return { __struct = "Proposal", removed_entity = entity }
    end
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {},
        toRemove = { 77 },
        proposal = {
          addedNodes = {}, addedSegments = {},
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil,
      ignoreErrors = false,
      playerInitiated = true,
    }, { api = api }))
    local job_sent = false
    local diags, logs = {}, {}
    local native_stub = {
      ping = function() return { protocol = "bridge_v1" } end,
      poll_replay = function(role)
        if role == "gui" and not job_sent then
          job_sent = true
          return { job_id = 1, tick = 10, client_id = 0, client_seq = 1, company_id = 1, type_id = 52, data = bytes }
        end
        return nil
      end,
      ack_replay = function() return true end,
      begin_replay_scope = function() return true end,
      end_replay_scope = function() return true end,
      build_native_forms_enabled = function() return true end,
    }
    local replayer = assert(mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = native_stub,
      log = function(line) logs[#logs + 1] = line end,
      diag = function(line) diags[#diags + 1] = line end,
    }))
    local n, err = replayer.pump(api, "gui")
    eq(err, nil)
    eq(n, 1)
    eq(#rm_calls, 1)
    eq(rm_calls[1].entity, 77)
    eq(rm_calls[1].cleanupStreetGraph, false)
    eq(#api.sent, 1)
    eq(api.made[1].args[1].removed_entity, 77)
    local joined = table.concat(diags, "\n")
    t.truthy(joined:find("rm_tool=building_remove", 1, true), joined)

    -- Result callback also formats infos= when build_native_forms=true
    api.callbacks[1]({
      resultProposalData = {
        errorState = { critical = false, messages = {}, infos = { "Place on Land" } },
        entities = {},
      },
    }, false)
    joined = table.concat(diags, "\n")
    t.truthy(joined:find("infos=1 info=Place on Land", 1, true), joined)
  end)
end
