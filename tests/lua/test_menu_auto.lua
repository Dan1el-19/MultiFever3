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
      if self.changing then self.page = "lobby" return true end -- lobby.change_save keeps the lobby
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
    function c:kick(id)
      self.kicked_id = id
      if over.kick_fails then self.message = "refused" return false end
      return true
    end
    function c:begin_change_save()
      self.changing, self.page, self.selected, self.host_check = true, "host", nil, nil
      return true
    end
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

  -- removal of a player and change of the save (D-130, D-131) ---------------------------------------
  t.test("auto settings: kick, save2 and rejoin are read; the start line names them", function()
    local s = auto.settings(env_of({ MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_KICK = "Join", MF3_AUTO_MENU_SAVE2 = "Second" }))
    t.eq(s.kick, "Join")
    t.eq(s.save2, "Second")
    t.eq(s.rejoin, false)
    t.eq(auto.settings(env_of({ MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_REJOIN = "1" })).rejoin, true)
    local _, lines = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_KICK = "Join", MF3_AUTO_MENU_SAVE2 = "Other" }, 1)
    t.truthy(has(lines, "MF3MENUAUTO lobby autoplay role=host save=MF3_TEST_B timeout=120 kick=Join save2=Other"))
  end)

  t.test("lobby script (host): removes the named player once, waits until it is gone and starts when it is back and ready", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_KICK = "Join" }, 60, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } end
      if c.kicked_id == 7 and i < 20 then c.snapshot.players[2] = nil end
      if i == 25 then c.snapshot.players[2] = { name = "Join", ready = true, id = 9 } end
      if c.started and c.load_state == "begun" then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.eq(ctl.kicked_id, 7)
    t.truthy(ctl.started)
    t.truthy(has(lines, "MF3MENUAUTO lobby kick sent player=Join id=7"))
    t.truthy(has(lines, "MF3MENUAUTO lobby kick done: player Join is no longer listed"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
    -- a player that is never removed, a missing player and a refused kick end with the reason
    local stuck = fake_ctl()
    local _, l2 = run_player(stuck, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_KICK = "Join", MF3_AUTO_MENU_TIMEOUT = "5" }, 60, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } end
    end)
    t.truthy(has(l2, "FAIL stage=wait_gone reason=kicked_player_still_listed"))
    local _, l3 = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_KICK = "Nobody" }, 20, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } end
    end)
    t.truthy(has(l3, "FAIL stage=kick reason=kick_no_player Nobody"))
    local _, l4 = run_player(fake_ctl({ kick_fails = true }), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_KICK = "Join" }, 20, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } end
    end)
    t.truthy(has(l4, "FAIL stage=kick reason=kick err message=refused"))
  end)

  t.test("lobby script (host): selects the second save once every player is ready, checks it and starts when the join is ready again", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_SAVE2 = "Other" }, 60, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } c.snapshot.manifest = { rev = 1 } end
      -- the snapshot keeps the old revision and its ready marks for some ticks after the change
      if c.changing and c.page == "lobby" and not c.change_seen then
        c.lag = (c.lag or 0) + 1
        if c.lag == 4 then
          c.change_seen = true
          c.snapshot.manifest = { rev = 2 }
          c.snapshot.players[2].ready = false
          c.ready_again_at = i + 5
        end
      end
      if c.ready_again_at and i == c.ready_again_at then c.snapshot.players[2].ready = true end
      if c.started and not c.started_rev then c.started_rev = c.snapshot.manifest.rev end
      if c.started and c.load_state == "begun" then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.eq(ctl.selected, 1) -- "Other" is the first listed save
    t.truthy(ctl.started)
    t.eq(ctl.started_rev, 2) -- not started from the stale ready marks of revision 1
    local checks = 0
    for _, l in ipairs(lines) do if l:find("host check ok", 1, true) then checks = checks + 1 end end
    t.eq(checks, 2)
    t.truthy(has(lines, "MF3MENUAUTO lobby stage=check_save2"))
    t.truthy(has(lines, "MF3MENUAUTO lobby save changed to Other rev="))
    t.truthy(has(lines, "rev=2"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
    local _, l2 = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_SAVE2 = "Missing" }, 20, function(i, c)
      if i == 8 then c.snapshot.players[2] = { name = "Join", ready = true, id = 7 } end
    end)
    t.truthy(has(l2, "FAIL stage=change_save reason=save_not_listed Missing"))
  end)

  -- the host's removal as the join's controller shows it: the session ends and the message names the reason
  local function remove_join(c)
    c.snapshot, c.in_session, c.page, c.message = nil, false, "home", "The host removed you from the lobby."
  end

  t.test("lobby script (join): a removal by the host is logged, the join connects again once and marks ready again", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1", MF3_AUTO_MENU_REJOIN = "1" }, 120, function(i, c)
      if c.snapshot and c.diff == nil then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.readied and not c.removed and i > 10 then c.removed = true c.readied, c.diff = false, nil remove_join(c) end
      if c.removed and c.readied and c.load_state == "idle" then c.load_state = "begun" end
      if c.removed and c.readied and i > 100 then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.eq(ctl.join_calls, 2)
    t.truthy(has(lines, "MF3MENUAUTO lobby removed by the host message=The host removed you from the lobby."))
    local joined, readies = 0, 0
    for _, l in ipairs(lines) do
      if l:find("lobby joined after", 1, true) then joined = joined + 1 end
      if l:find("lobby ready sent", 1, true) then readies = readies + 1 end
    end
    t.eq(joined, 2)
    t.eq(readies, 2)
    t.truthy(has(lines, "MF3MENUAUTO lobby ready sent rev=- count=2"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
    -- without MF3_AUTO_MENU_REJOIN a removal ends the run with its own reason
    local _, l2 = run_player(fake_ctl(), { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1" }, 40, function(i, c)
      if c.snapshot and c.diff == nil then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.readied and i == 12 then remove_join(c) end
    end)
    t.truthy(has(l2, "FAIL stage=loading reason=removed_by_host"))
  end)

  t.test("lobby script (join): a new manifest from the host after ready is checked again and the join marks ready again", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1" }, 120, function(i, c)
      if c.snapshot and not c.snapshot.manifest then c.snapshot.manifest = { rev = 1 } end
      if c.snapshot and c.diff == nil then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.readied and not c.changed and i > 10 then
        c.changed, c.readied = true, false
        c.snapshot.manifest = { rev = 2 }
        c.diff = { pending = true }
        c.diff_at = i + 4
      end
      if c.diff_at and i == c.diff_at then c.diff = { ready = true, errors = {}, downloadable = {} } end
      if c.changed and c.readied and c.load_state == "idle" then c.load_state = "begun" end
      if c.changed and c.readied and i > 100 then c.load_state = "released" end
    end)
    t.truthy(p.done and not p.failed)
    t.truthy(has(lines, "MF3MENUAUTO lobby ready sent rev=1 count=1"))
    t.truthy(has(lines, "MF3MENUAUTO lobby host changed the save rev=1->2"))
    t.truthy(has(lines, "MF3MENUAUTO lobby ready sent rev=2 count=2"))
    t.truthy(has(lines, "MF3MENUAUTO lobby DONE world started"))
  end)

  -- mod download through the real lobby controller (D-152) ------------------------------------------
  local modcheck = load_module("mf3_menu_modcheck")
  local lobby = load_module("mf3_menu_lobby")

  -- A join whose machine has the host's three mods installed; the hub fakes Mod Hub (unsubscribe removes a mod
  -- from the installed list after refreshMods, subscribe installs it again after a few polls).
  local function join_rig(opts)
    opts = opts or {}
    local rig = { now = 0, installed = { h_1 = true, h_2 = true, mf3_ui_1 = true }, listed = { h_1 = true, h_2 = true, mf3_ui_1 = true },
      pending_unsub = nil, installing = nil, calls = {}, lines = {} }
    local manifest = { rev = 1, mp_self = { content_hash = "mp" }, dlcs = {}, mods = {
      { mod_id = "mf3_ui_1", kind = "mp_self" },
      { mod_id = "h_1", kind = "modhub", modhub_mod_id = "11", content_hash = "H1", size = 900 },
      { mod_id = "h_2", kind = "modhub", modhub_mod_id = "12", content_hash = "H2", size = 40 } } }
    local bridge = { calls = {} }
    bridge.snap = { phase = "lobby", role = "join", manifest = manifest, save = { name = "S", match = "match" },
      players = { { name = "Host", ready = true }, { name = "Join", self = true } } }
    function bridge:join() return self.snap end
    function bridge:snapshot() return self.snap end
    function bridge:report_mod_status(arg) rig.calls[#rig.calls + 1] = "status:" .. arg.state end
    function bridge:set_ready() rig.calls[#rig.calls + 1] = "ready" return self.snap end
    local lp = {
      exists = function(id) return rig.listed[id] == true end,
      source = function(id) return rig.listed[id] and "mod.io" or nil end,
      content_hash = function(id) return ({ h_1 = "H1", h_2 = "H2" })[id] end,
      mp_hash = function() return "mp" end,
      installed = function() local out = {} for id in pairs(rig.listed) do out[#out + 1] = id end table.sort(out) return out end,
      forget = function() rig.forgets = (rig.forgets or 0) + 1 end,
    }
    local hub = { subs = {}, unsubs = {} }
    function hub.logged_in() return true end
    function hub.management() return "busy=false" end
    function hub.unsubscribe(id, cb)
      rig.calls[#rig.calls + 1] = "unsub:" .. id
      if opts.unsub_fails then cb(false, "boom") return end
      rig.pending_unsub = { id = id, cb = cb, at = rig.now + 1 }
    end
    function hub.subscribe(id, cb)
      rig.calls[#rig.calls + 1] = "sub:" .. id
      hub.subs[#hub.subs + 1] = id
      if opts.sub_fails then cb(false, "no_network") return end
      rig.installing = { id = id, at = rig.now + 2 }
      cb(true)
    end
    function hub.install_state(id)
      if rig.installing and rig.installing.id == id then return rig.now >= rig.installing.at and "Installed" or "Downloading" end
      return rig.installed[({ ["11"] = "h_1", ["12"] = "h_2" })[id]] and "Installed" or "None"
    end
    function hub.refresh()
      rig.calls[#rig.calls + 1] = "refresh"
      rig.listed = {}
      for id, v in pairs(rig.installed) do rig.listed[id] = v end
    end
    local ctl = lobby.new({ bridge = bridge, manifest = {}, modcheck = modcheck, loader = {}, saves = {}, lp = lp, hub = hub,
      clock = function() return rig.now end, log = function(m) rig.lines[#rig.lines + 1] = "lobby: " .. m end,
      mp_ids = { "mf3_ui_1" }, defaults = { name = "Join" } })
    rig.ctl, rig.hub, rig.bridge, rig.lp = ctl, hub, bridge, lp
    function rig.world_step()
      -- the engine: an unsubscription removes the files; a subscription finishes after its delay
      if rig.pending_unsub and rig.now >= rig.pending_unsub.at then
        rig.installed[({ ["11"] = "h_1", ["12"] = "h_2" })[rig.pending_unsub.id]] = nil
        local cb = rig.pending_unsub.cb
        rig.pending_unsub = nil
        cb(true)
      end
      if rig.installing and rig.now >= rig.installing.at then
        rig.installed[({ ["11"] = "h_1", ["12"] = "h_2" })[rig.installing.id]] = true
      end
    end
    return rig
  end

  local function drive(rig, vars, ticks)
    local lines, log = recorder()
    local s = auto.settings(env_of(vars))
    local p = auto.lobby_player(rig.ctl, s, { log = log, clock = function() return rig.now end })
    for _ = 1, ticks do
      rig.now = rig.now + 0.5
      rig.world_step()
      rig.ctl:step()
      p.tick()
      if p.done then break end
    end
    return p, lines
  end

  local join_vars = { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "127.0.0.1", MF3_AUTO_MENU_DOWNLOAD = "1",
    MF3_AUTO_MENU_DROP = "smallest", MF3_AUTO_MENU_END = "ready", MF3_AUTO_MENU_TIMEOUT = "60" }

  t.test("auto settings: download, drop, drop mode and end are read; a bad mode is reported and falls back", function()
    local s = auto.settings(env_of(join_vars))
    t.eq(s.download, true)
    t.eq(s.drop, "smallest")
    t.eq(s.drop_mode, "unsubscribe")
    t.eq(s.stop_at_ready, true)
    local s2 = auto.settings(env_of({ MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_DROP_MODE = "wipe", MF3_AUTO_MENU_END = "never" }))
    t.eq(s2.download, false)
    t.eq(s2.drop_mode, "unsubscribe")
    t.deep_eq(s2.unknown, { "drop_mode=wipe", "end=never" })
  end)

  t.test("lobby script (join): the smallest Mod Hub mod is unsubscribed, seen missing, downloaded on the script's consent and ready is sent", function()
    local rig = join_rig()
    local p, lines = drive(rig, join_vars, 200)
    t.eq(p.done and not p.failed, true, table.concat(lines, "\n"))
    t.truthy(has(lines, "drop mod=h_2 hub_id=12 size=40 mode=unsubscribe"))
    t.truthy(has(lines, "drop unsubscribe ok=true"))
    t.truthy(has(lines, "drop done: h_2 is no longer installed"))
    t.truthy(has(lines, "diff after drop ready=false errors=- downloadable=1"))
    t.truthy(has(lines, "download requested downloadable=1"))
    t.truthy(has(lines, "download done ready=true"))
    t.truthy(has(lines, "ready sent"))
    t.truthy(has(lines, "DONE lobby ready, world skipped"))
    t.deep_eq(rig.hub.subs, { "12" }) -- only the dropped mod was subscribed, once
    t.eq(rig.ctl.allow_downloads, true)
    t.truthy(has(rig.lines, "downloads started: 1 mod(s) h_2"))
    t.truthy(has(rig.lines, "downloads finished: state=done done=1/1 h_2=visible"))
    t.truthy(has(rig.lines, "download h_2: subscribing"))
  end)

  t.test("lobby script (join): without the download flag the mod stays missing and the run fails with the reason", function()
    local rig = join_rig()
    local vars = {}
    for k, v in pairs(join_vars) do vars[k] = v end
    vars.MF3_AUTO_MENU_DOWNLOAD = nil
    local p, lines = drive(rig, vars, 200)
    t.eq(p.failed, true)
    t.truthy(has(lines, "FAIL stage=wait_missing reason=download_not_allowed"))
    t.eq(#rig.hub.subs, 1) -- the failed run subscribes again: the mod was removed by the script (restore)
    t.truthy(has(lines, "restore: h_2 is not installed, subscribing again"))
  end)

  t.test("lobby script (join): a download that fails ends the run and puts the dropped mod back", function()
    local rig = join_rig({ sub_fails = true })
    local p, lines = drive(rig, join_vars, 200)
    t.eq(p.failed, true)
    t.truthy(has(lines, "FAIL stage=download reason=download_failed MODHUB_UNAVAILABLE:no_network"))
    t.truthy(has(lines, "restore: h_2 is not installed, subscribing again"))
    t.truthy(has(lines, "restore: subscribe h_2 ok=false reason=no_network"))
  end)

  t.test("lobby script (join): an unsubscription the game refuses fails the run and removes nothing", function()
    local rig = join_rig({ unsub_fails = true })
    local p, lines = drive(rig, join_vars, 60)
    t.eq(p.failed, true)
    t.truthy(has(lines, "FAIL stage=drop reason=drop_unsubscribe_failed"))
    t.eq(#rig.hub.subs, 0)
    t.truthy(rig.listed.h_2)
  end)

  t.test("lobby script (join): hide mode leaves the installation alone and still runs the subscribe path", function()
    local rig = join_rig()
    local vars = {}
    for k, v in pairs(join_vars) do vars[k] = v end
    vars.MF3_AUTO_MENU_DROP_MODE = "hide"
    local p, lines = drive(rig, vars, 200)
    t.eq(p.done and not p.failed, true, table.concat(lines, "\n"))
    t.truthy(has(lines, "drop hidden from the mod check"))
    t.truthy(has(lines, "download done ready=true"))
    t.truthy(rig.installed.h_2 and rig.listed.h_2)
    t.eq(#rig.hub.unsubs, 0)
    t.deep_eq(rig.hub.subs, { "12" })
  end)

  t.test("lobby script (join): a host mod the join really lacks is downloaded without a drop step", function()
    local rig = join_rig()
    rig.installed.h_1, rig.listed.h_1 = nil, nil
    local vars = { MF3_AUTO_MENU_LOBBY = "join", MF3_AUTO_MENU_ADDR = "h", MF3_AUTO_MENU_DOWNLOAD = "1", MF3_AUTO_MENU_END = "ready", MF3_AUTO_MENU_TIMEOUT = "60" }
    local p, lines = drive(rig, vars, 200)
    t.eq(p.done and not p.failed, true, table.concat(lines, "\n"))
    t.deep_eq(rig.hub.subs, { "11" })
    t.eq(has(lines, "drop mod="), false)
  end)

  t.test("lobby script (host): the script ends once a player is ready when the end is `ready`", function()
    local ctl = fake_ctl()
    local p, lines = run_player(ctl, { MF3_AUTO_MENU_LOBBY = "host", MF3_AUTO_MENU_SAVE = "MF3_TEST_B", MF3_AUTO_MENU_END = "ready" }, 30, function(i, c)
      if i == 5 and c.snapshot then c.snapshot.players[2] = { name = "Join", ready = true } end
    end)
    t.eq(p.done and not p.failed, true)
    t.truthy(has(lines, "DONE lobby ready, start skipped"))
    t.eq(ctl.started, nil)
    t.truthy(has(lines, "host check ok mods=2 dlcs=0 modhub=0"))
  end)

  t.test("lobby: recheck forgets the hashes and diffs again; the view offers it when the check is not ready", function()
    local rig = join_rig()
    local ctl = rig.ctl
    ctl:act("go_join")
    ctl.form.address = "h"
    t.truthy(ctl:join())
    rig.now = 1
    ctl:step()
    t.eq(ctl.diff.ready, true)
    rig.listed.h_1 = nil -- a mod removed outside the lobby
    t.truthy(ctl:act("recheck"))
    t.eq(ctl.diff.ready, false)
    t.eq(rig.forgets, 1)
    t.eq(#ctl.diff.downloadable, 1)
    local view = load_module("mf3_menu_view")
    local found
    for _, b in ipairs(view.build(ctl).buttons) do if b.id == "recheck" then found = true end end
    t.truthy(found)
    local idle = lobby.new({ bridge = {}, modcheck = modcheck, lp = {}, hub = {}, clock = function() return 0 end })
    t.eq(select(2, idle:recheck()), "no_manifest")
  end)

  -- the Mod Hub port over api.modhub (D-152) -------------------------------------------------------
  local function hub_api(opts)
    opts = opts or {}
    local seen = { requests = {} }
    local ModId = {}
    if opts.modid_style == "positional" then
      ModId.new = function(v) return { value = v } end
    elseif opts.modid_style == "blank" then
      ModId.new = function(v) if v ~= nil then error("positional not accepted") end return {} end
    end
    local function request(name)
      return { new = function(modid) seen.requests[#seen.requests + 1] = { name = name, modid = modid } return { name = name, modid = modid } end }
    end
    local modhub = {
      getBackendIdForSource = function() return 7 end,
      getUserInfo = function() if opts.logged_out then return nil end return { name = "u" } end,
      subscribeModAsync = function(b, req, cb) seen.sub = { b = b, req = req } cb(opts.result or { }) end,
      unsubscribeModAsync = function(b, req, cb) seen.unsub = { b = b, req = req } cb({}) end,
      getModInstallState = function(b, modid) seen.state_for = modid return 3 end,
      getModManagementState = function() return { busy = true, totalPending = 2, progress = 0.5 } end,
    }
    local at = { SubscribeModRequest = request("subscribe"), UnsubscribeModRequest = request("unsubscribe") }
    if opts.modid_style then at.Modhub = { ModId = ModId } end
    return { modhub = modhub, type = at }, seen
  end

  t.test("hub port: the ModId is built by the engine's constructor and handed to subscribe, unsubscribe and the state query", function()
    local api, seen = hub_api({ modid_style = "positional" })
    local lines, log = recorder()
    local hub = ports.hub(api, {}, log)
    local result
    hub.subscribe("4242", function(ok, why) result = { ok, why } end)
    t.deep_eq(result, { true, nil })
    t.eq(seen.sub.b, 7)
    t.eq(seen.sub.req.name, "subscribe")
    t.eq(seen.sub.req.modid.value, "4242")
    hub.unsubscribe("4242", function(ok) result = ok end)
    t.eq(result, true)
    t.eq(seen.unsub.req.name, "unsubscribe")
    t.eq(hub.install_state("4242"), "Installed")
    t.eq(seen.state_for.value, "4242")
    t.eq(hub.management(), "busy=true totalPending=2 progress=0.5")
    t.eq(hub.logged_in(), true)
    t.truthy(has(lines, "modhub ModId from Modhub.ModId new(value): value reads back"))
    t.eq(select("#", ports.hub(api, nil, nil)), 1)
  end)

  t.test("hub port: a ModId constructor that takes no argument is filled field by field; a missing one is reported", function()
    local api = hub_api({ modid_style = "blank" })
    local hub = ports.hub(api, {}, function() end)
    local result
    hub.subscribe("9", function(ok, why) result = { ok, why } end)
    t.deep_eq(result, { true, nil })
    local bare = hub_api()
    local hub2 = ports.hub(bare, {}, function() end)
    hub2.subscribe("9", function(ok, why) result = { ok, why } end)
    t.deep_eq(result, { false, "no_modid_ctor" })
    t.eq(hub2.install_state("9"), "None")
  end)

  t.test("hub port: an error in the result of the call reaches the downloader as a failure with its text", function()
    local api = hub_api({ modid_style = "positional", result = { error = "NETWORK" } })
    local lines, log = recorder()
    local hub = ports.hub(api, {}, log)
    local result
    hub.subscribe("5", function(ok, why) result = { ok, why } end)
    t.deep_eq(result, { false, "NETWORK" })
    t.truthy(has(lines, "modhub subscribeModAsync result table{error=NETWORK} -> NETWORK"))
    t.eq(ports.result_ok({ success = false }), false)
    t.eq(ports.result_ok(nil), false)
    t.eq(ports.result_ok({ error = 0 }), true)
    local logged_out = ports.hub(hub_api({ logged_out = true }), {}, log)
    t.eq(logged_out.logged_in(), false)
  end)

  -- [GRA] 2026-12-13: the shapes the game really has
  t.test("hub port: the constructors live under api.type.modhub and ModId.new takes no argument", function()
    local api, seen = hub_api()
    api.type.modhub = { ModId = { new = function(v) if v ~= nil then error("no matching overload") end return {} end },
      SubscribeModRequest = api.type.SubscribeModRequest }
    api.type.SubscribeModRequest = nil
    local lines, log = recorder()
    local hub = ports.hub(api, {}, log)
    local result
    hub.subscribe("6421005", function(ok, why) result = { ok, why } end)
    t.deep_eq(result, { true, nil })
    t.eq(seen.sub.req.modid.value, "6421005")
    t.truthy(has(lines, "modhub ModId from modhub.ModId new()+value: value reads back"))
  end)

  t.test("hub port: an AsyncResult is read through isSuccess and getError", function()
    local good = { isSuccess = function() return true end, getError = function() return 0 end }
    local bad = { isSuccess = function() return false end, getError = function() return 12 end }
    t.eq(ports.result_ok(good), true)
    local ok, why = ports.result_ok(bad)
    t.eq(ok, false)
    t.eq(why, "12")
  end)

  t.test("downloader: a subscribed mod whose install state stays None, or never finishes, fails with a reason", function()
    local now = 0
    local hub = { logged_in = function() return true end, subscribe = function(_, cb) cb(true) end,
      install_state = function() return "None" end, refresh = function() end }
    local lines, log = recorder()
    local dl = modcheck.Downloader.new(hub, { exists = function() return false end }, function() return now end, { log = log, none_timeout_s = 20 })
    dl:start({ { mod_id = "a", modhub_mod_id = "1" } })
    now = 1; dl:step()
    now = 10; t.eq(dl:step().state, "running")
    now = 25
    local sum = dl:step()
    t.eq(sum.state, "failed")
    t.deep_eq(sum.errors, { { code = "MODHUB_UNAVAILABLE", mod_id = "a", detail = "install_state_none" } })
    t.truthy(has(lines, "download a: failed (install state stayed None for 24 s)"))
    local hub2 = { logged_in = function() return true end, subscribe = function(_, cb) cb(true) end,
      install_state = function() return "Downloading" end, refresh = function() end }
    local dl2 = modcheck.Downloader.new(hub2, { exists = function() return false end }, function() return now end, { download_timeout_s = 100 })
    now = 0
    dl2:start({ { mod_id = "b", modhub_mod_id = "2" } })
    now = 1; dl2:step()
    now = 50; t.eq(dl2:step().state, "running")
    now = 150
    t.eq(dl2:step().errors[1].detail, "download_timeout")
  end)
end
