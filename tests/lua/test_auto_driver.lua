-- Testy sterownika tools/auto/driver/mf3_auto_driver.lua na sztucznym srodowisku (zegar wirtualny,
-- falszywe app/api). Nie dotyczy gry: sprawdza maszyne krokow, format linii MF3AUTO i degradacje
-- ("unsupported") bez rzucania wyjatkow.
local DRIVER_PATH = (arg and arg[0] or ""):match("^(.*)[/\\]tests[/\\]lua[/\\]run%.lua$")
DRIVER_PATH = (DRIVER_PATH and DRIVER_PATH ~= "" and (DRIVER_PATH .. "/") or "") .. "tools/auto/driver/mf3_auto_driver.lua"

local module = assert(loadfile(DRIVER_PATH))()

local function make_env(opts)
  opts = opts or {}
  local env = { lines = {}, clock = 0, time = 1000, quit = 0, loads = {}, speeds = {}, saves = {}, calls = {} }
  env.print = function(line) env.lines[#env.lines + 1] = line end
  env.os = {
    clock = function() return env.clock end,
    time = function() return env.time end,
  }
  env.app = {
    quit = function(save) env.quit = env.quit + 1; env.quit_arg = save end,
    loadGame = function(id, a, b) env.loads[#env.loads + 1] = { id = id, a = a, b = b } end,
    getUserProfile = function() return { getLastGame = function() return "LAST" end } end,
    SaveGameNamespace = { getSavegame = function() return "NS" end },
    findAllSavegames = function() return { { saveName = "Alpha", path = "/p/a" }, { saveName = "Beta", path = "/p/b" } } end,
    saveGame = function(name, cb) env.saves[#env.saves + 1] = name; env.save_cb = cb end,
  }
  env.api = {
    cmd = {
      makeGameSetSpeedCmd = function(s) return { speed = s } end,
      sendCommand = function(cmd) env.speeds[#env.speeds + 1] = cmd.speed end,
    },
    type = { SavegameId = { new = function() return {} end }, ComponentType = { GAME_TIME = "GT" } },
    engine = {
      util = { getWorld = function() return 7 end },
      getComponent = function() return { updateCount = env.uc or 0, tickCount = (env.uc or 0) + 5 } end,
    },
  }
  if opts.no_api_cmd then env.api.cmd = nil end
  env.package = { loaded = {} }
  env.require = function(name)
    if name == "mf3_native" and opts.native then return opts.native end
    error("module '" .. name .. "' not found")
  end
  env.root = { app = env.app, api = env.api, os = env.os, my = { double = function(x) return x * 2 end } }
  return env
end

-- Wywoluje update() n razy; po kazdym wywolaniu zegar rosnie o dt sekund.
local function pump(env, drv, n, dt)
  for _ = 1, n do
    env.clock = env.clock + (dt or 0.5)
    env.time = env.time + (dt or 0.5)
    drv.update()
  end
end

local function evs(env)
  local out = {}
  for _, line in ipairs(env.lines) do
    local ev = line:match("ev=(%S+)")
    if ev then out[#out + 1] = ev end
  end
  return out
end

local function count(env, ev)
  local n = 0
  for _, line in ipairs(env.lines) do
    if line:match("ev=" .. ev .. "%f[%s%z]") then n = n + 1 end
  end
  return n
end

local function find(env, pattern)
  for _, line in ipairs(env.lines) do
    if line:find(pattern) then return line end
  end
end

return function(t)
  local test, eq, truthy = t.test, t.eq, t.truthy

  test("auto: format linii MF3AUTO i przebieg load -> wait -> quit", function()
    local env = make_env()
    local drv = module.build(env, {
      run_id = "r1", slot = 2, title = "x", hb_sec = 100,
      steps = {
        { op = "wait_event", name = "mainMenuReady" },
        { op = "load_save" },
        { op = "wait_sec", sec = 3 },
        { op = "quit" },
      },
    })
    pump(env, drv, 4)
    eq(count(env, "LOAD"), 0, "bez mainMenuReady nic sie nie laduje")
    drv.handleEvent("main", "mainMenuReady", {})
    pump(env, drv, 2)
    eq(#env.loads, 1)
    eq(env.loads[1].id, "LAST", "domyslnie ostatni zapis")
    eq(env.loads[1].a, false)
    drv.handleEvent("main", "ready", {})
    pump(env, drv, 10)
    eq(env.quit, 1)
    eq(env.quit_arg, true, "quit bez zapisu")
    local line = find(env, "ev=START")
    truthy(line:find("^MF3AUTO run=r1 slot=2 t=%d+%.%d ev=START"), line)
    local done = find(env, "ev=DONE")
    truthy(done and done:find("result=ok") and done:find("failures=0"), done)
    eq(count(env, "DONE"), 1)
    eq(count(env, "QUIT"), 1)
  end)

  test("auto: load_save z nazwa buduje SavegameId, nieznana nazwa spada na ostatni zapis", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 100, steps = { { op = "load_save", name = "Beta", wait = false } } })
    pump(env, drv, 2)
    eq(env.loads[1].id.saveGameName, "Beta")
    eq(env.loads[1].id.path, "/p/b")
    eq(env.loads[1].id.saveGameNamespace, "NS")
    eq(env.loads[1].b, nil, "dwa argumenty jak w resyncu")
    truthy(find(env, "ev=LOAD how=byName ok=true"))

    local env2 = make_env()
    local drv2 = module.build(env2, { hb_sec = 100, steps = { { op = "load_save", name = "Nope", wait = false } } })
    pump(env2, drv2, 2)
    eq(env2.loads[1].id, "LAST")
    truthy(find(env2, "ev=LOAD_BYNAME_FAILED"))
    truthy(find(env2, "how=last"))
  end)

  test("auto: load_save czeka na ready i zglasza timeout", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "load_save", timeout = 5 } } })
    pump(env, drv, 30, 0.5)
    truthy(find(env, "STEP_DONE.-status=fail.-timeout_waiting_for_ready"))
    local done = find(env, "ev=DONE")
    truthy(done:find("result=with_failures"), done)
  end)

  test("auto: set_speed przez api.cmd, cykl i powtorzenia z interwalem", function()
    local env = make_env()
    local drv = module.build(env, {
      hb_sec = 1000,
      steps = { { op = "set_speed", cycle = { 2, 4, 1 }, times = 6, interval_sec = 1 }, { op = "quit" } },
    })
    pump(env, drv, 40, 0.5)
    t.deep_eq(env.speeds, { 2, 4, 1, 2, 4, 1 })
    eq(count(env, "REPEAT"), 5)
    eq(env.quit, 1)
  end)

  test("auto: ensure_running sends the speed again until the update counter advances", function()
    local env = make_env()
    env.uc = 100
    local drv = module.build(env, {
      hb_sec = 1000,
      steps = { { op = "ensure_running", timeout = 60, probe_sec = 2 }, { op = "mark", label = "po" } },
    })
    pump(env, drv, 12) -- 6 s: the counter stands still
    truthy(#env.speeds >= 2, "the speed command is repeated")
    eq(find(env, "label=po"), nil)
    env.uc = 130
    pump(env, drv, 3)
    truthy(find(env, "ev=RUNNING"))
    truthy(find(env, "label=po"))

    local env2 = make_env()
    env2.uc = 5
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "ensure_running", timeout = 5, probe_sec = 2 } } })
    pump(env2, drv2, 30)
    truthy(find(env2, "game_not_running"))
  end)

  test("auto: brak api.cmd -> unsupported, bez wyjatku; required przerywa scenariusz", function()
    local env = make_env({ no_api_cmd = true })
    local drv = module.build(env, {
      hb_sec = 1000,
      steps = { { op = "set_speed", speed = 2 }, { op = "mark", label = "po" } },
    })
    pump(env, drv, 5)
    truthy(find(env, "status=unsupported"))
    truthy(find(env, "label=po"), "bez required scenariusz idzie dalej")
    truthy(find(env, "result=with_failures"))

    local env2 = make_env({ no_api_cmd = true })
    local drv2 = module.build(env2, {
      hb_sec = 1000,
      steps = { { op = "set_speed", speed = 2, required = true }, { op = "mark", label = "po" } },
    })
    pump(env2, drv2, 6)
    truthy(find(env2, "ev=ABORT"))
    eq(find(env2, "label=po"), nil)
    truthy(find(env2, "result=aborted"))
    eq(env2.quit, 1)
  end)

  test("auto: nieznany op i wyjatek w kroku nie wywracaja sterownika", function()
    local env = make_env()
    local drv = module.build(env, {
      hb_sec = 1000,
      steps = { { op = "nie_ma_takiego" }, { op = "call", path = "my.double", args = { 21 } },
        { op = "call", path = "my.brak" }, { op = "mark", label = "koniec" } },
    })
    pump(env, drv, 8)
    truthy(find(env, "unknown_op_nie_ma_takiego"))
    truthy(find(env, "ev=CALL path=my.double ok=true ret=number:42"))
    truthy(find(env, "path_nil_at_brak"))
    truthy(find(env, "label=koniec"))
  end)

  test("auto: native wola mf3_native, a gdy modulu nie ma, zglasza unsupported", function()
    local env = make_env({ native = { trigger_resync = function(reason) return true, "r=" .. tostring(reason) end } })
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "native", fn = "trigger_resync", args = { "auto" } } } })
    pump(env, drv, 3)
    truthy(find(env, "ev=NATIVE fn=trigger_resync ok=true ret=boolean:true,string:r=auto"))

    local env2 = make_env()
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "native", fn = "trigger_resync" } } })
    pump(env2, drv2, 3)
    truthy(find(env2, "no_mf3_native"))
  end)

  test("auto: discover wypisuje klucze i typy w kawalkach", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "discover", targets = { "app", "api.cmd", "nie.ma" } } } })
    pump(env, drv, 3)
    truthy(find(env, "ev=DISCOVER path=app state=table count=6"))
    truthy(find(env, "ev=DISCOVER_KEYS path=app part=1 keys=.-quit:function"))
    truthy(find(env, "ev=DISCOVER_KEYS path=api.cmd part=1 keys=makeGameSetSpeedCmd:function,sendCommand:function"))
    truthy(find(env, "ev=DISCOVER path=nie.ma state=missing"))
  end)

  test("auto: save_game czeka na callback", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "save_game", name = "T1", timeout = 10 }, { op = "mark", label = "po" } } })
    pump(env, drv, 4)
    eq(env.saves[1], "T1")
    eq(find(env, "label=po"), nil, "przed callbackiem krok trwa")
    env.save_cb("ok")
    pump(env, drv, 3)
    truthy(find(env, "ev=SAVE_CB"))
    truthy(find(env, "label=po"))
  end)

  test("auto: wait_game_updates liczy updateCount gry, a w pauzie konczy sie timeoutem", function()
    local env = make_env()
    env.uc = 100
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "wait_game_updates", n = 50, timeout = 20 }, { op = "mark", label = "po" } } })
    pump(env, drv, 3)
    env.uc = 160
    pump(env, drv, 3)
    truthy(find(env, "label=po"))

    local env2 = make_env()
    env2.uc = 5
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "wait_game_updates", n = 50, timeout = 4 } } })
    pump(env2, drv2, 30)
    truthy(find(env2, "timeout_game_updates"))
  end)

  test("auto: zamrozony os.clock -> zegar liczony w wywolaniach update", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 1000, fallback_ups = 10, steps = { { op = "wait_sec", sec = 10 }, { op = "mark", label = "po" } } })
    for _ = 1, 100 do drv.update() end -- zegar stoi; po wykryciu (update 60) 10 update = 1 s
    truthy(find(env, "ev=CLOCK_FROZEN"))
    eq(find(env, "label=po"), nil, "po 100 update minelo ok. 4 s")
    for _ = 1, 100 do drv.update() end
    truthy(find(env, "label=po"), "po 200 update minelo ok. 14 s")
  end)

  test("auto: limit calkowity (max_total_sec) konczy scenariusz i wychodzi z gry", function()
    local env = make_env()
    local drv = module.build(env, { hb_sec = 1000, max_total_sec = 5, steps = { { op = "wait_sec", sec = 999 } } })
    pump(env, drv, 30, 0.5)
    truthy(find(env, "ev=TIMEOUT"))
    truthy(find(env, "result=timeout"))
    eq(env.quit, 1)
  end)

  test("auto: heartbeat i zdarzenia gry", function()
    local env = make_env()
    env.uc = 42
    local drv = module.build(env, { hb_sec = 2, steps = { { op = "wait_sec", sec = 20 } } })
    pump(env, drv, 12, 0.5)
    truthy(find(env, "ev=HB step=1 updates=%d+ uc=42"))
    truthy(find(env, "ev=HB .* sp=n/a"), "no GAME_SPEED in the mock: n/a")
    drv.handleEvent("x", "ready")
    truthy(find(env, "ev=EVENT name=ready"))
  end)

  test("auto: heartbeat carries GameSpeed.speedup when the component reads (D-159)", function()
    local env = make_env()
    env.api.type.ComponentType.GAME_SPEED = "GS"
    env.api.engine.getComponent = function(_, kind)
      if kind == "GS" then return { speedup = 4 } end
      return { updateCount = 10, tickCount = 15 }
    end
    local drv = module.build(env, { hb_sec = 2, steps = { { op = "wait_sec", sec = 20 } } })
    pump(env, drv, 12, 0.5)
    truthy(find(env, "ev=HB step=1 updates=%d+ uc=10 tc=15 sp=4"))
  end)

  test("auto: wait_speed follows the speed the other instance sets (D-159)", function()
    local env = make_env()
    env.sp = 1
    env.api.type.ComponentType.GAME_SPEED = "GS"
    env.api.engine.getComponent = function(_, kind)
      if kind == "GS" then return { speedup = env.sp } end
      return { updateCount = 10, tickCount = 15 }
    end
    local drv = module.build(env, {
      hb_sec = 1000,
      steps = {
        { op = "wait_speed", speed = 4, timeout = 60 },
        { op = "mark", label = "P2_4x" },
        { op = "wait_speed", speed = 4, ["not"] = true, hold_sec = 2, timeout = 60 },
        { op = "mark", label = "after" },
      },
    })
    pump(env, drv, 6)
    eq(find(env, "label=P2_4x"), nil)
    env.sp = 4
    pump(env, drv, 2)
    truthy(find(env, "ev=SPEED_SEEN speedup=4 want=4"))
    truthy(find(env, "label=P2_4x"))
    env.sp = 0
    pump(env, drv, 1)
    env.sp = 4 -- a blip shorter than hold_sec does not count
    pump(env, drv, 6)
    eq(find(env, "label=after"), nil)
    env.sp = 1
    pump(env, drv, 8)
    truthy(find(env, "want=not_4"))
    truthy(find(env, "label=after"))

    local env2 = make_env()
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "wait_speed", speed = 4, timeout = 9999 } } })
    pump(env2, drv2, 310)
    truthy(find(env2, "no_game_speed"))
  end)

  test("auto: wait_ipc ends as soon as the bridge reply fits, fails on its timeout, unsupported without a bridge", function()
    local env = make_env()
    local status = "OK:state=waiting role=host provider=1 resyncing=0 started=0 completed=0 failed=0"
    local polls = 0
    env.os.getenv = function(raw)
      if raw:find("auto.log:", 1, true) then return nil end
      polls = polls + 1
      return status
    end
    local drv = module.build(env, { hb_sec = 1000, steps = {
      { op = "wait_ipc", body = "resync.status", match = "state=running", timeout = 60 },
      { op = "mark", label = "running" },
      { op = "wait_ipc", body = "resync.status", field = "completed", ge = 1, hold_sec = 2, timeout = 60 },
      { op = "mark", label = "resynced" } } })
    pump(env, drv, 10, 0.5)
    eq(find(env, "label=running"), nil, "state=waiting does not fit")
    status = "OK:state=running role=host provider=1 resyncing=0 started=0 completed=0 failed=0"
    pump(env, drv, 6, 0.5)
    truthy(find(env, "ev=WAIT_IPC body=resync.status result=ok"))
    truthy(find(env, "label=running"))
    eq(find(env, "label=resynced"), nil, "completed=0 is below ge=1")
    status = "OK:state=running role=host provider=1 resyncing=1 started=1 completed=1 failed=0"
    pump(env, drv, 2, 0.5)
    status = "OK:state=running role=host provider=1 resyncing=0 started=1 completed=0 failed=0"
    pump(env, drv, 2, 0.5) -- a blip shorter than hold_sec does not count
    status = "OK:state=running role=host provider=1 resyncing=0 started=1 completed=1 failed=0"
    pump(env, drv, 8, 0.5)
    truthy(find(env, "label=resynced"), "completed=1 held for hold_sec")
    truthy(polls < 80, "polled about once per second, not on every frame")

    local env2 = make_env()
    env2.os.getenv = function(raw)
      if raw:find("auto.log:", 1, true) then return nil end
      return "OK:state=waiting resyncing=0"
    end
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "wait_ipc", match = "state=running", timeout = 5 }, { op = "mark", label = "after" } } })
    pump(env2, drv2, 20, 0.5)
    truthy(find(env2, "ev=WAIT_IPC body=resync.status result=timeout"))
    truthy(find(env2, "status=fail info=timeout_ipc_resync.status"))
    truthy(find(env2, "label=after"), "the scenario goes on after a failed wait")

    local env3 = make_env()
    env3.os.getenv = function() return nil end
    local drv3 = module.build(env3, { hb_sec = 1000, steps = { { op = "wait_ipc", match = "x", timeout = 600 } } })
    pump(env3, drv3, 8, 0.5)
    truthy(find(env3, "status=unsupported info=bridge_absent_or_ipc_off"), "no bridge ends the wait after three silent polls")
  end)

  test("auto: ipc buduje ramke mostka, sprawdza odpowiedz, bez mostka zglasza unsupported", function()
    local env = make_env()
    local seen_raw
    env.os.getenv = function(raw)
      if not raw:find("auto.log:", 1, true) then seen_raw = seen_raw or raw end
      return "ERR:not_host"
    end
    local drv = module.build(env, { hb_sec = 1000, steps = {
      { op = "ipc", body = "resync.trigger:auto", expect = "^ERR:not_host" },
      { op = "ipc", body = "resync.status", expect = "^OK" } } })
    pump(env, drv, 4)
    eq(seen_raw, "__MF3_IPC_v1__:19:resync.trigger:auto")
    truthy(find(env, "ev=IPC body=resync.trigger:auto ok=true reply=ERR:not_host"))
    truthy(find(env, "unexpected_reply_ERR:not_host"), "druga odpowiedz nie pasuje do expect")

    local env2 = make_env()
    env2.os.getenv = function() return nil end
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "ipc", body = "resync.status" } } })
    pump(env2, drv2, 3)
    truthy(find(env2, "bridge_absent_or_ipc_off"))
  end)

  test("auto: linie MF3AUTO trafiaja tez do mostka (auto.log), a brak mostka wylacza raportowanie", function()
    local env = make_env()
    local sent = {}
    env.os.getenv = function(raw) sent[#sent + 1] = raw; return "OK" end
    local drv = module.build(env, { run_id = "r9", slot = 2, hb_sec = 1000, steps = { { op = "mark", label = "x" } } })
    pump(env, drv, 3)
    truthy(#sent >= 2, "START i MARK")
    local frame = sent[1]
    local len, body = frame:match("^__MF3_IPC_v1__:(%d+):(.*)$")
    eq(tonumber(len), #body, "dlugosc ramki zgadza sie z trescia")
    truthy(body:find("^auto%.log:MF3AUTO run=r9 slot=2 t=[%d.]+ ev=START"), body)
    -- ta sama tresc na stdout
    truthy(find(env, "run=r9 slot=2"))

    local env2 = make_env()
    local calls = 0
    env2.os.getenv = function() calls = calls + 1; return nil end
    local drv2 = module.build(env2, { hb_sec = 1, steps = { { op = "wait_sec", sec = 30 } } })
    pump(env2, drv2, 20)
    eq(calls, 1, "po pierwszej odpowiedzi innej niz OK raportowanie sie wylacza")
    truthy(find(env2, "ev=HB"), "stdout dziala dalej")

    local env3 = make_env()
    local calls3 = 0
    env3.os.getenv = function() calls3 = calls3 + 1; return "OK" end
    local drv3 = module.build(env3, { report_ipc = false, steps = { { op = "mark", label = "y" } } })
    pump(env3, drv3, 3)
    eq(calls3, 0, "report_ipc=false")
  end)

  test("auto: ponowne uruchomienie sterownika (znacznik albo duzy os.clock) konczy sie RESTART_DETECTED", function()
    local env = make_env()
    local sc = { run_id = "r", slot = 1, hb_sec = 1000, steps = { { op = "mark", label = "x" } } }
    local first = module.build(env, sc)
    pump(env, first, 2)
    truthy(find(env, "label=x"))
    local second = module.build(env, sc) -- ten sam stan Lua (package.loaded)
    pump(env, second, 2)
    truthy(find(env, "ev=RESTART_DETECTED reason=marker"))
    truthy(find(env, "result=restarted"))
    eq(env.quit, 2, "oba przebiegi wychodza z gry (pierwszy po DONE, drugi po restarcie)")

    local env2 = make_env()
    env2.clock = 500
    local drv = module.build(env2, { run_id = "r2", slot = 1, restart_guard_sec = 240, steps = { { op = "mark", label = "x" } } })
    pump(env2, drv, 2)
    truthy(find(env2, "ev=RESTART_DETECTED reason=clock"))
    eq(find(env2, "label=x"), nil)
  end)

  -- krok "build": przeplyw typu 52 (kodek -> cmd.stage -> replay/sendCommand) na atrapach
  local function build_env(opts)
    opts = opts or {}
    local mock = require("mock_api")
    local env = make_env()
    env.api = mock.new()
    env.staged = {}
    local native = {
      stage_cmd = function(id, bytes)
        if opts.stage_reply then return false, opts.stage_reply end
        env.staged[#env.staged + 1] = { id = id, bytes = bytes }
        return true, nil
      end,
      clear_stage = function() env.cleared = (env.cleared or 0) + 1; return true end,
    }
    env.require = function(name)
      if name == "mf3_codec.codec" and not opts.no_codec then return require("mf3_codec.codec") end
      if name == "mf3_native" and not opts.no_native then return native end
      error("module '" .. name .. "' not found")
    end
    return env
  end

  local function run_build(env, step)
    local drv = module.build(env, { run_id = "b", slot = 1, hb_sec = 1000, steps = { step, { op = "mark", label = "po" } } })
    pump(env, drv, 6)
    return drv
  end

  test("auto: build koduje proposal, wstawia etap i wysyla komende typu 52", function()
    local env = build_env()
    run_build(env, { op = "build", from = { x = 1, y = 2, z = 3 }, to = { x = 41, y = 2, z = 3 } })
    eq(#env.staged, 1)
    eq(env.staged[1].id, 52)
    eq(#env.api.sent, 1, "komenda poszla przez api.cmd.sendCommand")
    local codec = require("mf3_codec.codec")
    local d = assert(codec.decode(env.staged[1].bytes))
    eq(d.id, 52)
    eq(d.values.proposal.streetProposal.nodesToAdd[2].comp.position.x, 41)
    truthy(find(env, "ev=BUILD ok=true stage=ok bytes=%d+ cmd=WorldBuildProposal"), "linia BUILD")
    truthy(find(env, "STEP_DONE i=1 op=build status=done"))
    truthy(find(env, "label=po"), "scenariusz idzie dalej")
  end)

  test("auto: build ze stage=false nie dotyka mostka, ale wysyla komende", function()
    local env = build_env()
    run_build(env, { op = "build", stage = false })
    eq(#env.staged, 0)
    eq(#env.api.sent, 1)
    truthy(find(env, "ev=BUILD ok=true stage=skipped"))
  end)

  test("auto: build bez kodeka albo mostka zglasza unsupported i niczego nie wysyla", function()
    local env = build_env({ no_codec = true })
    run_build(env, { op = "build" })
    truthy(find(env, "STEP_DONE i=1 op=build status=unsupported info=no_codec"))
    truthy(find(env, "ev=BUILD ok=false stage=%- why=no_codec_"))
    eq(#env.api.sent, 0)
    truthy(find(env, "label=po"), "brak wyjatku, scenariusz idzie dalej")

    local env2 = build_env({ no_native = true })
    run_build(env2, { op = "build" })
    truthy(find(env2, "status=unsupported info=no_native"))
    eq(#env2.api.sent, 0)
  end)

  test("auto: build, gdy mostek odrzuca etap: unsupported, bez wysylania", function()
    local env = build_env({ stage_reply = "bridge_absent" })
    run_build(env, { op = "build" })
    truthy(find(env, "status=unsupported info=stage_bridge_absent"))
    eq(#env.api.sent, 0)
  end)

  test("auto: build, gdy api.type.SimpleProposal* nie istnieje: unsupported i czyszczenie etapu", function()
    local env = build_env()
    env.api.cmd.sendCommand = function() error("nie powinno dojsc") end
    env.api.type.SimpleProposal = nil
    env.api.cmd.makeWorldBuildProposalCmd = nil
    run_build(env, { op = "build" })
    truthy(find(env, "status=unsupported info=replay"), "brak fabryki: replay zwraca blad")
    eq(env.cleared, 1, "etap wstawiony przed proba zostaje usuniety")
  end)

  test("auto: job queues the line through the mailbox, polls the result and logs it in parts", function()
    local env = make_env()
    local puts, takes = {}, 0
    env.os.getenv = function(raw)
      local body = raw:match("^__MF3_IPC_v1__:%d+:(.*)$")
      if body and body:find("^cmd%.auto_put_job:") then
        puts[#puts + 1] = body:sub(#"cmd.auto_put_job:" + 1)
        return "OK"
      elseif body == "cmd.auto_take_res" then
        takes = takes + 1
        if takes < 3 then return "EMPTY" end
        return "RES:id=j1_1 op=probe status=ok balance=1000000 edges=457 label=P1 loan=0 nodes=450 uc=42"
      end
      return "OK"
    end
    local drv = module.build(env, { slot = 1, hb_sec = 1000, steps = {
      { op = "job", job = "probe   label=P1" }, { op = "mark", label = "after" } } })
    pump(env, drv, 8)
    eq(puts[1], "j1_1 probe label=P1", "id prepended, blanks collapsed")
    truthy(find(env, "ev=JOB id=j1_1"))
    local res = find(env, "ev=JOBRES part=1")
    truthy(res and res:find("edges=457") and res:find("uc=42"), res)
    truthy(find(env, "label=after"), "the next step runs after the result")
    truthy(find(env, "STEP_DONE.-status=done"))
  end)

  test("auto: job maps failed and unsupported results to step statuses with a reason", function()
    local function run_with(result)
      local env = make_env()
      env.os.getenv = function(raw)
        local body = raw:match("^__MF3_IPC_v1__:%d+:(.*)$")
        if body == "cmd.auto_take_res" then return "RES:" .. result end
        return "OK"
      end
      local drv = module.build(env, { slot = 2, hb_sec = 1000, steps = { { op = "job", job = "build site=R1" } } })
      pump(env, drv, 4)
      return env
    end
    truthy(find(run_with("id=j2_1 op=build status=fail verdict=success=false"), "STEP_DONE.-status=fail.-success=false"))
    truthy(find(run_with("id=j2_1 op=build status=fail why=no_node_at_start"), "STEP_DONE.-status=fail.-no_node_at_start"))
    truthy(find(run_with("id=j2_1 op=station status=unsupported why=station_not_scripted"),
      "STEP_DONE.-status=unsupported.-station_not_scripted"))
  end)

  test("auto: job is unsupported when the mailbox is off or the bridge is absent, and times out without an answer", function()
    local env = make_env()
    env.os.getenv = function() return "ERR:off_or_full" end
    local drv = module.build(env, { hb_sec = 1000, steps = { { op = "job", job = "caps" } } })
    pump(env, drv, 3)
    truthy(find(env, "STEP_DONE.-status=unsupported.-mailbox_ERR:off_or_full"))

    local env2 = make_env()
    env2.os.getenv = function() return nil end
    local drv2 = module.build(env2, { hb_sec = 1000, steps = { { op = "job", job = "caps" } } })
    pump(env2, drv2, 3)
    truthy(find(env2, "STEP_DONE.-status=unsupported.-bridge_absent_or_ipc_off"))

    local env3 = make_env()
    env3.os.getenv = function(raw)
      if raw:find("cmd.auto_take_res", 1, true) then return "EMPTY" end
      return "OK"
    end
    local drv3 = module.build(env3, { hb_sec = 1000, steps = { { op = "job", job = "caps", timeout = 5 } } })
    pump(env3, drv3, 30, 0.5)
    truthy(find(env3, "STEP_DONE.-status=fail.-timeout_waiting_for_job_result"))
  end)

  test("auto: szablon bez scenariusza nie definiuje data()", function()
    eq(type(module.build), "function")
    eq(rawequal(_G.data, nil), true)
  end)
  -- M7 and M8 (docs/testing/MENU_AUTOMATION.md) ------------------------------------------------------------
  local function fake_async(env, done_after, data)
    local polls = 0
    return {
      isCompleted = function() polls = polls + 1 return polls > done_after end,
      get = function() return data end,
    }
  end

  test("probe_saves: lists the saves, polls the async info and logs the shapes of the result", function()
    local env = make_env()
    local info = { mods = { "mod_a_1", "mod_b_1" }, metadata = { gameModDescs = { { name = "A" } } }, modParams = { [""] = {} }, path = "" }
    env.app.getUserDataFolder = function() return "C:/ud" end
    env.app.getSavegameInfo = function() return fake_async(env, 3, { info = info }) end
    local drv = module.build(env, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "probe_saves", name = "Alpha", timeout = 30 }, { op = "quit" } } })
    pump(env, drv, 20)
    truthy(find(env, "ev=M7_LIST count=2 ms=%d+ first=Alpha|Beta"))
    truthy(find(env, "ev=M7_USERDATA folder=C:/ud"))
    truthy(find(env, "ev=M7_ASYNC shape=table{get,isCompleted}"))
    truthy(find(env, "ev=M7_RESULT ok=true"))
    truthy(find(env, "ev=M7_MODS shape=table{1,2} count=2 first=mod_a_1"))
    truthy(find(env, "ev=M7_DESCS meta=table{gameModDescs} count=1"))
    truthy(find(env, "ev=M7_PARAMS shape=table{}"))
    eq(env.quit, 1)
  end)

  test("probe_saves: an unknown save, a missing getSavegameInfo and a timeout fail the step, not the run", function()
    local env = make_env()
    env.app.getSavegameInfo = function() return fake_async(env, 1000, {}) end
    local drv = module.build(env, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "probe_saves", name = "Nope" }, { op = "probe_saves", name = "Alpha", timeout = 5 }, { op = "quit" } } })
    pump(env, drv, 40)
    truthy(find(env, "ev=STEP_DONE i=1 op=probe_saves status=fail info=probe_saves_.*save_not_found_Nope"))
    truthy(find(env, "ev=STEP_DONE i=2 op=probe_saves status=fail info=timeout_save_info"))
    eq(env.quit, 1)
    local env2 = make_env()
    local drv2 = module.build(env2, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "probe_saves", name = "Alpha" }, { op = "quit" } } })
    pump(env2, drv2, 6)
    truthy(find(env2, "ev=STEP_DONE i=1 op=probe_saves status=fail"))
  end)

  test("load_wait_start: waits for the barrier, logs that the world stays quiet, starts and sees it run", function()
    local env = make_env()
    local state = { waiting = true, progress = 0.2, started = 0, set = 0 }
    env.app.setWaitForStartReadyGame = function() state.set = state.set + 1 end
    env.app.isWaitForStartReadyGame = function() return state.waiting end
    env.app.getProgressMonitor = function() return { getProgress = function() return state.progress end } end
    env.app.startReadyGame = function() state.started = state.started + 1 env.uc = 100 end
    env.app.loadGame = function(id, a) env.loads[#env.loads + 1] = { id = id, a = a } end
    env.uc = 50
    local drv = module.build(env, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "load_wait_start", name = "Alpha", hold = 3, timeout = 60 }, { op = "quit" } } })
    pump(env, drv, 6)
    eq(state.set, 1)
    eq(#env.loads, 1)
    eq(state.started, 0, "not started before the barrier")
    state.progress = 1
    pump(env, drv, 4)
    truthy(find(env, "ev=M8_BARRIER"))
    eq(state.started, 0, "held at the barrier")
    pump(env, drv, 10)
    eq(state.started, 1)
    truthy(find(env, "ev=M8_QUIET uc_at_barrier=50 uc_now=50 quiet=true"))
    truthy(find(env, "ev=M8_START ok=true"))
    drv.handleEvent("main", "ready", {})
    pump(env, drv, 4)
    truthy(find(env, "ev=M8_RUNNING"))
    eq(env.quit, 1)
  end)

  test("load_wait_start: a world that moves at the barrier is reported, a missing barrier times out", function()
    local env = make_env()
    local state = { progress = 1 }
    env.app.setWaitForStartReadyGame = function() end
    env.app.isWaitForStartReadyGame = function() return true end
    env.app.getProgressMonitor = function() return { getProgress = function() return state.progress end } end
    env.app.startReadyGame = function() env.uc = env.uc + 10 end
    env.uc = 1
    local drv = module.build(env, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "load_wait_start", name = "Alpha", hold = 2 }, { op = "quit" } } })
    pump(env, drv, 3)
    env.uc = 30 -- the counter moved while waiting at the barrier
    pump(env, drv, 12)
    truthy(find(env, "ev=M8_QUIET uc_at_barrier=1 uc_now=30 quiet=false"))
    local env2 = make_env()
    env2.app.setWaitForStartReadyGame = function() end
    env2.app.isWaitForStartReadyGame = function() return false end
    env2.app.getProgressMonitor = function() return { getProgress = function() return 0.5 end } end
    local drv2 = module.build(env2, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "load_wait_start", name = "Alpha", timeout = 4 }, { op = "quit" } } })
    pump(env2, drv2, 20)
    truthy(find(env2, "ev=STEP_DONE i=1 op=load_wait_start status=fail info=timeout_waiting_for_barrier"))
    local env3 = make_env()
    local drv3 = module.build(env3, { run_id = "r", slot = 1, hb_sec = 100, steps = { { op = "load_wait_start", name = "Alpha" }, { op = "quit" } } })
    pump(env3, drv3, 4)
    truthy(find(env3, "ev=M8_API setWait=nil"))
    truthy(find(env3, "ev=STEP_DONE i=1 op=load_wait_start status=fail"))
  end)
end
