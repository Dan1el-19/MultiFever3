-- Tests of mod/mf3_ui_probe (UI framework probe, D-108) on a fake react/builtin/api. They check the probe's own
-- logic (output, reflection, stage registry, crash trail, menu replacement, fail-closed behaviour); nothing here
-- says how the real game's UI behaves, which is what the probe is for.
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_ui_probe/content/"

local NAMES = { "core", "inventory", "stages", "gallery", "run", "menu" }

local function load_module(name)
  return assert(loadfile(DIR .. "mf3_ui_probe_" .. name .. ".lua"))()
end

-- Fake game -------------------------------------------------------------------------------------------

local function fake_react()
  local R = { timers = {}, steps = {}, recipes = {} }
  local current -- state of the recipe being rendered: { states = {}, refs = {}, n = 0 }
  local persist = {}

  function R.useState(init)
    current.n = current.n + 1
    local slot = current.slots[current.n]
    if not slot then slot = { v = init } current.slots[current.n] = slot end
    return { old = function() return slot.v end, set = function(_, v) slot.v = v end }
  end
  function R.useRef(init)
    current.n = current.n + 1
    local slot = current.slots[current.n]
    if not slot then slot = { v = init } current.slots[current.n] = slot end
    return { get = function() return slot.v end, set = function(_, v) slot.v = v end }
  end
  function R.onStep(fn) R.steps[#R.steps + 1] = fn end
  function R.onStepTimer(fn, secs) R.timers[#R.timers + 1] = { fn = fn, secs = secs } end
  function R.RegisterRecipe(name, fn)
    persist[name] = persist[name] or { slots = {}, n = 0 }
    R.recipes[name] = fn
    return function(p)
      local prev = current
      current = persist[name]
      current.n = 0
      local out = fn(p)
      current = prev
      return out
    end
  end
  function R.reset_callbacks() R.timers, R.steps = {}, {} end
  return R
end

local function fake_builtin()
  local b = { type = {
    Orientation = { Vertical = "V", Horizontal = "H" },
    ImageViewScaling = { AutoFit = "fit", AutoZoom = "zoom" },
    ScrollBarPolicy = { AlwaysOff = "off", AsNeeded = "auto" },
  } }
  for _, n in ipairs({ "TextView", "Component", "BoxLayout", "ImageView", "Button", "TextInputField", "ScrollArea",
    "ProgressBar", "CheckBox", "FloatingLayout", "FloatingLayoutChild", "Window" }) do
    b[n] = function(props) return { kind = n, props = props or {} } end
  end
  return b
end

local function fake_api()
  local api = { gui = {}, type = {} }
  -- strict like a userdata: only `size` (a 2-vector) and `color` (a 4-vector) exist
  api.gui.StyleSheet = { new = function()
    local o = {}
    return setmetatable(o, {
      __index = function(_, k)
        if k == "size" or k == "color" then return nil end
        error("no such property " .. tostring(k))
      end,
      __newindex = function(t, k, v)
        local want = (k == "size" and 2) or (k == "color" and 4) or nil
        if want and type(v) == "table" and #v == want then rawset(t, k, v) return end
        error("bad assignment " .. tostring(k))
      end,
    })
  end }
  api.gui.NinePatch = { new = function() return {} end }
  api.type.Vec2f = { new = function(x, y) return { x, y } end }
  api.type.Vec4f = { new = function(a, b, c, d) return { a, b, c, d } end }
  return api
end

local function find(node, pred, acc)
  acc = acc or {}
  if type(node) ~= "table" or getmetatable(node) ~= nil then return acc end
  if pred(node) then acc[#acc + 1] = node end
  for _, v in pairs(node) do find(v, pred, acc) end
  return acc
end

local function fake_env(extra)
  local react, builtin, api = fake_react(), fake_builtin(), fake_api()
  local modules = {
    ["::/gui/main/react.lua"] = react,
    ["::/gui/main/builtin.lua"] = builtin,
    ["::/gui/main/gui_react_util.tl"] = { makeHorizontalSpacer = function() return builtin.Component({}) end,
      makeVerticalSpacer = function() return builtin.Component({}) end },
    ["::/gui/menu/menu_icon_react_util.tl"] = {
      CardButton = function(p) return { kind = "CardButton", props = p } end,
      makeCardLabelBottomComponent = function() return { kind = "bottom" } end,
      makePage = function() end, makeMainOuterCard = function() end, makeTabAnalogue = function() end,
    },
    ["::/gui/menu/main_menu.css.lua"] = { ["font-scale-body"] = { size = 3 }, ["primary"] = {}, ["card-wrap"] = {} },
  }
  local env = {
    state = "test", api = api, app = { getUserDataFolder = function() return "C:/ud/" end },
    G = { _VERSION = "Lua 5.2", print = print, api = api },
    react_internal = { recipeReplace = {}, originalRecipeFn = {} },
    ug_require = function(path)
      local m = modules[path]
      if m == nil then error("module not found: " .. path) end
      return m
    end,
    -- io.open never touches the disk in these tests (tests that need it pass their own stub)
    debug = debug, io = { open = function() return nil end }, os = os, package = package,
    getenv = function() return nil end, clock = os.clock, print = function() end,
    mod_id = "mf3_ui_probe_1",
  }
  for k, v in pairs(extra or {}) do env[k] = v end
  return env, react, builtin, api, modules
end

local function make_sink(core)
  return core.sink({ state = "test" })
end

local function has_line(sink, needle)
  for _, l in ipairs(sink.lines) do if l:find(needle, 1, true) then return true end end
  return false
end

return function(t)
  local M = {}
  for _, n in ipairs(NAMES) do M[n] = load_module(n) end
  local core, inventory, stages, gallery, run, menu = M.core, M.inventory, M.stages, M.gallery, M.run, M.menu

  t.test("probe: no module reads or writes an undeclared global", function()
    local allowed = {}
    for _, n in ipairs({ "assert", "error", "ipairs", "next", "pairs", "pcall", "select", "setmetatable", "getmetatable",
      "tonumber", "tostring", "type", "string", "table", "math", "rawget", "rawset", "print" }) do
      allowed[n] = true
    end
    for _, f in ipairs(NAMES) do
      local env = setmetatable({}, {
        __index = function(_, k)
          if allowed[k] then return _G[k] end
          error("mf3_ui_probe_" .. f .. ": read of global " .. tostring(k))
        end,
        __newindex = function(_, k) error("mf3_ui_probe_" .. f .. ": write of global " .. tostring(k)) end,
      })
      local chunk = assert(loadfile(DIR .. "mf3_ui_probe_" .. f .. ".lua", "t", env))
      local ok, err = pcall(chunk)
      if not ok then error(err) end
    end
  end)

  -- core ------------------------------------------------------------------------------------------------
  t.test("core sink: line format, control characters, truncation, bound", function()
    local s = core.sink({ state = "menu", max_lines = 3 })
    s.emit("sec", "a\nb\tc")
    s.emit("sec", string.rep("x", 1000))
    s.emit("sec", "third")
    s.emit("sec", "dropped")
    t.eq(s.lines[1], "MF3UIP|menu|sec|a b c")
    t.eq(#s.lines[2], #"MF3UIP|menu|sec|" + core.MAX_TEXT + 3)
    t.eq(#s.lines, 3)
    t.eq(s.dropped, 1)
  end)

  t.test("core sink: writes and flushes every line to the first file that opens", function()
    local written, flushed = {}, 0
    local handle = { write = function(_, ...) written[#written + 1] = table.concat({ ... }) end,
      flush = function() flushed = flushed + 1 end, close = function() end }
    local tried = {}
    local s = core.sink({ state = "game", paths = { "bad/one", "good/two", "never" },
      open = function(p) tried[#tried + 1] = p if p == "good/two" then return handle end return nil end })
    s.emit("a", "one")
    s.emit("a", "two")
    t.eq(s.path, "good/two")
    t.eq(#tried, 2)
    t.eq(#written, 2)
    t.eq(flushed, 2)
    t.eq(written[1], "MF3UIP|game|a|one\n")
  end)

  t.test("core sink: a failing file or print never throws", function()
    local s = core.sink({ state = "x", print = function() error("print broke") end, paths = { "p" },
      open = function() return { write = function() error("disk full") end, flush = function() end } end })
    s.emit("a", "still fine")
    t.eq(#s.lines, 1)
  end)

  t.test("core keys_of / get / describe survive proxies that throw", function()
    local proxy = setmetatable({}, { __index = function(_, k) error("strict: " .. tostring(k)) end,
      __pairs = function() error("no pairs") end })
    local keys = core.keys_of(proxy)
    t.eq(#keys, 0)
    local v, ok = core.get(proxy, "x")
    t.eq(ok, false)
    t.eq(v, nil)
    local ud = setmetatable({}, { __index = { alpha = 1, beta = function() end } })
    local k2, source = core.keys_of(ud)
    t.eq(source, "table")
    local lookalike = setmetatable({}, { __metatable = false })
    t.eq(core.describe(lookalike):sub(1, 5), "table")
    t.eq(core.describe(function() end, debug):sub(1, 8), "function")
    t.eq(core.describe("a\nb"), 'string "a b"')
  end)

  t.test("core walk: depth bound, cycles, and truncation marker", function()
    local s = make_sink(core)
    local root = { a = { b = { c = { d = 1 } } }, loop = nil }
    root.loop = root
    for i = 1, 5 do root["k" .. i] = i end
    core.walk(s, "w", root, "root", { depth = 2, max_children = 4 })
    t.eq(has_line(s, "(truncated at 4)"), true)
    local small = { a = { b = { c = 1 } } }
    local s2 = make_sink(core)
    core.walk(s2, "w", small, "r", { depth = 2 })
    t.eq(has_line(s2, "r.a.b = table"), true)
    t.eq(has_line(s2, "r.a.b.c"), false)
  end)

  -- inventory ----------------------------------------------------------------------------------------------
  t.test("inventory: sections, modules, classes and the style probe on a fake state", function()
    local env, _, _, api = fake_env()
    env.state = "menu"
    local s = make_sink(core)
    env.core = core
    local summary = inventory.run(env, s)
    for _, sec in ipairs({ "caps", "react", "api", "modules", "builtin", "css", "stylesheet", "globals" }) do
      t.eq(has_line(s, "|" .. sec .. "|-- begin"), true, "section " .. sec)
      t.eq(has_line(s, "|" .. sec .. "|-- end"), true, "section end " .. sec)
    end
    t.eq(type(summary.builtin), "table")
    t.eq(has_line(s, "FAIL ::/gui/menu/dialog_react_util.tl"), true)
    t.eq(has_line(s, "ok ::/gui/menu/menu_icon_react_util.tl"), true)
    -- game-only modules are not tried in the menu state
    t.eq(has_line(s, "try ::/gui/main/game.tl"), false)
    local found = {}
    for _, c in ipairs(summary.classes) do found[c] = true end
    t.eq(found["font-scale-body"], true)
    t.eq(found["card-wrap"], true)
    t.eq(has_line(s, "known size read=nil accepts=Vec2f"), true)
    t.eq(has_line(s, "known color read=nil accepts=Vec4f"), true)
    t.eq(has_line(s, "known padding read=error"), true)
    t.eq(has_line(s, "calibration read of unknown field: error"), true)
    t.eq(has_line(s, "capability[widget] builtin.ProgressBar"), true)
    t.eq(has_line(s, "enum builtin.type.Orientation = Horizontal,Vertical"), true)
  end)

  t.test("inventory: game state tries the game-only modules; extra modules are honoured per state", function()
    local env = fake_env()
    env.state = "game"
    env.core = core
    env.extra_modules = { common = { "::/gui/extra/common.lua" }, menu = { "::/gui/extra/menu.lua" }, game = { "::/gui/extra/game.lua" } }
    local s = make_sink(core)
    inventory.run(env, s)
    t.eq(has_line(s, "try ::/gui/main/game.tl"), true)
    t.eq(has_line(s, "try ::/gui/extra/common.lua"), true)
    t.eq(has_line(s, "try ::/gui/extra/game.lua"), true)
    t.eq(has_line(s, "try ::/gui/extra/menu.lua"), false)
  end)

  t.test("inventory: a section that throws is reported and the rest still runs", function()
    local env = fake_env()
    env.state = "menu"
    env.core = core
    env.api = setmetatable({}, { __index = function() error("api is strict") end })
    local s = make_sink(core)
    inventory.run(env, s)
    t.eq(has_line(s, "|stylesheet|"), true)
    t.eq(has_line(s, "|css|-- end"), true)
  end)

  t.test("inventory: missing everything yields reports, not errors", function()
    local s = make_sink(core)
    local summary = inventory.run({ core = core, state = "menu" }, s)
    t.eq(type(summary), "table")
    t.eq(has_line(s, "ug_require not available"), true)
    t.eq(has_line(s, "ERROR"), false)
  end)

  -- stages ---------------------------------------------------------------------------------------------------
  t.test("stages: ids are unique, every stage has a category, a title and a note", function()
    local seen = {}
    for _, st in ipairs(stages.STAGES) do
      t.eq(seen[st.id], nil, "duplicate " .. st.id)
      seen[st.id] = true
      t.eq(type(st.title), "string")
      t.eq(type(st.note), "string")
      t.eq(st.risk == "low" or st.risk == "guess", true)
      t.eq(type(st.build), "function")
    end
  end)

  local function gallery_for(env_overrides, stage_overrides)
    local env, react, builtin, api, modules = fake_env()
    env.state = "test"
    env.core = core
    local sink = make_sink(core)
    local g = gallery.new({
      react = react, builtin = builtin, api = api, sink = sink, stages = stage_overrides or stages,
      menuUi = modules["::/gui/menu/menu_icon_react_util.tl"], guiUtil = modules["::/gui/main/gui_react_util.tl"],
      classes = { "font-scale-body", "primary" }, mod_id = "mf3_ui_probe_1", clock = env_overrides and env_overrides.clock or os.clock,
      settings = env_overrides and env_overrides.settings or { allow_risky = true },
    })
    return g, sink, react, builtin
  end

  t.test("stages: every stage builds on the fake game without an error", function()
    local g, sink = gallery_for()
    for _, st in ipairs(stages.STAGES) do
      local node = g.recipes[st.id]({})
      t.eq(type(node), "table", st.id)
    end
    t.eq(has_line(sink, "build error"), false)
    for _, st in ipairs(stages.STAGES) do t.eq(has_line(sink, "built " .. st.id), true, st.id) end
  end)

  t.test("gallery: the crash trail logs enter, built, drawn in order", function()
    local g, sink, react = gallery_for({ settings = { allow_risky = false, start = "T1" } })
    local page = g.page({})
    t.eq(type(page), "table")
    -- find the "C1" button and click it
    local buttons = find(page, function(n) return n.kind == "Button" and n.props.onClick end)
    local clicked = false
    for _, b in ipairs(buttons) do
      local content = b.props.content
      if content and content.props and content.props.text == "C1" then b.props.onClick() clicked = true end
    end
    t.eq(clicked, true)
    t.eq(has_line(sink, "|stage|enter C1"), true)
    g.page({}) -- redraw after the state change: the stage recipe runs
    t.eq(has_line(sink, "|stage|built C1"), true)
    -- the one-second timer of the stage fires "drawn"
    for _, tm in ipairs(react.timers) do if tm.secs == 1.0 then tm.fn() end end
    t.eq(has_line(sink, "|stage|drawn "), true)
  end)

  t.test("gallery: guess stages are hidden until switched on; the filter and the start id apply", function()
    local g = gallery_for({ settings = { allow_risky = false } })
    for _, s in ipairs(g.visible(false)) do t.eq(s.risk, "low") end
    local n_low, n_all = #g.visible(false), #g.visible(true)
    t.eq(n_all > n_low, true)
    local g2 = gallery_for({ settings = { allow_risky = true, only = { E2 = true, T1 = true }, start = "E2" } })
    t.eq(#g2.visible(true), 2)
    t.eq(g2.initial_id(), "E2")
  end)

  t.test("gallery: a stage that throws is contained and logged", function()
    local broken = { STAGES = { { id = "X1", cat = "text", title = "x", risk = "low", note = "n",
      build = function() error("boom") end } } }
    local g, sink = gallery_for({ settings = {} }, broken)
    local node = g.recipes.X1({})
    t.eq(type(node), "table")
    t.eq(has_line(sink, "build error X1"), true)
    t.eq(has_line(sink, "built X1"), false)
  end)

  t.test("gallery: the root of every recipe is a layout, never a component or a text ([GRA] 2026-12-12)", function()
    local g = gallery_for({ settings = { allow_risky = true } })
    t.eq(g.page({}).kind, "BoxLayout")
    for id, recipe in pairs(g.recipes) do
      t.eq(recipe({}).kind, "BoxLayout", id)
    end
    local broken = { STAGES = { { id = "X1", cat = "text", title = "x", risk = "low", note = "n",
      build = function() error("boom") end } } }
    local g2 = gallery_for({ settings = {} }, broken)
    t.eq(g2.recipes.X1({}).kind, "BoxLayout")
  end)

  t.test("gallery: the automatic tour walks the visible stages and stops", function()
    local now = 0
    local g, sink, react = gallery_for({ clock = function() return now end,
      settings = { allow_risky = false, auto = 5 } })
    local expected = #g.visible(false)
    local function latest_tick()
      local fn
      for _, tm in ipairs(react.timers) do if tm.secs == 0.5 then fn = tm.fn end end
      return fn
    end
    for _ = 1, expected + 3 do
      react.reset_callbacks()
      g.page({})              -- a draw registers the page's timers
      now = now + 6
      latest_tick()()         -- the tour timer fires after `auto` seconds
    end
    local entered = 0
    for _, l in ipairs(sink.lines) do if l:find("|stage|enter ", 1, true) then entered = entered + 1 end end
    t.eq(entered, expected - 1)
    t.eq(has_line(sink, "|stage|tour done"), true)
  end)

  -- run ------------------------------------------------------------------------------------------------------
  t.test("run settings: defaults and parsing", function()
    local d = run.settings(function() return nil end)
    t.eq(d.mode, "inventory")
    t.eq(d.allow_risky, false)
    local vars = { MF3_UI_PROBE_MODE = "gallery", MF3_UI_PROBE_RISKY = "1", MF3_UI_PROBE_STAGES = "T1, C1,L3",
      MF3_UI_PROBE_AUTO = "4.5", MF3_UI_PROBE_START = "C1", MF3_UI_PROBE_DIR = "D:/logs/" }
    local s = run.settings(function(k) return vars[k] end)
    t.eq(s.mode, "gallery")
    t.eq(s.allow_risky, true)
    t.eq(s.only.T1 and s.only.C1 and s.only.L3, true)
    t.eq(s.auto, 4.5)
    t.eq(s.start, "C1")
    t.eq(run.settings(function() return "nonsense" end).mode, "inventory")
    t.eq(run.settings(function() error("getenv broke") end).mode, "inventory")
  end)

  local function loader() return function(name) return assert(loadfile(DIR .. name .. ".lua"))() end end

  t.test("run: mode off does nothing; inventory mode logs; log path candidates are tried", function()
    local env = fake_env({ load = loader(), getenv = function(k) return k == "MF3_UI_PROBE_MODE" and "off" or nil end })
    local rep = run.start(env)
    t.eq(rep.ok, false)
    t.eq(rep.reason, "mode_off")

    local opened = {}
    local env2 = fake_env({ load = loader(), state = "menu",
      io = { open = function(p) opened[#opened + 1] = p return nil end } })
    local rep2 = run.start(env2)
    t.eq(rep2.ok, true)
    t.eq(opened[1], "C:/ud/mf3/mf3_ui_probe_menu.log")
    t.eq(opened[2], "C:/ud/mf3_ui_probe_menu.log")
    t.eq(opened[3], "mf3_ui_probe_menu.log")
    t.eq(has_line(rep2.sink, "start mode=inventory"), true)
    t.eq(rep2.summary ~= nil, true)
  end)

  t.test("run: a module that fails to load is reported, never thrown", function()
    local env = fake_env({ load = function(name) if name:find("gallery") then error("missing") end return loader()(name) end })
    local rep = run.start(env)
    t.eq(rep.ok, false)
    t.eq(rep.reason:find("load_gallery", 1, true) ~= nil, true)
  end)

  -- menu entry -----------------------------------------------------------------------------------------------
  local function menu_env(mode, extra)
    local env, react, builtin = fake_env({ load = loader(), state = "menu",
      getenv = function(k) return k == "MF3_UI_PROBE_MODE" and mode or nil end })
    local made = {}
    env.detail = { makeRecipeId = function(name) made[#made + 1] = name return "id:" .. name end }
    env.react_internal.originalRecipeFn["id:MainPage"] = function(p) return { kind = "OriginalMainPage", props = p } end
    for k, v in pairs(extra or {}) do env[k] = v end
    return env, react, builtin, made
  end

  t.test("menu: inventory mode does not touch the menu", function()
    local env = menu_env("inventory")
    local before = env.detail.makeRecipeId
    local rep = menu.install(env)
    t.eq(rep.ok, true)
    t.eq(env.detail.makeRecipeId, before)
    t.eq(next(env.react_internal.recipeReplace), nil)
  end)

  t.test("menu: gallery mode arms the MainPage replacement before the inventory loads modules", function()
    local env, react, builtin = menu_env("gallery")
    local rep = menu.install(env)
    t.eq(rep.replacement, true)
    t.eq(env.detail.makeRecipeId("MainPage"), "id:MainPage")
    local repl = env.react_internal.recipeReplace["id:MainPage"]
    t.eq(type(repl), "function")
    local tree = repl({ commonParams = {} })
    t.eq(tree.kind, "FloatingLayout")
    t.eq(#find(tree, function(n) return n.kind == "OriginalMainPage" end), 1)
    local buttons = find(tree, function(n) return n.kind == "Button" end)
    t.eq(#buttons, 1)
    buttons[1].props.onClick()
    t.eq(has_line(rep.sink, "|menu|open gallery"), true)
    local tree2 = repl({ commonParams = {} })
    t.eq(#find(tree2, function(n) return n.kind == "OriginalMainPage" end), 0)
    -- the gallery page carries a Back button that returns to the main page
    local back
    for _, b in ipairs(find(tree2, function(n) return n.kind == "Button" end)) do
      if b.props.content.props.text == "Back" then back = b end
    end
    t.eq(back ~= nil, true)
    back.props.onClick()
    t.eq(#find(repl({}), function(n) return n.kind == "OriginalMainPage" end), 1)
  end)

  -- [GAME] probe M4: makeRecipeId is a table in the menu state; game functions may be callable tables
  t.test("menu: gallery mode works when makeRecipeId and the original recipe are callable tables", function()
    local env = menu_env("gallery")
    local plain = env.detail.makeRecipeId
    env.detail.makeRecipeId = setmetatable({}, { __call = function(_, ...) return plain(...) end })
    local orig = env.react_internal.originalRecipeFn["id:MainPage"]
    env.react_internal.originalRecipeFn["id:MainPage"] = setmetatable({}, { __call = function(_, p) return orig(p) end })
    local rep = menu.install(env)
    t.eq(rep.replacement, true)
    t.eq(env.detail.makeRecipeId("MainPage"), "id:MainPage")
    local tree = env.react_internal.recipeReplace["id:MainPage"]({ commonParams = {} })
    t.eq(#find(tree, function(n) return n.kind == "OriginalMainPage" end), 1)
    local env2 = menu_env("gallery")
    env2.detail.makeRecipeId = 42
    local rep2 = menu.install(env2)
    t.eq(rep2.replacement, false)
    t.eq(has_line(rep2.sink, "not armed: makeRecipeId_not_callable"), true)
  end)

  t.test("menu: if the gallery cannot be built the game's own page is returned", function()
    local env = menu_env("gallery")
    env.load = function(name)
      if name == "mf3_ui_probe_gallery" then
        return { new = function() error("gallery broke") end }
      end
      return loader()(name)
    end
    local rep = menu.install(env)
    env.detail.makeRecipeId("MainPage")
    local repl = env.react_internal.recipeReplace["id:MainPage"]
    local out = repl({ x = 1 })
    t.eq(out.kind, "OriginalMainPage")
    t.eq(env.react_internal.recipeReplace["id:MainPage"], nil)
    t.eq(has_line(rep.sink, "setup failed"), true)
  end)

  t.test("menu: missing detail or recipeReplace means not armed, no error", function()
    local env = menu_env("gallery")
    env.detail = nil
    local rep = menu.install(env)
    t.eq(rep.replacement, false)
    t.eq(has_line(rep.sink, "not armed: no_makeRecipeId"), true)
    local env2 = menu_env("gallery")
    env2.react_internal.recipeReplace = nil
    t.eq(menu.install(env2).replacement, false)
  end)

  t.test("menu: makeRecipeId that cannot be assigned is reported", function()
    local env = menu_env("gallery")
    env.detail = setmetatable({}, { __index = { makeRecipeId = function() return "x" end },
      __newindex = function() error("readonly") end })
    local rep = menu.install(env)
    t.eq(rep.replacement, false)
  end)

  t.test("assets: the test images exist and have the expected headers", function()
    local function read(p)
      local f = assert(io.open(DIR .. p, "rb"))
      local d = f:read("*a")
      f:close()
      return d
    end
    local png = read("gfx/probe.png")
    t.eq(png:sub(2, 4), "PNG")
    local tga = read("gfx/probe.tga")
    t.eq(#tga, 18 + 64 * 64 * 4)
    t.eq(tga:byte(3), 2)
  end)
end
