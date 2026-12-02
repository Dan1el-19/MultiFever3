-- TF3 script entry point for mf3_resync (clean-room, no globals except data()).
-- Loads mf3_resync_core under pcall so a require failure never aborts TF3's mod loader.
local function load_core()
  local ok, core = pcall(require, "mf3_resync_core")
  if ok and type(core) == "table" then return core end
  ok, core = pcall(require, "mf3_resync_1::/mf3_resync_core.lua")
  if ok and type(core) == "table" then return core end
  pcall(print, "MF3RESYNC failed to require mf3_resync_core:", tostring(core))
  return nil
end

local core = load_core()
local driver = core and core.new({
  log = function(msg) pcall(print, msg) end,
}) or nil

local mod = {}

mod.guiUpdate = function()
  if driver ~= nil then
    pcall(driver.gui_update, app, api)
  end
end

function data()
  return mod
end

return mod
