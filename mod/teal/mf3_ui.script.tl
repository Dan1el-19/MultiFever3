-- MF3 session window (minimal UI v1): shows the state of the MultiFever3 session and, for the
-- host, a manual resync button. Teal source; `content/mf3_ui.script.lua` is generated from it
-- (tools/teal/tlcheck.lua --gen) and is what the game loads.
--
-- Runs in the game's UI Lua state as a `react-plugin ::ModEntryPointExtension` (see
-- content/mf3_ui.res.lua). Talks to mf3_bridge.dll only through mod mf3_bridge's `mf3_native`
-- (os.getenv IPC): reads `resync.status` and `cmd.status`, sends `resync.trigger`. It does NOT
-- start or stop a session: Host/Join stay in mf3\config.txt (`sync=host|join`); the window shows
-- what the config produced. Texts are English on purpose (font coverage unknown).
--
-- The call shapes of the game's React API (RegisterPluginRecipe, RegisterWrapperRecipe, Window,
-- TextView, Button, addSingletonWindow, getDefaultWindowContainer) follow MPFever's UI code for
-- build 40444 (mpfever_ui.script.lua, mpfever_bar.res.lua; GPL-3.0-or-later; listed in
-- THIRD_PARTY_LICENSES.txt). No code was copied. All of it is [DO WERYFIKACJI W GRZE].
--
-- Zero globals except `data()` (AGENTS.md §2.6).

local record State<T>
  old: function(self: State<T>): T
  set: function(self: State<T>, value: T)
end

local record React
  RegisterPluginRecipe: function(extension: any, name: string, render: function(params: any): any): any
  RegisterWrapperRecipe: function(name: string, base: any, render: function(wp: {string:any}): any): any
  useState: function<T>(initial: T): State<T>
  onStep: function(fn: function())
  onStepTimer: function(fn: function(), seconds: number)
  onUnmount: function(fn: function())
end

local record Builtin
  Window: function(props: {string:any}): any
  BoxLayout: function(props: {string:any}): any
  Component: function(props: {string:any}): any
  TextView: function(props: {string:any}): any
  Button: function(props: {string:any}): any
  type: {string:{string:any}}
end

local record WindowApi
  -- Plain functions (called with a dot, as MPFever does), not methods.
  addSingletonWindow: function(recipe: any, props: {string:any})
  removeAllWindows: function(recipe: any)
end

local record WindowContainer
  getApi: function(self: WindowContainer): WindowApi
end

local record WindowContainerRef
  hasExpired: function(self: WindowContainerRef): boolean
  get: function(self: WindowContainerRef): WindowContainer
end

local record GameModule
  record Globals
    getDefaultWindowContainer: function(): WindowContainerRef
  end
  game_react_globals: Globals
end

local record EntryPointModule
  ModEntryPointExtension: any
end

-- The `mf3_native` client of mod mf3_bridge (declared in mod/tealdef/mf3_native.d.tl).
local record Native
  status: function(): string, string
  resync_status: function(): string, string
  trigger_resync: function(reason?: string): boolean, string
end

-- ---------------------------------------------------------------- view model (pure, unit-tested)

local record View
  level: string        -- "idle" | "ok" | "warn" | "error"
  headline: string
  lines: {string}
  can_resync: boolean
end

local record Input
  resync: string       -- body of `resync.status` (nil when unavailable)
  resync_err: string
  cmd: string          -- body of `cmd.status` (nil when unavailable)
  cmd_err: string
end

local record Model
  parse: function(s: string): {string:string}
  build: function(inp: Input): View
  key: function(v: View): string
end

local model: Model = {}

-- "state=running role=host provider=1" and "pending=0:inflight=0:paused=0" -> {key = value}
function model.parse(s: string): {string:string}
  local out: {string:string} = {}
  if s == nil then
    return out
  end
  for k, v in string.gmatch(s, "([%w_]+)=([^%s:]*)") do
    out[k] = v
  end
  return out
end

local function dash(v: string): string
  if v == nil or v == "" then
    return "-"
  end
  return v
end

