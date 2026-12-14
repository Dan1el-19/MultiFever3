local codec = require("mf3_codec.codec")
local proposal = require("mf3_codec.proposal")
local build_wire = require("mf3_codec.build_wire")
local capture = require("mf3_bridge.content.mf3_build_capture")
local mock = require("mock_api")

local function make_transf(tx, ty, tz)
  return {
    1, 0, 0, 0,
    0, 1, 0, 0,
    0, 0, 1, 0,
    tx or 0, ty or 0, tz or 0, 1,
  }
end

local function make_rich_simple_cmd()
  return {
    proposal = {
      constructionsToAdd = {
        {
          fileName = "station/rail/CargoStation.con",
          params = { seed = 42, tracks = 2, catenary = true },
          transf = make_transf(120, 45, 12),
          playerEntity = 7,
          name = "StacjaTowarowa",
          setAsHeadquarterHack = false,
        },
        {
          fileName = "industry/bakery.con",
          params = { level = 1 },
          transf = make_transf(-30, 80, 10),
          playerEntity = -1,
          name = "",
          setAsHeadquarterHack = true,
        },
      },
      constructionsToRemove = { 101, 102 },
      old2new = {
        { key = 101, value = 201 },
        { key = 102, value = 202 },
      },
      old2newByRank = {
        { key = 1, value = 201 },
        { key = 2, value = 202 },
      },
      streetProposal = {
        nodesToAdd = {
          {
            entity = -1,
            comp = {
              position = { x = 10.5, y = 20.5, z = 0 },
              doubleSlipSwitch = false,
              trafficLightPreference = 0,
            },
          },
          {
            entity = -2,
            comp = {
              position = { x = 50.5, y = 20.5, z = 0 },
              doubleSlipSwitch = true,
              trafficLightPreference = 2,
            },
          },
        },
        edgesToAdd = {
          {
            entity = -3,
            type = 0,
            comp = {
              node0 = -1,
              node1 = -2,
              tangent0 = { x = 40, y = 0, z = 0 },
              tangent1 = { x = 40, y = 0, z = 0 },
              type = 0,
              typeIndex = 3,
              roadType = 1,
              roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
              roadStyle = "::/infrastructure/street/country/country_new_small.street",
              roadDevelopmentLocked = true,
              objects = { { entity = 900, side = 1 } },
              position0 = nil,
              position1 = nil,
              distance = 0,
              laneConfigs = {
                {
                  speed = 50,
                  width = 4,
                  height = 0.3,
                  forward = true,
                  transportModes = {
                    PERSON = false, CARGO = true, CAR = true, BUS = true, TRUCK = true,
                    TRAM = false, ELECTRIC_TRAM = false, TRAIN = false, ELECTRIC_TRAIN = false,
                    AIRCRAFT = false, SHIP = false, SMALL_AIRCRAFT = false, SMALL_SHIP = false,
                    HELICOPTER = false, TRAM_TRACK = false, ELECTRIC_TRAM_TRACK = false,
                  },
                  offset = 2,
                },
              },
              edgeDecorations = { { id = 17, flag = true } },
            },
            precedenceNode0 = 2,
            precedenceNode1 = 1,
            playerOwned = 7,
          },
        },
        nodesToRemove = { 11, 12 },
        edgesToRemove = { 21 },
        edgeObjectsToAdd = {
          {
            edgeEntity = -3,
            name = "signal_block",
            param = 0.5,
            left = false,
            playerEntity = 7,
            model = "railroad/signal.mdl",
          },
        },
        edgeObjectsToRemove = { 31 },
        nodeConfigsToAdd = {
          {
            entity = -1,
            comp = {
              laneConnections = {
                { segment0 = -3, lane0 = 0, segment1 = 21, lane1 = 1, withRoad = true, withTram = false },
              },
              crosswalks = { 12 },
              trafficLightPreference = 2,
              doubleSlipSwitch = false,
              userModifiedLaneConnections = true,
              userModifiedTrafficLightStates = false,
              trafficLightConfig = nil,
            },
          },
        },
        nodeConfigsToRemove = { 41 },
        new2oldSegments = { { key = -3, values = { 21 } } },
        old2newSegments = { { key = 21, values = { -3 } } },
        new2oldNodes = { { key = -1, values = { 11 } } },
        old2newNodes = { { key = 11, values = { -1 } } },
        frozenNodes = { 12 },
      },
    },
    context = {
      player = 7,
      checkTerrainAlignment = true,
      cleanupStreetGraph = true,
      gatherBuildings = false,
      gatherFields = true,
    },
    ignoreErrors = false,
    playerInitiated = true,
  }
end

