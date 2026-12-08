-- In-game entry of the UI probe (GUI state). Two ways in, both optional:
--   * react-plugin on ModEntryPointExtension (mf3_ui_probe.res.lua): on its first step it runs the read-only
--     inventory and, in mode "gallery", opens a window with the gallery page;
--   * react-replacement-config (mf3_ui_probe_wrap.res.lua): the mechanism that is known to run in the GUI state
--     (mf3_bridge uses it); `doReplace` only runs the inventory, so a failing plugin does not cost the result.
-- Settings come from environment variables, see mf3_ui_probe_run.lua. The form of the plugin follows
-- mod/mf3_ui_1 (build 40444, [DO WERYFIKACJI W GRZE]).

local M = {}

local MOD_ID = "mf3_ui_probe_1"
local G = _G

local function log(msg)
  pcall(print, "MF3UIP script: " .. tostring(msg))
end

local function game_require()
  local fn = G["ug_require"]
  if type(fn) == "function" then return fn end
  return nil
end

local function load_mod_module(name)
  local fn = game_require() or require
  local ok, mod = pcall(fn, MOD_ID .. "::/" .. name .. ".lua")
  if ok and mod ~= nil then return mod end
  error("cannot load " .. name .. ": " .. tostring(mod))
end

local function build_env()
  return {
    state = "game", mod_id = MOD_ID, load = load_mod_module,
    G = G, api = G["api"], app = G["app"], react_internal = G["_react"],
    ug_require = game_require(), require = require, print = print, getenv = os.getenv, clock = os.clock,
    debug = G["debug"], io = G["io"], os = G["os"], package = G["package"],
  }
end

local report = nil
local env = nil
local run = nil

local function ensure_started()
  if report ~= nil then return report end
  local ok, err = pcall(function()
    env = build_env()
    run = load_mod_module("mf3_ui_probe_run")
    report = run.start(env)
  end)
  if not ok then
    report = { ok = false, reason = tostring(err) }
    log("start failed: " .. tostring(err))
  end
  return report
end

local window_recipe = nil
local window_open = false

local function open_window(gallery)
  if window_open or window_recipe == nil then return window_open end
  local ok, err = pcall(function()
    local game = report.summary.modules["::/gui/main/game.tl"]
    local ref = game.game_react_globals.getDefaultWindowContainer()
    if ref == nil or ref:hasExpired() then error("no window container") end
    local api = ref:get():getApi()
    api.addSingletonWindow(window_recipe, {
      onClose = function()
        window_open = false
        pcall(function() api.removeAllWindows(window_recipe) end)
      end,
    })
  end)
  if not ok then
    report.sink.emit("game", "window not opened: " .. tostring(err))
    return false
  end
  window_open = true
  report.sink.emit("game", "window opened")
  return true
end

local function register()
  local fn = game_require()
  if fn == nil then return end
  local react = fn("::/gui/main/react.lua")
  local builtin = fn("::/gui/main/builtin.lua")
  local entry = fn("::/gui/main/mod_entry_point.tl")
  if react == nil or builtin == nil or entry == nil or entry.ModEntryPointExtension == nil then
    log("UI modules not available")
    return
  end
  local recipe = react.RegisterPluginRecipe(entry.ModEntryPointExtension, "MF3ProbeEntry", function(_params)
    react.onStep(function()
      if window_open or window_recipe ~= nil then return end
      local rep = ensure_started()
      if not rep or not rep.ok then return end
      window_recipe = false
      if rep.settings.mode ~= "gallery" then return end
      local gallery, why = run.build_gallery(env, rep)
      if not gallery then return end
      window_recipe = react.RegisterWrapperRecipe("MF3UIProbeWindow", builtin.Window, function(wp)
        return builtin.Window({
          title = "MF3 UI probe", id = "window.mf3.uiprobe", initialX = 0.5, initialY = 0.1,
          movable = true, closable = true, autoFocusOnBecomingVisible = false, onClose = wp["onClose"],
          content = builtin.BoxLayout({ children = { gallery.page({}) } }),
        })
      end)
      open_window(gallery)
    end)
    return builtin.BoxLayout({ children = {} })
  end)
  M["MF3ProbeEntry"] = recipe
end

-- react-replacement-config entry: inventory only
M.doReplace = function(_replacement_api)
  ensure_started()
end

if game_require() ~= nil then
  local ok, err = pcall(register)
  if not ok then log("register failed: " .. tostring(err)) end
end

function data()
  return M
end

return M
