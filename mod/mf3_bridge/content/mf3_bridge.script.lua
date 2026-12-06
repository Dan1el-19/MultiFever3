-- TF3 script entry point for mod/mf3_bridge (clean-room, zero globals except data()).
-- Protects all require calls under pcall so a missing codec/module never aborts TF3's loader.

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
  return {
    wire = wire,
    schema = schema,
    codec = codec,
    native = native,
    ui_wrap = ui_wrap,
    replay_mod = replay_mod,
    build_capture_mod = build_capture_mod,
    get_api = function() return api end,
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
if deps then
  replay_driver = deps.replay_mod.new(deps)
  if deps.build_capture_mod then
    build_capture = deps.build_capture_mod.new(deps)
  end
end

local mod = {}

mod.gsUpdate = function()
  if replay_driver ~= nil then
    pcall(replay_driver.pump, api, "sim")
  end
end

local gui_events_subscribed = false
local gui_subscribe_failed_logged = false
local gui_unmatched_logged = false

local function subscribe_gui_events(guiState)
  if gui_events_subscribed or guiState == nil then
    return
  end
  local ok_ev, err_ev = pcall(function()
    if guiState.subscribeToEvent == nil then error("missing subscribeToEvent") end
    guiState:subscribeToEvent("builder.proposalCreate")
    guiState:subscribeToEvent("builder.proposalPrepareForApply")
    guiState:subscribeToEvent("builder.proposalApply")
  end)
  if ok_ev then
    gui_events_subscribed = true
    if deps ~= nil then deps.diag("MF3BRIDGE gsGuiUpdate subscribed mode=events") end
    return
  end
  local ok_all, err_all = pcall(function()
    if guiState.subscribeToAllEvents == nil then error("missing subscribeToAllEvents") end
    guiState:subscribeToAllEvents()
  end)
  if ok_all then
    gui_events_subscribed = true
    if deps ~= nil then deps.diag("MF3BRIDGE gsGuiUpdate subscribed mode=all") end
    return
  end
  if not gui_subscribe_failed_logged then
    gui_subscribe_failed_logged = true
    if deps ~= nil then
      deps.diag("MF3BRIDGE gsGuiUpdate subscribe failed: events=" .. tostring(err_ev) ..
        " all=" .. tostring(err_all))
    end
  end
end

mod.gsGuiUpdate = function(_userParams, _state, guiState)
  subscribe_gui_events(guiState)
  if deps ~= nil then
    -- Ensure api.cmd is wrapped in the GUI game-script state as well as React UI.
    pcall(deps.ui_wrap.install, api, deps)
  end
  if replay_driver ~= nil then
    pcall(replay_driver.pump, api, "gui")
  end
end

-- The return value is the game's answer to the event. Normally nil (as before). With
-- build_preview_refuse=1 handle_event can return { errorMessages = {...}, skipRender = false } for
-- builder.proposalCreate: the tool then shows the reason in red and does not build [HIPOTEZA, 40444].
--
-- Argument layout: MPFever's game script receives (userParams, state, guiState, src, id, name, param)
-- [ICH KOD]; for a `guiHandleEventScript` entry of a mod the layout was not recorded in the game
-- ([DO WERYFIKACJI]). The event is therefore located by its name (the first string argument that
-- starts with "builder."), with `id` the argument before and `param` the one after it; when no such
-- argument exists, arguments 5..7 are used for the diagnostic line only.
local gui_events_seen = {}
local gui_events_logged = 0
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

local function arg_types(...)
  local parts = {}
  for i = 1, select("#", ...) do
    parts[#parts + 1] = type((select(i, ...)))
  end
  return table.concat(parts, ",")
end

mod.gsGuiHandleEvent = function(...)
  local id, name, param, argc = locate_event(...)
  if deps ~= nil and type(name) ~= "string" and not gui_unmatched_logged then
    gui_unmatched_logged = true
    deps.diag("MF3BRIDGE gsGuiHandleEvent unmatched argc=" .. tostring(argc) ..
      " types=" .. arg_types(...))
  end
  if deps ~= nil and type(name) == "string" then
    local key = tostring(id) .. "/" .. name
    if not gui_events_seen[key] and gui_events_logged < MAX_GUI_EVENT_LOGS then
      gui_events_seen[key] = true
      gui_events_logged = gui_events_logged + 1
      -- first time per (id, name): proves the entry point is called, and with which arguments
      deps.diag("MF3BRIDGE gsGuiHandleEvent first " .. key .. " argc=" .. tostring(argc) ..
        " types=" .. arg_types(...) .. " capture=" .. tostring(build_capture ~= nil) ..
        " connected=" .. tostring(replay_driver ~= nil and replay_driver.connected))
    end
  end
  if build_capture ~= nil and replay_driver ~= nil and type(name) == "string" then
    -- The capture does not wait for the pump to connect: this entry point can run in another
    -- script instance than gsGuiUpdate, whose `connected` flag would stay false for ever.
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
