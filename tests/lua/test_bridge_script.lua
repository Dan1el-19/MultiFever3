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
    local veto = mod.gsGuiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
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
    mod.gsGuiHandleEvent("streetBuilder", "builder.proposalCreate", { native_road_proposal(), {} })
    eq(#env.staged, 1)
  end)

  test("bridge script: without a bridge nothing is staged and nothing throws", function()
    local mod, env = load_script({ bridge_absent = true })
    mod.gsGuiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
      { native_road_proposal(), {} })
    eq(#env.staged, 0)
  end)

  test("bridge script: the first event of each kind leaves a line in the bridge log", function()
    local mod, env = load_script()
    for _ = 1, 5 do
      mod.gsGuiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate",
        { native_road_proposal(), {} })
    end
    mod.gsGuiHandleEvent({}, {}, {}, "src", "vehicleStore", "mission.buyVehicle", {})
    local function count(list, needle)
      local n = 0
      for _, line in ipairs(list) do if line:find(needle, 1, true) then n = n + 1 end end
      return n
    end
    eq(count(env.logged, "gsGuiHandleEvent first streetBuilder/builder.proposalCreate"), 1)
    eq(count(env.logged, "gsGuiHandleEvent first vehicleStore/mission.buyVehicle"), 1)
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

  test("bridge script: gsGuiUpdate subscribes guiState to builder events once", function()
    local mod, env = load_script()
    local subs = {}
    local guiState = {
      subscribeToEvent = function(_, ev) subs[#subs + 1] = ev end,
    }
    mod.gsGuiUpdate({}, {}, guiState)
    mod.gsGuiUpdate({}, {}, guiState)
    t.deep_eq(subs, {
      "builder.proposalCreate",
      "builder.proposalPrepareForApply",
      "builder.proposalApply",
    })
    local count = 0
    for _, line in ipairs(env.logged) do
      if line:find("gsGuiUpdate subscribed mode=events", 1, true) then count = count + 1 end
    end
    eq(count, 1)
  end)

  test("bridge script: gsGuiUpdate falls back to subscribeToAllEvents when subscribeToEvent fails", function()
    local mod, env = load_script()
    local all_calls = 0
    local guiState = {
      subscribeToAllEvents = function() all_calls = all_calls + 1 end,
    }
    mod.gsGuiUpdate({}, {}, guiState)
    mod.gsGuiUpdate({}, {}, guiState)
    eq(all_calls, 1)
    local found = false
    for _, line in ipairs(env.logged) do
      if line:find("gsGuiUpdate subscribed mode=all", 1, true) then found = true end
    end
    t.truthy(found, "no mode=all diagnostic line")
  end)

  test("bridge script: gsGuiHandleEvent logs unmatched argument layout once", function()
    local mod, env = load_script()
    mod.gsGuiHandleEvent("x", 123)
    mod.gsGuiHandleEvent("y", 456)
    local count = 0
    for _, line in ipairs(env.logged) do
      if line:find("gsGuiHandleEvent unmatched argc=2 types=string,number", 1, true) then count = count + 1 end
    end
    eq(count, 1)
  end)

  test("bridge script: an empty preview is reported once with its shape, not silently", function()
    local mod, env = load_script()
    local empty = { toAdd = {}, toRemove = {}, proposal = { addedNodes = {}, addedSegments = {} } }
    mod.gsGuiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate", { empty, {} })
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
    mod.gsGuiHandleEvent({}, {}, {}, "src", "streetBuilder", "builder.proposalCreate", { bad, {} })
    eq(#env.staged, 0)
    local found = false
    for _, line in ipairs(env.logged) do
      if line:find("build capture: result", 1, true) and line:find("Vec3f", 1, true) then found = true end
    end
    t.truthy(found, "no diagnostic line with the encode error")
  end)
end
