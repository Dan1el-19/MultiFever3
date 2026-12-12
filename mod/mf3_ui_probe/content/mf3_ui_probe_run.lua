-- mf3_ui_probe_run: shared start-up of the UI probe for both hosts (the main-menu prefix and the in-game
-- plugin). Reads the settings from environment variables, opens the log, runs the read-only inventory and
-- builds the gallery on request. Never throws; the returned report says what happened.
--
-- Settings (environment variables of the game process; all optional):
--   MF3_UI_PROBE_MODE     "inventory" (default: log only, nothing is drawn) | "gallery" (inventory + page) | "off"
--   MF3_UI_PROBE_RISKY    "1": stages marked `guess` are on from the start
--   MF3_UI_PROBE_STAGES   comma list of stage ids to offer (default all)
--   MF3_UI_PROBE_START    stage id shown first
--   MF3_UI_PROBE_AUTO     seconds per stage: walks through all visible stages by itself, then logs `tour done`
--   MF3_UI_PROBE_OPEN     "1": the menu host shows the gallery from the first draw (no click on the button)
--   MF3_UI_PROBE_DIR      directory for mf3_ui_probe_<state>.log (default: <user data>/mf3 then <user data>)
--
-- env: state ("menu" | "game"), load(name) -> module of this mod, G, api, app, react_internal (_react), ug_require,
-- require, print, getenv, clock, debug, io, os, package. Missing pieces are reported.

local M = {}

local pcall, type, tostring, tonumber, ipairs = pcall, type, tostring, tonumber, ipairs

M.MODULES = { "core", "inventory", "stages", "gallery" }

local function split_ids(s)
  local set, any = {}, false
  for id in tostring(s):gmatch("[^,%s]+") do set[id] = true any = true end
  return any and set or nil
end

function M.settings(getenv)
  local function get(k)
    if type(getenv) ~= "function" then return nil end
    local ok, v = pcall(getenv, k)
    if ok and v ~= nil and v ~= "" then return v end
    return nil
  end
  local mode = get("MF3_UI_PROBE_MODE") or "inventory"
  if mode ~= "inventory" and mode ~= "gallery" and mode ~= "off" then mode = "inventory" end
  return {
    mode = mode,
    allow_risky = get("MF3_UI_PROBE_RISKY") == "1",
    only = get("MF3_UI_PROBE_STAGES") and split_ids(get("MF3_UI_PROBE_STAGES")) or nil,
    start = get("MF3_UI_PROBE_START"),
    auto = tonumber(get("MF3_UI_PROBE_AUTO") or ""),
    open = get("MF3_UI_PROBE_OPEN") == "1",
    dir = get("MF3_UI_PROBE_DIR"),
  }
end

local function join(dir, name)
  dir = tostring(dir):gsub("[/\\]+$", "")
  return dir .. "/" .. name
end

local function log_paths(env, settings, name)
  local paths = {}
  if settings.dir then paths[#paths + 1] = join(settings.dir, name) end
  -- (no type check: the game's functions may be callable tables, probe M4; pcall refuses anything else)
  if env.app and env.app.getUserDataFolder ~= nil then
    local ok, d = pcall(env.app.getUserDataFolder)
    if ok and type(d) == "string" and d ~= "" then
      paths[#paths + 1] = join(d, "mf3/" .. name)
      paths[#paths + 1] = join(d, name)
    end
  end
  paths[#paths + 1] = name
  return paths
end

-- Opens the log and loads the modules; runs nothing against the game.
function M.open(env)
  local report = { ok = false, stage = "start" }
  local ok, err = pcall(function()
    local settings = M.settings(env.getenv)
    report.settings = settings
    if settings.mode == "off" then report.reason = "mode_off" return end

    local mods = {}
    for _, name in ipairs(M.MODULES) do
      report.stage = "load_" .. name
      mods[name] = env.load("mf3_ui_probe_" .. name)
    end
    report.mods = mods

    report.stage = "sink"
    local open = env.io and env.io.open
    local sink = mods.core.sink({
      state = env.state,
      print = env.print,
      open = open and function(path) return open(path, "a") end or nil,
      paths = log_paths(env, settings, "mf3_ui_probe_" .. tostring(env.state) .. ".log"),
    })
    report.sink = sink
    sink.emit("run", "start mode=" .. settings.mode .. " log=" .. tostring(sink.path or "(print only)"))
    report.ok = true
  end)
  if not ok then
    report.ok, report.reason = false, "error at " .. tostring(report.stage) .. ": " .. tostring(err)
  end
  return report
end

-- Read-only inventory of the state (needs a report from open()).
function M.inventory(env, report)
  local ok, err = pcall(function()
    local sink, mods = report.sink, report.mods
    report.stage = "extra_modules"
    local extra
    local eok, em = pcall(env.load, "mf3_ui_probe_modules")
    if eok and type(em) == "table" then extra = em end
    sink.emit("run", "extra module list: " .. (extra and "present" or "none"))

    report.stage = "inventory"
    local inv_env = {
      core = mods.core, G = env.G, api = env.api, app = env.app, react = env.react_internal, state = env.state,
      ug_require = env.ug_require, require = env.require, debug = env.debug, io = env.io, os = env.os,
      package = env.package, getenv = env.getenv, extra_modules = extra,
    }
    report.summary = mods.inventory.run(inv_env, sink)
    report.stage = "done"
  end)
  if not ok then
    report.ok, report.reason = false, "error at " .. tostring(report.stage) .. ": " .. tostring(err)
    if report.sink then report.sink.emit("run", "ERROR " .. report.reason) end
  end
  return report
end

function M.start(env)
  local report = M.open(env)
  if not report.ok then return report end
  return M.inventory(env, report)
end

-- Builds the gallery from a finished start() report. Returns the gallery object or nil, reason.
function M.build_gallery(env, report)
  local ok, g = pcall(function()
    local s = report.summary
    local modules = s and s.modules or {}
    local react = modules["::/gui/main/react.lua"]
    local builtin = modules["::/gui/main/builtin.lua"]
    if type(react) ~= "table" or type(builtin) ~= "table" then error("react.lua or builtin.lua not loaded") end
    return report.mods.gallery.new({
      react = react, builtin = builtin, api = env.api, sink = report.sink, stages = report.mods.stages,
      menuUi = modules["::/gui/menu/menu_icon_react_util.tl"], guiUtil = modules["::/gui/main/gui_react_util.tl"],
      classes = s.classes, mod_id = env.mod_id or "mf3_ui_probe_1", clock = env.clock,
      settings = report.settings,
    })
  end)
  if ok then return g end
  if report.sink then report.sink.emit("run", "gallery not built: " .. tostring(g)) end
  return nil, tostring(g)
end

return M
