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
    log = function(msg) pcall(print, msg) end,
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

mod.gsGuiUpdate = function()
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
mod.gsGuiHandleEvent = function(_, _, _, _, id, name, param)
  if build_capture ~= nil and replay_driver ~= nil and replay_driver.connected then
    local ok, _, _, veto = pcall(build_capture.handle_event, id, name, param)
    if ok and type(veto) == "table" then
      return veto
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
