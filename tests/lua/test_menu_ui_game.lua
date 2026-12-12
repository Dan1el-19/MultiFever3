-- Tests of the game binding of the menu's ui adapter (mod/mf3_menu/content/mf3_menu_ui_game.lua, D-132) and of
-- the recipe path of the page on a fake game: a recording builtin, a react with hooks and a step timer, the
-- card helper and style sheets. The fake has the shapes the adapter assumes; nothing here proves that the game
-- has them (probe M5).
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_menu/content/"

local function load_module(name) return assert(loadfile(DIR .. name .. ".lua"))() end

-- a table that can be called like a function (probe M4: the game's functions may be such tables)
local function callable_table(fn)
  return setmetatable({}, { __call = function(_, ...) return fn(...) end })
end

-- Fake game ---------------------------------------------------------------------------------------
-- opts: drop = { builtin = {names}, react = {names} }, no_menu, no_style, card_error, no_progress
local function fake_game(opts)
  opts = opts or {}
  local G = { recipes = {}, timers = {}, made = {} }

  local builtin = { type = { Orientation = { Vertical = "V", Horizontal = "H" } } }
  local names = { "TextView", "Component", "BoxLayout", "FloatingLayout", "FloatingLayoutChild", "Button", "TextInputField", "ProgressBar" }
  for _, n in ipairs(names) do
    local ctor = function(p) local node = { kind = n, p = p }; G.made[#G.made + 1] = node; return node end
    -- one constructor is a callable table, as the game's functions may be
    builtin[n] = n == "TextView" and callable_table(ctor) or ctor
  end
  if opts.no_progress then builtin.ProgressBar = nil end
  for _, n in ipairs((opts.drop or {}).builtin or {}) do builtin[n] = nil end
  if opts.no_orientation then builtin.type = nil end

  -- react: one instance per recipe; hooks are kept by call order and re-read on every draw
  local react = {}
  local current
  function react.RegisterRecipe(name, fn)
    local inst = { name = name, fn = fn, states = {}, draws = 0 }
    G.recipes[name] = inst
    return function(...)
      local args = { n = select("#", ...), ... }
      return { kind = "element", recipe = name, args = args }
    end
  end
  function react.useState(init)
    local inst = current
    inst.hook = inst.hook + 1
    local i = inst.hook
    if inst.states[i] == nil then inst.states[i] = { v = init } end
    local cell = inst.states[i]
    return { old = function() return cell.v end, set = function(_, v) cell.v = v; inst.dirty = true end }
  end
  function react.onStepTimer(fn, interval)
    local inst = current
    inst.timer = { fn = fn, interval = interval }
  end
  function react.onStep(fn)
    local inst = current
    inst.frame = fn
  end
  for _, n in ipairs((opts.drop or {}).react or {}) do react[n] = nil end

  -- draws an element of a recipe (as the game would): hooks run inside
  function G.draw(el)
    local inst = G.recipes[el.recipe]
    current = inst
    inst.hook, inst.dirty = 0, false
    inst.draws = inst.draws + 1
    local out = inst.fn(table.unpack(el.args, 1, el.args.n))
    current = nil
    return out
  end

  local menu
  if not opts.no_menu then
    menu = {
      CardButton = function(p)
        if opts.card_error then error("card refused") end
        return { kind = "CardButton", p = p }
      end,
      makeCardLabelBottomComponent = function(title, sub) return { kind = "CardLabel", title = title, sub = sub } end,
    }
  end

  local api = {}
  if not opts.no_style then
    api.gui = { StyleSheet = { new = function() return {} end } }
    api.type = {
      Vec2f = { new = function(x, y) return { x, y } end },
      Vec4f = { new = function(a, b, c, d) return { a, b, c, d } end },
    }
  end

  local modules = {
    ["::/gui/main/react.lua"] = not opts.no_react and react or nil,
    ["::/gui/main/builtin.lua"] = builtin,
    ["::/gui/menu/menu_icon_react_util.tl"] = menu,
  }
  G.loaded = {}
  function G.ug_require(path)
    G.loaded[#G.loaded + 1] = path
    local m = modules[path]
    if m == nil then error("module not found: " .. path) end
    return m
  end
  G.react, G.builtin, G.menu, G.api = react, builtin, menu, api
  return G
end

-- every node of a tree (depth first)
local function walk(node, out)
  out = out or {}
  if type(node) ~= "table" then return out end
  out[#out + 1] = node
  local p = node.p or {}
  for _, k in ipairs({ "content", "layout", "item", "bottomComponent" }) do walk(p[k], out) end
  for _, c in ipairs(p.children or {}) do walk(c, out) end
  return out
end

local function find(node, pred)
  for _, n in ipairs(walk(node)) do if pred(n) then return n end end
  return nil
end

local function texts(node)
  local s = {}
  for _, n in ipairs(walk(node)) do if n.kind == "TextView" then s[#s + 1] = n.p.text end end
  return s
end

local function has_text(node, needle)
  for _, x in ipairs(texts(node)) do if tostring(x):find(needle, 1, true) then return true end end
  return false
end

return function(t)
  local UG = load_module("mf3_menu_ui_game")

  t.test("ui_game: no global is written; _G is read only at build time", function()
    local allowed = {}
    for _, n in ipairs({ "ipairs", "pcall", "tostring", "tonumber", "type", "getmetatable", "rawget" }) do allowed[n] = true end
    local env = setmetatable({}, {
      __index = function(_, k) if allowed[k] then return _G[k] end error("read of global " .. tostring(k)) end,
      __newindex = function(_, k) error("write of global " .. tostring(k)) end,
    })
    local mod = assert(loadfile(DIR .. "mf3_menu_ui_game.lua", "t", env))()
    -- in a strict state where _G is not readable the fallback fails closed instead of throwing
    local ui, why = mod.build({ api = {} })
    t.eq(ui, nil)
    t.eq(why, "no_ug_require")
  end)

  t.test("ui_game: ug_require served through the metatable of a strict _G is found", function()
    local g = fake_game()
    local declared = { ug_require = g.ug_require }
    local strict_g = setmetatable({}, {
      __index = function(_, k)
        if declared[k] ~= nil then return declared[k] end
        error("variable '" .. tostring(k) .. "' is not declared")
      end,
      __newindex = function(_, k) error("assign to undeclared variable '" .. tostring(k) .. "'") end,
    })
    local allowed = { ipairs = true, pairs = true, pcall = true, tostring = true, tonumber = true, type = true,
      getmetatable = true, setmetatable = true, rawget = true, error = true, select = true, next = true,
      table = true, math = true, string = true, os = true }
    local env = setmetatable({}, {
      __index = function(_, k)
        if k == "_G" then return strict_g end
        if allowed[k] then return _G[k] end
        error("read of global " .. tostring(k))
      end,
      __newindex = function(_, k) error("write of global " .. tostring(k)) end,
    })
    local mod = assert(loadfile(DIR .. "mf3_menu_ui_game.lua", "t", env))()
    local ui, why = mod.build({ api = g.api })
    t.eq(why, nil)
    t.eq(type(ui), "table")
  end)

  t.test("ui_game: build loads react, builtin and the card helper through ug_require", function()
    local g = fake_game()
    local ui, why = UG.build({ ug_require = g.ug_require, api = g.api })
    t.truthy(ui, why)
    t.deep_eq(g.loaded, { "::/gui/main/react.lua", "::/gui/main/builtin.lua", "::/gui/menu/menu_icon_react_util.tl" })
    for _, k in ipairs({ "text", "row", "column", "dot", "bar", "floating", "card_button", "panel", "button", "text_field",
      "list_item", "banner", "recipe", "use_refresh", "use_step" }) do
      t.eq(type(ui[k]), "function", k)
    end
    -- the UI kit accepts the adapter (all required primitives present)
    local kit, kwhy = load_module("mf3_menu_ui_kit").new(ui, load_module("mf3_menu_ui_theme"), load_module("mf3_menu_ui_model"))
    t.truthy(kit, kwhy)
  end)

  t.test("ui_game: the menu state's global ug_require is used when env has none", function()
    local g = fake_game()
    rawset(_G, "ug_require", g.ug_require)
    local ok, ui, why = pcall(UG.build, { api = g.api })
    rawset(_G, "ug_require", nil)
    t.eq(ok, true)
    t.truthy(ui, why)
  end)

  t.test("ui_game: a missing module or constructor installs nothing and says what is missing", function()
    local function reason(opts)
      local g = fake_game(opts)
      local ui, why = UG.build({ ug_require = g.ug_require, api = g.api })
      t.eq(ui, nil)
      return why
    end
    t.eq(select(2, UG.build({ api = {} })), "no_ug_require")
    t.eq(select(2, UG.build({ ug_require = 42, api = {} })), "no_ug_require")
    t.truthy(reason({ no_react = true }):find("^no_react"))
    t.eq(reason({ drop = { builtin = { "TextInputField" } } }), "missing_builtin:TextInputField")
    t.eq(reason({ drop = { builtin = { "FloatingLayoutChild" } } }), "missing_builtin:FloatingLayoutChild")
    t.eq(reason({ drop = { react = { "onStepTimer" } } }), "missing_react:onStepTimer")
    t.eq(reason({ no_orientation = true }), "missing_builtin:type.Orientation")
    t.eq(select(2, UG.build(nil)), "no_env")
  end)

  t.test("ui_game: optional pieces degrade: no card helper, no progress bar, no style sheets", function()
    local g = fake_game({ no_menu = true, no_progress = true, no_style = true })
    local ui = assert(UG.build({ ug_require = g.ug_require, api = g.api }))
    t.eq(ui.bar, nil)
    t.eq(ui.dot, nil)
    t.eq(ui.has_style, false)
    local card = ui.card_button({ title = "Multiplayer", subtitle = "MF3", onClick = function() end })
    t.eq(card.kind, "Button")
    t.eq(card.p.meta.class, "primary")
    t.truthy(has_text(card, "Multiplayer"))
    -- rows have no spacers without style sheets
    local row = ui.row({ children = { ui.text({ text = "a" }), ui.text({ text = "b" }) }, gap = 2 })
    t.eq(#row.p.layout.p.children, 2)
    -- the kit still builds (dot and bar are optional)
    t.truthy(load_module("mf3_menu_ui_kit").new(ui, load_module("mf3_menu_ui_theme"), load_module("mf3_menu_ui_model")))
  end)

  t.test("ui_game: primitives have the shapes of the game's builtin components", function()
    local g = fake_game()
    local ui = assert(UG.build({ ug_require = g.ug_require, api = g.api }))
    -- text: the normal tone keeps the class colour, the others set a style sheet colour
    local plain = ui.text({ text = "Lobby", tone = "normal" })
    t.eq(plain.kind, "TextView")
    t.eq(plain.p.text, "Lobby")
    t.eq(plain.p.meta.class, "font-scale-body")
    t.eq(plain.p.meta.styleSheet, nil)
    local warn = ui.text({ text = "late", tone = "warn" })
    t.deep_eq(warn.p.meta.styleSheet.color, UG.TONE_COLOR.warn)
    t.eq(ui.text({ text = 5, tone = "nope" }).p.text, "5")
    -- row and column: box layouts with the orientation, spacers between children
    local row = ui.row({ children = { plain, warn }, gap = 2 })
    t.eq(row.kind, "Component")
    t.eq(row.p.layout.p.orientation, "H")
    t.eq(#row.p.layout.p.children, 3)
    t.deep_eq(row.p.layout.p.children[2].p.meta.styleSheet.size, { 2 * UG.UNIT, 1 })
    local col = ui.column({ children = { plain }, gap = 1 })
    t.eq(col.p.layout.p.orientation, "V")
    t.eq(#col.p.layout.p.children, 1)
    -- floating: a filling child (the game's page) and anchored ones, each wrapped mouse-transparent
    local fl = ui.floating({ { node = plain, anchor = { 0.5, 0.5 }, fill = true }, { node = warn, anchor = { 0.5, 0.95 } }, { node = nil } })
    t.eq(fl.kind, "FloatingLayout")
    t.eq(#fl.p.children, 2)
    t.eq(fl.p.children[1].p.h, -1)
    t.eq(fl.p.children[1].p.v, -1)
    t.eq(fl.p.children[2].p.h, 0.5)
    t.eq(fl.p.children[2].p.v, 0.95)
    t.eq(fl.p.children[2].p.item.p.mouseTransparent, true)
    t.eq(fl.p.children[2].p.item.p.layout.p.children[1], warn)
    -- the card: drawn from primitives with an own look (D-147): a button with a gold frame and own texts
    local clicked = 0
    local card = ui.card_button({ title = "Multiplayer", subtitle = "MultiFever3", onClick = function() clicked = clicked + 1 end })
    t.eq(card.kind, "Button")
    t.eq(card.p.meta.class, "secondary")
    t.deep_eq(card.p.meta.styleSheet.size, { 391, 314 })
    t.deep_eq(card.p.meta.styleSheet.borderColor, UG.TONE_COLOR.gold)
    t.truthy(has_text(card, "Multiplayer"))
    t.truthy(has_text(card, "MultiFever3"))
    t.eq(find(card, function(n) return n.kind == "CardButton" end), nil)
    card.p.onClick()
    t.eq(clicked, 1)
    -- the face has a body above and a label bar at the bottom, with explicit sizes
    t.truthy(find(card, function(n) return n.kind == "Component" and n.p.meta.styleSheet and n.p.meta.styleSheet.size and n.p.meta.styleSheet.size[2] == UG.CARD_LOOK.bar_height and n.p.meta.styleSheet.size[1] == 385 end))
    -- with a size and a gap a strip child fills the gap and the face follows it, no padding is involved
    local boxed = ui.card_button({ title = "Multiplayer", subtitle = "x", size = { 403, 314 }, gap = 12, onClick = function() end })
    t.eq(boxed.kind, "Component")
    t.deep_eq(boxed.p.meta.styleSheet.size, { 403, 314 })
    t.eq(boxed.p.meta.styleSheet.padding, nil)
    local strip, face = boxed.p.layout.p.children[1], boxed.p.layout.p.children[2]
    t.deep_eq(strip.p.meta.styleSheet.size, { 12, 314 })
    t.deep_eq(strip.p.meta.styleSheet.backgroundColor, UG.CARD_LOOK.gap_fill)
    t.eq(face.kind, "Button")
    t.deep_eq(face.p.meta.styleSheet.size, { 391, 314 })
    -- without a gap the face is returned as it is
    t.eq(ui.card_button({ title = "M", size = { 391, 314 }, onClick = function() end }).kind, "Button")
    -- buttons and list items
    local btn = ui.button({ label = "Start", enabled = false, onClick = function() end })
    t.eq(btn.kind, "Button")
    t.eq(btn.p.meta.enabled, false)
    t.eq(btn.p.meta.class, "secondary")
    t.eq(ui.button({ label = "x" }).p.meta.enabled, true)
    t.eq(ui.list_item({ text = "save 1", selected = true }).p.meta.class, "primary")
    t.eq(ui.list_item({ text = "save 2" }).p.meta.class, "secondary")
    -- text field: TextInputField whose typing reaches onChange
    local got
    local tf = ui.text_field({ label = "Address", value = "10.0.0.2", onChange = function(v) got = v end })
    local input = find(tf, function(n) return n.kind == "TextInputField" end)
    t.truthy(input)
    t.eq(input.p.value, "10.0.0.2")
    t.eq(input.p.placeholderText, "Address")
    input.p.onTyping("10.0.0.3")
    t.eq(got, "10.0.0.3")
    t.eq(find(ui.text_field({ label = "Name" }), function(n) return n.kind == "TextInputField" end).p.value, "")
    -- bar: ProgressBar value clamped to 0..1
    t.eq(ui.bar({ value = 3, max = 4 }).p.value, 0.75)
    t.eq(ui.bar({ value = 9, max = 4 }).p.value, 1)
    t.eq(ui.bar({ value = 1, max = 0 }).p.value, 0)
    -- dot, panel, banner
    t.deep_eq(ui.dot({ tone = "ok" }).p.meta.styleSheet.backgroundColor, UG.TONE_COLOR.ok)
    local panel = ui.panel({ title = "Lobby", message = "Waiting", children = { btn } })
    t.truthy(has_text(panel, "Lobby"))
    t.truthy(has_text(panel, "Waiting"))
    t.truthy(find(panel, function(n) return n == btn end))
    t.truthy(has_text(ui.banner({ text = "Loading the world" }), "Loading the world"))
  end)

  t.test("ui_game: without style sheets the card is the game's CardButton; when it fails a plain button follows", function()
    local g = fake_game({ no_style = true })
    local ui = assert(UG.build({ ug_require = g.ug_require, api = g.api, log = function() end }))
    local card = ui.card_button({ title = "Multiplayer", subtitle = "MultiFever3" })
    t.eq(card.kind, "CardButton")
    t.eq(card.p.class, "small-rectangle-card")
    t.eq(card.p.bottomComponent.title, "Multiplayer")
    t.deep_eq(card.p.images, UG.CARD_IMAGES)
    g = fake_game({ no_style = true, card_error = true })
    local logs = {}
    ui = assert(UG.build({ ug_require = g.ug_require, api = g.api, log = function(m) logs[#logs + 1] = m end }))
    t.eq(ui.card_button({ title = "Multiplayer" }).kind, "Button")
    t.truthy(logs[1]:find("CardButton failed", 1, true))
    t.eq(ui.card_button({ title = "Multiplayer" }).kind, "Button")
    t.eq(#logs, 1)
  end)

  -- the whole tile on the fake game: entry, page recipe, timer, card click -------------------------
  local ipc = load_module("mf3_menu_ipc")
  local entry = load_module("mf3_menu")

  local function tile_env(g)
    local env = { load = function(n) return load_module(n) end }
    env.react = { recipeReplace = {}, originalRecipeFn = {} }
    env.detail = { ids = 0 }
    -- makeRecipeId is a callable table, as probe M4 saw it
    env.detail.makeRecipeId = callable_table(function(name)
      env.detail.ids = env.detail.ids + 1
      env.react.originalRecipeFn[env.detail.ids] = function(p) return { kind = "GamePage", page = name, p = p } end
      return env.detail.ids
    end)
    env.transport = function() return ipc.encode_reply({ phase = "idle" }) end
    env.app = { findAllSavegames = function() return {} end, SaveGameNamespace = { getSavegame = function() return "NS" end } }
    env.api = g.api
    env.ug_require = g.ug_require
    env.clock = function() return 0 end
    env.logs = {}
    env.log = function(m) env.logs[#env.logs + 1] = m end
    return env
  end

  t.test("tile on the fake game: MainPage draws the game's page with the card inside a recipe of its own", function()
    local g = fake_game()
    local env = tile_env(g)
    local rep = entry.install(env)
    t.eq(rep.ok, true, tostring(rep.reason))
    t.eq(rep.ui_reason, nil)
    t.eq(rep.kit_reason, nil)
    local id = env.detail.makeRecipeId("MainPage")
    local replacement = env.react.recipeReplace[id]
    t.truthy(replacement)
    -- the replacement returns an element of the tile's own recipe, registered on the first draw
    local el = replacement({ commonParams = "cp" })
    t.eq(el.kind, "element")
    t.eq(el.recipe, "MF3MenuMainPage")
    t.truthy(replacement({}).recipe == "MF3MenuMainPage")
    -- drawing it runs the hooks and draws the game's page (with its arguments) and the card
    local tree = g.draw(el)
    local inst = g.recipes.MF3MenuMainPage
    t.eq(inst.timer.interval, 0.25)
    t.eq(tree.kind, "FloatingLayout")
    local game_page = find(tree, function(n) return n.kind == "GamePage" end)
    t.truthy(game_page)
    t.eq(game_page.p.commonParams, "cp")
    t.eq(tree.p.children[1].p.h, -1)
    local card = find(tree, function(n) return n.kind == "Button" and has_text(n, "Multiplayer") end)
    t.truthy(card)
    -- the timer steps the controller; with the page closed it does not ask for a draw
    inst.timer.fn()
    t.eq(inst.dirty, false)
    -- a click on the card opens the lobby home page and asks for a draw
    card.p.onClick()
    t.eq(rep.controller.page, "home")
    t.eq(inst.dirty, true)
    local home = g.draw(el)
    t.eq(find(home, function(n) return n.kind == "Button" and has_text(n, "Host or join") end), nil)
    t.truthy(find(home, function(n) return n.kind == "Button" end))
    -- while the page is open the timer asks for a draw on every step
    inst.timer.fn()
    t.eq(inst.dirty, true)
  end)

  t.test("tile on the fake game: the controller is stepped by the timer and by the frame, one pump (D-151)", function()
    local g = fake_game()
    local env = tile_env(g)
    local clock = 100
    env.clock = function() return clock end
    local rep = entry.install(env)
    t.eq(rep.ok, true, tostring(rep.reason))
    local id = env.detail.makeRecipeId("MainPage")
    local el = env.react.recipeReplace[id]({})
    g.draw(el)
    local inst = g.recipes.MF3MenuMainPage
    t.truthy(inst.timer and inst.frame)
    local ctl = rep.controller
    local steps, sources = 0, {}
    local base = ctl.step
    ctl.step = function(self, source) steps = steps + 1; sources[#sources + 1] = source; return base(self, source) end
    -- the timer always runs
    inst.timer.fn()
    t.eq(steps, 1)
    t.eq(sources[1], "timer")
    -- frames inside the interval do not step; one after REFRESH_S does
    inst.frame(); clock = 100.1; inst.frame()
    t.eq(steps, 1)
    clock = 100.3; inst.frame()
    t.eq(steps, 2)
    t.eq(sources[2], "frame")
    -- the frame path alone keeps stepping when the timer has stopped (the world waits for the start)
    for i = 1, 8 do clock = clock + 0.26; inst.frame() end
    t.eq(steps, 10)
    -- a clock that does not advance does not starve the frame path
    local before = steps
    for _ = 1, 70 do inst.frame() end
    t.truthy(steps > before)
    t.eq(env.logs[#env.logs] ~= nil, true)
  end)

  t.test("tile on the fake game: the pump without react.onStep keeps the timer only, and a failing step is logged", function()
    local g = fake_game({ drop = { react = { "onStep" } } })
    local env = tile_env(g)
    local rep = entry.install(env)
    t.eq(rep.ok, true, tostring(rep.reason))
    local id = env.detail.makeRecipeId("MainPage")
    g.draw(env.react.recipeReplace[id]({}))
    local inst = g.recipes.MF3MenuMainPage
    t.truthy(inst.timer)
    t.eq(inst.frame, nil)
    rep.controller.step = function() error("boom") end
    inst.timer.fn() -- must not raise into the game
    local found
    for _, m in ipairs(env.logs) do if m:find("step failed", 1, true) then found = true end end
    t.truthy(found)
  end)

  t.test("tile on the fake game: ProgressPage outside a session draws the game's page inside a layout (a recipe root must be one)", function()
    local g = fake_game()
    local env = tile_env(g)
    t.eq(entry.install(env).ok, true)
    local id = env.detail.makeRecipeId("ProgressPage")
    local el = env.react.recipeReplace[id]({ x = 1 })
    t.eq(el.recipe, "MF3MenuProgressPage")
    local tree = g.draw(el)
    t.eq(tree.kind, "FloatingLayout")
    local page = find(tree, function(n) return n.kind == "GamePage" end)
    t.truthy(page)
    t.eq(page.page, "ProgressPage")
    t.eq(tree.p.children[1].p.h, -1) -- fills the screen like the session overlay's base
  end)

  t.test("tile on the fake game: a recipe that cannot be registered leaves the game's page in place", function()
    local g = fake_game()
    local env = tile_env(g)
    t.eq(entry.install(env).ok, true)
    g.react.RegisterRecipe = function() error("no recipes here") end
    local id = env.detail.makeRecipeId("MainPage")
    local out = env.react.recipeReplace[id]({ a = 1 })
    t.eq(out.kind, "GamePage")
    t.eq(env.react.recipeReplace[id], nil)
    local found = false
    for _, m in ipairs(env.logs) do if m:find("recipe not registered", 1, true) then found = true end end
    t.truthy(found)
  end)

  t.test("tile on the fake game: an error while drawing shows the game's page", function()
    local g = fake_game()
    local env = tile_env(g)
    local rep = entry.install(env)
    t.eq(rep.ok, true)
    local id = env.detail.makeRecipeId("MainPage")
    local el = env.react.recipeReplace[id]({})
    rep.controller.act = function() error("boom") end
    g.builtin.FloatingLayout = function() error("layout refused") end
    local tree = g.draw(el)
    t.eq(tree.kind, "GamePage")
  end)
end
