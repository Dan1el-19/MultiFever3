-- Tests of the MF3 UI kit (mod/mf3_menu, D-106): model helpers, components on a recording fake `ui`,
-- the fallback without optional primitives, and the wiring into the lobby view and page recipes.
-- Mocks only: how the game draws the primitives is probe M5 and is not covered here.
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_menu/content/"

local function load_module(name) return assert(loadfile(DIR .. "mf3_menu_" .. name .. ".lua"))() end

return function(t)
  local theme, model = load_module("ui_theme"), load_module("ui_model")
  local Kit, view, page = load_module("ui_kit"), load_module("view"), load_module("page")

  -- recording fake ui ------------------------------------------------------------------------------
  local function fake_ui(skip)
    skip = skip or {}
    local ui = {}
    local kinds = { "text", "row", "column", "dot", "bar", "floating", "card_button", "panel", "button", "text_field", "list_item", "banner" }
    for _, k in ipairs(kinds) do
      if not skip[k] then ui[k] = function(a) return { kind = k, a = a } end end
    end
    return ui
  end

  -- flattens a node tree into a list of every node (depth first)
  local function walk(node, out)
    out = out or {}
    if type(node) ~= "table" then return out end
    if node.kind then out[#out + 1] = node end
    local a = node.a or {}
    for _, c in ipairs(a.children or {}) do walk(c, out) end
    for _, p in ipairs(node.kind == "floating" and a or {}) do walk(p.node, out) end
    return out
  end

  local function texts(node)
    local s = {}
    for _, n in ipairs(walk(node)) do if n.kind == "text" then s[#s + 1] = n.a.text end end
    return s
  end

  local function has_text(node, needle)
    for _, x in ipairs(texts(node)) do if x:find(needle, 1, true) then return true end end
    return false
  end

  local function count_kind(node, kind)
    local n = 0
    for _, x in ipairs(walk(node)) do if x.kind == kind then n = n + 1 end end
    return n
  end

  -- no globals --------------------------------------------------------------------------------------
  t.test("ui kit: no module reads or writes an undeclared global", function()
    local allowed = {}
    for _, n in ipairs({ "assert", "error", "ipairs", "next", "pairs", "pcall", "select", "setmetatable", "getmetatable",
      "tonumber", "tostring", "type", "string", "table", "math", "os", "rawget", "rawset", "print", "require" }) do
      allowed[n] = true
    end
    for _, f in ipairs({ "ui_theme", "ui_model", "ui_kit" }) do
      local env = setmetatable({}, {
        __index = function(_, k) if allowed[k] then return _G[k] end error(f .. ": read of global " .. tostring(k)) end,
        __newindex = function(_, k) error(f .. ": write of global " .. tostring(k)) end,
      })
      assert(loadfile(DIR .. "mf3_menu_" .. f .. ".lua", "t", env))()
    end
  end)

  -- model: ping --------------------------------------------------------------------------------------
  t.test("model: ping classes follow the thresholds and bad input is unknown", function()
    local function lv(ms) return (model.ping_level(theme, ms)) end
    t.eq(lv(0), "good")
    t.eq(lv(60), "good")
    t.eq(lv(61), "fair")
    t.eq(lv(150), "fair")
    t.eq(lv(151), "poor")
    t.eq(lv(nil), "unknown")
    t.eq(lv(-1), "unknown")
    t.eq(lv(12.5), "unknown")
    t.eq(lv(0 / 0), "unknown")
    t.eq(lv("40"), "unknown")
    t.eq(select(2, model.ping_level(theme, 20)), 4)
    t.eq(select(2, model.ping_level(theme, 100)), 2)
    t.eq(select(2, model.ping_level(theme, 900)), 1)
    t.eq(select(2, model.ping_level(theme, nil)), 0)
  end)

  t.test("model: ping text and ascii bars", function()
    t.eq(model.ping_text(theme, 42), "42 ms")
    t.eq(model.ping_text(theme, 99999), "9999+ ms")
    t.eq(model.ping_text(theme, nil), "-- ms")
    t.eq(model.ping_ascii(theme, 3), "[|||.]")
    t.eq(model.ping_ascii(theme, 0), "[....]")
    t.eq(model.ping_ascii(theme, 99), "[||||]")
    t.eq(model.ping_ascii(theme, "x"), "[....]")
    local p = model.ping(theme, 200)
    t.eq(p.tone, "error")
    t.eq(p.text, "200 ms")
  end)

  -- model: names and players ---------------------------------------------------------------------------
  t.test("model: names are shortened on a character boundary", function()
    t.eq(model.short_name(theme, "Dan"), "Dan")
    t.eq(model.short_name(theme, nil), "?")
    t.eq(model.short_name(theme, ""), "?")
    local long = string.rep("a", 40)
    t.eq(model.short_name(theme, long), string.rep("a", 24) .. "...")
    -- 12 two-byte characters = 24 bytes fit; a 13th must be dropped whole, never cut in half
    local pl = string.rep("\xC5\x82", 13)
    t.eq(model.short_name(theme, pl), string.rep("\xC5\x82", 12) .. "...")
    local odd = string.rep("a", 23) .. string.rep("\xC5\x82", 3)
    t.eq(model.short_name(theme, odd), string.rep("a", 23) .. "...")
  end)

  t.test("model: player rows carry status by phase, keep the order and tolerate junk", function()
    local players = {
      { name = "Host", ready = true, self = true, ping_ms = 5 },
      { name = "Guest", ready = false, ping_ms = 80 },
      "junk",
      { name = "Late", loaded = true },
    }
    local rows = model.player_rows(theme, players, "lobby")
    t.eq(#rows, 3)
    t.eq(rows[1].name, "Host")
    t.eq(rows[1].marker, ">")
    t.eq(rows[1].status, "ready")
    t.eq(rows[2].status, "waiting")
    t.eq(rows[2].ping.level, "fair")
    t.eq(rows[3].ping.level, "unknown")
    local loading = model.player_rows(theme, players, "loading")
    t.eq(loading[1].status, "loading")
    t.eq(loading[3].status, "loaded")
    t.deep_eq(model.player_rows(theme, nil, "lobby"), {})
    t.deep_eq(model.player_rows(theme, "x", "lobby"), {})
  end)

  -- model: mods --------------------------------------------------------------------------------------
  local function diff_of(...)
    local d = { entries = {} }
    for i, st in ipairs({ ... }) do d.entries[i] = { mod_id = "m" .. i, state = st } end
    return d
  end

  t.test("model: mod summary states", function()
    t.eq(model.mod_summary(nil, nil).state, "waiting")
    t.eq(model.mod_summary({}, nil).state, "waiting")
    local ready = model.mod_summary(diff_of("MATCH", "DLC_OK"), nil)
    t.eq(ready.state, "ready")
    t.eq(ready.text, "Mods: 2/2 all match the host")
    local chk = model.mod_summary(diff_of("MATCH", "PENDING"), nil)
    t.eq(chk.state, "checking")
    t.eq(chk.pending, 1)
    local bad = model.mod_summary(diff_of("MATCH", "HASH_MISMATCH", "MISSING_MODHUB"), nil)
    t.eq(bad.state, "blocked")
    t.eq(bad.problems, 2)
    t.eq(bad.tone, "error")
    t.eq(bad.text, "Mods: 1/3 2 need attention")
  end)

  t.test("model: downloads move a mod from problem to progress and finally to ok", function()
    local d = diff_of("MATCH", "MISSING_MODHUB", "MISSING_MODHUB")
    local dl = { state = "running", items = { m2 = { state = "downloading" }, m3 = { state = "queued" } } }
    local s = model.mod_summary(d, dl)
    t.eq(s.state, "downloading")
    t.eq(s.downloading, 2)
    dl.items.m2.state, dl.items.m3.state, dl.state = "visible", "visible", "done"
    local done = model.mod_summary(d, dl)
    t.eq(done.state, "ready")
    t.eq(done.ok, 3)
    dl.items.m3.state, dl.state = "failed", "failed"
    t.eq(model.mod_summary(d, dl).state, "blocked")
    dl.items.m3.state, dl.state = "invisible", "restart_required"
    t.eq(model.mod_summary(d, dl).state, "restart")
  end)

  -- model: session -----------------------------------------------------------------------------------
  t.test("model: session summary", function()
    t.eq(model.session_summary(nil, "x").text, "Bridge unavailable")
    t.eq(model.session_summary(nil, nil).text, "Not in a session")
    local s = model.session_summary({ phase = "lobby", role = "host", players = { {}, {} }, save = { name = "Alpha", match = "mismatch" } }, nil)
    t.eq(s.text, "lobby")
    t.eq(s.players, 2)
    t.eq(s.save, "Alpha")
    t.truthy(s.save_warn)
    local e = model.session_summary({ phase = "closed", error = { code = "HEARTBEAT" } }, nil)
    t.eq(e.tone, "error")
    t.eq(e.error, "HEARTBEAT")
    t.eq(model.session_summary({ phase = "weird" }, nil).tone, "muted")
  end)

  -- kit construction ---------------------------------------------------------------------------------
  t.test("kit: construction needs text, row and column", function()
    t.truthy(Kit.new(fake_ui(), theme, model))
    t.eq(select(2, Kit.new(fake_ui({ row = true }), theme, model)), "missing_primitive:row")
    t.eq(select(2, Kit.new(fake_ui({ text = true }), theme, model)), "missing_primitive:text")
    t.eq(select(2, Kit.new(fake_ui({ column = true }), theme, model)), "missing_primitive:column")
    t.eq(select(2, Kit.new(nil, theme, model)), "no_ui")
    t.eq(select(2, Kit.new(fake_ui(), nil, model)), "no_theme_or_model")
  end)

  -- components ---------------------------------------------------------------------------------------
  t.test("kit: ping indicator uses the bar primitive and tone of the class", function()
    local kit = Kit.new(fake_ui(), theme, model)
    local node = kit:ping_indicator({ ping = model.ping(theme, 100) })
    t.eq(node.kind, "row")
    local bar = walk(node)[2]
    t.eq(bar.kind, "bar")
    t.eq(bar.a.value, 2)
    t.eq(bar.a.max, 4)
    t.eq(bar.a.tone, "warn")
    t.truthy(has_text(node, "100 ms"))
  end)

  t.test("kit: without optional primitives every component still renders as text", function()
    local kit = Kit.new(fake_ui({ bar = true, dot = true }), theme, model)
    local ping = kit:ping_indicator({ ping = model.ping(theme, 20) })
    t.eq(count_kind(ping, "bar"), 0)
    t.truthy(has_text(ping, "[||||]"))
    local mods = kit:mod_status_bar({ summary = model.mod_summary(diff_of("MATCH", "MATCH", "PENDING", "PENDING"), nil) })
    t.truthy(has_text(mods, "[|||||....."))
    t.eq(count_kind(kit:session_status_bar({ summary = model.session_summary({ phase = "lobby" }) }), "dot"), 0)
  end)

  t.test("kit: player list draws a row per player and an empty state", function()
    local kit = Kit.new(fake_ui(), theme, model)
    local rows = model.player_rows(theme, { { name = "A", self = true, ready = true, ping_ms = 10 }, { name = "B" } }, "lobby")
    local node = kit:player_list({ rows = rows })
    t.eq(node.kind, "column")
    t.truthy(has_text(node, "Players (2)"))
    t.truthy(has_text(node, "> A"))
    t.truthy(has_text(node, "[ready]"))
    t.truthy(has_text(node, "[waiting]"))
    t.truthy(has_text(node, "-- ms"))
    t.eq(count_kind(node, "bar"), 2)
    local empty = kit:player_list({ rows = {} })
    t.truthy(has_text(empty, "Players (0)"))
    t.truthy(has_text(empty, "nobody here yet"))
    t.truthy(has_text(kit:player_list(nil), "Players (0)"))
  end)

  t.test("kit: mod status bar carries the tone of the summary and no bar for an empty list", function()
    local kit = Kit.new(fake_ui(), theme, model)
    local node = kit:mod_status_bar({ summary = model.mod_summary(diff_of("MATCH", "HASH_MISMATCH"), nil) })
    local first = walk(node)[2]
    t.eq(first.a.tone, "error")
    t.eq(count_kind(node, "bar"), 1)
    t.eq(count_kind(kit:mod_status_bar({}), "bar"), 0)
    t.truthy(has_text(kit:mod_status_bar(nil), "waiting for the host's list"))
  end)

  t.test("kit: session status bar shows phase, role, players, save and error", function()
    local kit = Kit.new(fake_ui(), theme, model)
    local s = model.session_summary({ phase = "lobby", role = "join", players = { {} }, save = { name = "Alpha", match = "mismatch" }, error = { code = "X" } })
    local node = kit:session_status_bar({ summary = s })
    t.eq(node.kind, "column")
    for _, w in ipairs({ "lobby", "guest", "1 player", "save: Alpha", "error: X", "differs" }) do t.truthy(has_text(node, w), w) end
    t.eq(count_kind(node, "dot"), 1)
    local plain = kit:session_status_bar({ summary = model.session_summary({ phase = "hosting", role = "host", players = { {}, {} } }) })
    t.eq(plain.kind, "row")
    t.truthy(has_text(plain, "2 players"))
    t.truthy(has_text(plain, "host"))
  end)

  t.test("kit: an unknown tone is passed to the adapter as normal", function()
    local kit = Kit.new(fake_ui(), theme, model)
    t.eq(kit:_text("x", "neon").a.tone, "normal")
    t.eq(kit:_text("x", "ok").a.tone, "ok")
  end)

  -- wiring: view and page ---------------------------------------------------------------------------
  local function stub_ctl(over)
    local c = {
      page = "lobby", form = { name = "N", port = 1, address = "" }, options = {}, saves = {},
      snapshot = {
        phase = "lobby", role = "join", save = { name = "Alpha", match = "match" },
        players = { { name = "Host", ready = true, ping_ms = 30 }, { name = "Me", self = true, ping_ms = 31 } },
      },
      diff = { entries = { { mod_id = "a", name = "Alpha mod", state = "MATCH" }, { mod_id = "b", name = "Beta mod", state = "MISSING_MODHUB" } },
        errors = {}, downloadable = { {} }, ready = false },
      deps = { modcheck = { message = function(code) return code end } },
      acts = {},
    }
    function c:self_ready() return false end
    function c:can_ready() return false end
    function c:can_start() return false end
    function c:step() end
    function c:act(id, arg) self.acts[#self.acts + 1] = id end
    for k, v in pairs(over or {}) do c[k] = v end
    return c
  end
  local kit_data = { model = model, theme = theme }

  t.test("view: kit data is added only when asked for, the old fields stay", function()
    local c = stub_ctl()
    local plain = view.build(c)
    t.eq(plain.session, nil)
    t.eq(plain.player_rows, nil)
    t.eq(#plain.players, 2)
    local vm = view.build(c, kit_data)
    t.eq(vm.session.text, "lobby")
    t.eq(#vm.player_rows, 2)
    t.eq(vm.player_rows[2].self, true)
    t.eq(vm.mod_summary.state, "blocked")
    t.eq(vm.players[1].ping_ms, 30)
    c.snapshot.role = "host"
    t.eq(view.build(c, kit_data).mod_summary, nil)
    c.page = "loading"
    local lv = view.build(c, kit_data)
    t.eq(lv.mod_summary, nil)
    t.eq(lv.player_rows[1].status, "ready") -- status follows the snapshot phase, not the page
    c.page = "home"
    t.eq(view.build(c, kit_data).session, nil)
  end)

  local function page_env(ui)
    local env = { ui = ui, view = view, react = { recipeReplace = {}, originalRecipeFn = {} }, detail = { ids = 0 } }
    env.detail.makeRecipeId = function(name)
      env.detail.ids = env.detail.ids + 1
      env.react.originalRecipeFn[env.detail.ids] = function() return { kind = "orig", name = name } end
      return env.detail.ids
    end
    return env
  end

  t.test("page: the lobby is drawn through the kit and lists only mods that do not match", function()
    local ui = fake_ui()
    local env = page_env(ui)
    env.kit, env.kit_data = Kit.new(ui, theme, model), kit_data
    local c = stub_ctl()
    page.install(env, c)
    local id = env.detail.makeRecipeId("MainPage")
    local tree = env.react.recipeReplace[id]()
    local panel = tree.a[1].node
    t.eq(panel.kind, "panel")
    t.eq(panel.a.children[1].kind, "row")
    t.truthy(has_text(panel, "Players (2)"))
    t.truthy(has_text(panel, "Mods: 1/2 1 need attention"))
    t.truthy(has_text(panel, "Beta mod: missing (Mod Hub)"))
    t.eq(has_text(panel, "Alpha mod:"), false)
    t.eq(count_kind(panel, "bar"), 3)
  end)

  t.test("page: without a kit the plain text rendering is unchanged", function()
    local ui = fake_ui({ row = true, column = true })
    local env = page_env(ui)
    t.eq(select(2, Kit.new(ui, theme, model)), "missing_primitive:row")
    local c = stub_ctl()
    page.install(env, c)
    local id = env.detail.makeRecipeId("MainPage")
    local panel = env.react.recipeReplace[id]().a[1].node
    t.truthy(has_text(panel, "Alpha mod: OK"))
    t.truthy(has_text(panel, "Beta mod: missing (Mod Hub)"))
    t.truthy(has_text(panel, "  Host  [ready]"))
    t.eq(count_kind(panel, "bar"), 0)
  end)

  t.test("page: ProgressPage shows the barrier, the session bar and the loaded state of each player", function()
    local ui = fake_ui()
    local env = page_env(ui)
    env.kit, env.kit_data = Kit.new(ui, theme, model), kit_data
    local c = stub_ctl({ page = "loading", in_session = true })
    c.snapshot.phase = "loading"
    c.snapshot.players[1].loaded = true
    page.install(env, c)
    env.detail.makeRecipeId("MainPage")
    local prog = env.detail.makeRecipeId("ProgressPage")
    local tree = env.react.recipeReplace[prog]()
    t.eq(tree.kind, "floating")
    -- the game's page and one panel with a solid background: title, session bar and player rows together
    t.eq(#tree.a, 2)
    local panel = tree.a[2].node
    t.eq(panel.kind, "panel")
    t.truthy(has_text(panel, "[loaded]"))
    t.truthy(has_text(panel, "[loading]"))
    t.truthy(has_text(panel, "loading"))
    t.truthy(has_text(panel, "Waiting for all players") or panel.a.title ~= nil)
    t.eq(#panel.a.children, 2)
  end)

  t.test("page: a failing kit component returns the game's page (fail closed)", function()
    local ui = fake_ui()
    local env = page_env(ui)
    env.kit, env.kit_data = Kit.new(ui, theme, model), kit_data
    local logged
    env.log = function(m) logged = m end
    page.install(env, stub_ctl())
    local id = env.detail.makeRecipeId("MainPage")
    ui.bar = function() error("bar broke") end
    local tree = env.react.recipeReplace[id]()
    t.eq(tree.kind, "orig")
    t.truthy(logged:find("bar broke", 1, true))
  end)

  t.test("entry: the kit is wired when the adapter has the primitives and skipped otherwise", function()
    local entry = assert(loadfile(DIR .. "mf3_menu.lua"))()
    local function env_with(ui)
      local env = page_env(ui)
      env.load = function(n) return assert(loadfile(DIR .. n .. ".lua"))() end
      env.transport = function() return "ok\n" end
      env.app = { findAllSavegames = function() return {} end, SaveGameNamespace = { getSavegame = function() return "NS" end } }
      env.api = {}
      env.clock = function() return 0 end
      return env
    end
    local rep = entry.install(env_with(fake_ui()))
    t.eq(rep.ok, true)
    t.eq(rep.kit_reason, nil)
    local rep2 = entry.install(env_with(fake_ui({ row = true })))
    t.eq(rep2.ok, true)
    t.eq(rep2.kit_reason, "missing_primitive:row")
  end)
end
