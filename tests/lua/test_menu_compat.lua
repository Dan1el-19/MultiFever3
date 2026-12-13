-- Tests of the detected-mods screen of mod/mf3_menu (D-110): the compatibility list, the controller
-- methods, the view model and the drawing through the UI kit. Mocks only; nothing here proves how the
-- game lists installed mods (probe M6) or draws the primitives (probe M5).
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_menu/content/"

local function load_module(name) return assert(loadfile(DIR .. "mf3_menu_" .. name .. ".lua"))() end

return function(t)
  local compat, data = load_module("compat"), load_module("compat_data")
  local lobby, view, page = load_module("lobby"), load_module("view"), load_module("page")
  local theme, model, Kit = load_module("ui_theme"), load_module("ui_model"), load_module("ui_kit")
  local ports, modcheck = load_module("ports"), load_module("modcheck")

  local function sample_data()
    return {
      schema = 1, data_rev = "test",
      multiplayer_mods = { { id = "mpfever", name = "MPFever" }, { id = "tpf3mp", name = "TPF3-MP" } },
      entries = {
        { id = "good_mod", name = "Good Mod", status = "compatible", build_min = 40000, build_max = 40500 },
        { id = "bad_mod", name = "Bad Mod", status = "broken", note = "crashes on load" },
        { id = "versioned", name = "Versioned", status = "compatible", version = "2", note = "ok" },
        { id = "quirky", name = "Quirky", status = "compatible", issue = "no tooltips" },
        { id = "bogus", name = "Bogus", status = "weird" },
      },
    }
  end

  -- the compatibility list -----------------------------------------------------------------------
  t.test("compat: the shipped data is valid and lists the other multiplayer mods", function()
    local list = assert(compat.new(data))
    local mp, info = list:is_multiplayer("mpfever_1")
    t.eq(mp, true)
    t.eq(info.name, "MPFever")
    t.eq(list:lookup("tpf3mp_3").status, "broken")
    t.eq(list:lookup("MPFever_12").status, "broken")
    t.eq(list:is_multiplayer("mf3_menu_1"), false)
    t.eq(list:lookup("some_mod_1").status, "untested")
  end)

  t.test("compat: ids are matched without the revision suffix, case-insensitively", function()
    t.eq(compat.base_id("Good_Mod_7"), "good_mod")
    t.eq(compat.base_id("plain"), "plain")
    t.eq(compat.base_id("x_1_2"), "x_1")
    t.eq(compat.base_id("_1"), nil)
    t.eq(compat.base_id(""), nil)
    t.eq(compat.base_id(5), nil)
  end)

  t.test("compat: lookup maps entries to statuses and explains untested", function()
    local list = assert(compat.new(sample_data()))
    local r = list:lookup("good_mod_1", { build = 40444 })
    t.eq(r.status, "compatible")
    t.eq(r.reason, "LISTED")
    r = list:lookup("good_mod_1", { build = 41000 })
    t.eq(r.status, "untested")
    t.eq(r.reason, "BUILD_OTHER")
    r = list:lookup("good_mod_1", {})
    t.eq(r.status, "untested")
    t.eq(r.reason, "BUILD_UNKNOWN")
    r = list:lookup("bad_mod_1")
    t.eq(r.status, "broken")
    t.eq(r.text, "crashes on load")
    t.eq(list:lookup("versioned_1", { version = "2" }).status, "compatible")
    t.eq(list:lookup("versioned_1", { version = "3" }).reason, "VERSION_OTHER")
    t.eq(list:lookup("versioned_1").reason, "VERSION_UNKNOWN")
    t.eq(list:lookup("quirky_1").issue, "no tooltips")
    t.eq(list:lookup("bogus_1").reason, "NOT_LISTED") -- an entry with an unknown status is ignored
    t.eq(list:lookup("nothing_1").reason, "NOT_LISTED")
  end)

  t.test("compat: a multiplayer mod is broken whatever the entries say, and bad input never throws", function()
    local d = sample_data()
    d.entries[#d.entries + 1] = { id = "mpfever", name = "x", status = "compatible" }
    local list = assert(compat.new(d))
    t.eq(list:lookup("mpfever_1").reason, "MULTIPLAYER_MOD")
    for _, v in ipairs({ 1, true, {}, "x" }) do
      t.eq(list:lookup(v).status, "untested")
      t.eq(list:lookup("a_1", v).status, "untested")
    end
    t.eq(select(2, compat.new(nil)), "bad_data")
    t.eq(select(2, compat.new({ schema = 2, multiplayer_mods = {}, entries = {} })), "bad_data")
    t.eq(select(2, compat.new({ schema = 1, entries = {} })), "bad_data")
    local rep = list:report("junk", nil)
    t.eq(rep.total, 0)
  end)

  t.test("compat: the report sorts broken first, hides built-in, DLC and MF3 mods and counts them", function()
    local list = assert(compat.new(sample_data()))
    local rep = list:report({
      { mod_id = "good_mod_1", kind = "modhub" }, { mod_id = "zeta_1", kind = "modhub", name = "Zeta" },
      { mod_id = "bad_mod_1", kind = "modhub" }, { mod_id = "mpfever_1", kind = "modhub", where = "save" },
      { mod_id = "b_1", kind = "builtin" }, { mod_id = "mf3_menu_1", kind = "mp_self" }, { mod_id = "dlc_a", kind = "dlc" },
      { mod_id = "good_mod_1", kind = "modhub" }, -- duplicate
      { mod_id = 7 },
    }, { build = 40444 })
    t.eq(rep.total, 7)
    t.eq(#rep.rows, 4)
    t.eq(rep.rows[1].status, "broken")
    t.eq(rep.rows[#rep.rows].status, "compatible")
    t.deep_eq(rep.counts, { compatible = 1, untested = 1, broken = 2 })
    t.deep_eq(rep.hidden, { builtin = 1, mf3 = 1, dlc = 1 })
    t.eq(#rep.multiplayer, 1)
    t.eq(compat.multiplayer_names(rep), "MPFever")
    t.eq(rep.tone, "error")
    t.eq(rep.text, "Mods: 1 compatible, 1 untested, 2 broken")
    -- a multiplayer mod is reported even when it is classified as built-in or local
    local r2 = list:report({ { mod_id = "tpf3mp_1", kind = "builtin" } })
    t.eq(#r2.multiplayer, 1)
    t.eq(compat.multiplayer_names(nil), "")
  end)

  t.test("compat: messages", function()
    t.truthy(compat.message("MULTIPLAYER_MODS", "A, B"):find("A, B", 1, true))
    t.eq(compat.message("NOPE"), "NOPE")
  end)

  -- ports -------------------------------------------------------------------------------------------
  t.test("ports: installed() tolerates strings, records and failures", function()
    local function lp_with(rep)
      local app = { getUserProfile = function() return { getModRep = function() return rep end } end }
      return ports.local_port(app, { hashes = function() return nil end }, function() return {} end)
    end
    local lp = lp_with({ getInstalledMods = function() return { "a_1", { name = "b_1" }, { other = 1 }, 5, n = 4 } end })
    t.deep_eq(lp.installed(), { "a_1", "b_1" })
    t.eq(lp_with({ getInstalledMods = function() error("boom") end }).installed(), nil)
    t.eq(lp_with({ getInstalledMods = function() return "x" end }).installed(), nil)
    t.eq(lp_with({}).installed(), nil)
    local none = ports.local_port({ getUserProfile = function() error("no profile") end }, {}, nil)
    t.eq(none.installed(), nil)
  end)

  t.test("ports: exists, source and mod_id hand the engine's ModId to ModRep, not the name", function()
    -- the engine's ModId is not a string: ModRep refuses a name ("const ModId expected, got string")
    local ids, installed = {}, { "a_1", "dlc_x" }
    local function id_for(name) ids[name] = ids[name] or setmetatable({ name = name }, { __tostring = function() return "ModId" end }) return ids[name] end
    local seen_args = {}
    local rep = {}
    rep.getInstalledMods = function(_)
      local list = { n = #installed }
      for i, name in ipairs(installed) do list[i] = id_for(name) end
      return list
    end
    rep.exists = function(_, id)
      seen_args[#seen_args + 1] = id
      if type(id) == "string" then error("const ModId expected, got string") end
      return true
    end
    rep.getModSource = function(_, id)
      if type(id) == "string" then error("const ModId expected, got string") end
      return id.name == "a_1" and "BuiltInMods" or "DLC"
    end
    local app = { getUserProfile = function() return { getModRep = function() return rep end } end }
    local lp = ports.local_port(app, { hashes = function() return nil end }, function() return {} end)
    t.eq(lp.exists("a_1"), true)
    t.eq(seen_args[#seen_args], id_for("a_1"))
    t.eq(lp.exists("nope_1"), false)
    t.eq(lp.source("dlc_x"), "DLC")
    t.eq(lp.source("nope_1"), nil)
    t.eq(lp.mod_id("a_1"), id_for("a_1"))
    t.eq(lp.mod_id("nope_1"), "nope_1")
    t.deep_eq(lp.installed(), { "a_1", "dlc_x" })
    -- a mod that appears later is found by the rescan on a miss
    installed[#installed + 1] = "late_1"
    t.eq(lp.exists("late_1"), true)
    -- forget drops the index (a mod that was removed is not reported any more)
    installed = { "a_1" }
    lp.forget()
    t.eq(lp.exists("dlc_x"), false)
  end)

  -- controller ------------------------------------------------------------------------------------------
  local function make_ctl(opts)
    opts = opts or {}
    local now, scans = 0, { n = 0 }
    local deps = {
      bridge = { snapshot = function() return opts.snap end, report_mod_status = function() return {} end, leave = function() return { phase = "idle" } end },
      manifest = load_module("manifest"), modcheck = modcheck,
      saves = { list = function() return {} end, info = function() end },
      lp = {
        exists = function() return true end, source = function() return "mod.io" end,
        content_hash = function() return "h" end, mp_hash = function() return "m" end,
        installed = opts.installed and function() scans.n = scans.n + 1; return opts.installed end or nil,
      },
      hub = { logged_in = function() return false end }, clock = function() return now end,
      log = function(m) scans[#scans + 1] = m end, mp_ids = {}, defaults = {},
      game_build = opts.build or 40444,
    }
    if not opts.no_compat then deps.compat = assert(compat.new(sample_data())) end
    local c = lobby.new(deps)
    return c, { now = function(v) if v then now = v end return now end, scans = scans }
  end

  local manifest = {
    rev = 1, dlcs = { "dlc_a" },
    mods = {
      { mod_id = "good_mod_1", kind = "modhub", name = "Good Mod" }, { mod_id = "x_1", kind = "modhub", name = "" },
      { mod_id = "b_1", kind = "builtin" },
    },
  }

  t.test("controller: the report covers the session manifest and installed multiplayer mods only", function()
    local c, h = make_ctl({ installed = { "mpfever_1", "random_1", "good_mod_1" } })
    t.eq(c:multiplayer_names(), "MPFever") -- installed, no session
    local rep = c:compat_report()
    t.eq(rep.total, 1) -- random mods that are only installed do not clutter the list
    t.eq(rep.has_manifest, false)
    c.in_session, c.snapshot, c.page = true, { phase = "lobby", role = "join", manifest = manifest }, "lobby"
    h.now(20) -- the scan cache expired
    rep = c:compat_report()
    t.eq(rep.has_manifest, true)
    t.eq(rep.total, 5) -- 3 mods + 1 DLC + the installed multiplayer mod
    t.deep_eq(rep.hidden, { builtin = 1, mf3 = 0, dlc = 1 })
    t.eq(rep.counts.compatible, 1)
    t.eq(rep.counts.broken, 1)
    t.eq(rep.counts.untested, 1)
    t.eq(c:compat_report(), rep) -- cached while nothing changed
    t.truthy(h.scans[#h.scans]:find("MPFever", 1, true))
  end)

  t.test("controller: installed list is cached and a failing scan is harmless", function()
    local c, h = make_ctl({ installed = { "mpfever_1" } })
    c:multiplayer_names(); c:multiplayer_names(); c:compat_report()
    t.eq(h.scans.n, 1)
    h.now(11)
    c:_scan_installed()
    t.eq(h.scans.n, 2)
    local c2 = make_ctl({})
    t.eq(c2:multiplayer_names(), "") -- no lp.installed: nothing detected, nothing thrown
    local c3 = make_ctl({ no_compat = true })
    t.eq(c3:compat_report(), nil)
    t.eq(c3:multiplayer_names(), "")
  end)

  t.test("controller: the mods page opens from a page, returns to it, also inside a session", function()
    local c = make_ctl({})
    c:open()
    c:act("go_host")
    c:act("go_mods")
    t.eq(c.page, "mods")
    c:act("back")
    t.eq(c.page, "host")
    c.in_session, c.page = true, "lobby"
    c:act("go_mods")
    t.eq(c.page, "mods")
    c:act("back") -- back from the mods page must not leave the session
    t.eq(c.page, "lobby")
    t.eq(c.in_session, true)
    local off = make_ctl({ no_compat = true })
    off:open()
    off:act("go_mods")
    t.eq(off.page, "home")
    t.truthy(off.message)
  end)

  -- view and drawing ----------------------------------------------------------------------------------
  local kit_data = { model = model, theme = theme }

  t.test("view: another multiplayer mod gives an error line on home, host, join and lobby", function()
    local c = make_ctl({ installed = { "mpfever_1" } })
    for _, pg in ipairs({ "home", "host", "join", "lobby" }) do
      c.page = pg
      c.snapshot = pg == "lobby" and { phase = "lobby", role = "host", players = {} } or nil
      local vm = view.build(c)
      local found = false
      for _, l in ipairs(vm.lines) do
        if l.tone == "error" and l.text:find("MPFever", 1, true) and l.text:find("not supported", 1, true) then found = true end
      end
      t.truthy(found, pg)
    end
    local clean = make_ctl({ installed = {} })
    clean.page = "home"
    t.eq(#view.build(clean).lines, 0)
  end)

  t.test("view: the mods page lists statuses, hidden counts and a back button; the lobby has the entry button", function()
    local c = make_ctl({})
    c.in_session, c.snapshot, c.page = true, { phase = "lobby", role = "join", manifest = manifest, players = {} }, "lobby"
    local lv = view.build(c)
    local has_btn = false
    for _, b in ipairs(lv.buttons) do if b.id == "go_mods" then has_btn = true end end
    t.truthy(has_btn)
    local summary = false
    for _, l in ipairs(lv.lines) do if l.text:find("Mods: 1 compatible", 1, true) then summary = true end end
    t.truthy(summary)
    c:act("go_mods")
    local vm = view.build(c)
    t.eq(vm.title, "Detected mods")
    t.eq(#vm.mods, 2) -- "good_mod" and "x" (built-in and the DLC are only counted)
    t.eq(vm.mods[1].state, "COMPAT_untested")
    t.eq(vm.mods[2].text, "compatible")
    t.eq(vm.mods[2].tone, "ok")
    local joined = {}
    for _, l in ipairs(vm.lines) do joined[#joined + 1] = l.text end
    joined = table.concat(joined, "\n")
    t.truthy(joined:find("1 built-in, 0 MultiFever3, 1 DLC", 1, true))
    t.truthy(joined:find("untested does not mean broken", 1, true))
    t.eq(vm.buttons[#vm.buttons].id, "back")
    t.eq(vm.compat_view, nil) -- no kit: plain rendering only
    local kvm = view.build(c, kit_data)
    t.eq(#kvm.compat_view.rows, 2)
    t.eq(kvm.compat_view.rows[1].status, "untested")
  end)

  t.test("view: the mods page without a session explains what to do, and without a list says so", function()
    local c = make_ctl({})
    c.page = "mods"
    local vm = view.build(c)
    local text = {}
    for _, l in ipairs(vm.lines) do text[#text + 1] = l.text end
    t.truthy(table.concat(text, "\n"):find("Select a save", 1, true))
    local off = make_ctl({ no_compat = true })
    off.page = "mods"
    local ov = view.build(off)
    t.truthy(ov.lines[1].text:find("unavailable", 1, true))
    t.eq(ov.buttons[1].id, "back")
  end)

  t.test("view: the host page offers the mods page only for a checked save", function()
    local c = make_ctl({})
    c.page = "host"
    local function ids(vm) local o = {} for _, b in ipairs(vm.buttons) do o[#o + 1] = b.id end return table.concat(o, ",") end
    t.eq(ids(view.build(c)), "host,back")
    c.host_check = { ok = true, manifest = manifest }
    t.eq(ids(view.build(c)), "host,go_mods,back")
    c:act("go_mods")
    t.eq(c:compat_report().total, 4)
  end)

  local function fake_ui()
    local ui = {}
    for _, k in ipairs({ "text", "row", "column", "dot", "bar", "floating", "card_button", "panel", "button", "text_field", "list_item", "banner" }) do
      ui[k] = function(a) return { kind = k, a = a } end
    end
    return ui
  end
  local function texts(node, out)
    out = out or {}
    if type(node) ~= "table" then return out end
    if node.kind == "text" then out[#out + 1] = { text = node.a.text, tone = node.a.tone } end
    local a = node.a or {}
    for _, ch in ipairs(a.children or {}) do texts(ch, out) end
    if node.kind == "floating" then for _, p in ipairs(a) do texts(p.node, out) end end
    return out
  end
  local function find(list, needle)
    for _, x in ipairs(list) do if x.text:find(needle, 1, true) then return x end end
  end

  local function page_env(ui, with_kit)
    local env = { ui = ui, view = view, react = { recipeReplace = {}, originalRecipeFn = {} }, detail = { ids = 0 } }
    env.detail.makeRecipeId = function(name)
      env.detail.ids = env.detail.ids + 1
      env.react.originalRecipeFn[env.detail.ids] = function() return { kind = "orig", name = name } end
      return env.detail.ids
    end
    if with_kit then env.kit, env.kit_data = Kit.new(ui, theme, model), kit_data end
    return env
  end

  t.test("kit: the compat list draws a status and a tone per mod, and survives empty input", function()
    local kit = Kit.new(fake_ui(), theme, model)
    local v = model.compat_view(theme, {
      text = "Mods: 1 compatible, 0 untested, 1 broken", tone = "error",
      rows = { { name = "Bad", mod_id = "bad_1", status = "broken", text = "crashes" }, { name = "Fine", status = "compatible", text = "listed" },
        { name = "Q", status = "compatible", issue = "no tooltips" }, { name = "N", status = "nonsense", text = "x" } },
    })
    t.eq(#v.rows, 4)
    t.eq(v.rows[4].status, "untested") -- an unknown status degrades to untested
    local list = texts(kit:compat_list({ view = v }))
    t.eq(find(list, "[broken]").tone, "error")
    t.eq(find(list, "[compatible]").tone, "ok")
    t.truthy(find(list, "crashes"))
    t.truthy(find(list, "no tooltips"))
    t.eq(find(list, "listed"), nil) -- the detail of a compatible mod stays quiet
    t.truthy(find(texts(kit:compat_list(nil)), "no list"))
    t.eq(model.compat_view(theme, nil).empty, true)
  end)

  t.test("page: the mods page is drawn through the kit, and as plain text without it", function()
    local c = make_ctl({})
    c.in_session, c.snapshot, c.page = true, { phase = "lobby", role = "join", manifest = manifest, players = {} }, "mods"
    local ui = fake_ui()
    local env = page_env(ui, true)
    page.install(env, c)
    local id = env.detail.makeRecipeId("MainPage")
    local panel = env.react.recipeReplace[id]().a[1].node
    local list = texts(panel)
    t.truthy(find(list, "Mods: 1 compatible, 1 untested, 0 broken"))
    t.truthy(find(list, "[untested]"))
    t.truthy(find(list, "Back") == nil) -- buttons are not text nodes
    local plain_env = page_env(ui, false)
    page.install(plain_env, c)
    local pid = plain_env.detail.makeRecipeId("MainPage")
    local plain = texts(plain_env.react.recipeReplace[pid]().a[1].node)
    t.eq(find(plain, "Good Mod: compatible").tone, "ok")
    t.eq(find(plain, "x_1: untested - not in the compatibility list").tone, "warn")
  end)

end