function model.build(inp: Input): View
  local have_r = inp.resync ~= nil and inp.resync ~= ""
  local have_c = inp.cmd ~= nil and inp.cmd ~= ""
  if not have_r and not have_c then
    return {
      level = "error",
      headline = "No answer from mf3_bridge",
      lines = {
        "resync.status: " .. dash(inp.resync_err),
        "cmd.status: " .. dash(inp.cmd_err),
        "Check mf3\\config.txt (lua_bridge=1, resync_provider=1) and bridge.log.",
      },
      can_resync = false,
    }
  end

  local r = model.parse(inp.resync)
  local c = model.parse(inp.cmd)
  local role = r["role"]
  local state = r["state"]
  local lines: {string} = {}
  local level = "idle"
  local headline = "Bridge up, no sync runtime"

  if have_r then
    lines[#lines + 1] = "Role: " .. dash(role) .. "    State: " .. dash(state)
    if r["resyncing"] == "1" then
      level, headline = "warn", "Resync in progress"
    elseif role == "off" then
      level, headline = "idle", "Sync is off (mf3\\config.txt: sync=host or sync=join)"
    elseif state == "running" then
      level = "ok"
      if role == "host" then
        headline = "Connected: host"
      elseif role == "join" then
        headline = "Connected: client"
      else
        headline = "Running (" .. dash(role) .. ")"
      end
    elseif state == "connecting" then
      level, headline = "warn", "Connecting..."
    elseif state == "waiting" then
      level, headline = "idle", "Waiting for the world to load"
    elseif state == "stopped" then
      level, headline = "error", "Session stopped (see bridge.log)"
    else
      level, headline = "error", "Unknown state: " .. dash(state)
    end
    lines[#lines + 1] = "Resync: started " .. dash(r["started"]) .. ", completed " .. dash(r["completed"])
      .. ", failed " .. dash(r["failed"]) .. "    save provider: " .. (r["provider"] == "1" and "yes" or "no")
  else
    lines[#lines + 1] = "resync.status: " .. dash(inp.resync_err)
  end

  if have_c then
    lines[#lines + 1] = "Commands: pending " .. dash(c["pending"]) .. ", in flight " .. dash(c["inflight"])
      .. ", ok " .. dash(c["ok"]) .. ", failed " .. dash(c["fail"]) .. "    paused: "
      .. (c["paused"] == "1" and "yes" or "no")
  else
    lines[#lines + 1] = "cmd.status: " .. dash(inp.cmd_err)
  end

  return {
    level = level,
    headline = headline,
    lines = lines,
    can_resync = have_r and role == "host" and state == "running" and r["provider"] == "1"
      and r["resyncing"] ~= "1",
  }
end

-- Stable text key: the window is re-rendered only when it changes.
function model.key(v: View): string
  return v.level .. "|" .. v.headline .. "|" .. table.concat(v.lines, "|") .. "|" .. (v.can_resync and "1" or "0")
end

-- ---------------------------------------------------------------- game glue

local M: {string:any} = { model = model }

local TAG = "MF3UI "

local function log(msg: string)
  pcall(print, TAG .. msg)
end

-- The UI state's own require (`ug_require`); falls back to `require`. Returns nil on failure.
local function ug_require_fn(): function(string): any
  local fn = (_G as {string:any})["ug_require"]
  if fn == nil then
    return nil
  end
  return fn as function(string): any
end

local function load_module(path: string): any
  local fn = ug_require_fn()
  if fn == nil then
    fn = require as function(string): any
  end
  local ok, mod = pcall(fn, path)
  if ok and mod ~= nil then
    return mod
  end
  log("cannot load " .. path .. ": " .. tostring(mod))
  return nil
end

local current: View = model.build({})
local native: Native = nil
local window_recipe: any = nil
local window_open = false
local opened_once = false

local function poll(): boolean
  local inp: Input = {}
  if native ~= nil then
    inp.resync, inp.resync_err = native.resync_status()
    inp.cmd, inp.cmd_err = native.status()
  else
    inp.resync_err, inp.cmd_err = "mf3_native unavailable", "mf3_native unavailable"
  end
  current = model.build(inp)
  return inp.resync ~= nil or inp.cmd ~= nil
end

local function default_window_api(): WindowApi
  local ok, api = pcall(function(): WindowApi
    local game = load_module("::/gui/main/game.tl") as GameModule
    if game == nil then
      return nil
    end
    local ref = game.game_react_globals.getDefaultWindowContainer()
    if ref == nil or ref:hasExpired() then
      return nil
    end
    return ref:get():getApi()
  end)
  if ok then
    return api
  end
  log("window api: " .. tostring(api))
  return nil
end

local function install(react: React, builtin: Builtin)
  window_recipe = react.RegisterWrapperRecipe("MF3SessionWindow", builtin.Window, function(wp: {string:any}): any
    -- Hooks first, the same ones on every render.
    local key = react.useState("")
    react.onStepTimer(function()
      poll()
      local k = model.key(current)
      if key:old() ~= k then
        key:set(k)
      end
    end, 0.5)
    react.onUnmount(function()
      window_open = false
    end)

    local vertical = builtin.type["Orientation"]["Vertical"]
    local children: {any} = {
      builtin.TextView({ meta = { class = "font-scale-headline" }, text = current.headline }),
    }
    for _, line in ipairs(current.lines) do
      children[#children + 1] = builtin.TextView({ meta = { class = "font-scale-body" }, text = line })
    end
    if current.can_resync then
      children[#children + 1] = builtin.Button({
        meta = { class = "secondary", tooltip = "Host only: reload the host's save on every client" },
        content = builtin.TextView({ meta = { class = "font-scale-body" }, text = "Manual resync" }),
        onClick = function()
          if native ~= nil then
            local ok, detail = native.trigger_resync("ui")
            log("manual resync ok=" .. tostring(ok) .. " detail=" .. tostring(detail))
          end
        end,
      })
    end
    return builtin.Window({
      title = "MultiFever3",
      id = "window.mf3.session",
      initialX = 0.99,
      initialY = 0.1,
      movable = true,
      closable = true,
      -- it opens by itself: it must not take the keyboard from the game
      autoFocusOnBecomingVisible = false,
      onClose = wp["onClose"],
      content = builtin.BoxLayout({ orientation = vertical, children = children }),
    })
  end)
end

local function open_window(): boolean
  if window_open or window_recipe == nil then
    return window_open
  end
  local api = default_window_api()
  if api == nil then
    return false
  end
  local ok, err = pcall(function(): any
    api.addSingletonWindow(window_recipe, {
      onClose = function()
        window_open = false
        pcall(function(): any
          api.removeAllWindows(window_recipe)
          return nil
        end)
      end,
    })
    return nil
  end)
  if not ok then
    log("window not opened: " .. tostring(err))
    return false
  end
  window_open = true
  return true
end

-- Registration: only inside the game's UI state (the plain-Lua unit tests have no `ug_require`).
local function register()
  local react = load_module("::/gui/main/react.lua") as React
  local builtin = load_module("::/gui/main/builtin.lua") as Builtin
  local entry = load_module("::/gui/main/mod_entry_point.tl") as EntryPointModule
  if react == nil or builtin == nil or entry == nil or entry.ModEntryPointExtension == nil then
    log("UI modules not available, window disabled")
    return
  end
  native = load_module("mf3_bridge_1::/mf3_native.lua") as Native
  install(react, builtin)
  local recipe = react.RegisterPluginRecipe(entry.ModEntryPointExtension, "MF3Entry", function(_params: any): any
    -- Mounted for the whole game; invisible. Opens the window once, at a step, when the bridge answers.
    react.onStep(function()
      if opened_once then
        return
      end
      if poll() then
        opened_once = true
        log("bridge answered, opening window: " .. tostring(open_window()))
      end
    end)
    react.onUnmount(function()
      opened_once = false
      window_open = false
    end)
    return builtin.BoxLayout({ children = {} })
  end)
  M["MF3Entry"] = recipe
end

if ug_require_fn() ~= nil then
  local ok, err = pcall(function(): any
    register()
    return nil
  end)
  if not ok then
    log("register failed: " .. tostring(err))
  end
end

global function data(): {string:any}
  return M
end

return M
