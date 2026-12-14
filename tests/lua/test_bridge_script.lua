-- Entry point of mod/mf3_bridge (mf3_bridge.script.lua): the GUI game script's builder events must
-- reach mf3_build_capture whatever the argument layout and whichever script instance connected to
-- the bridge, and must leave a diagnostic trail (B3 in-game test 2026-12-05: staged=0, no log line).
local codec = require("mf3_codec.codec")
local wire = require("mf3_codec.wire")
local schema = require("mf3_codec.schema")
local replay_mod = require("mf3_bridge.content.mf3_replay")
local capture_mod = require("mf3_bridge.content.mf3_build_capture")

local PRELOAD = {
  "mf3_codec.wire", "mf3_codec.schema", "mf3_codec.codec", "mf3_native", "mf3_ui_wrap",
  "mf3_replay", "mf3_build_capture",
}

-- Loads the script file with fake `native` / `ui_wrap`; the real replay driver and build capture.
local function load_script(opts)
  opts = opts or {}
  local saved_preload, saved_print = {}, print
  local saved_loaded = {}
  for _, name in ipairs(PRELOAD) do
    saved_preload[name] = package.preload[name]
    saved_loaded[name] = package.loaded[name]
    package.loaded[name] = nil
  end
  local printed, logged, staged = {}, {}, {}
  local pings = 0
  local native = {
    ping = function()
      pings = pings + 1
      if opts.bridge_absent then return nil, "bridge_absent" end
      return { protocol = "bridge_v1", paused = false }
    end,
    in_replay_scope = function() return false end,
    stage_cmd = function(type_id, bytes)
      staged[#staged + 1] = { type_id = type_id, bytes = bytes }
      return true
    end,
    clear_stage = function() return true end,
    poll_replay = function() return nil, nil end,
    log_line = function(text) logged[#logged + 1] = text return true end,
  }
  package.preload["mf3_codec.wire"] = function() return wire end
  package.preload["mf3_codec.schema"] = function() return schema end
  package.preload["mf3_codec.codec"] = function() return codec end
  package.preload["mf3_native"] = function() return native end
  package.preload["mf3_ui_wrap"] = function() return { install = function() end } end
  package.preload["mf3_replay"] = function() return replay_mod end
  package.preload["mf3_build_capture"] = function() return capture_mod end
  rawset(_G, "print", function(...)
    local parts = {}
    for i = 1, select("#", ...) do parts[#parts + 1] = tostring((select(i, ...))) end
    printed[#printed + 1] = table.concat(parts, " ")
  end)
  local chunk = assert(loadfile("mod/mf3_bridge/content/mf3_bridge.script.lua"))
  local ok, mod = pcall(chunk)
  rawset(_G, "print", saved_print)
  for _, name in ipairs(PRELOAD) do
    package.preload[name] = saved_preload[name]
    package.loaded[name] = saved_loaded[name]
  end
  rawset(_G, "data", nil)
  assert(ok, tostring(mod))
  return mod, { printed = printed, logged = logged, staged = staged, pings = function() return pings end }
end

-- The street part of a native Proposal as TF3 build 40444 hands it over (member names of a
-- native Proposal from api/tealdef and v8_probe1: addedNodes / addedSegments, SegmentAndEntity with
-- type, comp (BaseEdge), streetEdge (BaseEdgeStreet), playerOwned (PlayerOwned)).
local function native_road_proposal()
  return {
    toAdd = {},
    toRemove = {},
    proposal = {
      addedNodes = {
        { entity = -1, comp = { position = { x = 100.25, y = 200.5, z = 3.0 } } },
        { entity = -2, comp = { position = { x = 140.25, y = 200.5, z = 3.0 } } },
      },
      addedSegments = {
        {
          entity = -3,
          type = 0,
          comp = {
            node0 = -1, node1 = -2,
            tangent0 = { x = 40, y = 0, z = 0 }, tangent1 = { x = 40, y = 0, z = 0 },
            type = 0, typeIndex = -1,
            roadType = 0,
            roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
            roadStyle = "::/infrastructure/street/country/country_new_small.street",
            roadDevelopmentLocked = false,
            objects = {},
          },
          streetEdge = { precedenceNode0 = 2, precedenceNode1 = 2 },
          playerOwned = { player = 16693 },
        },
      },
      removedNodes = {}, removedSegments = {},
      edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
      nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
    },
  }
end

return function(t)
  local test, eq = t.test, t.eq

  test("bridge script: builder.proposalCreate with the 7-argument layout is staged without any pump", function()
    local mod, env = load_script()
    local veto = mod.guiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
      { native_road_proposal(), { errorState = { critical = false } } })
    eq(veto, nil)
    eq(#env.staged, 1, "the preview was not staged")
    eq(env.staged[1].type_id, 52)
    -- the staged payload is a valid type 52 command
    local ok, decoded = pcall(codec.decode, env.staged[1].bytes)
    t.truthy(ok, tostring(decoded))
  end)

  test("bridge script: the event is found by name when the layout is (id, name, param)", function()
    local mod, env = load_script()
    mod.guiHandleEvent("streetBuilder", "builder.proposalCreate", { native_road_proposal(), {} })
    eq(#env.staged, 1)
  end)

  test("bridge script: without a bridge nothing is staged and nothing throws", function()
    local mod, env = load_script({ bridge_absent = true })
    mod.guiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
      { native_road_proposal(), {} })
    eq(#env.staged, 0)
  end)

  test("bridge script: the first event of each kind leaves a line in the bridge log", function()
    local mod, env = load_script()
    for _ = 1, 5 do
      mod.guiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
        { native_road_proposal(), {} })
    end
    mod.guiHandleEvent({}, {}, {}, "src", "vehicleStore", "mission.buyVehicle", {})
    local function count(list, needle)
      local n = 0
      for _, line in ipairs(list) do if line:find(needle, 1, true) then n = n + 1 end end
      return n
    end
    eq(count(env.logged, "guiHandleEvent first streetBuilder/builder.proposalCreate"), 1)
    eq(count(env.logged, "guiHandleEvent first vehicleStore/mission.buyVehicle"), 1)
    eq(count(env.logged, "build capture: first event id=streetBuilder"), 1)
    eq(count(env.logged, "-> staged"), 1, "outcome logged once, with the proposal shape")
    local shape
    for _, line in ipairs(env.logged) do if line:find("-> staged", 1, true) then shape = line end end
    t.truthy(shape:find("addedSegments=table#1", 1, true), shape)
    t.truthy(shape:find("playerOwned=table", 1, true), shape)
    t.truthy(shape:find("roadTemplate=string", 1, true), shape)
    t.truthy(shape:find("roadStyle=string", 1, true), shape)
    t.truthy(shape:find("seg1val{", 1, true), shape)
    t.truthy(shape:find("po=16693", 1, true), shape)
  end)

  test("bridge script: mf3_bridge.gs.lua binds update, handleEvent, guiUpdate and guiHandleEvent", function()
    local env_gs = {}
    local chunk, err = loadfile("mod/mf3_bridge/content/mf3_bridge.gs.lua", "t", env_gs)
    t.truthy(chunk, "loadfile gs.lua: " .. tostring(err))
    chunk()
    local spec = env_gs.data()
    eq(spec.updateScript.fileName, "mf3_bridge.script@update")
    eq(spec.handleEventScript.fileName, "mf3_bridge.script@handleEvent")
    eq(spec.guiUpdateScript.fileName, "mf3_bridge.script@guiUpdate")
    eq(spec.guiHandleEventScript.fileName, "mf3_bridge.script@guiHandleEvent")
  end)

  local function count(list, needle)
    local n = 0
    for _, line in ipairs(list) do if line:find(needle, 1, true) then n = n + 1 end end
    return n
  end

  local function make_tf3_state(opts)
    opts = opts or {}
    local subs = {}
    local all = false
    local val = opts.value or {}
    local methods = {
      hasEventSubscriptions = function() return all or #subs > 0 end,
      get = function() return val end,
      set = function(_, v) val = v end,
    }
    if not opts.omit_subscribe_event then
      methods.subscribeToEvent = function(_, ev)
        if opts.readonly then
          error("Cannot subscribe to events in readonly GameScriptStateNotificationHelper")
        end
        subs[#subs + 1] = ev
      end
    end
    methods.subscribeToAllEvents = function()
      if opts.readonly then
        error("Cannot subscribe to events in readonly GameScriptStateNotificationHelper")
      end
      all = true
      if opts.on_all then opts.on_all() end
    end
    methods.subscribeToNoEvents = function()
      if opts.readonly then
        error("Cannot subscribe to events in readonly GameScriptStateNotificationHelper")
      end
      subs = {}
      all = false
    end
    local mt = {
      __index = methods,
      __members = {
        get_native = true,
        hasEventSubscriptions = true,
        set_native = true,
        subscribeToAllEvents = true,
        subscribeToEvent = true,
        subscribeToNoEvents = true,
      },
    }
    local obj = setmetatable({}, mt)
    return obj, function() return subs, all end
  end

  local function make_tf3_gui_table(initial)
    local val = initial or {}
    local methods = {
      get = function() return val end,
      set = function(_, v) val = v end,
      clone = function() return make_tf3_gui_table(val) end,
      equals = function() return true end,
    }
    return setmetatable({}, {
      __index = methods,
      __newindex = function() error("GameScriptTableHelper is not directly assignable") end,
    })
  end

  test("bridge script: update subscribes writable state to builder events once", function()
    local mod, env = load_script()
    local state, inspect_subs = make_tf3_state()
    mod.update({}, state, 0.2)
    mod.update({}, state, 0.2)
    local subs, all = inspect_subs()
    eq(all, false)
    eq(state:hasEventSubscriptions(), true)
    t.deep_eq(subs, {
      "builder.proposalCreate",
      "builder.proposalPrepareForApply",
      "builder.proposalApply",
    })
    eq(count(env.logged, "update subscribed mode=events had=false now=true"), 1)
    eq(count(env.logged, "MF3BRIDGE cb update args argc=3"), 1)
  end)

  test("bridge script: update falls back to subscribeToAllEvents when subscribeToEvent fails", function()
    local mod, env = load_script()
    local all_calls = 0
    local state = make_tf3_state({
      omit_subscribe_event = true,
      on_all = function() all_calls = all_calls + 1 end,
    })
    mod.update({}, state, 0.2)
    mod.update({}, state, 0.2)
    eq(all_calls, 1)
    eq(count(env.logged, "update subscribed mode=all had=false"), 1)
  end)

  test("bridge script: handleEvent subscribes writable state and logs first event + args once", function()
    local mod, env = load_script()
    local state, inspect_subs = make_tf3_state()
    mod.handleEvent({}, state, "", "", "initNewGame", {})
    mod.handleEvent({}, state, "", "", "initNewGame", {})
    mod.handleEvent({}, state, "", "", "handleLegacy", {})
    local subs = inspect_subs()
    t.deep_eq(subs, {
      "builder.proposalCreate",
      "builder.proposalPrepareForApply",
      "builder.proposalApply",
    })
    eq(count(env.logged, "handleEvent subscribed mode=events"), 1)
    eq(count(env.logged, "handleEvent first /initNewGame src= argc=6"), 1)
    eq(count(env.logged, "handleEvent first /handleLegacy src= argc=6"), 1)
    eq(count(env.logged, "MF3BRIDGE cb handleEvent args argc=6"), 1)
  end)

  test("bridge script: guiUpdate ignores GameScriptTableHelper guiState and readonly state without subscribe errors", function()
    local mod, env = load_script()
    local readonly_state = make_tf3_state({ readonly = true })
    local gui_table = make_tf3_gui_table({ testKey = 1 })
    mod.guiUpdate({}, readonly_state, gui_table)
    mod.guiUpdate({}, readonly_state, nil)
    eq(count(env.logged, "subscribe failed"), 0)
    eq(count(env.logged, "MF3BRIDGE cb guiUpdate args argc=3"), 1)
  end)

  test("bridge script: cb args inspection handles metatable with throwing __index or __tostring without inspect_err", function()
    local mod, env = load_script()
    local bad_mt = setmetatable({}, {
      __index = function() error("strict metatable rejects missing key") end,
      __tostring = function() error("strict tostring fails") end,
    })
    local weird_state = setmetatable({
      subscribeToEvent = function() end,
      hasEventSubscriptions = function() return false end,
    }, bad_mt)
    mod.update({}, weird_state, 0.1)
    eq(count(env.logged, "inspect_err"), 0)
    eq(count(env.logged, "MF3BRIDGE cb update args argc=3"), 1)
  end)

  test("bridge script: guiHandleEvent works with strict TF3 7-arg GameScriptStateReadOnly and GameScriptTableHelper", function()
    local mod, env = load_script()
    local state = make_tf3_state()
    mod.update({}, state, 0.2)
    local readonly_state = make_tf3_state({ readonly = true })
    local gui_table = make_tf3_gui_table()
    mod.guiHandleEvent({}, readonly_state, gui_table, "", "streetBuilder", "builder.proposalCreate",
      { native_road_proposal(), {} })
    eq(#env.staged, 1)
    eq(count(env.logged, "MF3BRIDGE cb guiHandleEvent args argc=7"), 1)
    eq(count(env.logged, "guiHandleEvent first streetBuilder/builder.proposalCreate"), 1)
  end)

  test("bridge script: guiHandleEvent logs unmatched argument layout once", function()
    local mod, env = load_script()
    mod.guiHandleEvent("x", 123)
    mod.guiHandleEvent("y", 456)
    local count = 0
    for _, line in ipairs(env.logged) do
      if line:find("guiHandleEvent unmatched argc=2 types=string,number", 1, true) then count = count + 1 end
    end
    eq(count, 1)
  end)

  test("bridge script: an empty preview is reported once with its shape, not silently", function()
    local mod, env = load_script()
    local empty = { toAdd = {}, toRemove = {}, proposal = { addedNodes = {}, addedSegments = {} } }
    mod.guiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate", { empty, {} })
    eq(#env.staged, 0)
    local found = false
    for _, line in ipairs(env.logged) do
      if line:find("-> empty_proposal", 1, true) and line:find("addedNodes=table#0", 1, true) then found = true end
    end
    t.truthy(found, "no 'empty_proposal' diagnostic line")
  end)

  test("bridge script: a proposal the codec rejects logs the encode error and its shape", function()
    local mod, env = load_script()
    local bad = native_road_proposal()
    bad.proposal.addedNodes[1].comp.position = { x = "a", y = 0, z = 0 }
    mod.guiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate", { bad, {} })
    eq(#env.staged, 0)
    local found = false
    for _, line in ipairs(env.logged) do
      if line:find("build capture: result", 1, true) and line:find("Vec3f", 1, true) then found = true end
    end
    t.truthy(found, "no diagnostic line with the encode error")
  end)

  test("bridge replay: type 52 WorldBuildProposal runs in gui role under ReplayScope with diag", function()
    local mock = require("mock_api")
    local wire = require("mf3_codec.wire")
    local schema = require("mf3_codec.schema")
    local mf3_replay = require("mf3_bridge.content.mf3_replay")
    local api = mock.new({ strict_tf3_userdata = true })
    local prop = native_road_proposal()
    prop.proposal.addedSegments[1].comp.roadType = api.type.enum.RoadType.STREET
    local payload = assert(codec.encode(52, {
      proposal = prop, context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local jobs = {
      gui = { { job_id = 42, tick = 100, client_id = 0, client_seq = 1, company_id = 1, type_id = 52, data = payload } },
      sim = {},
    }
    local acks = {}
    local diags = {}
    local scope_depth = 0
    local replayer, rerr = mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = {
        ping = function() return { protocol = "bridge_v1" } end,
        poll_replay = function(role)
          local q = jobs[role]
          if q and #q > 0 then return table.remove(q, 1) end
          return nil
        end,
        ack_replay = function(id, ok) acks[#acks + 1] = { id = id, ok = ok }; return true end,
        begin_replay_scope = function() scope_depth = scope_depth + 1; return true end,
        end_replay_scope = function() scope_depth = scope_depth - 1; return true end,
      },
      diag = function(line) diags[#diags + 1] = line end,
    })
    eq(rerr, nil)
    local n, perr = replayer.pump(api, "gui")
    eq(perr, nil)
    eq(n, 1)
    eq(scope_depth, 0)
    eq(#acks, 1)
    eq(acks[1].id, 42)
    eq(acks[1].ok, true)
    eq(#api.sent, 1)
    local has_gui_log, has_pre_log = false, false
    for _, line in ipairs(diags) do
      if line:find("MF3BRIDGE replay_gui job=42 tick=100 ok=1", 1, true) then has_gui_log = true end
      if line:find("MF3BRIDGE prop pre", 1, true) then has_pre_log = true end
    end
    t.truthy(has_gui_log, "missing MF3BRIDGE replay_gui diagnostic")
    t.truthy(has_pre_log, "missing MF3BRIDGE prop pre diagnostic")
  end)

  test("mf3_replay: a build refused by the reference guard is acked as failed and asks for a resync (D-156)", function()
    local wire = require("mf3_codec.wire")
    local schema = require("mf3_codec.schema")
    local mf3_replay = require("mf3_bridge.content.mf3_replay")
    local fake_codec = setmetatable({
      replay = function() return nil, "refs_guard: refs guard: refused problems=1 [rmEdge absent 7]" end,
    }, { __index = codec })
    local jobs = { gui = { { job_id = 9, tick = 3, client_id = 0, client_seq = 1, company_id = 1, type_id = 52, data = "x" } }, sim = {} }
    local acks, resyncs, logs, order = {}, {}, {}, {}
    local resync_reply = { true, "queued" }
    local replayer = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = fake_codec,
      native = {
        ping = function() return { protocol = "bridge_v1" } end,
        poll_replay = function(role)
          local q = jobs[role]
          if q and #q > 0 then return table.remove(q, 1) end
          return nil
        end,
        ack_replay = function(id, ok, detail) order[#order + 1] = "ack"; acks[#acks + 1] = { id = id, ok = ok, detail = detail }; return true end,
        begin_replay_scope = function() order[#order + 1] = "begin"; return true end,
        end_replay_scope = function() order[#order + 1] = "end"; return true end,
        trigger_resync = function(reason)
          order[#order + 1] = "resync"
          resyncs[#resyncs + 1] = reason
          return resync_reply[1], resync_reply[2]
        end,
      },
      log = function(l) logs[#logs + 1] = l end,
      diag = function() end,
    }))
    eq(replayer.pump({}, "gui"), 1)
    eq(#acks, 1)
    eq(acks[1].ok, false)
    t.truthy(tostring(acks[1].detail):find("refs_guard", 1, true))
    t.deep_eq(resyncs, { "refs_guard" })
    -- the resync is no part of the replay: it comes after the scope has ended and the ack is sent
    t.deep_eq(order, { "begin", "end", "ack", "resync" })
    local saw = false
    for _, l in ipairs(logs) do if l:find("replay refs_guard resync job=9 requested=true", 1, true) then saw = true end end
    t.truthy(saw, table.concat(logs, "\n"))
    -- a join cannot start a resync: the refusal is logged as a difference that stays
    jobs.gui[1] = { job_id = 11, tick = 5, client_id = 0, client_seq = 3, company_id = 1, type_id = 52, data = "x" }
    resync_reply = { false, "not_host" }
    eq(replayer.pump({}, "gui"), 1)
    local warned = false
    for _, l in ipairs(logs) do
      if l:find("WARN replay refs_guard: a refused build is NOT repaired here job=11", 1, true) then warned = true end
    end
    t.truthy(warned, table.concat(logs, "\n"))
    resync_reply = { true, "queued" }
    -- any other failure asks for nothing
    jobs.gui[1] = { job_id = 10, tick = 4, client_id = 0, client_seq = 2, company_id = 1, type_id = 52, data = "x" }
    fake_codec.replay = function() return nil, "factory: Unknown exception" end
    eq(replayer.pump({}, "gui"), 1)
    eq(#resyncs, 2)
  end)

  test("mf3_replay: the deferred step of a station build re-enters the replay scope (D-121)", function()
    local mock = require("mock_api")
    local wire = require("mf3_codec.wire")
    local schema = require("mf3_codec.schema")
    local mf3_replay = require("mf3_bridge.content.mf3_replay")
    local api = mock.new({ native_api = true })
    local payload = assert(codec.encode(52, {
      proposal = {
        toAdd = {
          { fileName = "station/road/street_station.con", params = { seed = 2 },
            transf = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 50,60,0,1 }, playerEntity = 16693, name = "Snapped Bus" },
        },
        toRemove = {},
        proposal = {
          addedNodes = {
            { entity = -1, comp = { position = { x = 50, y = 60, z = 0 } } },
            { entity = -2, comp = { position = { x = 60, y = 60, z = 0 } } },
          },
          addedSegments = {
            { entity = -3, type = 0, comp = {
                node0 = -1, node1 = -2,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "::/infrastructure/constructions/station_road.street_template", objects = {},
                laneConfigs = { { speed = 20, width = 3, height = 0.3, forward = true,
                                  transportModes = { CAR = true }, offset = 0 } } } },
            { entity = -4, type = 0, comp = {
                node0 = -2, node1 = 42,
                tangent0 = { x = 10, y = 0, z = 0 }, tangent1 = { x = 10, y = 0, z = 0 },
                type = 0, typeIndex = -1, roadType = 1,
                roadTemplate = "standard/town_small_new.lua", objects = {} } },
          },
          removedNodes = {}, removedSegments = {},
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }, { api = api }))
    local jobs = { gui = { { job_id = 7, tick = 5, client_id = 0, client_seq = 1, company_id = 1, type_id = 52, data = payload } }, sim = {} }
    local scope_depth, max_depth_in_cb = 0, nil
    local replayer = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec,
      native = {
        ping = function() return { protocol = "bridge_v1" } end,
        poll_replay = function(role)
          local q = jobs[role]
          if q and #q > 0 then return table.remove(q, 1) end
          return nil
        end,
        ack_replay = function() return true end,
        begin_replay_scope = function() scope_depth = scope_depth + 1; return true end,
        end_replay_scope = function() scope_depth = scope_depth - 1; return true end,
      },
      diag = function() end,
    }))
    local orig = api.cmd.makeWorldBuildProposalCmd
    local in_callback = false
    api.cmd.makeWorldBuildProposalCmd = function(...)
      if in_callback then max_depth_in_cb = scope_depth end
      return orig(...)
    end
    local n = replayer.pump(api, "gui")
    eq(n, 1)
    eq(scope_depth, 0)
    eq(#api.made, 1) -- the dry run only
    -- the callback arrives later, outside the scope of the job
    in_callback = true
    api.callbacks[1]({ proposal = { toAdd = { { __struct = "ConstructionEntity" } } } }, false)
    eq(max_depth_in_cb, 1)
    eq(scope_depth, 0)
    eq(#api.made, 2)
    eq(api.made[2].args[1].__struct, "Proposal")
  end)

  test("mf3_replay: passes build_native_forms into codec.replay ctx for type 52", function()
    local wire = require("mf3_codec.wire")
    local schema = require("mf3_codec.schema")
    local mf3_replay = require("mf3_bridge.content.mf3_replay")

    local function run_case(enabled_fn)
      local seen_ctx = nil
      local logs = {}
      local job_sent = false
      local native_stub = {
        ping = function() return { protocol = "bridge_v1" } end,
        poll_replay = function(role)
          if role == "gui" and not job_sent then
            job_sent = true
            return { job_id = 11, tick = 20, client_id = 0, client_seq = 1, company_id = 1, type_id = 52, data = "payload" }
          end
          return nil
        end,
        ack_replay = function() return true end,
        begin_replay_scope = function() return true end,
        end_replay_scope = function() return true end,
        build_native_forms_enabled = enabled_fn,
      }
      local replayer = assert(mf3_replay.new({
        wire = wire,
        schema = schema,
        codec = {
          replay = function(_api, _data, ctx)
            seen_ctx = ctx
            return true
          end,
        },
        native = native_stub,
        log = function(line) logs[#logs + 1] = line end,
      }))
      local n, err = replayer.pump({}, "gui")
      eq(err, nil)
      eq(n, 1)
      return seen_ctx, logs
    end

    local ctx_on, logs_on = run_case(function() return true, nil end)
    eq(ctx_on.build_native_forms, true)
    local found_on = false
    for _, line in ipairs(logs_on) do
      if line == "MF3BRIDGE build native forms=on" then found_on = true end
    end
    t.truthy(found_on, "expected MF3BRIDGE build native forms=on log")

    local ctx_off, logs_off = run_case(function() return false, nil end)
    eq(ctx_off.build_native_forms, false)
    local found_off = false
    for _, line in ipairs(logs_off) do
      if line == "MF3BRIDGE build native forms=off" then found_off = true end
    end
    t.truthy(found_off, "expected MF3BRIDGE build native forms=off log")

    local ctx_absent = run_case(nil)
    eq(ctx_absent.build_native_forms, false)
  end)
end
