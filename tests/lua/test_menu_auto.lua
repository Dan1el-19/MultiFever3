-- Tests of the automation of the main-menu tile (mod/mf3_menu/content/mf3_menu_auto.lua, the info awaiter of
-- mf3_menu_ports and the diagnosis of mf3_menu_ui_game, D-144) on fakes. They check the logic of the scripts
-- and the lines that the test runner reads; nothing here proves how the game's menu state answers (M5-M8).
local ROOT = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
ROOT = (ROOT and ROOT ~= "" and (ROOT .. "/") or "")
local DIR = ROOT .. "mod/mf3_menu/content/"

local function load_module(name) return assert(loadfile(DIR .. name .. ".lua"))() end

return function(t)
  local auto = load_module("mf3_menu_auto")
  local ports = load_module("mf3_menu_ports")
  local ui_game = load_module("mf3_menu_ui_game")

  local function env_of(vars)
    return function(name) return vars[name] end
  end

  local function recorder()
    local lines = {}
    return lines, function(m) lines[#lines + 1] = m end
  end

  local function has(lines, needle)
    for _, l in ipairs(lines) do
      if l:find(needle, 1, true) then return true end
    end
    return false
  end

  -- settings -----------------------------------------------------------------------------------
  t.test("auto: without a process variable nothing is requested", function()
    t.eq(auto.settings(env_of({})), nil)
    t.eq(auto.settings(nil), nil)
    t.eq(auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "" })), nil)
  end)

  t.test("auto: settings read the probes, the lobby role and the form values; unknown names are kept apart", function()
    local s = auto.settings(env_of({
      MF3_AUTO_MENU_PROBES = "diag, m6,bogus", MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_SAVE = "MF3_TEST_B",
      MF3_AUTO_MENU_NAME = "Join", MF3_AUTO_MENU_ADDR = "127.0.0.1", MF3_AUTO_MENU_PORT = "27150", MF3_AUTO_MENU_TIMEOUT = "30",
    }))
    t.truthy(s.probes.diag and s.probes.m6)
    t.eq(s.probes.m5, nil)
    t.deep_eq(s.unknown, { "bogus" })
    t.eq(s.role, "join")
    t.eq(s.save, "MF3_TEST_B")
    t.eq(s.address, "127.0.0.1")
    t.eq(s.port, 27150)
    t.eq(s.timeout, 30)
    local bad = auto.settings(env_of({ MF3_AUTO_MENU_LOBBY = "spectator" }))
    t.eq(bad.role, nil)
    t.deep_eq(bad.unknown, { "lobby=spectator" })
  end)

  t.test("auto: no module reads or writes an undeclared global at load time", function()
    local allowed = {}
    for _, n in ipairs({ "assert", "error", "ipairs", "next", "pairs", "pcall", "select", "setmetatable", "getmetatable",
      "tonumber", "tostring", "type", "string", "table", "math", "os", "rawget", "rawset", "print", "require" }) do
      allowed[n] = true
    end
    local env = setmetatable({}, {
      __index = function(_, k)
        if allowed[k] then return _G[k] end
        error("read of global " .. tostring(k))
      end,
      __newindex = function(_, k) error("write of global " .. tostring(k)) end,
    })
    assert(pcall(assert(loadfile(DIR .. "mf3_menu_auto.lua", "t", env))))
  end)

  t.test("auto: the m8 player loads with the wait flag, waits for the barrier, holds and starts", function()
    local calls, progress, waiting = {}, 0.1, false
    local app = {
      setWaitForStartReadyGame = function() calls[#calls + 1] = "wait_flag" end,
      loadGame = function(ref, flag) calls[#calls + 1] = "load:" .. tostring(ref) .. ":" .. tostring(flag) end,
      isWaitForStartReadyGame = function() return waiting end,
      getProgressMonitor = function() return { getProgress = function() return progress end } end,
      startReadyGame = function() calls[#calls + 1] = "start" end,
    }
    local lines, log = recorder()
    local s = auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "m8", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_TIMEOUT = "30" }))
    t.eq(s.probes.m8, true)
    local p = auto.m8_player(s, { log = log, clock = function() return 0 end, app = app,
      saves = { find = function(name) return name == "MF3_TEST_B" and "REF" or nil end } })
    for _ = 1, 7 do p.tick() end
    t.eq(#calls, 0) -- the menu settles first
    p.tick()
    t.eq(calls[1], "wait_flag")
    t.eq(calls[2], "load:REF:false")
    t.truthy(has(lines, "MF3MENUAUTO m8 load ok=true"))
    progress, waiting = 0.79, true
    for _ = 1, 10 do p.tick() end
    t.eq(#calls, 2) -- below 1: no barrier yet
    progress = 1
    p.tick()
    t.truthy(has(lines, "MF3MENUAUTO m8 barrier"))
    for _ = 1, 4 do p.tick() end -- under 3 s at 0.25 s per tick
    t.eq(#calls, 2)
    for _ = 1, 12 do p.tick() end
    t.eq(calls[3], "start")
    t.truthy(has(lines, "MF3MENUAUTO m8 start ok=true"))
    t.eq(p.done and not p.failed, true)
    -- no barrier within the timeout, and an unknown save, end with a reason
    local lines2, log2 = recorder()
    local p2 = auto.m8_player(s, { log = log2, clock = function() return 0 end, app = app, saves = { find = function() return "REF" end } })
    progress, waiting = 0.3, false
    for _ = 1, 200 do p2.tick() end
    t.truthy(has(lines2, "MF3MENUAUTO m8 FAIL stage=load reason=timeout_waiting_for_barrier"))
    local lines3, log3 = recorder()
    local p3 = auto.m8_player(s, { log = log3, clock = function() return 0 end, app = app, saves = { find = function() return nil end } })
    for _ = 1, 10 do p3.tick() end
    t.truthy(has(lines3, "MF3MENUAUTO m8 FAIL stage=wait reason=save_not_found MF3_TEST_B"))
  end)

  t.test("auto: the m8 player logs the barrier and the start when the click runs the game's Start button", function()
    local calls = {}
    local app = {
      setWaitForStartReadyGame = function() end,
      loadGame = function() end,
      isWaitForStartReadyGame = function() return true end,
      getProgressMonitor = function() return { getProgress = function() return 0.9 end } end,
      startReadyGame = function() calls[#calls + 1] = "start" end,
    }
    local lines, log = recorder()
    local s = auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "m8", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_TIMEOUT = "30" }))
    local p = auto.m8_player(s, { log = log, clock = function() return 0 end, app = app, saves = { find = function() return "REF" end } })
    for _ = 1, 8 do p.tick() end
    -- the step timer has stopped: only the click calls the wrapped function
    app.startReadyGame()
    t.eq(calls[1], "start")
    t.truthy(has(lines, "MF3MENUAUTO m8 barrier t_load=0.0 via=click"))
    t.truthy(has(lines, "MF3MENUAUTO m8 start ok=true err=- via=click"))
    t.eq(p.done and not p.failed, true)
    app.startReadyGame()
    t.eq(#calls, 2) -- later calls pass through without another log line
  end)

  t.test("auto: probe_m5 loads the probe host in a state without rawget and rawset", function()
    local fake_g = { require = nil, pcall = pcall }
    local requested, installed = {}, {}
    fake_g.require = function(path)
      requested[#requested + 1] = path
      return { install = function(e) installed[#installed + 1] = e.mod_id return { ok = true } end }
    end
    local env = setmetatable({ _G = fake_g }, {
      __index = function(_, k)
        if k == "rawget" or k == "rawset" then return nil end
        return _G[k]
      end,
    })
    local mod = assert(loadfile(DIR .. "mf3_menu_auto.lua", "t", env))()
    local lines = {}
    local ok = mod.probe_m5({ log = function(l) lines[#lines + 1] = l end, api = {}, app = {} },
      function(section, text) lines[#lines + 1] = section .. " " .. text end, { getenv = function() return nil end })
    t.eq(ok, true)
    t.eq(requested[1], "mf3_ui_probe_1::/mf3_ui_probe_menu.lua")
    t.eq(installed[1], "mf3_ui_probe_1")
    -- a failing require restores the game's globals without rawset
    fake_g.require = function() fake_g._currentModIdTr = "other" error("boom") end
    fake_g._currentModIdTr = "orig"
    local ok2 = mod.probe_m5({ api = {}, app = {} }, function(section, text) lines[#lines + 1] = section .. " " .. text end, { getenv = function() return nil end })
    t.eq(ok2, false)
    t.eq(fake_g._currentModIdTr, "orig")
    t.truthy(lines[#lines]:find("FAIL load mf3_ui_probe_menu", 1, true))
  end)

  -- diagnosis of the ui adapter -------------------------------------------------------------------
  t.test("ui_game.diagnose lists every missing piece and ends with the verdict of resolve", function()
    local lines = ui_game.diagnose({ api = {} })
    local text = table.concat(lines, "\n")
    t.truthy(text:find("ug_require=missing", 1, true))
    t.truthy(text:find("api.gui.StyleSheet.new=missing", 1, true))
    t.truthy(text:find("builtin.Button=no_module", 1, true))
    t.eq(lines[#lines], "resolve=no_ug_require")
    t.eq(ui_game.diagnose(nil)[1], "env=no_env")
  end)

  t.test("ui_game.diagnose names the module that failed to load and the constructors that are missing", function()
    local function ug(path)
      if path == ui_game.PATHS.react then error("react broke") end
      return { type = { Orientation = { Vertical = 1, Horizontal = 2 } }, TextView = function() end }
    end
    local lines = ui_game.diagnose({ ug_require = ug, api = {} })
    local text = table.concat(lines, "\n")
    t.truthy(text:find("module_react=load ::/gui/main/react.lua: ", 1, true))
    t.truthy(text:find("react broke", 1, true))
    t.truthy(text:find("module_builtin=ok", 1, true))
    t.truthy(text:find("builtin.TextView=ok", 1, true))
    t.truthy(text:find("builtin.Button=missing", 1, true))
    t.truthy(lines[#lines]:find("resolve=no_react", 1, true))
  end)

  t.test("auto: probe_diag forwards the lines of the diagnosis as MF3MENUAUTO ui", function()
    local lines, log = recorder()
    auto.run_probes({ log = log, api = {}, app = {} }, auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "diag" })), { ui_game = ui_game })
    t.truthy(has(lines, "MF3MENUAUTO start probes=diag lobby=- unknown=-"))
    t.truthy(has(lines, "MF3MENUAUTO ui ug_require=missing"))
    t.truthy(has(lines, "MF3MENUAUTO ui resolve=no_ug_require"))
  end)

  t.test("auto: probe_diag also describes detail.makeRecipeId (type, metatable) and whether the page accepts it", function()
    local page = assert(loadfile(DIR .. "mf3_menu_page.lua"))()
    local lines, log = recorder()
    local locked = setmetatable({}, { __metatable = "locked" })
    auto.run_probes({ log = log, api = {}, app = {}, detail = { makeRecipeId = locked } },
      auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "diag" })), { ui_game = ui_game, page = page })
    t.truthy(has(lines, "MF3MENUAUTO ui makeRecipeId is table mt=protected:string callable=true"))
    lines, log = recorder()
    auto.run_probes({ log = log, api = {}, app = {}, detail = { makeRecipeId = {} } },
      auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "diag" })), { ui_game = ui_game, page = page })
    t.truthy(has(lines, "makeRecipeId is table mt=none callable=false"))
  end)

  -- M6 -------------------------------------------------------------------------------------------
  t.test("auto: M6 logs the read-only calls, the count and asks only with an id of the installed list", function()
    local lines, log = recorder()
    local asked = {}
    local rep = {
      getInstalledMods = function() return { "a_1", "b_1", n = 2 } end,
      exists = function(_, id) asked[#asked + 1] = id return true end,
      getModSource = function() return "UserMods" end,
    }
    rep.__index = rep
    local env = {
      log = log, clock = os.clock,
      api = { modhub = {
        getBackendIdForSource = function(src) return "backend:" .. src end,
        isInitialized = function() return true end,
        getUserInfo = function() return nil end,
      } },
      app = { getUserProfile = function() return { getModRep = function() return setmetatable({}, rep) end } end, refreshMods = function() end },
    }
    auto.run_probes(env, auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "m6" })), {})
    t.truthy(has(lines, "MF3MENUAUTO m6 api.modhub table{"))
    t.truthy(has(lines, "MF3MENUAUTO m6 modhub.getBackendIdForSource(mod.io) ok"))
    t.truthy(has(lines, "MF3MENUAUTO m6 modhub.getUserInfo(backend) ok"))
    t.truthy(has(lines, "MF3MENUAUTO m6 installed mods count=2"))
    t.truthy(has(lines, "MF3MENUAUTO m6 app.refreshMods function"))
    t.deep_eq(asked, { "a_1" })
  end)

  t.test("auto: M6 reports a call that raises and goes on", function()
    local lines, log = recorder()
    local env = { log = log, clock = os.clock, api = {}, app = { getUserProfile = function() error("no profile") end } }
    auto.run_probes(env, auto.settings(env_of({ MF3_AUTO_MENU_PROBES = "m6" })), {})
    t.truthy(has(lines, "MF3MENUAUTO m6 api.modhub nil:nil"))
    t.truthy(has(lines, "MF3MENUAUTO m6 app.getUserProfile():getModRep() error"))
    t.truthy(has(lines, "MF3MENUAUTO m6 app.refreshMods nil"))
  end)

  -- the save info awaiter ---------------------------------------------------------------------------
  local function fake_async(done_after, result, over)
    local polls = 0
    local a = {}
    a.isCompleted = function()
      polls = polls + 1
      return polls > done_after
    end
    a.get = function() return result end
    for k, v in pairs(over or {}) do a[k] = v end
    return a
  end

  t.test("info awaiter: polls isCompleted, hands over get().info (else get()) and removes the entry", function()
    local now = 0
    local events = {}
    local aw = ports.info_awaiter(function() return now end, function(kind, text) events[#events + 1] = kind .. ":" .. text end)
    local got, err
    aw.await(fake_async(2, { info = { mods = { "x" } } }), function(info, e) got, err = info, e end)
    aw.poll() aw.poll()
    t.eq(got, nil)
    now = 1.5
    aw.poll()
    t.deep_eq(got, { mods = { "x" } })
    t.eq(err, nil)
    t.eq(#aw.pending, 0)
    t.truthy(events[1]:find("completed after 1.50 s", 1, true))
    local plain
    aw.await(fake_async(0, { mods = {} }), function(info) plain = info end)
    aw.poll()
    t.deep_eq(plain, { mods = {} })
  end)

  t.test("info awaiter: a timeout, a missing method, an error in get and a plain value reach the callback", function()
    local now = 0
    local aw = ports.info_awaiter(function() return now end)
    local r = {}
    aw.await(fake_async(1000, {}), function(i, e) r.timeout = { i, e } end)
    now = 31
    aw.poll()
    t.deep_eq(r.timeout, { nil, "timeout" })
    aw.await({ isCompleted = true }, function(i, e) r.nofn = { i, e } end)
    aw.poll()
    t.eq(r.nofn[1], nil)
    t.truthy(r.nofn[2]:find("isCompleted", 1, true))
    aw.await(fake_async(0, nil, { get = function() error("boom") end }), function(i, e) r.get = { i, e } end)
    aw.poll()
    t.truthy(r.get[2]:find("get: ", 1, true))
    aw.await({ info = { v = 1 } }, function(i) r.value = i end)
    t.deep_eq(r.value, { v = 1 })
    aw.await(nil, function(i, e) r.none = { i, e } end)
    t.deep_eq(r.none, { nil, "no_async" })
  end)

  -- the lobby script ----------------------------------------------------------------------------------
  -- a scripted controller: the actions change its fields the way the real one does
  local function fake_ctl(over)
    over = over or {}
    local c = { page = "none", saves = { { name = "Other" }, { name = "MF3_TEST_B" } }, load_state = "idle", in_session = false, calls = {} }
    function c:act(id, arg)
      self.calls[#self.calls + 1] = id
      if id == "open" then self.page = "home"
      elseif id == "go_host" then self.page = "host"
      elseif id == "go_join" then self.page = "join"
      elseif id == "select_save" then self.selected = arg self.host_check = over.host_check or { ok = true, manifest = { mods = { 1, 2 }, dlcs = {} } }
      elseif id == "set_field" then self.form = self.form or {} self.form[arg.name] = arg.value
      elseif id == "ready" then self.readied = true
      elseif id == "fetch_save" then self.fetched = true
      end
    end
    function c:host()
      if over.host_fails then self.message = "port busy" return nil, "NET" end
      self.snapshot = { phase = "lobby", role = "host", players = { { name = "Host", self = true } } }
      self.page, self.in_session = "lobby", true
      return true
    end
    function c:can_start() return self.snapshot ~= nil and #self.snapshot.players == 2 and self.snapshot.players[2].ready == true end
    function c:start() self.started = true self.load_state = "begun" return true end
    function c:join()
      self.join_calls = (self.join_calls or 0) + 1
      if self.join_calls <= (over.refuse or 0) then self.message = "refused" return nil, "CONNECT" end
      if self.join_calls <= (over.drop or 0) then
        -- accepted at once, connecting on the bridge's thread (the test ends it in before_tick)
        self.snapshot = { phase = "connecting", role = "join", players = {} }
        self.page, self.in_session = "lobby", true
        return true
      end
      self.snapshot = { phase = "lobby", role = "join", players = { { name = "Host" }, { name = "Join", self = true } }, save = { match = over.save_match or "equal" } }
      self.page, self.in_session = "lobby", true
      return true
    end
    function c:can_ready() return self.diff ~= nil and self.diff.ready == true and not (self.snapshot.save.match == "mismatch") end
    return c
  end

  local function run_player(ctl, settings_vars, ticks, before_tick)
    local lines, log = recorder()
    local s = auto.settings(env_of(settings_vars))
    local p = auto.lobby_player(ctl, s, { log = log, clock = function() return 0 end })
    for i = 1, ticks do
      if before_tick then before_tick(i, ctl) end
      p.tick()
    end
    return p, lines
  end

  t.test("lobby script (host): selects the save, opens the lobby, waits for a ready player, starts and finishes on release", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_NAME = "Host", MF3_AUTO_MENU_PORT = "27150" }, 30, function(i, c)
      if i == 12 then c.snapshot.players[2] = { name = "Join", ready = true } end
      if i == 20 then c.load_state = "loaded" end
      if i == 24 then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.eq(ctl.selected, 2)
    t.eq(ctl.form.name, "Host")
    t.eq(ctl.form.port, "27150")
    t.truthy(ctl.started)
    t.truthy(has(lines, "MF3MENUAUTO lobby saves listed=2 first=Other|MF3_TEST_B"))
    t.truthy(has(lines, "MF3MENUAUTO lobby host check ok mods=2 dlcs=0"))
    t.truthy(has(lines, "MF3MENUAUTO lobby stage=wait_players"))
    t.truthy(has(lines, "MF3MENUAUTO lobby snapshot phase=lobby role=host players=Host-,Join+"))
    t.truthy(has(lines, "MF3MENUAUTO lobby world loaded, waiting for the start barrier"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
    t.eq(has(lines, "FAIL"), false)
  end)

  t.test("lobby script (host): a save that is not listed, a failed check and a lobby that does not open end with FAIL and the reason", function()
    local _, lines = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "Missing" }, 6)
    t.truthy(has(lines, "MF3MENUAUTO lobby FAIL stage=go_host reason=save_not_listed Missing"))
    local _, l2 = run_player(fake_ctl({ host_check = { ok = false, code = "HOST_UNSUPPORTED_LOCAL_MOD", detail = "mine_1" } }),
      { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B" }, 8)
    t.truthy(has(l2, "FAIL stage=check reason=host_check code=HOST_UNSUPPORTED_LOCAL_MOD detail=mine_1"))
    local _, l3 = run_player(fake_ctl({ host_fails = true }), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B" }, 8)
    t.truthy(has(l3, "FAIL stage=host reason=host err=NET message=port busy"))
  end)

  t.test("lobby script (host): a lobby without a ready player ends with a timeout; time counts steps when the clock stands still", function()
    local p, lines = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_TIMEOUT = "10" }, 100)
    t.truthy(p.failed)
    t.truthy(has(lines, "FAIL stage=wait_players reason=no_ready_player_timeout"))
  end)

  t.test("lobby script (join): retries a refused connection, checks the diff, marks ready and finishes on release", function()
    local ctl = fake_ctl({ refuse = 3 })
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1", MF3_AUTO_MENU_NAME = "Join", MF3_AUTO_MENU_PORT = "27150" }, 120, function(i, c)
      if c.snapshot and c.diff == nil then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.readied and c.load_state == "idle" then c.load_state = "begun" end
      if c.readied and i > 100 then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.eq(ctl.join_calls, 4)
    t.eq(ctl.form.address, "127.0.0.1")
    t.truthy(ctl.readied)
    t.truthy(has(lines, "MF3MENUAUTO lobby join attempt 1 refused err=CONNECT message=refused"))
    t.truthy(has(lines, "MF3MENUAUTO lobby joined after 4 attempt(s)"))
    t.truthy(has(lines, "MF3MENUAUTO lobby diff ready=true errors=- downloadable=0 save_match=equal"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
  end)

  t.test("lobby script (join): a connection that ends before the lobby opens is tried again, and joined is logged only in the lobby phase", function()
    local ctl = fake_ctl({ drop = 2 })
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1" }, 80, function(i, c)
      if c.snapshot and c.snapshot.phase == "connecting" and i % 2 == 0 then
        c.snapshot, c.in_session, c.message = nil, false, "Session ended: CONNECT (refused)"
      end
      if c.snapshot and c.diff == nil and c.snapshot.phase == "lobby" then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.readied and c.load_state == "idle" then c.load_state = "begun" end
      if c.readied and i > 60 then c.load_state = "released" end
    end)
    t.eq(ctl.join_calls, 3)
    t.truthy(has(lines, "MF3MENUAUTO lobby join attempt 1 ended before the lobby opened"))
    t.eq(has(lines, "joined after 1 attempt"), false)
    t.truthy(has(lines, "MF3MENUAUTO lobby joined after 3 attempt(s)"))
    t.truthy(p.done and not p.failed)
    -- nobody ever listens: the run ends with a reason of its own, counted from the first attempt
    local never = fake_ctl({ drop = 1000 })
    local _, l2 = run_player(never, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1", MF3_AUTO_MENU_TIMEOUT = "20" }, 200, function(_, c)
      if c.snapshot and c.snapshot.phase == "connecting" then c.snapshot, c.in_session, c.message = nil, false, "Session ended" end
    end)
    t.truthy(has(l2, "FAIL stage=wait_diff reason=join_never_connected"))
  end)

  t.test("lobby script (join): a mismatching save is fetched first; a diff that is not ready ends with FAIL and the codes", function()
    local ctl = fake_ctl({ save_match = "mismatch" })
    run_player(ctl, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1" }, 40, function(_, c)
      if c.snapshot and c.diff == nil then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.fetched then c.snapshot.save.match = "equal" end
    end)
    t.truthy(ctl.fetched)
    t.truthy(ctl.readied)
    local ctl2 = fake_ctl()
    local _, lines = run_player(ctl2, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1" }, 20, function(_, c)
      if c.snapshot and c.diff == nil then c.diff = { ready = false, errors = { { code = "MOD_MISSING" }, { code = "MP_MOD_MISMATCH" } }, downloadable = {} } end
    end)
    t.truthy(has(lines, "FAIL stage=wait_diff reason=diff_not_ready MOD_MISSING,MP_MOD_MISMATCH"))
  end)

  t.test("lobby script: a session that ends while loading is reported, a controller error does not escape", function()
    local ctl = fake_ctl()
    local _, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B" }, 40, function(i, c)
      if i == 5 and c.snapshot then c.snapshot.players[2] = { name = "Join", ready = true } end
      if c.started then c.snapshot.phase, c.in_session, c.load_state = "closed", false, "idle" end
    end)
    t.truthy(has(lines, "FAIL stage=loading reason=session_ended"))
    local broken = fake_ctl()
    broken.host = function() error("controller exploded") end
    local _, l2 = run_player(broken, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B" }, 8)
    t.truthy(has(l2, "FAIL stage=host reason=error"))
  end)
end
