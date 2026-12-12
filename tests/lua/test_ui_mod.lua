-- Testy moda mf3_ui (mod/mf3_ui_1/content/mf3_ui.script.lua, generowany z src/*.tl): model widoku
-- (czysty) oraz klej z atrapami modulow gry (react/builtin/okno). Nie dotyczy gry: sprawdza, ze
-- kod nie rzuca bledow, nie otwiera okna bez odpowiedzi mostu i wola API w ksztalcie z MPFever.
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/")) or ""
local SCRIPT = ROOT .. "mod/mf3_ui_1/content/mf3_ui.script.lua"

local function load_script(extra)
  local env = setmetatable({}, { __index = _G })
  env._G = env
  for k, v in pairs(extra or {}) do env[k] = v end
  local chunk = assert(loadfile(SCRIPT, "t", env))
  return chunk(), env
end

return function(t)
  local RUNNING = "state=running role=host provider=1 resyncing=0 started=2 completed=1 failed=0"
  local CMD = "pending=0:inflight=0:ok=5:fail=1:timeout=0:late_ack=0:staged=6:paused=0"

  t.test("ui model: parse key=value, spaces and colons", function()
    local M = load_script()
    local m = M.model
    t.eq(m.parse(RUNNING).role, "host")
    t.eq(m.parse(CMD).ok, "5")
    t.eq(m.parse(CMD).paused, "0")
    t.deep_eq(m.parse(nil), {})
  end)

  t.test("ui model: no answer from the bridge is an error", function()
    local v = load_script().model.build({ resync_err = "bridge_absent", cmd_err = "bridge_absent" })
    t.eq(v.level, "error")
    t.eq(v.can_resync, false)
  end)

  t.test("ui model: host running with provider can resync", function()
    local v = load_script().model.build({ resync = RUNNING, cmd = CMD })
    t.eq(v.level, "ok")
    t.eq(v.headline, "Connected: host")
    t.eq(v.can_resync, true)
  end)

  t.test("ui model: client cannot trigger resync; resyncing and stopped", function()
    local m = load_script().model
    local c = m.build({ resync = "state=running role=join provider=1 resyncing=0" })
    t.eq(c.headline, "Connected: client")
    t.eq(c.can_resync, false)
    local r = m.build({ resync = "state=running role=host provider=1 resyncing=1" })
    t.eq(r.level, "warn")
    t.eq(r.can_resync, false)
    t.eq(m.build({ resync = "state=stopped role=host provider=1 resyncing=0" }).level, "error")
    t.eq(m.build({ resync = "state=connecting role=join provider=0 resyncing=0" }).headline, "Connecting...")
    t.eq(m.build({ resync = "state=waiting role=host provider=0 resyncing=0" }).level, "idle")
    t.eq(m.build({ resync = "state=stopped role=off provider=0 resyncing=0" }).level, "idle")
  end)

  t.test("ui model: key changes with the content only", function()
    local m = load_script().model
    local a = m.build({ resync = RUNNING, cmd = CMD })
    local b = m.build({ resync = RUNNING, cmd = CMD })
    local c = m.build({ resync = RUNNING, cmd = CMD:gsub("ok=5", "ok=6") })
    t.eq(m.key(a), m.key(b))
    t.truthy(m.key(a) ~= m.key(c))
  end)

  t.test("ui mod: without ug_require nothing is registered", function()
    local M = load_script()
    t.eq(M.MF3Entry, nil)
  end)

  -- Atrapy modulow gry.
  local function make_game(opts)
    local g = { states = {}, steps = {}, timers = {}, unmounts = {}, windows = {}, removed = 0, logs = {}, resyncs = {} }
    local react = {}
    function react.RegisterPluginRecipe(ext, name, render)
      g.plugin = { ext = ext, name = name, render = render }
      return "plugin:" .. name
    end
    function react.RegisterWrapperRecipe(name, base, render)
      g.wrapper = { name = name, base = base, render = render }
      return "wrapper:" .. name
    end
    function react.useState(initial)
      local st = { v = initial }
      function st:old() return self.v end
      function st:set(v) self.v = v end
      g.states[#g.states + 1] = st
      return st
    end
    function react.onStep(fn) g.steps[#g.steps + 1] = fn end
    function react.onStepTimer(fn, sec) g.timers[#g.timers + 1] = { fn = fn, sec = sec } end
    function react.onUnmount(fn) g.unmounts[#g.unmounts + 1] = fn end
    local builtin = { Window = function(p) return { kind = "Window", p = p } end, type = { Orientation = { Vertical = "V", Horizontal = "H" } } }
    for _, n in ipairs({ "BoxLayout", "Component", "TextView", "Button" }) do
      builtin[n] = function(p) return { kind = n, p = p } end
    end
    local wapi = {
      addSingletonWindow = function(recipe, props) g.windows[#g.windows + 1] = { recipe = recipe, props = props } end,
      removeAllWindows = function() g.removed = g.removed + 1 end,
    }
    local game = { game_react_globals = { getDefaultWindowContainer = function()
      return { hasExpired = function() return false end, get = function() return { getApi = function() return wapi end } end }
    end } }
    local native = {
      status = function() if opts.cmd then return opts.cmd end return nil, "bridge_absent" end,
      resync_status = function() if opts.resync then return opts.resync end return nil, "bridge_absent" end,
      trigger_resync = function(reason) g.resyncs[#g.resyncs + 1] = reason return true, "queued" end,
    }
    local modules = {
      ["::/gui/main/react.lua"] = react,
      ["::/gui/main/builtin.lua"] = builtin,
      ["::/gui/main/mod_entry_point.tl"] = { ModEntryPointExtension = "EXT" },
      ["::/gui/main/game.tl"] = game,
      ["mf3_bridge_1::/mf3_native.lua"] = native,
    }
    g.ug_require = function(path)
      local m = modules[path]
      if m == nil then error("module not found: " .. path) end
      return m
    end
    return g
  end

  local function boot(opts)
    local g = make_game(opts)
    local printed = {}
    local M = load_script({ ug_require = g.ug_require, print = function(...) printed[#printed + 1] = table.concat({ ... }, " ") end })
    g.M, g.printed = M, printed
    return g
  end

  t.test("ui mod: registers the plugin on ModEntryPointExtension and the window recipe", function()
    local g = boot({ resync = RUNNING, cmd = CMD })
    t.eq(g.plugin.ext, "EXT")
    t.eq(g.plugin.name, "MF3Entry")
    t.eq(g.M.MF3Entry, "plugin:MF3Entry")
    t.eq(g.wrapper.name, "MF3SessionWindow")
    t.eq(type(g.wrapper.base), "function")
  end)

  t.test("ui mod: window opens once at a step when the bridge answers", function()
    local g = boot({ resync = RUNNING, cmd = CMD })
    local node = g.plugin.render({})
    t.eq(node.kind, "BoxLayout")
    t.eq(#g.steps, 1)
    g.steps[1]()
    t.eq(#g.windows, 1)
    t.eq(g.windows[1].recipe, "wrapper:MF3SessionWindow")
    g.steps[1]()
    t.eq(#g.windows, 1, "no second window")
  end)

  t.test("ui mod: window does not open without a bridge answer", function()
    local g = boot({})
    g.plugin.render({})
    g.steps[1]()
    g.steps[1]()
    t.eq(#g.windows, 0)
  end)

  t.test("ui mod: window recipe renders headline, lines and the resync button", function()
    local g = boot({ resync = RUNNING, cmd = CMD })
    g.plugin.render({})
    g.steps[1]()
    local closed = 0
    local win = g.wrapper.render({ onClose = function() closed = closed + 1 end })
    t.eq(win.kind, "Window")
    t.eq(win.p.id, "window.mf3.session")
    t.eq(win.p.onClose ~= nil, true)
    local kids = win.p.content.p.children
    t.eq(kids[1].p.text, "Connected: host")
    local button = kids[#kids]
    t.eq(button.kind, "Button")
    button.p.onClick()
    t.deep_eq(g.resyncs, { "ui" })
    -- the timer updates the state only when the view changed
    t.eq(#g.timers, 1)
    g.timers[1].fn()
    local key = g.states[1].v
    t.truthy(key ~= "")
    g.timers[1].fn()
    t.eq(g.states[1].v, key)
  end)

  t.test("ui mod: closing the window removes it; unmount lets it open again", function()
    local g = boot({ resync = RUNNING, cmd = CMD })
    g.plugin.render({})
    g.steps[1]()
    g.windows[1].props.onClose()
    t.eq(g.removed, 1)
    g.unmounts[1]()
    g.steps[1]()
    t.eq(#g.windows, 2)
  end)

  t.test("ui mod: a client has no resync button", function()
    local g = boot({ resync = "state=running role=join provider=1 resyncing=0", cmd = CMD })
    g.plugin.render({})
    g.steps[1]()
    local win = g.wrapper.render({})
    local kids = win.p.content.p.children
    t.eq(kids[#kids].kind, "TextView")
  end)
end