return function(t)
  local test, eq = t.test, t.eq

  test("proposal: round-trip SimpleProposal i replay na mock_api", function()
    local orig = make_rich_simple_cmd()
    local bytes, err = codec.encode(52, orig)
    t.truthy(bytes, err)
    local d, derr = codec.decode(bytes)
    t.truthy(d, derr)
    eq(d.id, 52)
    eq(d.name, "WorldBuildProposal")
    eq(d.kind, "observed")
    t.deep_eq(d.values, orig)
    eq(codec.encode(52, d.values), bytes)

    local api = mock.new()
    -- "full_renum": every configuration is sent and the ids are renumbered (the layout asserted below)
    local args, aerr = codec.build_args(api, d, {
      tick = 77, variant = { name = "full_renum", nc = "full", ids = "renum" },
    })
    t.truthy(args, aerr)
    eq(args.n, 4)
    local sp = args[1]
    -- Sprawdzenie copy-on-read w mock_api: streetProposal i comp zostały zapisane z powrotem.
    -- Unified disjoint negative renumbering: edge -3 -> -1, nodes -1/-2 -> -2/-3.
    eq(sp.streetProposal.nodesToAdd[1].comp.position.x, 10.5)
    eq(sp.streetProposal.nodesToAdd[1].entity, -2)
    eq(sp.streetProposal.nodesToAdd[2].entity, -3)
    eq(sp.streetProposal.edgesToAdd[1].comp.node0, -2)
    eq(sp.streetProposal.edgesToAdd[1].comp.node1, -3)
    eq(sp.streetProposal.edgesToAdd[1].comp.roadTemplate, "::/infrastructure/street/country/country_new_small.street_template")
    eq(sp.streetProposal.edgesToAdd[1].comp.roadDevelopmentLocked, true)
    eq(sp.streetProposal.edgesToAdd[1].playerOwned.player, 7)
    eq(sp.streetProposal.edgeObjectsToAdd[1].model, "railroad/signal.mdl")
    eq(sp.streetProposal.edgesToAdd[1].entity, -1)
    eq(sp.streetProposal.edgeObjectsToAdd[1].edgeEntity, -1)
    eq(#sp.streetProposal.edgesToAdd[1].comp.laneConfigs, 1)
    eq(sp.streetProposal.nodeConfigsToAdd[1].comp.laneConnections[1].segment0, -1)
    -- Pułapki MPFever: playerEntity == -1 zachowane, brak seed -> tick*1000+i, brak nazwy -> basename.
    eq(sp.constructionsToAdd[1].params.seed, 42)
    eq(sp.constructionsToAdd[2].playerEntity, -1)
    eq(sp.constructionsToAdd[2].params.seed, 77 * 1000 + 2)
    eq(sp.constructionsToAdd[2].name, "bakery")
    eq(args[2].player, 7)
    -- Combined constructionsToAdd + streetProposal sets ignoreErrors=true, playerInitiated=false.
    eq(args[3], true)
    eq(args[4], false)

    local ok, rerr = codec.replay(api, bytes, { tick = 77 })
    t.truthy(ok, rerr)
  end)

  test("proposal: station_plan recognises the tool's form (frozen nodes, plain track template, stretch from the world)", function()
    local function values(frozen, touch)
      return { proposal = {
        constructionsToAdd = { { fileName = "x.con", frozenNodes = frozen, segmentsBefore = 1 } },
        constructionsToRemove = {},
        streetProposal = {
          nodesToAdd = { { entity = -1 }, { entity = -2 } },
          edgesToAdd = {
            { entity = -3, comp = { node0 = touch and 5085 or -1, node1 = -2,
              roadTemplate = "::/infrastructure/track/standard/standard.street_template" } },
            { entity = -4, comp = { node0 = -1, node1 = -2,
              roadTemplate = "::/infrastructure/track/standard/standard.street_template" } },
          },
          nodesToRemove = {}, edgesToRemove = {}, edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
        },
      } }
    end
    t.truthy(proposal.station_plan(values({ 0 }, true)), "frozen nodes and a stretch from an existing node")
    t.truthy(not proposal.station_plan(values({}, true)), "without frozen nodes the street part is the tool's own")
    t.truthy(not proposal.station_plan(values({ 0 }, false)), "a standalone construction has no stretch")
    -- a call after a build that did touch the world must not leak its filter result into a standalone one
    proposal.station_plan(values({ 0 }, true))
    t.truthy(not proposal.station_plan(values({ 0 }, false)), "no stale filter state")
  end)

  test("proposal: normalizacja natywnego Proposal (toAdd/toRemove/proposal) do identycznych bajtów", function()
    local ref = {
      proposal = {
        constructionsToAdd = {
          {
            fileName = "street/town_small.con",
            params = { seed = 9 },
            transf = make_transf(1, 2, 3),
            playerEntity = -1,
            name = "Ulica",
            setAsHeadquarterHack = false,
          },
        },
        constructionsToRemove = { 55 },
        old2new = { [55] = 88 },
        streetProposal = {
          nodesToAdd = {
            { entity = -1, position = { x = 1, y = 2, z = 3 }, doubleSlipSwitch = false, trafficLightPreference = 0 },
          },
          edgesToAdd = {
            {
              entity = -2,
              type = 0,
              comp = {
                node0 = -1,
                node1 = 9,
                tangent0 = { x = 10, y = 0, z = 0 },
                tangent1 = { x = 10, y = 0, z = 0 },
                type = 0,
                typeIndex = -1,
                roadType = 0,
                roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
                roadStyle = "::/infrastructure/street/country/country_new_small.street",
                roadDevelopmentLocked = false,
                objects = { { 700, 0 } },
              },
              precedenceNode0 = 2,
              precedenceNode1 = 2,
              playerOwned = { player = 16693 },
            },
          },
          nodesToRemove = { 5 },
          edgesToRemove = { 6 },
          edgeObjectsToAdd = { { segmentEntity = -2, name = "stop", param = 0.25, left = true, playerEntity = 2, model = "bus.mdl" } },
          edgeObjectsToRemove = { 7 },
          nodeConfigsToAdd = {
          {
            entity = -1,
            comp = {
              laneConnections = {
                { segment0 = -3, lane0 = 0, segment1 = 21, lane1 = 1, withRoad = true, withTram = false },
              },
              crosswalks = { 12 },
              trafficLightPreference = 2,
              doubleSlipSwitch = false,
              userModifiedLaneConnections = true,
              userModifiedTrafficLightStates = false,
              trafficLightConfig = nil,
            },
          },
        },
          nodeConfigsToRemove = { 8 },
          new2oldSegments = { [-2] = { 6 } },
          old2newSegments = { [6] = { -2 } },
          new2oldNodes = { [-1] = { 5 } },
          old2newNodes = { [5] = { -1 } },
          frozenNodes = { 5 },
        },
      },
      context = nil,
      ignoreErrors = true,
      playerInitiated = true,
    }

    local native_form = {
      proposal = {
        toAdd = {
          {
            fileName = "street/town_small.con",
            construction = { params = { seed = 9 } },
            transf = make_transf(1, 2, 3),
            playerEntity = -1,
            name = "Ulica",
          },
        },
        toRemove = { { entity = 55 } },
        old2new = { [55] = 88 },
        proposal = {
          addedNodes = ref.proposal.streetProposal.nodesToAdd,
          addedSegments = ref.proposal.streetProposal.edgesToAdd,
          removedNodes = { 5 },
          removedSegments = { 6 },
          edgeObjectsToAdd = ref.proposal.streetProposal.edgeObjectsToAdd,
          edgeObjectsToRemove = { 7 },
          nodeConfigsToAdd = ref.proposal.streetProposal.nodeConfigsToAdd,
          nodeConfigsToRemove = { 8 },
          new2oldSegments = { [-2] = { 6 } },
          old2newSegments = { [6] = { -2 } },
          new2oldNodes = { [-1] = { 5 } },
          old2newNodes = { [5] = { -1 } },
          frozenNodes = { 5 },
        },
      },
      context = nil,
      ignoreErrors = true,
      playerInitiated = true,
    }

    local b_ref, e1 = codec.encode(52, ref)
    local b_nat, e2 = codec.encode(52, native_form)
    t.truthy(b_ref, e1)
    t.truthy(b_nat, e2)
    eq(b_nat, b_ref)

    local d = codec.decode(b_nat)
    eq(#d.values.proposal.old2newByRank, 1)
    eq(d.values.proposal.old2newByRank[1].key, 1)
    eq(d.values.proposal.old2newByRank[1].value, 88)
  end)

  test("proposal: deterministyczne sortowanie map niezależnie od pairs()", function()
    local p1 = {
      proposal = {
        constructionsToAdd = {},
        constructionsToRemove = {},
        old2new = { [30] = 300, [5] = 50, [17] = 170 },
        streetProposal = {
          nodesToAdd = {},
          edgesToAdd = {},
          nodesToRemove = {},
          edgesToRemove = {},
          new2oldSegments = { [20] = { 2, 3 }, [-4] = { 1 }, [9] = { 7 } },
        },
      },
      withCostRep = false,
      ignoreErrors = false,
    }
    local p2 = {
      proposal = {
        constructionsToAdd = {},
        constructionsToRemove = {},
        old2new = { [5] = 50, [17] = 170, [30] = 300 },
        streetProposal = {
          nodesToAdd = {},
          edgesToAdd = {},
          nodesToRemove = {},
          edgesToRemove = {},
          new2oldSegments = { [9] = { 7 }, [20] = { 2, 3 }, [-4] = { 1 } },
        },
      },
      withCostRep = false,
      ignoreErrors = false,
    }
    local b1, e1 = codec.encode(52, p1)
    local b2, e2 = codec.encode(52, p2)
    t.truthy(b1, e1)
    t.truthy(b2, e2)
    eq(b1, b2)
  end)

  test("proposal: odrzuca czysty terrain oraz błędy limitów/kolejności w encode i decode", function()
    local terrain_only = {
      proposal = { terrain = { raise = true }, constructionsToAdd = {}, constructionsToRemove = {} },
      ignoreErrors = false,
      playerInitiated = true,
    }
    local bt, et = codec.encode(52, terrain_only)
    t.is_nil_err(bt, et, "terrain")

    -- Terrain + konstrukcja jest dozwolona (np. wyrównanie przy stacji).
    local terrain_with_con = {
      proposal = {
        terrain = { raise = true },
        constructionsToAdd = { { fileName = "a.con", params = {}, transf = {} } },
      },
      ignoreErrors = false,
      playerInitiated = true,
    }
    local btc, etc = codec.encode(52, terrain_with_con)
    t.truthy(btc, etc)

    -- Limit konstrukcji > max_constructions
    local too_many = { proposal = { constructionsToAdd = {} }, ignoreErrors = false, playerInitiated = true }
    for i = 1, proposal.LIMITS.max_constructions + 1 do
      too_many.proposal.constructionsToAdd[i] = { fileName = "c.con", params = {}, transf = {} }
    end
    local bm, em = codec.encode(52, too_many)
    t.is_nil_err(bm, em, "limit")

    -- Nieposortowane / duplikat klucza w decode (ochrona spójności z fuzz)
    local valid = make_rich_simple_cmd()
    local bad_sorted = make_rich_simple_cmd()
    bad_sorted.proposal.old2new = { { key = 200, value = 1 }, { key = 100, value = 2 } }
    local okv, errv = proposal.validate_decoded(bad_sorted)
    t.truthy(not okv and errv:find("rosnąć", 1, true))

    -- Nieskończony transf lub nie-tabela params odrzucone w validate_decoded
    local bad_tr = make_rich_simple_cmd()
    bad_tr.proposal.constructionsToAdd[1].transf[1] = 1 / 0
    local ok_tr, err_tr = proposal.validate_decoded(bad_tr)
    t.truthy(not ok_tr and err_tr)

    local bad_params = make_rich_simple_cmd()
    bad_params.proposal.constructionsToAdd[1].params = 123
    local ok_p, err_p = proposal.validate_decoded(bad_params)
    t.truthy(not ok_p and err_p)
  end)

  test("mf3_build_capture: Prepare vs Create, errorState.critical, budżet 8ms + cooldown, scope i Apply", function()
    local staged = {}
    local cleared = 0
    local in_replay = false
    local t_now = 10.0
    local logs = {}

    local cap = capture.new({
      codec = codec,
      native = {
        in_replay_scope = function() return in_replay end,
        stage_cmd = function(type_id, bytes)
          staged[#staged + 1] = { type_id = type_id, bytes = bytes }
          return true
        end,
        clear_stage = function() cleared = cleared + 1 end,
      },
      clock = function() return t_now end,
      log = function(msg) logs[#logs + 1] = msg end,
    })

    local street_prop = {
      streetProposal = {
        nodesToAdd = { { entity = -1, position = { x = 1, y = 2, z = 0 } } },
        edgesToAdd = {},
      },
    }
    local con_prop = {
      toAdd = { { fileName = "station.con", params = {}, transf = make_transf(0, 0, 0) } },
    }

    -- Krytyczny podgląd na Create pomijany i czyści poprzedni staged z create.
    local ok1, e1 = cap.handle_event("streetBuilder", "builder.proposalCreate", { street_prop })
    t.truthy(ok1, e1)
    eq(#staged, 1)
    eq(staged[1].type_id, 52)
    eq(cap.stats.staged_create, 1)

    local ok_crit, e_crit = cap.handle_event("streetBuilder", "builder.proposalCreate", {
      street_prop,
      { errorState = { critical = true } },
    })
    eq(ok_crit, false)
    eq(e_crit, "critical")
    eq(cleared, 1)
    eq(cap.stats.skipped_critical, 1)

    -- Narzędzie używające Prepare wycisza przyszłe proposalCreate dla tego tool_id.
    local ok_prep, e_prep = cap.handle_event("conBuilder", "builder.proposalPrepareForApply", { con_prop })
    t.truthy(ok_prep, e_prep)
    eq(cap.stats.staged_prepare, 1)
    local ok_sup, e_sup = cap.handle_event("conBuilder", "builder.proposalCreate", { con_prop })
    eq(ok_sup, false)
    eq(e_sup, "uses_prepare")

    -- Apply czyści bufor stage.
    local ok_app, e_app = cap.handle_event("conBuilder", "builder.proposalApply", {})
    eq(ok_app, true)
    eq(e_app, "applied")
    eq(cleared, 2)
    eq(cap.stats.cleared_apply, 1)

    -- Przekroczenie budżetu 8ms na proposalCreate aktywuje 1s cooldown.
    local slow_native = {
      in_replay_scope = function() return false end,
      stage_cmd = function(type_id, bytes)
        t_now = t_now + 0.012
        staged[#staged + 1] = { type_id = type_id, bytes = bytes }
        return true
      end,
      clear_stage = function() cleared = cleared + 1 end,
    }
    local cap_slow = capture.new({
      codec = codec,
      native = slow_native,
      clock = function() return t_now end,
      log = function(msg) logs[#logs + 1] = msg end,
    })
    t.truthy(cap_slow.handle_event("roadTool", "builder.proposalCreate", { street_prop }))
    eq(cap_slow.stats.skipped_slow_budget, 1)
    t_now = t_now + 0.2
    local ok_cd, e_cd = cap_slow.handle_event("roadTool", "builder.proposalCreate", { street_prop })
    eq(ok_cd, false)
    eq(e_cd, "cooldown")
    eq(cap_slow.stats.skipped_cooldown, 1)
    t_now = t_now + 1.0
    t.truthy(cap_slow.handle_event("roadTool", "builder.proposalCreate", { street_prop }))

    -- Wywołanie z wnętrza replay scope nie powinno ponownie buforować.
    in_replay = true
    local ok_rep, e_rep = cap.handle_event("streetBuilder", "builder.proposalCreate", { street_prop })
    eq(ok_rep, false)
    eq(e_rep, "in_replay_scope")
    eq(cap.stats.skipped_replay, 1)

    -- Gdy native.stage_cmd zgłasza bridge_absent, nie zlicza błędów kodowania.
    local cap_dormant = capture.new({
      codec = codec,
      native = {
        in_replay_scope = function() return false end,
        stage_cmd = function() return false, "bridge_absent" end,
        clear_stage = function() end,
      },
    })
    local ok_abs, e_abs = cap_dormant.handle_event("streetBuilder", "builder.proposalCreate", { street_prop })
    eq(ok_abs, false)
    eq(e_abs, "bridge_absent")
    eq(cap_dormant.stats.encode_errors, 0)
  end)

  test("mf3_build_capture: odmowa w podglądzie (build_preview_refuse) tylko w opisanych przypadkach", function()
    local good_prop = {
      toAdd = { { fileName = "a.con", params = {}, transf = make_transf(0, 0, 0) } },
    }
    local bad_prop = { -- kodek odrzuca: transf musi mieć 0 lub 16 liczb
      toAdd = { { fileName = "a.con", params = {}, transf = { 1, 2 } } },
    }
    local street_prop = {
      streetProposal = { nodesToAdd = { { entity = -1, position = { x = 1, y = 2, z = 0 } } }, edgesToAdd = {} },
    }
    local function make(state, stage_ok)
      local env = { state = state, staged = 0, cleared = 0, queries = 0, t = 100.0 }
      env.cap = capture.new({
        codec = codec,
        native = {
          in_replay_scope = function() return false end,
          stage_cmd = function()
            env.staged = env.staged + 1
            if stage_ok == false then return false, "ERR:stage:x" end
            return true
          end,
          clear_stage = function() env.cleared = env.cleared + 1 end,
          refuse_state = function()
            env.queries = env.queries + 1
            if env.state == nil then return nil, "bridge_absent" end
            return env.state
          end,
        },
        clock = function() return env.t end,
      })
      return env
    end
    local function ev(env, id, payload, extra)
      return env.cap.handle_event(id, "builder.proposalCreate", { payload, extra })
    end
    local function text_of(veto)
      for k in pairs(veto.errorMessages) do return k end
    end

    -- klucz wyłączony: nigdy odmowy, odpowiedź ostateczna (jedno zapytanie)
    local off = make({ enabled = false, session = "intercept" })
    local ok, err, veto = ev(off, "roadTool", bad_prop)
    eq(ok, false); t.truthy(err); eq(veto, nil)
    off.t = off.t + 1000
    eq(select(3, ev(off, "roadTool", bad_prop)), nil)
    eq(off.queries, 1)
    eq(off.cap.stats.refused_unsupported, 0)

    -- bridge nieobecny: bez odmowy, ponowna próba dopiero po REFUSE_ABSENT_RETRY_S
    local absent = make(nil)
    eq(select(3, ev(absent, "roadTool", bad_prop)), nil)
    eq(select(3, ev(absent, "roadTool", bad_prop)), nil)
    eq(absent.queries, 1)
    absent.t = absent.t + capture.REFUSE_ABSENT_RETRY_S + 0.1
    ev(absent, "roadTool", bad_prop)
    eq(absent.queries, 2)

    -- sesja nieaktywna (bez intercept): zły kształt nie jest odmawiany
    local inactive = make({ enabled = true, session = "inactive" })
    eq(select(3, ev(inactive, "roadTool", bad_prop)), nil)

    -- intercept: odmowa tylko dla kształtu odrzuconego przez kodek
    local on = make({ enabled = true, session = "intercept" })
    local ok_good, _, veto_good = ev(on, "roadTool", good_prop)
    t.truthy(ok_good); eq(veto_good, nil)
    local ok_bad, err_bad, veto_bad = ev(on, "roadTool", bad_prop)
    eq(ok_bad, false)
    t.truthy(err_bad)
    eq(type(veto_bad), "table")
    eq(veto_bad.skipRender, false)
    eq(text_of(veto_bad), capture.DEFAULT_MESSAGES.unsupported)
    eq(on.cap.stats.refused_unsupported, 1)
    t.truthy(on.cleared >= 1, "stary etap podglądu usunięty przy odmowie")
    -- pusty podgląd, krytyczny podgląd i błąd etapu (nie kodeka): bez odmowy
    eq(select(3, ev(on, "roadTool", {})), nil)
    eq(select(3, ev(on, "roadTool", bad_prop, { errorState = { critical = true } })), nil)
    local stage_fail = make({ enabled = true, session = "intercept" }, false)
    local okf, _, vf = ev(stage_fail, "roadTool", good_prop)
    eq(okf, false); eq(vf, nil)
    eq(on.cap.stats.refused_unsupported, 1)

    -- resync: odmowa dla każdego podglądu (także poprawnego i narzędzia z Prepare), własny tekst
    local rs = make({ enabled = true, session = "resync" })
    local okr, errr, vr = ev(rs, "roadTool", good_prop)
    eq(okr, false); eq(errr, "refused_resync")
    eq(text_of(vr), capture.DEFAULT_MESSAGES.resync)
    eq(rs.staged, 0, "w resyncu nic nie buforujemy")
    local _, errp, vp = ev(rs, "conBuilder", good_prop)
    eq(errp, "refused_resync")
    eq(type(vp), "table")
    rs.cap.handle_event("conTool", "builder.proposalPrepareForApply", { good_prop })
    local _, errq, vq = ev(rs, "conTool", good_prop)
    eq(errq, "uses_prepare")
    eq(type(vq), "table")
    eq(rs.cap.stats.refused_resync, 3)

    -- stan odświeża się po TTL: koniec resyncu = koniec odmowy
    rs.state = { enabled = true, session = "intercept" }
    rs.t = rs.t + capture.REFUSE_STATE_TTL_S + 0.01
    local oke, _, ve = ev(rs, "roadTool", good_prop)
    t.truthy(oke); eq(ve, nil)

    -- Apply i wnętrze replay scope: bez zmian, bez odmowy
    local okp, ep, vpp = on.cap.handle_event("roadTool", "builder.proposalApply", {})
    eq(okp, true); eq(ep, "applied"); eq(vpp, nil)
  end)

  test("benchmark: 200x encode+decode propozycji 16-węzłowej poniżej 2.0s (<8ms/iter) i mniejsze od tekstu Lua", function()
    local nodes, edges = {}, {}
    for i = 1, 16 do
      nodes[i] = {
        entity = -i,
        comp = {
          position = { x = i * 25.0, y = (i % 4) * 15.0, z = 0.0 },
          doubleSlipSwitch = (i % 2 == 0),
          trafficLightPreference = i % 3,
        },
      }
      edges[i] = {
        entity = -(100 + i),
        type = 0,
        comp = {
          node0 = -i,
          node1 = -(i == 16 and 1 or i + 1),
          tangent0 = { x = 25.0, y = 0.0, z = 0.0 },
          tangent1 = { x = 25.0, y = 0.0, z = 0.0 },
          type = 0,
          typeIndex = 2,
          roadType = 0,
          roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
          roadStyle = "::/infrastructure/street/country/country_new_small.street",
          roadDevelopmentLocked = false,
          objects = { { entity = 1000 + i, side = 0 } },
        },
        precedenceNode0 = 2,
        precedenceNode1 = 2,
        playerOwned = 1,
      }
    end
    local big = {
      proposal = {
        constructionsToAdd = {
          {
            fileName = "station/street/bus_hub.con",
            params = { seed = 100, lanes = 4, shelter = true, style = "modern" },
            transf = make_transf(400, -120, 14.5),
            playerEntity = 1,
            name = "DworzecGlowny",
            setAsHeadquarterHack = false,
          },
          {
            fileName = "depot/tram_depot.con",
            params = { seed = 200, bays = 2 },
            transf = make_transf(440, -120, 14.5),
            playerEntity = 1,
            name = "Zajezdnia",
            setAsHeadquarterHack = false,
          },
        },
        constructionsToRemove = {},
        old2new = {},
        old2newByRank = {},
        streetProposal = {
          nodesToAdd = nodes,
          edgesToAdd = edges,
          nodesToRemove = {},
          edgesToRemove = {},
          edgeObjectsToAdd = {},
          edgeObjectsToRemove = {},
          nodeConfigsToAdd = {
          {
            entity = -1,
            comp = {
              laneConnections = {
                { segment0 = -3, lane0 = 0, segment1 = 21, lane1 = 1, withRoad = true, withTram = false },
              },
              crosswalks = { 12 },
              trafficLightPreference = 2,
              doubleSlipSwitch = false,
              userModifiedLaneConnections = true,
              userModifiedTrafficLightStates = false,
              trafficLightConfig = nil,
            },
          },
        },
          nodeConfigsToRemove = {},
          new2oldSegments = {},
          old2newSegments = {},
          new2oldNodes = {},
          old2newNodes = {},
          frozenNodes = {},
        },
      },
      context = {
        player = 1,
        checkTerrainAlignment = true,
        cleanupStreetGraph = true,
        gatherBuildings = true,
        gatherFields = false,
      },
      ignoreErrors = false,
      playerInitiated = true,
    }

    local function serialize_lua_text(v)
      local tv = type(v)
      if tv == "string" then
        return string.format("%q", v)
      elseif tv == "number" or tv == "boolean" then
        return tostring(v)
      elseif tv ~= "table" then
        return "nil"
      end
      local parts = { "{" }
      for k, val in pairs(v) do
        local ks = type(k) == "string" and ("[" .. string.format("%q", k) .. "]=") or ("[" .. tostring(k) .. "]=")
        parts[#parts + 1] = ks .. serialize_lua_text(val) .. ","
      end
      parts[#parts + 1] = "}"
      return table.concat(parts)
    end

    local t0 = os.clock()
    local bytes
    for _ = 1, 200 do
      bytes = codec.encode(52, big)
      local d = codec.decode(bytes)
      if not d then error("decode failed in benchmark") end
    end
    local dt = os.clock() - t0
    t.truthy(bytes and #bytes > 0)
    -- Średnio poniżej 8 ms na (encode+decode) nawet w czystym Lua 5.2 (lokalnie ~2.5 ms).
    t.truthy(dt < 2.0, "200x encode+decode zbyt wolne: " .. tostring(dt) .. "s")

    local lua_text = serialize_lua_text(big)
    t.truthy(#bytes < #lua_text, "binarka (" .. #bytes .. " B) nie jest mniejsza od tekstu Lua (" .. #lua_text .. " B)")
  end)

  test("proposal: TF3 build 40444 road Proposal (v8_probe1 + api/tealdef) round-trip and strict userdata replay", function()
    local api = mock.new({ strict_tf3_userdata = true })
    local road_prop = {
      toAdd = {},
      toRemove = {},
      old2new = {},
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0.0, y = 0.0, z = 30.5 } } },
          { entity = -2, comp = { position = { x = 40.0, y = 0.0, z = 25.75 } } },
        },
        addedSegments = {
          {
            entity = -3,
            type = 0,
            comp = {
              node0 = -1,
              node1 = -2,
              tangent0 = { x = 40.0, y = 0.0, z = -4.75 },
              tangent1 = { x = 40.0, y = 0.0, z = -4.75 },
              type = api.type.enum.BaseEdgeType.NORMAL,
              typeIndex = -1,
              roadType = api.type.enum.RoadType.STREET,
              roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
              roadStyle = "::/infrastructure/street/country/country_new_small.street",
              roadDevelopmentLocked = false,
              objects = {},
            },
            streetEdge = {
              precedenceNode0 = api.type.enum.PrecedencePreference.AUTO,
              precedenceNode1 = api.type.enum.PrecedencePreference.AUTO,
            },
            playerOwned = { player = 16693 },
          },
        },
        removedNodes = {},
        removedSegments = {},
        edgeObjectsToAdd = {},
        edgeObjectsToRemove = {},
        nodeConfigsToAdd = {
          {
            entity = -1,
            comp = {
              laneConnections = {
                { segment0 = -3, lane0 = 0, segment1 = 21, lane1 = 1, withRoad = true, withTram = false },
              },
              crosswalks = { 12 },
              trafficLightPreference = 2,
              doubleSlipSwitch = false,
              userModifiedLaneConnections = true,
              userModifiedTrafficLightStates = false,
              trafficLightConfig = nil,
            },
          },
        },
        nodeConfigsToRemove = {},
      },
    }

    local bytes, enc_err = codec.encode(52, {
      proposal = road_prop,
      context = nil,
      ignoreErrors = false,
      playerInitiated = true,
    }, { api = api })
    t.truthy(bytes, enc_err)

    local dec, dec_err = codec.decode(bytes)
    t.truthy(dec, dec_err)
    local re_bytes, re_err = codec.encode(52, dec.values)
    t.truthy(re_bytes, re_err)
    eq(re_bytes, bytes, "bit-identical re-encode")

    local seg = dec.values.proposal.streetProposal.edgesToAdd[1]
    eq(seg.type, 0)
    eq(seg.comp.type, 0)
    eq(seg.comp.typeIndex, -1)
    eq(seg.comp.roadType, 1)
    eq(seg.comp.roadTemplate, "::/infrastructure/street/country/country_new_small.street_template")
    eq(seg.comp.roadStyle, "::/infrastructure/street/country/country_new_small.street")
    eq(seg.precedenceNode0, 2)
    eq(seg.precedenceNode1, 2)
    eq(seg.playerOwned, 16693)

    local ok, rerr = codec.replay(api, bytes, { tick = 10 })
    t.truthy(ok, rerr)
    eq(#api.made, 1)
    local made = api.made[1]
    eq(made.__cmd, "WorldBuildProposal")
    eq(made.args.n, 4)
    eq(made.args[2].player, 27060)
    eq(made.args[2].checkTerrainAlignment, true)
    eq(made.args[2].cleanupStreetGraph, false)
    eq(made.args[2].gatherBuildings, true)
    eq(made.args[2].gatherFields, true)
    eq(made.args[3], false) -- ignoreErrors
    eq(made.args[4], true)  -- playerInitiated
    local built_seg = made.args[1].streetProposal.edgesToAdd[1]
    eq(built_seg.entity, -1) -- renumbered from native -3 -> -1
    eq(built_seg.type, 0)
    eq(built_seg.comp.roadType, api.type.enum.RoadType.STREET)
    eq(#built_seg.comp.laneConfigs, 4) -- populated from streetTemplateRep
    eq(built_seg.comp.roadTemplate, "::/infrastructure/street/country/country_new_small.street_template")
    eq(built_seg.comp.roadStyle, "::/infrastructure/street/country/country_new_small.street")
    eq(built_seg.playerOwned.player, 16693)
    eq(built_seg.streetEdge.precedenceNode0, api.type.enum.PrecedencePreference.AUTO)
    eq(built_seg.streetEdge.precedenceNode1, api.type.enum.PrecedencePreference.AUTO)
  end)

  test("proposal: RoadType.TRACK=0 allows empty laneConfigs and preserves distance", function()
    local api = mock.new({ strict_tf3_userdata = true, player_entity = 12345 })
    local track_prop = {
      toAdd = {}, toRemove = {},
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
          { entity = -2, comp = { position = { x = 50, y = 0, z = 0 } } },
        },
        addedSegments = {
          {
            entity = -3,
            type = 1, -- TRACK
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 50, y = 0, z = 0 }, tangent1 = { x = 50, y = 0, z = 0 },
              type = api.type.enum.BaseEdgeType.NORMAL, typeIndex = -1,
              roadType = api.type.enum.RoadType.TRACK,
              roadTemplate = "::/infrastructure/track/standard.track_template",
              roadStyle = "::/infrastructure/track/standard.track",
              distance = 5,
              laneConfigs = {},
              edgeDecorations = { { id = 42, flag = false } },
              objects = {},
            },
          },
        },
        removedNodes = {}, removedSegments = {},
        edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
        nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
      },
    }
    local bytes = assert(codec.encode(52, {
      proposal = track_prop, context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local dec = assert(codec.decode(bytes))
    eq(dec.values.proposal.streetProposal.edgesToAdd[1].comp.roadType, 0)
    eq(dec.values.proposal.streetProposal.edgesToAdd[1].comp.distance, 5)
    local ok, err = codec.replay(api, bytes, { tick = 5 })
    t.truthy(ok, err)
    local seg = api.made[1].args[1].streetProposal.edgesToAdd[1]
    eq(seg.comp.roadType, api.type.enum.RoadType.TRACK)
    eq(seg.comp.distance, 5)
    eq(seg.comp.edgeDecorations[1][1], 42)
    eq(seg.comp.edgeDecorations[1][2], false)
    eq(api.made[1].args[2].player, 12345)
  end)

  test("proposal: transportModesWriteShift compensates Lua 5.2 lua_next shift and custom lanes beat template", function()
    local api = mock.new({
      strict_tf3_userdata = true,
      simulate_transport_modes_shift = true,
      disable_street_templates = true,
    })
    local road_prop = {
      toAdd = {}, toRemove = {},
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
          { entity = -2, comp = { position = { x = 30, y = 0, z = 0 } } },
        },
        addedSegments = {
          {
            entity = -3,
            type = 0,
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 30, y = 0, z = 0 }, tangent1 = { x = 30, y = 0, z = 0 },
              type = 0, typeIndex = -1,
              roadType = api.type.enum.RoadType.STREET,
              roadTemplate = "custom_tram_street.lua",
              objects = {},
              laneConfigs = {
                {
                  speed = 40, width = 3.5, height = 0.25, forward = true, offset = 2,
                  transportModes = { [0] = false, [3] = true, [5] = true }, -- BUS=3, TRAM=5
                },
              },
            },
          },
        },
        removedNodes = {}, removedSegments = {},
        edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
        nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
      },
    }
    local bytes = assert(codec.encode(52, {
      proposal = road_prop, context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local ok, err = codec.replay(api, bytes, { tick = 11 })
    t.truthy(ok, err)
    local built_lc = api.made[1].args[1].streetProposal.edgesToAdd[1].comp.laneConfigs[1]
    eq(built_lc.transportModes[2], false) -- NOT shifted left!
    eq(built_lc.transportModes[3], true)  -- BUS stays at bit 3
    eq(built_lc.transportModes[5], true)  -- TRAM stays at bit 5
    eq(built_lc.speed, 40)
  end)

  test("proposal: BaseNodeLaneConnectionAndEntity userdata, renumberStreet, and cfgGuard", function()
    local api = mock.new({
      strict_tf3_userdata = true,
      existing_node_configs = { [500] = true },
    })
    local function mk_ro_userdata(tbl)
      local u = {}
      setmetatable(u, { __index = function(_, k) return tbl[k] end })
      return u
    end
    local nc_ud = mk_ro_userdata({
      entity = 500,
      comp = mk_ro_userdata({
        laneConnections = {
          mk_ro_userdata({ segment0 = -3, lane0 = 0, segment1 = 800, lane1 = 1, withRoad = true, withTram = false }),
        },
        crosswalks = { 500 },
        trafficLightPreference = api.type.enum.TrafficLightPreference.YES,
        doubleSlipSwitch = false,
        userModifiedLaneConnections = true,
        userModifiedTrafficLightStates = false,
      }),
    })
    local prop = {
      toAdd = {}, toRemove = {},
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
          { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
        },
        addedSegments = {
          {
            entity = -3,
            type = 0,
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
              type = 0, typeIndex = -1,
              roadType = api.type.enum.RoadType.STREET,
              roadTemplate = "standard/town_small_new.lua",
              objects = { { -400000000, api.type.enum.EdgeObjectType.STOP_LEFT } },
            },
          },
        },
        removedNodes = {}, removedSegments = {},
        edgeObjectsToAdd = {
          {
            edgeEntity = -3, name = "bus_stop", param = 0.5,
            left = true, playerEntity = 27060, model = "street/bus_stop.mdl",
          },
        },
        edgeObjectsToRemove = {},
        nodeConfigsToAdd = { nc_ud },
        nodeConfigsToRemove = { 999 }, -- missing locally -> filtered by cfgGuard, 500 added!
      },
    }
    local bytes = assert(codec.encode(52, {
      proposal = prop, context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local ok, err = codec.replay(api, bytes, { tick = 12 })
    t.truthy(ok, err)
    local ssp = api.made[1].args[1].streetProposal
    eq(ssp.edgesToAdd[1].entity, -1)
    eq(ssp.edgeObjectsToAdd[1].edgeEntity, -1)
    eq(ssp.edgesToAdd[1].comp.objects[1][1], -400000000)
    eq(ssp.nodeConfigsToAdd[1].entity, 500)
    eq(ssp.nodeConfigsToAdd[1].comp.laneConnections[1].segment0, -1)
    eq(ssp.nodeConfigsToAdd[1].comp.trafficLightPreference, api.type.enum.TrafficLightPreference.YES)
    t.deep_eq(ssp.nodeConfigsToRemove, { 500 })
  end)

  test("proposal: fail-closed empty laneConfigs and per-stage + min_edge_probe diagnostics", function()
    local diags = {}
    local bare_api = mock.new({ strict_tf3_proposals = true, disable_street_templates = true })
    local bytes = assert(codec.encode(52, {
      proposal = {
        streetProposal = {
          nodesToAdd = {
            { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
            { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
          },
          edgesToAdd = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "missing_template.lua",
                objects = {}, laneConfigs = {},
              },
            },
          },
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }))
    local ok1, err1 = codec.replay(bare_api, bytes, {
      tick = 1, diag = function(line) diags[#diags + 1] = line end,
    })
    eq(ok1, nil)
    t.truthy(tostring(err1):find("laneConfigs", 1, true), tostring(err1))
    eq(#bare_api.made, 0)
    local function without_skips(list)
      local out = {}
      for _, l in ipairs(list) do
        if not l:find("MF3BRIDGE prop skip", 1, true) then out[#out + 1] = l end
      end
      return out
    end
    t.truthy(without_skips(diags)[1]:find("MF3BRIDGE prop stage_fail", 1, true), diags[1])

    -- Now simulate Unknown exception on full proposal while minimal 1-edge probe succeeds (not sent).
    local probe_diags = {}
    local good_api = mock.new({ strict_tf3_userdata = true })
    local orig_maker = good_api.cmd.makeWorldBuildProposalCmd
    local calls = 0
    good_api.cmd.makeWorldBuildProposalCmd = function(sp, ctx, ign, pi)
      calls = calls + 1
      if calls <= 4 then error("Unknown exception") end -- the script variants (the native ones need the native API)
      return orig_maker(sp, ctx, ign, pi)
    end
    local ok_bytes = assert(codec.encode(52, {
      proposal = {
        streetProposal = {
          nodesToAdd = {
            { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
            { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
          },
          edgesToAdd = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "standard/town_small_new.lua",
                objects = {},
              },
            },
          },
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }))
    local ok2, err2 = codec.replay(good_api, ok_bytes, {
      tick = 2, diag = function(line) probe_diags[#probe_diags + 1] = line end,
    })
    eq(ok2, nil)
    t.truthy(tostring(err2):find("Unknown exception", 1, true))
    eq(#good_api.sent, 0)
    eq(#good_api.made, 1) -- probe called maker once without sendCommand
    local joined = table.concat(without_skips(probe_diags), "\n")
    local function pos(needle, from)
      local i = joined:find(needle, from or 1, true)
      t.truthy(i, needle .. " missing in:\n" .. joined)
      return i
    end
    -- the engine removal does not apply to a road; every other variant is tried in order
    t.truthy(joined:find("var=engine_removal", 1, true) == nil, joined)
    local p1 = pos("prop pre")
    local p2 = pos("var=dropnew_renum", p1)
    local p3 = pos("prop factory_fail", p2)
    local p4 = pos("var=full_native", p3)
    local p5 = pos("var=dropnew_native", p4)
    local p6 = pos("var=nonc_renum", p5)
    pos("MF3BRIDGE prop min_edge_probe ok=true lc=4", p6)
  end)

  test("mf3_build_capture: builder.proposalApply ignores ReplayScope without clearing host stage", function()
    local in_scope = false
    local staged = 0
    local cleared = 0
    local cap = capture.new({
      api = mock.new(),
      codec = codec,
      native = {
        in_replay_scope = function() return in_scope end,
        stage_cmd = function() staged = staged + 1; return true end,
        clear_stage = function() cleared = cleared + 1; return true end,
      },
      read_refuse_state = function() return { session = "intercept", resyncing = false } end,
      clock = function() return 1.0 end,
      log = function() end,
    })
    in_scope = true
    local ok, reason = cap.handle_event("streetBuilder", "builder.proposalApply", {})
    eq(ok, true)
    eq(reason, "in_replay_scope")
    eq(cleared, 0)
    eq(cap.stats.skipped_replay, 1)
  end)

  test("proposal: 5-node 4-edge road keeps disjoint negative IDs (no CreateShapes pr.second collision)", function()
    local api = mock.new({ strict_tf3_proposals = true, strict_tf3_userdata = true })
    -- Reproduces the exact B3 failure shape from 36b154e: 5 added nodes, 4 added segments,
    -- 5 nodeConfigsToAdd, native shared negative IDs (-1..-9).
    local nodes, segs, ncs = {}, {}, {}
    for i = 1, 5 do
      nodes[i] = { entity = -i, comp = { position = { x = (i - 1) * 20, y = 0, z = 0 } } }
      local lcs = {}
      if i > 1 and i < 5 then
        lcs[1] = { segment0 = -(5 + i - 1), lane0 = 0, segment1 = -(5 + i), lane1 = 0, withRoad = true, withTram = false }
      end
      ncs[i] = {
        entity = -i,
        comp = {
          laneConnections = lcs,
          crosswalks = {},
          trafficLightPreference = api.type.enum.TrafficLightPreference.AUTO,
          doubleSlipSwitch = false,
          userModifiedLaneConnections = false,
          userModifiedTrafficLightStates = false,
        },
      }
    end
    for i = 1, 4 do
      segs[i] = {
        entity = -(5 + i),
        type = 0,
        comp = {
          node0 = -i,
          node1 = -(i + 1),
          tangent0 = { x = 20, y = 0, z = 0 },
          tangent1 = { x = 20, y = 0, z = 0 },
          type = 0,
          typeIndex = -1,
          roadType = api.type.enum.RoadType.STREET,
          roadTemplate = "standard/town_small_new.lua",
          objects = {},
        },
      }
    end
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {}, toRemove = {},
        proposal = {
          addedNodes = nodes,
          addedSegments = segs,
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = ncs, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local ok, err = codec.replay(api, bytes, { tick = 635 })
    t.truthy(ok, err)
    local ssp = api.made[1].args[1].streetProposal
    eq(#ssp.edgesToAdd, 4)
    eq(#ssp.nodesToAdd, 5)
    -- First variant: the configurations of the 5 new nodes are not sent (MPFever sends none either).
    eq(#ssp.nodeConfigsToAdd, 0)
    -- Edges take -1..-4; nodes take -5..-9 (strictly disjoint in CreateShapes boundingVolumes).
    local seen = {}
    for i = 1, 4 do
      eq(ssp.edgesToAdd[i].entity, -i)
      eq(ssp.edgesToAdd[i].comp.node0, -(4 + i))
      eq(ssp.edgesToAdd[i].comp.node1, -(4 + i + 1))
      seen[ssp.edgesToAdd[i].entity] = "edge"
    end
    for i = 1, 5 do
      eq(ssp.nodesToAdd[i].entity, -(4 + i))
      t.truthy(seen[ssp.nodesToAdd[i].entity] == nil, "node/edge entity collision")
    end

    -- The engine refuses the first two variants: the third one (no configurations, native ids) is sent.
    local calls, diags = 0, {}
    local orig_maker = api.cmd.makeWorldBuildProposalCmd
    api.cmd.makeWorldBuildProposalCmd = function(sp, c, ign, pi)
      calls = calls + 1
      if calls <= 1 then error("Unknown exception") end
      return orig_maker(sp, c, ign, pi)
    end
    local before = #api.made
    local ok2, err2 = codec.replay(api, bytes, { tick = 636, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok2, err2)
    eq(calls, 2)
    local ssp2 = api.made[before + 1].args[1].streetProposal
    -- "full_native": every configuration, ids exactly as the host's tool numbered them.
    eq(#ssp2.nodeConfigsToAdd, 5)
    eq(ssp2.nodesToAdd[1].entity, -1)
    eq(ssp2.nodeConfigsToAdd[2].entity, -2)
    eq(ssp2.nodeConfigsToAdd[2].comp.laneConnections[1].segment0, -6)
    eq(ssp2.edgesToAdd[1].entity, -6)
    local joined = table.concat(diags, "\n")
    t.truthy(joined:find("prop variant_ok var=full_native attempt=2", 1, true), joined)
    t.truthy(joined:find("ncs=0/5", 1, true), joined)

    -- The engine refuses the first three variants: the last one sends no configuration at all.
    local calls3, diags3 = 0, {}
    api.cmd.makeWorldBuildProposalCmd = function(sp, c, ign, pi)
      calls3 = calls3 + 1
      if calls3 <= 3 then error("Unknown exception") end
      return orig_maker(sp, c, ign, pi)
    end
    local before3 = #api.made
    local ok3, err3 = codec.replay(api, bytes, { tick = 637, diag = function(l) diags3[#diags3 + 1] = l end })
    t.truthy(ok3, err3)
    eq(calls3, 4)
    local ssp3 = api.made[before3 + 1].args[1].streetProposal
    eq(#ssp3.nodeConfigsToAdd, 0)
    eq(ssp3.nodesToAdd[1].entity, -5) -- renumbered like the first variant
    t.truthy(table.concat(diags3, "\n"):find("prop variant_ok var=nonc_renum attempt=4", 1, true), table.concat(diags3, "\n"))
  end)

  test("proposal: a pure removal is replayed with the engine's own removal proposal (D-121)", function()
    local api = mock.new({ native_api = true })
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {}, toRemove = { 900 },
        proposal = {
          addedNodes = {}, addedSegments = {},
          removedNodes = { 70 }, removedSegments = { 7, 8 },
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local diags = {}
    local ok, err = codec.replay(api, bytes, { tick = 700, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok, err)
    eq(#api.made, 1)
    eq(#api.removal_calls, 1)
    eq(api.removal_calls[1][1], 7)
    eq(api.removal_calls[1][2], 8)
    local args = api.made[1].args
    eq(args[1].__struct, "Proposal")
    eq(#args[1].proposal.removedSegments, 2)
    -- the captured construction removal is carried over
    eq(args[1].toRemove[1], 900)
    -- the bulldozer's defaults when no context travelled
    eq(args[2].cleanupStreetGraph, true)
    eq(args[2].gatherBuildings, false)
    eq(args[2].checkTerrainAlignment, false)
    eq(args[3], false)
    eq(args[4], true)
    t.truthy(table.concat(diags, "\n"):find("var=engine_removal", 1, true), table.concat(diags, "\n"))
    -- the engine's verdict is reported through the callback
    eq(#api.callbacks, 1)
    api.callbacks[1]({ resultProposalData = { errorState = { critical = false, messages = {} }, entities = { 1, 2 } } }, true)
    t.truthy(table.concat(diags, "\n"):find("prop result success=true balance=nil>nil critical=false messages=0 entities=2", 1, true),
      table.concat(diags, "\n"))
  end)

  test("proposal: without the engine API the removal falls through to the script variants", function()
    local api = mock.new({})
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
    local ok, err = codec.replay(api, bytes, { tick = 701, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok, err)
    local joined = table.concat(diags, "\n")
    t.truthy(joined:find("prop stage_fail", 1, true), joined)
    t.truthy(joined:find("var=dropnew_renum", 1, true), joined)
    eq(api.made[1].args[1].streetProposal.edgesToRemove[1], 7)
  end)

  test("proposal: a build that replaces existing segments goes straight to the native form (D-121, D-156)", function()
    local api = mock.new({
      native_api = true,
      engine_extra_segments = { 8 },
      engine_removed_nodes = { 70, 71 },
    })
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {}, toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
            { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
          },
          addedSegments = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = api.type.enum.RoadType.STREET,
                roadTemplate = "standard/town_small_new.lua", objects = {},
              },
            },
          },
          removedNodes = { 70 }, removedSegments = { 7 },
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = { checkTerrainAlignment = true, cleanupStreetGraph = true, gatherBuildings = true,
                  gatherFields = true, player = 27060 },
      ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local diags = {}
    local ok, err = codec.replay(api, bytes, { tick = 702, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok, err)
    local joined = table.concat(diags, "\n")
    -- D-156: the script variants never reach the factory for a build that removes existing segments
    eq(#api.made, 1)
    for _, name in ipairs({ "dropnew_renum", "full_native", "dropnew_native" }) do
      t.truthy(joined:find("prop skip var=" .. name, 1, true), name .. ": " .. joined)
    end
    t.truthy(joined:find("prop pre", 1, true) and joined:find("var=native_full", 1, true), joined)
    local args = api.made[1].args
    eq(args[1].__struct, "Proposal")
    local np = args[1].proposal
    eq(#np.addedNodes, 2)
    eq(#np.addedSegments, 1)
    eq(np.addedNodes[1].entity, -1) -- the tool's own ids
    -- the engine removes more than the tool did: only the tool's segment stays, the tool's own node list is used
    eq(#np.removedSegments, 1)
    eq(np.removedSegments[1].entity, 7)
    eq(#np.removedNodes, 1)
    eq(np.removedNodes[1].entity, 70)
    eq(args[2].cleanupStreetGraph, false)
    eq(args[3], false)
    eq(args[4], true)
  end)

  test("proposal: a removal target that does not exist here is refused by the reference guard (D-156)", function()
    -- the one existence check of a replayed build lives in refs.guard (PR 131's `missing_removals` was merged into it)
    local api = mock.new({ native_api = true })
    api.type.ComponentType.BASE_EDGE = 1
    api.type.ComponentType.BASE_NODE = 2
    local present = { [7] = true, [70] = true }
    api.engine.entityExists = function(e) return present[e] == true end
    api.engine.getComponent = function(ent, ctype)
      if (ctype == 1 or ctype == 2) and present[ent] then return { entity = ent } end
      return nil
    end
    local function cmd(edge, node)
      return {
        proposal = {
          toAdd = {}, toRemove = {},
          proposal = {
            addedNodes = {}, addedSegments = {},
            removedNodes = { node }, removedSegments = { edge },
            edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
            nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          },
        },
        context = nil, ignoreErrors = false, playerInitiated = true,
      }
    end
    local diags = {}
    local bytes = assert(codec.encode(52, cmd(7, 99), { api = api }))
    local ok, err = codec.replay(api, bytes, { tick = 710, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(not ok)
    t.truthy(tostring(err):find(codec.REFS_GUARD, 1, true), tostring(err))
    t.truthy(tostring(err):find("rmNode absent 99", 1, true), tostring(err))
    t.truthy(table.concat(diags, "\n"):find("refs guard", 1, true), table.concat(diags, "\n"))
    eq(#api.made, 0)
    bytes = assert(codec.encode(52, cmd(8, 70), { api = api }))
    ok, err = codec.replay(api, bytes, { tick = 711, diag = function() end })
    t.truthy(not ok)
    t.truthy(tostring(err):find("rmEdge absent 8", 1, true), tostring(err))
    eq(#api.made, 0)
    -- everything present: the build goes through
    bytes = assert(codec.encode(52, cmd(7, 70), { api = api }))
    ok, err = codec.replay(api, bytes, { tick = 712, diag = function() end })
    t.truthy(ok, err)
    eq(#api.made, 1)
  end)

  test("proposal: a removed node without a readable component fails the native variant, no script variant is tried (D-156)", function()
    -- the guard cannot answer here (no entityExists), so the native variant is the last line: it must not hand the
    -- engine an empty node, and the script variants are not applicable to a build that removes existing entities
    local api = mock.new({ native_api = true })
    api.type.ComponentType.BASE_NODE = 2
    api.engine.getComponent = function() return nil end -- the removed node is not there
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {}, toRemove = {},
        proposal = {
          addedNodes = { { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
                         { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } } },
          addedSegments = { {
            entity = -3, type = 0,
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
              type = 0, typeIndex = -1, roadType = api.type.enum.RoadType.STREET,
              roadTemplate = "standard/town_small_new.lua", objects = {},
            },
          } },
          removedNodes = { 70 }, removedSegments = { 7 },
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local diags = {}
    local ok, err = codec.replay(api, bytes, { tick = 713, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(not ok)
    local log = table.concat(diags, "\n")
    t.truthy(log:find("removed node 70 does not exist in this world", 1, true), log)
    t.truthy(not log:find("prop pre ", 1, true), log)
    t.truthy(log:find("prop skip var=dropnew_renum", 1, true), log)
    t.truthy(tostring(err):find("removed node 70 does not exist in this world", 1, true), tostring(err))
  end)

  test("proposal: construction proposals have no native street variant", function()
    local api = mock.new({ native_api = true })
    local diags = {}
    local bytes = assert(codec.encode(52, make_rich_simple_cmd(), { api = api }))
    local ok, err = codec.replay(api, bytes, { tick = 703, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok, err)
    eq(#api.made, 1)
    eq(api.made[1].args[1].__struct, "SimpleProposal")
    t.truthy(table.concat(diags, "\n"):find("prop skip var=engine_removal", 1, true))
  end)

  local function snapped_station_bytes(api, wire)
    return assert(codec.encode(52, {
      proposal = {
        toAdd = {
          { fileName = "station/road/street_station.con", params = { seed = 2 }, transf = {
              1,0,0,0, 0,1,0,0, 0,0,1,0, 50,60,0,1 }, playerEntity = 16693, name = "Snapped Bus",
            frozenNodes = { 1 }, segmentsBefore = 0 },
        },
        toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 50, y = 60, z = 0 } } },
            { entity = -2, comp = { position = { x = 60, y = 60, z = 0 } } },
          },
          addedSegments = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "::/infrastructure/constructions/station_road.street_template",
                objects = {},
                laneConfigs = {
                  { speed = 20, width = 3, height = 0.3, forward = true,
                    transportModes = { CAR = true, BUS = true }, offset = 0 },
                },
              },
            },
            {
              entity = -4, type = 0,
              comp = {
                node0 = -2, node1 = 42,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "standard/town_small_new.lua",
                objects = {},
              },
            },
          },
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api, build_wire = wire }))
  end

  test("proposal: a snapped station is built natively from the engine's conversion (D-121)", function()
    local api = mock.new({ native_api = true })
    -- tree mode carries the frozen nodes of the construction (the plain schema does not)
    local bytes = snapped_station_bytes(api, build_wire.new())
    local scopes, diags = 0, {}
    local rctx = {
      build_wire = build_wire.new(),
      tick = 800,
      diag = function(l) diags[#diags + 1] = l end,
      with_scope = function(fn) scopes = scopes + 1; fn() end,
    }
    local ok, err = codec.replay(api, bytes, rctx)
    t.truthy(ok, err)
    -- only the dry run so far: the construction twice, no street part, refused on purpose
    eq(#api.made, 1)
    local dry = api.made[1].args
    eq(#dry[1].constructionsToAdd, 2)
    eq(dry[1].streetProposal == nil, true)
    eq(dry[2].cleanupStreetGraph, false)
    eq(dry[2].gatherBuildings, true)
    eq(#api.callbacks, 1)

    -- the engine answers with its conversion of the construction
    local conv_ce = { __struct = "ConstructionEntity", fileName = "station/road/street_station.con" }
    -- (the dry run holds the construction twice: the second is the guaranteed collision and must not be built)
    local conv_dup = { __struct = "ConstructionEntity", fileName = "station/road/street_station.con" }
    api.callbacks[1]({ proposal = { toAdd = { conv_ce, conv_dup } } }, false)
    eq(scopes, 1)
    eq(#api.made, 2)
    local args = api.made[2].args
    eq(args[1].__struct, "Proposal", table.concat(diags, "\n"))
    eq(args[1].toAdd[1], conv_ce)
    eq(#args[1].toAdd, 1)
    eq(conv_ce.frozenNodes[1], 1)
    eq(conv_ce.segmentsBefore, 0)
    -- the tool's complete street part, ids as the tool made them, nothing filtered
    eq(#args[1].proposal.addedNodes, 2)
    eq(#args[1].proposal.addedSegments, 2)
    eq(args[1].proposal.addedSegments[1].entity, -3)
    eq(args[2].cleanupStreetGraph, false)
    eq(args[3], false)
    eq(args[4], true)
    t.truthy(codec.conversion_keep ~= nil and codec.conversion_keep.conv ~= nil)
    t.truthy(table.concat(diags, "\n"):find("prop variant_ok var=station_native", 1, true), table.concat(diags, "\n"))
    -- the build's own verdict is requested as well
    eq(#api.callbacks, 2)
  end)

  test("proposal: a failed conversion falls back to the script station", function()
    local api = mock.new({ native_api = true })
    local bytes = snapped_station_bytes(api)
    local diags = {}
    local ok, err = codec.replay(api, bytes, {
      tick = 801,
      diag = function(l) diags[#diags + 1] = l end,
      with_scope = function(fn) fn() end,
    })
    t.truthy(ok, err)
    api.callbacks[1]({ proposal = { toAdd = {} } }, false)
    eq(#api.made, 2)
    eq(api.made[2].args[1].__struct, "SimpleProposal")
    eq(#api.made[2].args[1].streetProposal.edgesToAdd, 1) -- the old behaviour: construction segments dropped
    t.truthy(table.concat(diags, "\n"):find("station_native fallback", 1, true), table.concat(diags, "\n"))
  end)

  test("proposal: without a replay scope the station keeps the script route", function()
    local api = mock.new({ native_api = true })
    local bytes = snapped_station_bytes(api)
    local ok, err = codec.replay(api, bytes, { tick = 802 })
    t.truthy(ok, err)
    eq(#api.made, 1)
    eq(api.made[1].args[1].__struct, "SimpleProposal")
  end)

  test("proposal: standalone station omits generated streetProposal; snapped station drops construction segments", function()
    local api = mock.new({ strict_tf3_proposals = true })
    -- Standalone small station: constructionsToAdd + purely negative generated segments.
    local standalone_bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {
          { fileName = "station/road/street_station.con", params = { seed = 1 }, transf = {
              1,0,0,0, 0,1,0,0, 0,0,1,0, 50,60,0,1 }, playerEntity = 16693, name = "Small Bus" },
        },
        toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 50, y = 60, z = 0 } } },
            { entity = -2, comp = { position = { x = 60, y = 60, z = 0 } } },
          },
          addedSegments = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "::/infrastructure/constructions/station_road.street_template",
                objects = {},
              },
            },
          },
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local ok1, err1 = codec.replay(api, standalone_bytes, { tick = 10 })
    t.truthy(ok1, err1)
    local sp1 = api.made[1].args[1]
    eq(#sp1.constructionsToAdd, 1)
    eq(sp1.streetProposal == nil and 0 or #(sp1.streetProposal.nodesToAdd or {}), 0)
    eq(sp1.streetProposal == nil and 0 or #(sp1.streetProposal.edgesToAdd or {}), 0)
    eq(api.made[1].args[3], false)
    eq(api.made[1].args[4], true)

    -- Snapped station: one internal construction segment + one connector segment to existing node 42.
    local snapped_bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {
          { fileName = "station/road/street_station.con", params = { seed = 2 }, transf = {
              1,0,0,0, 0,1,0,0, 0,0,1,0, 50,60,0,1 }, playerEntity = 16693, name = "Snapped Bus" },
        },
        toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 50, y = 60, z = 0 } } },
            { entity = -2, comp = { position = { x = 60, y = 60, z = 0 } } },
          },
          addedSegments = {
            {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "::/infrastructure/constructions/station_road.street_template",
                objects = {},
              },
            },
            {
              entity = -4, type = 0,
              comp = {
                node0 = -2, node1 = 42,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "standard/town_small_new.lua",
                objects = {},
              },
            },
          },
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local ok2, err2 = codec.replay(api, snapped_bytes, { tick = 11 })
    t.truthy(ok2, err2)
    local sp2 = api.made[2].args[1]
    eq(#sp2.constructionsToAdd, 1)
    eq(#sp2.streetProposal.edgesToAdd, 1)
    eq(sp2.streetProposal.edgesToAdd[1].entity, -1)
    eq(sp2.streetProposal.edgesToAdd[1].comp.node0, -2)
    eq(sp2.streetProposal.edgesToAdd[1].comp.node1, 42)
    eq(#sp2.streetProposal.nodesToAdd, 1)
    eq(sp2.streetProposal.nodesToAdd[1].entity, -2)
    eq(api.made[2].args[3], true)
    eq(api.made[2].args[4], false)
  end)

  test("proposal: a construction segment that starts at an existing node is kept as the stretch to the network", function()
    local api = mock.new({ strict_tf3_proposals = true })
    local function seg(ent, n0, n1, tmpl)
      return {
        entity = ent, type = 0,
        comp = {
          node0 = n0, node1 = n1,
          tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
          type = 0, typeIndex = -1, roadType = 0, roadTemplate = tmpl, objects = {},
          laneConfigs = {
            { speed = 50, width = 4, height = 0.3, forward = true, offset = 0, transportModes = { TRAIN = true } },
          },
        },
      }
    end
    local tmpl = "::/infrastructure/track/simple/simple.street_template"
    local bytes = assert(codec.encode(52, {
      proposal = {
        toAdd = {
          { fileName = "station/rail/small.con", params = { seed = 3 }, transf = {
              1,0,0,0, 0,1,0,0, 0,0,1,0, 50,60,0,1 }, playerEntity = 16693, name = "Rail" },
        },
        toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 60, y = 60, z = 0 } } },
            { entity = -2, comp = { position = { x = 70, y = 60, z = 0 } } },
            { entity = -3, comp = { position = { x = 80, y = 60, z = 0 } } },
          },
          addedSegments = {
            seg(-4, 77, -1, tmpl), -- starts at the existing track end 77: the stretch
            seg(-5, -1, -2, tmpl), -- internal to the construction
            seg(-6, -2, -3, tmpl), -- internal to the construction
          },
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    -- Off by default (a kept stretch made the station vanish in the game); the switch stays testable.
    local diags = {}
    local ok, err = codec.replay(api, bytes, { tick = 12, diag = function(l) diags[#diags + 1] = l end })
    t.truthy(ok, err)
    local ssp0 = api.made[1].args[1].streetProposal
    eq(#(ssp0 and ssp0.edgesToAdd or {}), 0)
    t.truthy(table.concat(diags, "\n"):find("conf=3/0/3", 1, true), table.concat(diags, "\n"))

    proposal.KEEP_STRETCH = true
    diags = {}
    local ok2, err2 = codec.replay(api, bytes, { tick = 13, diag = function(l) diags[#diags + 1] = l end })
    proposal.KEEP_STRETCH = false
    t.truthy(ok2, err2)
    local ssp = api.made[2].args[1].streetProposal
    eq(#ssp.edgesToAdd, 1)
    eq(ssp.edgesToAdd[1].comp.node0, 77)
    eq(#ssp.nodesToAdd, 1)
    local joined = table.concat(diags, "\n")
    t.truthy(joined:find("conf=2/1/3", 1, true), joined)
  end)

  test("mf3_build_capture: proposalCreate routes to stage_preview while proposalPrepareForApply uses stage_cmd", function()
    local previews, staged, cleared, diags = 0, 0, 0, {}
    local cap = capture.new({
      codec = codec,
      native = {
        stage_preview = function(tid, bytes)
          eq(tid, 52)
          t.truthy(type(bytes) == "string" and #bytes > 4)
          previews = previews + 1
          return true
        end,
        stage_cmd = function(tid, bytes)
          eq(tid, 52)
          t.truthy(type(bytes) == "string" and #bytes > 4)
          staged = staged + 1
          return true
        end,
        clear_stage = function() cleared = cleared + 1; return true end,
      },
      clock = function() return 1.0 end,
      diag = function(line) diags[#diags + 1] = line end,
      log = function() end,
    })
    local road_prop = {
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
          { entity = -2, comp = { position = { x = 10, y = 0, z = 0 } } },
        },
        addedSegments = {
          {
            entity = -3, type = 0,
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
              type = 0, typeIndex = -1, roadType = 1,
              roadTemplate = "standard/town_small_new.lua",
              objects = {},
            },
          },
        },
      },
    }
    -- 10 hover/drag previews do not call stage_cmd (committed count stays 0).
    for _ = 1, 10 do
      local ok = cap.handle_event("streetBuilder", "builder.proposalCreate", { road_prop, {} })
      eq(ok, true)
    end
    eq(previews, 10)
    eq(staged, 0)
    local ok_a, why_a = cap.handle_event("streetBuilder", "builder.proposalApply", { road_prop, {}, {} })
    eq(ok_a, true)
    eq(why_a, "applied")
    eq(cleared, 1)
    eq(cap.stats.applied, 1)
    local saw_apply_diag = false
    for _, line in ipairs(diags) do
      if line:find("MF3BRIDGE build apply id=streetBuilder n=1", 1, true) then saw_apply_diag = true end
    end
    t.truthy(saw_apply_diag, "expected build apply diag line for latency measurement")

    -- Construction tool with Prepare commits once via stage_cmd.
    local ok_p = cap.handle_event("constructionBuilder", "builder.proposalPrepareForApply", { road_prop, {} })
    eq(ok_p, true)
    eq(staged, 1)
  end)

  test("proposal: build_native_forms removal routing (building_remove, street_remove, fallback, and legacy gate)", function()
    local function encode_removal(api, cons, segs, nodes, context)
      return assert(codec.encode(52, {
        proposal = {
          toAdd = {},
          toRemove = cons or {},
          proposal = {
            addedNodes = {}, addedSegments = {},
            removedNodes = nodes or {}, removedSegments = segs or {},
            edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
            nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          },
        },
        context = context,
        ignoreErrors = false,
        playerInitiated = true,
      }, { api = api }))
    end

    local function attach_building_remove(api)
      api.building_removals = {}
      api.engine.util.proposal.createProposalRemove = function(entity, ctx)
        api.building_removals[#api.building_removals + 1] = {
          entity = entity,
          cleanupStreetGraph = ctx.cleanupStreetGraph,
          checkTerrainAlignment = ctx.checkTerrainAlignment,
          gatherBuildings = ctx.gatherBuildings,
          gatherFields = ctx.gatherFields,
          player = ctx.player,
        }
        return { __struct = "Proposal", removed_entity = entity, toRemove = {} }
      end
    end

    -- 1. Legacy mode (build_native_forms off): empty edgesToRemove returns M.NA for engine_removal.
    do
      local api = mock.new({ native_api = true })
      attach_building_remove(api)
      local bytes = encode_removal(api, { 77 }, {}, {}, nil)
      local dec = assert(codec.decode(bytes, { api = api }))
      local args, err, sum = proposal.rebuild_args_staged(api, dec.values, {
        variant = proposal.REPLAY_VARIANTS[1],
      })
      eq(args, nil)
      eq(err, proposal.NA)
      eq(sum.rm_tool, nil)
      eq(#api.building_removals, 0)

      local ok, rerr = codec.replay(api, bytes, { tick = 900 })
      t.truthy(ok, rerr)
      eq(#api.building_removals, 0)
      eq(api.made[1].args[1].__struct, "SimpleProposal")
      eq(api.made[1].args[1].constructionsToRemove[1], 77)
    end

    -- 2. build_native_forms = true: pure construction removal -> createProposalRemove + building_remove.
    do
      local api = mock.new({ native_api = true })
      attach_building_remove(api)
      local bytes = encode_removal(api, { 77 }, {}, {}, nil)
      local diags = {}
      local ok, rerr = codec.replay(api, bytes, {
        tick = 901,
        build_native_forms = true,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, rerr)
      eq(#api.building_removals, 1)
      eq(#api.removal_calls, 0)
      eq(api.building_removals[1].entity, 77)
      eq(api.building_removals[1].cleanupStreetGraph, false)
      eq(api.building_removals[1].checkTerrainAlignment, false)
      eq(api.building_removals[1].gatherBuildings, false)
      eq(api.building_removals[1].gatherFields, true)
      eq(api.made[1].args[1].removed_entity, 77)
      eq(api.made[1].args[2].cleanupStreetGraph, false)
      eq(api.made[1].args[3], false)
      eq(api.made[1].args[4], true)
      local joined = table.concat(diags, "\n")
      t.truthy(joined:find("rm_tool=building_remove", 1, true), joined)
    end

    -- 3. build_native_forms = true: construction + edges with context.cleanupStreetGraph = false -> building_remove.
    do
      local api = mock.new({ native_api = true })
      attach_building_remove(api)
      local bytes = encode_removal(api, { 77 }, { 12 }, { 5 }, {
        checkTerrainAlignment = false,
        cleanupStreetGraph = false,
        gatherBuildings = false,
        gatherFields = true,
        player = 27060,
      })
      local diags = {}
      local ok, rerr = codec.replay(api, bytes, {
        tick = 902,
        build_native_forms = true,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, rerr)
      eq(#api.building_removals, 1)
      eq(#api.removal_calls, 0)
      eq(api.building_removals[1].entity, 77)
      eq(api.building_removals[1].cleanupStreetGraph, false)
      eq(api.building_removals[1].player, 27060)
      t.truthy(table.concat(diags, "\n"):find("rm_tool=building_remove", 1, true))
    end

    -- 4. build_native_forms = true: street + roadside building with cleanupStreetGraph = true -> street_remove.
    do
      local api = mock.new({ native_api = true })
      attach_building_remove(api)
      local bytes = encode_removal(api, { 88 }, { 12, 13 }, { 5 }, {
        checkTerrainAlignment = false,
        cleanupStreetGraph = true,
        gatherBuildings = false,
        gatherFields = true,
        player = 27060,
      })
      local diags = {}
      local ok, rerr = codec.replay(api, bytes, {
        tick = 903,
        build_native_forms = true,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, rerr)
      eq(#api.building_removals, 0)
      eq(#api.removal_calls, 1)
      eq(api.made[1].args[1].toRemove[1], 88)
      eq(api.made[1].args[2].cleanupStreetGraph, true)
      t.truthy(table.concat(diags, "\n"):find("rm_tool=street_remove", 1, true))
    end

    -- 5. build_native_forms = true: pure construction removal falls back to SimpleProposal if createProposalRemove missing.
    do
      local api = mock.new({ native_api = true })
      local bytes = encode_removal(api, { 77 }, {}, {}, nil)
      local diags = {}
      local ok, rerr = codec.replay(api, bytes, {
        tick = 904,
        build_native_forms = true,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, rerr)
      eq(api.made[1].args[1].__struct, "SimpleProposal")
      eq(api.made[1].args[1].constructionsToRemove[1], 77)
      t.truthy(table.concat(diags, "\n"):find("prop skip var=engine_removal", 1, true))
    end
  end)

  test("proposal: with build_native_forms the reference guard refuses a captured removed node that is absent here (D-156, D-166)", function()
    -- under build_native_forms the native form takes removedNodes from the captured nodesToRemove, so the guard is
    -- what stops a node that this world does not have before the engine sees it
    local api = mock.new({ native_api = true, engine_removed_nodes = { 70 } })
    api.type.ComponentType.BASE_EDGE = 1
    api.type.ComponentType.BASE_NODE = 2
    local present = { [7] = true, [70] = true }
    api.engine.entityExists = function(e) return present[e] == true end
    api.engine.getComponent = function(ent, ctype)
      if (ctype == 1 or ctype == 2) and present[ent] then
        return { entity = ent, position = { x = 11, y = 22, z = 0 } }
      end
      return nil
    end
    local function cmd(node)
      return {
        proposal = {
          toAdd = {}, toRemove = {},
          proposal = {
            addedNodes = {
              { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
              { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
            },
            addedSegments = { {
              entity = -3, type = 0,
              comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = api.type.enum.RoadType.STREET,
                roadTemplate = "standard/town_small_new.lua", objects = {},
              },
            } },
            removedNodes = { node }, removedSegments = { 7 },
            edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
            nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          },
        },
        context = nil, ignoreErrors = false, playerInitiated = true,
      }
    end
    local diags = {}
    local bytes = assert(codec.encode(52, cmd(99), { api = api }))
    local ok, err = codec.replay(api, bytes, {
      tick = 905, build_native_forms = true, diag = function(l) diags[#diags + 1] = l end,
    })
    t.truthy(not ok)
    t.truthy(tostring(err):find(codec.REFS_GUARD, 1, true), tostring(err))
    t.truthy(tostring(err):find("rmNode absent 99", 1, true), tostring(err))
    eq(#api.made, 0)
    -- the same build with the node present goes through the native form with the captured node
    diags = {}
    bytes = assert(codec.encode(52, cmd(70), { api = api }))
    ok, err = codec.replay(api, bytes, {
      tick = 906, build_native_forms = true, diag = function(l) diags[#diags + 1] = l end,
    })
    t.truthy(ok, err)
    eq(#api.made, 1)
    eq(api.made[1].args[1].__struct, "Proposal")
    eq(api.made[1].args[1].proposal.removedNodes[1].entity, 70)
    t.truthy(table.concat(diags, "\n"):find("rm_tool=native_seg", 1, true), table.concat(diags, "\n"))
  end)

  test("proposal: build_native_forms native_from_simple builds removedNodes from BASE_NODE even when count matches", function()
    local function run_case(flag)
      local api = mock.new({
        native_api = true,
        engine_removed_nodes = { 70 },
      })
      api.type.ComponentType.BASE_NODE = 1
      local get_comp_calls = 0
      local orig_get_comp = api.engine.getComponent
      api.engine.getComponent = function(ent, ctype)
        if ctype == api.type.ComponentType.BASE_NODE and ent == 70 then
          get_comp_calls = get_comp_calls + 1
          return { __struct = "BaseNode", position = { x = 11, y = 22, z = 0 } }
        end
        return orig_get_comp(ent, ctype)
      end
      local bytes = assert(codec.encode(52, {
        proposal = {
          toAdd = {}, toRemove = {},
          proposal = {
            addedNodes = {
              { entity = -1, comp = { position = { x = 0, y = 0, z = 0 } } },
              { entity = -2, comp = { position = { x = 20, y = 0, z = 0 } } },
            },
            addedSegments = {
              {
                entity = -3, type = 0,
                comp = {
                  node0 = -1, node1 = -2,
                  tangent0 = { x = 20, y = 0, z = 0 }, tangent1 = { x = 20, y = 0, z = 0 },
                  type = 0, typeIndex = -1, roadType = api.type.enum.RoadType.STREET,
                  roadTemplate = "standard/town_small_new.lua", objects = {},
                },
              },
            },
            removedNodes = { 70 }, removedSegments = { 7 },
            edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
            nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          },
        },
        context = { checkTerrainAlignment = true, cleanupStreetGraph = true, gatherBuildings = true,
                    gatherFields = true, player = 27060 },
        ignoreErrors = false, playerInitiated = true,
      }, { api = api }))
      local diags = {}
      local ok, err = codec.replay(api, bytes, {
        tick = 910,
        build_native_forms = flag,
        diag = function(l) diags[#diags + 1] = l end,
      })
      t.truthy(ok, err)
      local log = table.concat(diags, "\n")
      -- D-156: a build that removes existing segments never reaches the factory as a script variant, with or
      -- without build_native_forms; the first command sent is the native one
      eq(#api.made, 1)
      for _, name in ipairs({ "dropnew_renum", "full_native", "dropnew_native" }) do
        t.truthy(log:find("prop skip var=" .. name, 1, true), name .. ": " .. log)
      end
      eq(api.made[1].args[1].__struct, "Proposal")
      t.truthy(log:find("var=native_full", 1, true), log)
      return api.made[1].args[1], get_comp_calls, log
    end

    local p_off, calls_off, diag_off = run_case(false)
    eq(calls_off, 0)
    eq(p_off.proposal.removedNodes[1].entity, 70)
    eq(p_off.proposal.removedNodes[1].comp, nil)
    eq(diag_off:find("rm_tool=", 1, true), nil)

    local p_on, calls_on, diag_on = run_case(true)
    eq(calls_on, 1)
    eq(p_on.proposal.removedNodes[1].entity, 70)
    t.truthy(p_on.proposal.removedNodes[1].comp ~= nil)
    eq(p_on.proposal.removedNodes[1].comp.position.x, 11)
    t.truthy(diag_on:find("rm_tool=native_seg", 1, true), diag_on)
  end)
end
