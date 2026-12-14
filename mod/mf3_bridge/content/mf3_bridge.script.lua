-- TF3 script entry point for mod/mf3_bridge (clean-room, zero globals except data()).
-- Protects all require calls under pcall so a missing codec/module never aborts TF3's loader.
-- Game-script callback layout and sim-side event subscription mirror TF3 base scripts
-- (mission/mission.gs.lua, mission_sim.script.tl, company.script.tl) and MPFever
-- (https://github.com/dkdknight/MPFever, commit a9e75db717cdda0b370f1c9bc21fa9490ecdec67,
-- mod/mpfever_1/content/mpfever.gs.lua and mpfever_bridge.script.lua L3347-3350, L25324-25387,
-- GPL-3.0-or-later; see THIRD_PARTY_LICENSES.txt); serialization stays MF3 binary type 52 (v3).

local function try_require(...)
  local n = select("#", ...)
  local last_err = nil
  for i = 1, n do
    local name = select(i, ...)
    local ok, mod = pcall(require, name)
    if ok and type(mod) == "table" then
      return mod
    end
    last_err = mod
  end
  return nil, last_err
end

local function load_deps()
  local wire, e1 = try_require("mf3_codec.wire", "mf3_bridge_1::/mf3_codec/wire.lua")
  if not wire then return nil, "wire:" .. tostring(e1) end
  local schema, e2 = try_require("mf3_codec.schema", "mf3_bridge_1::/mf3_codec/schema.lua")
  if not schema then return nil, "schema:" .. tostring(e2) end
  local codec, e3 = try_require("mf3_codec.codec", "mf3_bridge_1::/mf3_codec/codec.lua")
  if not codec then return nil, "codec:" .. tostring(e3) end
  local native, e4 = try_require("mf3_native", "mf3_bridge_1::/mf3_native.lua")
  if not native then return nil, "native:" .. tostring(e4) end
  local ui_wrap, e5 = try_require("mf3_ui_wrap", "mf3_bridge_1::/mf3_ui_wrap.lua")
  if not ui_wrap then return nil, "ui_wrap:" .. tostring(e5) end
  local replay_mod, e6 = try_require("mf3_replay", "mf3_bridge_1::/mf3_replay.lua")
  if not replay_mod then return nil, "replay:" .. tostring(e6) end
  local build_capture_mod = try_require("mf3_build_capture", "mf3_bridge_1::/mf3_build_capture.lua")
  local build_wire_mod = try_require("mf3_codec.build_wire", "mf3_bridge_1::/mf3_codec/build_wire.lua")
  local speed_clamp_mod = try_require("mf3_speed_clamp", "mf3_bridge_1::/mf3_speed_clamp.lua")
  local deps_diag = function(msg)
    pcall(print, msg)
    if type(native.log_line) == "function" then pcall(native.log_line, msg) end
  end
  local world_sums_mod = try_require("mf3_world_sums", "mf3_bridge_1::/mf3_world_sums.lua")
  local auto_agent_mod = try_require("mf3_auto_agent", "mf3_bridge_1::/mf3_auto_agent.lua")
  local proposal_mod = try_require("mf3_codec.proposal", "mf3_bridge_1::/mf3_codec/proposal.lua")
  return {
    auto_agent_mod = auto_agent_mod,
    proposal_mod = proposal_mod,
    wire = wire,
    schema = schema,
    codec = codec,
    native = native,
    ui_wrap = ui_wrap,
    speed_clamp_mod = speed_clamp_mod,
    replay_mod = replay_mod,
    build_capture_mod = build_capture_mod,
    get_api = function() return api end,
    -- tree mode of type 52 (D-113): the capture asks native.build_wire_enabled() lazily and, when on,
    -- takes the VM-wide session from here
    build_wire_session = build_wire_mod and function() return build_wire_mod.shared({ on_event = deps_diag }) end or nil,
    world_sums_mod = world_sums_mod,
    log = function(msg) pcall(print, msg) end,
    -- diagnostics: stdout and the bridge log of this process (bridge.log is per process, stdout is
    -- shared by both game instances in a two-instance test)
    diag = function(msg)
      pcall(print, msg)
      if type(native.log_line) == "function" then pcall(native.log_line, msg) end
    end,
  }, nil
end

local deps, dep_err = load_deps()
if not deps then
  pcall(print, "MF3BRIDGE failed to load dependencies:", tostring(dep_err))
end

local replay_driver = nil
local build_capture = nil
local world_sums = nil
local auto_agent = nil
if deps then
  replay_driver = deps.replay_mod.new(deps)
  if deps.world_sums_mod then
    world_sums = deps.world_sums_mod.new(deps)
  end
  if deps.build_capture_mod then
    build_capture = deps.build_capture_mod.new(deps)
    -- the command wrapper asks it whether a type-52 build was already staged by the capture (D-134)
    deps.capture = build_capture
  end
  -- Test automation (config auto_jobs=1, D-122): the agent idles unless the bridge enables it.
  if deps.auto_agent_mod then
    auto_agent = deps.auto_agent_mod.new({
      native = deps.native, codec = deps.codec, proposal = deps.proposal_mod,
      capture = build_capture, world_sums_mod = deps.world_sums_mod,
      get_api = deps.get_api, diag = deps.diag,
    })
  end
end

local mod = {}

local MAX_INSPECT_KEYS = 16
local cb_args_logged = {}

local function sorted_keys_safe(tbl, limit)
  if type(tbl) ~= "table" then
    return nil
  end
  local keys = {}
  local truncated = false
  local ok = pcall(function()
    for k, _ in pairs(tbl) do
      if #keys >= (limit or MAX_INSPECT_KEYS) then
        truncated = true
        break
      end
      keys[#keys + 1] = tostring(k)
    end
  end)
  if not ok then
    return "pairs_err"
  end
  table.sort(keys)
  local out = table.concat(keys, ",")
  if truncated then
    out = out .. ",..."
  end
  return out
end

local function member_type_safe(v, field)
  local ok, t = pcall(function() return type(v[field]) end)
  return ok and t or "err"
end

-- Inspects a callback argument once without mutating native containers (never pairs userdata or
-- indexes arbitrary keys on unknown userdata; probes state/guiState method names only for arg 2/3;
-- uses rawget/pcall on metatables because LuaBridge class metatables may reject raw metamethod keys).
local function inspect_mt_parts(parts, v)
  local ok_mt, mt = pcall(getmetatable, v)
  if not ok_mt then
    parts[#parts + 1] = "mt=get_err"
    return
  end
  if mt == nil then
    return
  end
  if type(mt) == "table" then
    parts[#parts + 1] = "mt{" .. (sorted_keys_safe(mt, 12) or "") .. "}"
    local ok_idx, idx = pcall(rawget, mt, "__index")
    if ok_idx and type(idx) == "table" then
      parts[#parts + 1] = "idx{" .. (sorted_keys_safe(idx, MAX_INSPECT_KEYS) or "") .. "}"
    elseif ok_idx and idx ~= nil then
      parts[#parts + 1] = "idx=" .. type(idx)
    end
    local ok_mem, mem = pcall(rawget, mt, "__members")
    if ok_mem and type(mem) == "table" then
      parts[#parts + 1] = "members{" .. (sorted_keys_safe(mem, MAX_INSPECT_KEYS) or "") .. "}"
    elseif ok_mem and mem ~= nil then
      parts[#parts + 1] = "members=" .. type(mem)
    end
  else
    local ok_s, s = pcall(tostring, mt)
    parts[#parts + 1] = "mt=" .. type(mt) .. (ok_s and (":" .. tostring(s)) or "")
  end
end

local function inspect_arg(v, index)
  local tv = type(v)
  if tv == "table" then
    local parts = { "table{" .. (sorted_keys_safe(v, MAX_INSPECT_KEYS) or "") .. "}" }
    inspect_mt_parts(parts, v)
    return table.concat(parts, " ")
  elseif tv == "userdata" then
    local parts = { "userdata" }
    inspect_mt_parts(parts, v)
    if index == 2 or index == 3 then
      parts[#parts + 1] = string.format("has=%s,sub=%s,all=%s,get=%s,set=%s",
        member_type_safe(v, "hasEventSubscriptions"),
        member_type_safe(v, "subscribeToEvent"),
        member_type_safe(v, "subscribeToAllEvents"),
        member_type_safe(v, "get"),
        member_type_safe(v, "set"))
    end
    return table.concat(parts, " ")
  elseif tv == "string" then
    if #v > 48 then
      return "string(" .. tostring(#v) .. ":" .. v:sub(1, 48) .. "...)"
    end
    return "string(" .. v .. ")"
  end
  return tv
end

local function log_cb_args_once(cb_name, ...)
  if deps == nil or cb_args_logged[cb_name] then
    return
  end
  cb_args_logged[cb_name] = true
  local argc = select("#", ...)
  local parts = {}
  for i = 1, argc do
    local ok, desc = pcall(inspect_arg, (select(i, ...)), i)
    parts[#parts + 1] = "[" .. tostring(i) .. "]=" .. (ok and desc or "inspect_err")
  end
  deps.diag("MF3BRIDGE cb " .. cb_name .. " args argc=" .. tostring(argc) ..
    " " .. table.concat(parts, " "))
end

local sim_events_subscribed = false
local sim_subscribe_failed_logged = false
local sim_events_seen = {}
local sim_events_logged = 0
local sim_unmatched_logged = false
local MAX_SIM_EVENT_LOGS = 20

-- TF3 40444 accepts event subscriptions only on the writable GameScriptStateNotificationHelper
-- passed as arg 2 (`state`) of simulation callbacks (`update` / `handleEvent`); `guiState` (arg 3
-- of `guiUpdate` / `guiHandleEvent`) is a `GameScriptTableHelper` without subscription methods and
-- `state` in GUI callbacks is readonly.
local function subscribe_sim_events(state, source)
  if sim_events_subscribed or state == nil then
    return
  end
  local ok_has, has_sub = pcall(function()
    if state.hasEventSubscriptions == nil then return nil end
    return state:hasEventSubscriptions()
  end)
  local ok_ev, err_ev = pcall(function()
    if state.subscribeToEvent == nil then error("missing subscribeToEvent") end
    state:subscribeToEvent("builder.proposalCreate")
    state:subscribeToEvent("builder.proposalPrepareForApply")
    state:subscribeToEvent("builder.proposalApply")
  end)
  if ok_ev then
    sim_events_subscribed = true
    local ok_now, now_sub = pcall(function()
      if state.hasEventSubscriptions == nil then return nil end
      return state:hasEventSubscriptions()
    end)
    if deps ~= nil then
      deps.diag("MF3BRIDGE " .. source .. " subscribed mode=events had=" ..
        (ok_has and tostring(has_sub) or "err") .. " now=" ..
        (ok_now and tostring(now_sub) or "err"))
    end
    return
  end
  local ok_all, err_all = pcall(function()
    if state.subscribeToAllEvents == nil then error("missing subscribeToAllEvents") end
    state:subscribeToAllEvents()
  end)
  if ok_all then
    sim_events_subscribed = true
    if deps ~= nil then
      deps.diag("MF3BRIDGE " .. source .. " subscribed mode=all had=" ..
        (ok_has and tostring(has_sub) or "err"))
    end
    return
  end
  if not sim_subscribe_failed_logged then
    sim_subscribe_failed_logged = true
    if deps ~= nil then
      deps.diag("MF3BRIDGE " .. source .. " subscribe failed: events=" .. tostring(err_ev) ..
        " all=" .. tostring(err_all))
    end
  end
end

local function arg_types(...)
  local parts = {}
  for i = 1, select("#", ...) do
    parts[#parts + 1] = type((select(i, ...)))
  end
  return table.concat(parts, ",")
end

mod.update = function(...)
  log_cb_args_once("update", ...)
  local _userParams, state = ...
  subscribe_sim_events(state, "update")
  if replay_driver ~= nil then
    pcall(replay_driver.pump, api, "sim")
  end
end

mod.handleEvent = function(...)
  log_cb_args_once("handleEvent", ...)
  local _userParams, state, src, id, name = ...
  subscribe_sim_events(state, "handleEvent")
  local argc = select("#", ...)
  if deps ~= nil and type(name) ~= "string" and not sim_unmatched_logged then
    sim_unmatched_logged = true
    deps.diag("MF3BRIDGE handleEvent unmatched argc=" .. tostring(argc) ..
      " types=" .. arg_types(...))
  end
  if deps ~= nil and type(name) == "string" then
    local key = tostring(id) .. "/" .. name
    if not sim_events_seen[key] and sim_events_logged < MAX_SIM_EVENT_LOGS then
      sim_events_seen[key] = true
      sim_events_logged = sim_events_logged + 1
      deps.diag("MF3BRIDGE handleEvent first " .. key .. " src=" .. tostring(src) ..
        " argc=" .. tostring(argc) .. " types=" .. arg_types(...))
    end
  end
  return nil
end

mod.guiUpdate = function(...)
  log_cb_args_once("guiUpdate", ...)
  if deps ~= nil then
    -- Ensure api.cmd is wrapped in the GUI game-script state as well as React UI.
    pcall(deps.ui_wrap.install, api, deps)
  end
  if replay_driver ~= nil then
    pcall(replay_driver.pump, api, "gui")
  end
  -- World sums (config world_sums=1, D-112): read only when the bridge says the game is paused
  -- and settled, after the replay queue has been drained.
  if world_sums ~= nil and replay_driver ~= nil and replay_driver.connected then
    pcall(world_sums.pump, api)
  end
  -- Build jobs of the test automation, after the replays of the other player.
  if auto_agent ~= nil then
    pcall(auto_agent.pump)
  end
end

-- The return value is the game's answer to the event. Normally nil (as before). With
-- build_preview_refuse=1 guiHandleEvent can return { errorMessages = {...}, skipRender = false }
-- for builder.proposalCreate: the tool then shows the reason in red and does not build
-- (same shape as MPFever G.streetVeto / company.script.tl).
--
-- TF3 passes (userParams, state, guiState, src, id, name, param) (7 args); we also keep name
-- scanning for `builder.*` so unit tests with shorter call shapes work uniformly.
local gui_events_seen = {}
local gui_events_logged = 0
local gui_unmatched_logged = false
local MAX_GUI_EVENT_LOGS = 30

local function locate_event(...)
  local argc = select("#", ...)
  for i = 1, argc do
    local v = select(i, ...)
    if type(v) == "string" and v:find("^builder%.") then
      local id = nil
      if i > 1 then id = (select(i - 1, ...)) end
      local param = nil
      if i < argc then param = (select(i + 1, ...)) end
      return id, v, param, argc
    end
  end
  if argc >= 7 then
    local id, name, param = select(5, ...)
    return id, name, param, argc
  end
  return nil, nil, nil, argc
end

mod.guiHandleEvent = function(...)
  log_cb_args_once("guiHandleEvent", ...)
  local id, name, param, argc = locate_event(...)
  if deps ~= nil and type(name) ~= "string" and not gui_unmatched_logged then
    gui_unmatched_logged = true
    deps.diag("MF3BRIDGE guiHandleEvent unmatched argc=" .. tostring(argc) ..
      " types=" .. arg_types(...))
  end
  if deps ~= nil and type(name) == "string" then
    local key = tostring(id) .. "/" .. name
    if not gui_events_seen[key] and gui_events_logged < MAX_GUI_EVENT_LOGS then
      gui_events_seen[key] = true
      gui_events_logged = gui_events_logged + 1
      -- first time per (id, name): proves the entry point is called, and with which arguments
      deps.diag("MF3BRIDGE guiHandleEvent first " .. key .. " argc=" .. tostring(argc) ..
        " types=" .. arg_types(...) .. " capture=" .. tostring(build_capture ~= nil) ..
        " connected=" .. tostring(replay_driver ~= nil and replay_driver.connected))
    end
  end
  if build_capture ~= nil and replay_driver ~= nil and type(name) == "string" then
    -- The capture does not wait for the pump to connect: this entry point can run in another
    -- script instance than guiUpdate, whose `connected` flag would stay false forever.
    local ready = replay_driver.connected
    if not ready and type(replay_driver.ensure_ready) == "function" then
      local ok_r, r = pcall(replay_driver.ensure_ready)
      ready = ok_r and r == true
    end
    if ready then
      local ok, _, _, veto = pcall(build_capture.handle_event, id, name, param)
      if ok and type(veto) == "table" then
        return veto
      end
    end
  end
  return nil
end

mod.installReactWrap = function()
  if deps ~= nil then
    pcall(deps.ui_wrap.install, api, deps)
    -- the game's speed buttons must not lower the session speed on their own (D-154)
    if deps.speed_clamp_mod then
      local ok, stats, err = pcall(deps.speed_clamp_mod.install, api, { native = deps.native, log = deps.diag })
      if not ok or stats == nil then
        pcall(deps.diag, "MF3BRIDGE speed clamp not installed: " .. tostring(ok and err or stats))
      end
    end
  end
end

-- Called by the game in the React UI Lua state at UI boot, from mf3_ui_wrap.res.lua
-- (`react-replacement-config`: the game runs "<filePath>@<doReplaceFn>", doReplaceFn is the NAME of
-- this field). Same entry point as MPFever's doReplace (mod/mpfever_1/content/mpfever_ui.res.lua and
-- mpfever_ui.script.lua, GPL-3.0-or-later; THIRD_PARTY_LICENSES.txt). Never throws into the loader.
mod.doReplace = function(_replacement_api)
  pcall(mod.installReactWrap)
end

function data()
  return mod
end

return mod
