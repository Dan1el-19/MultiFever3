-- mf3_auto: sterownik scenariuszy testowych MultiFever3 (kod wlasny, clean-room).
--
-- Uruchamiany przez gre, bez klikania:
--     TransportFever3.exe --script "mf3_auto_1::/mf3_auto_s1.lua"
-- (mechanizm --script: docs/spike_40444.md §11). Ten plik to SZABLON: tools/mf3_auto.ps1 wstawia
-- scenariusz (tabele Lua) miedzy znaczniki MF3_AUTO_SCENARIO i zapisuje wynik jako mf3_auto_sN.lua.
--
-- Co robi: wykonuje liste krokow ("op") w petli update/handleEvent stanu --script, a o postepie
-- informuje linie "MF3AUTO ..." w stdout.txt (print). Orkiestrator czyta te linie i logi mostka.
-- Kazdy krok jest w pcall: nic tu nie moze wywrocic gry. Czego stan --script nie ma (np. api.cmd),
-- krok zglasza jako "unsupported", zamiast zgadywac.
--
-- Znane fakty ([GRA], docs/spike_40444.md §11): update() biega w menu i po wczytaniu gry,
-- handleEvent dostaje zdarzenia "mainMenuReady" i "ready", app.loadGame(app.getUserProfile():getLastGame(),
-- false, nil) wczytuje ostatni zapis, app.quit(true) zamyka gre bez zapisu. Reszta ([HIPOTEZA], do
-- potwierdzenia scenariuszem "discover"): api.cmd w tym stanie, app.findAllSavegames, api.type.SavegameId,
-- app.saveGame, licznik api.engine GAME_TIME.
--
-- Format linii: MF3AUTO run=<id> slot=<n> t=<sek> ev=<ZDARZENIE> klucz=wartosc ...
-- (wartosci bez bialych znakow, spacje zamieniane na "_", max 200 znakow).

local SCENARIO = --[[MF3_AUTO_SCENARIO_BEGIN]] nil --[[MF3_AUTO_SCENARIO_END]]

local unpack_ = table.unpack or unpack

--- Buduje sterownik. `env` (do testow): print, os, api, app, require, root (tabela nazw globalnych
--- dostepnych dla kroku "call"). `sc`: scenariusz.
local function build(env, sc)
  local print_ = env.print
  local os_ = env.os
  local D = {}

  local run_id = tostring(sc.run_id or "run")
  local slot = tonumber(sc.slot) or 1
  local steps = sc.steps or {}
  local hb_sec = tonumber(sc.hb_sec) or 5
  local max_total = tonumber(sc.max_total_sec) or 1800
  local fallback_ups = tonumber(sc.fallback_ups) or 30

  -- Ochrona przed petla: jesli swiat zostanie przeladowany (np. resync), a stan --script powstanie
  -- od nowa, sterownik wystartowalby scenariusz od poczatku (i znow wczytywal zapis). Wykrywamy to po
  -- znaczniku w package.loaded (ten sam stan Lua, plik wykonany ponownie) i po duzym os.clock przy
  -- pierwszym update (swiezy start procesu ma maly). Wtedy: RESTART_DETECTED i wyjscie z gry.
  local restart_guard = tonumber(sc.restart_guard_sec) or 240
  local restart_reason = nil
  do
    local pkg = env.package
    local marker = "mf3_auto_marker_" .. tostring(sc.slot or 1)
    if type(pkg) == "table" and type(pkg.loaded) == "table" then
      if pkg.loaded[marker] ~= nil then restart_reason = "marker" else pkg.loaded[marker] = tostring(sc.run_id) end
    end
  end

  local updates = 0
  local mode = "clock"
  local offset = 0   -- ciaglosc zegara przy przejsciu na licznik wywolan update
  local c0, t0
  do
    local okc, c = pcall(os_.clock)
    local okt, t = pcall(os_.time)
    c0 = okc and c or 0
    t0 = okt and t or 0
  end

  local function now()
    if mode == "updates" then return updates / fallback_ups + offset end
    if mode == "time" then
      local ok, t = pcall(os_.time)
      return ok and (t - t0) or 0
    end
    local ok, c = pcall(os_.clock)
    return ok and (c - c0) or 0
  end

  local function clean(v)
    local s = tostring(v)
    s = s:gsub("%s+", "_")
    if #s > 200 then s = s:sub(1, 200) end
    return s
  end

  --- Ta sama linia do bridge.log tej instancji (ramka "auto.log:" na kanale os.getenv; w bridge.log
  --- wiersz ma pid, wiec dwie instancje sie nie mieszaja, w odroznieniu od wspolnego stdout.txt).
  --- Najlepsza proba: bez mostka (os.getenv zwraca nil albo blad) raportowanie sie wylacza,
  --- a stdout zostaje. Wylacznik: scenariusz "report_ipc": false.
  local report_on = sc.report_ipc ~= false
  function D.report_ipc(line)
    if not report_on or type(os_.getenv) ~= "function" then return end
    local body = "auto.log:" .. line
    local ok, reply = pcall(os_.getenv, "__MF3_IPC_v1__:" .. #body .. ":" .. body)
    if not ok or reply ~= "OK" then report_on = false end
  end

  --- emit("EV", "k1", v1, "k2", v2, ...)
  local function emit(ev, ...)
    local parts = { "MF3AUTO", "run=" .. run_id, "slot=" .. slot, string.format("t=%.1f", now()), "ev=" .. ev }
    local n = select("#", ...)
    for i = 1, n - 1, 2 do
      local k, v = select(i, ...)
      parts[#parts + 1] = clean(k) .. "=" .. clean(v)
    end
    local line = table.concat(parts, " ")
    pcall(print_, line)
    D.report_ipc(line)
  end

  -- ---------------------------------------------------------------------------------------------
  -- Pomocnicze: sciezki, liczniki gry
  -- ---------------------------------------------------------------------------------------------

  local function resolve(path)
    local node = env.root
    for key in tostring(path):gmatch("[^.]+") do
      if type(node) ~= "table" then return nil, "not_a_table_at_" .. key end
      node = node[key]
      if node == nil then return nil, "nil_at_" .. key end
    end
    return node
  end

  local function game_counters()
    local ok, uc, tc = pcall(function()
      local api = env.api
      local world = api.engine.util.getWorld()
      local gt = api.engine.getComponent(world, api.type.ComponentType.GAME_TIME)
      return gt.updateCount, gt.tickCount
    end)
    if ok and type(uc) == "number" then return uc, tc end
    return nil
  end

  --- GameSpeed.speedup of the world (0, 1, 2, 4); nil when it cannot be read. The component reads in the GUI
  --- and the engine [GRA, docs/spike_40444.md]; its Lua name GAME_SPEED is [HYPOTHESIS] (by analogy with
  --- GAME_TIME), so the heartbeat says "n/a" when it is wrong (D-159).
  local function game_speed()
    local ok, sp = pcall(function()
      local api = env.api
      local kind = api.type.ComponentType.GAME_SPEED
      if kind == nil then return nil end
      local gs = api.engine.getComponent(api.engine.util.getWorld(), kind)
      return gs and gs.speedup
    end)
    if ok and type(sp) == "number" then return sp end
    return nil
  end

  local function sorted_keys(t)
    local keys = {}
    local ok = pcall(function()
      for k in pairs(t) do keys[#keys + 1] = tostring(k) end
    end)
    if not ok then return nil end
    table.sort(keys)
    return keys
  end

  local function stringify(...)
    local parts = {}
    for i = 1, select("#", ...) do
      local v = (select(i, ...))
      parts[#parts + 1] = type(v) .. ":" .. clean(v)
    end
    return table.concat(parts, ",")
  end

  -- ---------------------------------------------------------------------------------------------
  -- Stan
  -- ---------------------------------------------------------------------------------------------

  local seen = {}          -- nazwa zdarzenia -> true (do nastepnego load_save)
  local event_count = 0
  local idx = 0            -- indeks biezacego kroku (0 = jeszcze nie zaczeto)
  local st = nil           -- stan biezacego kroku
  local failures = 0
  local started = false
  local finished = false
  local aborted = false
  local last_hb = 0
  local quit_called = false

  local function do_quit(reason)
    emit("QUIT", "reason", reason)
    quit_called = true
    local ok, err = pcall(function() env.app.quit(true) end)
    if not ok then emit("QUIT_FAILED", "err", err) end
  end

  --- Zamyka scenariusz: linia DONE, potem (domyslnie) wyjscie z gry BEZ zapisu.
  local function finish(result)
    if finished then return end
    finished = true
    emit("DONE", "result", result, "failures", failures, "steps", #steps, "updates", updates)
    if sc.auto_quit ~= false and not quit_called then do_quit(result) end
  end

  -- ---------------------------------------------------------------------------------------------
  -- Operacje. Zwracaja: "done" | "wait" | "unsupported", opis | "fail", opis
  -- ---------------------------------------------------------------------------------------------

  local ops = {}

  function ops.mark(step)
    emit("MARK", "label", step.label or "?")
    return "done"
  end

  function ops.wait_event(step, s)
    s.t0 = s.t0 or now()
    if seen[step.name] then return "done" end
    if now() - s.t0 > (tonumber(step.timeout) or 120) then
      return "fail", "timeout_waiting_for_event_" .. tostring(step.name)
    end
    return "wait"
  end

  function ops.wait_sec(step, s)
    s.t0 = s.t0 or now()
    if now() - s.t0 >= (tonumber(step.sec) or 0) then return "done" end
    return "wait"
  end

  function ops.wait_updates(step, s)
    s.u0 = s.u0 or updates
    if updates - s.u0 >= (tonumber(step.n) or 0) then return "done" end
    return "wait"
  end

  --- Czeka na N krokow SYMULACJI (GameTime.updateCount); w pauzie licznik stoi (wtedy zadziala
  --- tylko timeout). Wymaga api.engine w stanie --script ([HIPOTEZA]).
  function ops.wait_game_updates(step, s)
    local uc = game_counters()
    if uc == nil then
      s.misses = (s.misses or 0) + 1
      if s.misses > 300 then return "unsupported", "no_game_time_counter" end
      return "wait"
    end
    s.uc0 = s.uc0 or uc
    s.t0 = s.t0 or now()
    if uc - s.uc0 >= (tonumber(step.n) or 0) then return "done" end
    if now() - s.t0 > (tonumber(step.timeout) or 600) then return "fail", "timeout_game_updates" end
    return "wait"
  end

  local function find_save(name)
    local app, api = env.app, env.api
    local ns = app.SaveGameNamespace.getSavegame()
    local list = app.findAllSavegames(ns)
    local found
    local function consider(info)
      if found == nil and type(info) ~= "nil" and tostring(info.saveName) == tostring(name) then found = info end
    end
    local okp = pcall(function() for _, info in ipairs(list) do consider(info) end end)
    if (not okp) or found == nil then
      pcall(function() for i = 1, #list do consider(list[i]) end end)
    end
    if found == nil then return nil, "save_not_found_" .. tostring(name) end
    local id = api.type.SavegameId.new()
    id.path = found.path
    id.saveGameName = found.saveName
    id.saveGameNamespace = ns
    return id
  end

  --- load_save: {name=?, wait=true, timeout=180}. Bez `name` wczytuje ostatni zapis profilu [GRA].
  function ops.load_save(step, s)
    if not s.called then
      s.called = true
      s.t0 = now()
      seen.ready = false
      local how, ok, err = "last", false, nil
      if step.name and step.name ~= "" then
        local id, ferr = nil, nil
        local okf, e1, e2 = pcall(find_save, step.name)
        if okf then id, ferr = e1, e2 else ferr = e1 end
        if id then
          how = "byName"
          ok, err = pcall(function() env.app.loadGame(id, false) end)
        else
          emit("LOAD_BYNAME_FAILED", "err", ferr)
        end
      end
      if not ok then
        how = "last"
        ok, err = pcall(function()
          env.app.loadGame(env.app.getUserProfile():getLastGame(), false, nil)
        end)
      end
      emit("LOAD", "how", how, "ok", ok, "err", ok and "-" or err)
      if not ok then return "fail", "loadGame_failed_" .. clean(err) end
      if step.wait == false then return "done" end
      return "wait"
    end
    if seen.ready then return "done" end
    if now() - s.t0 > (tonumber(step.timeout) or 180) then return "fail", "timeout_waiting_for_ready" end
    return "wait"
  end

  -- Shape of a value of the game's API for the probe lines: the type and (bounded) the key names of the table or
  -- of the __index table behind a proxy.
  local function shape(v)
    local t = type(v)
    if t ~= "table" and t ~= "userdata" then return t .. ":" .. clean(v) end
    local keys = {}
    pcall(function()
      local tbl = v
      local mt = getmetatable(tbl)
      if type(mt) == "table" and type(mt.__index) == "table" then tbl = mt.__index end
      if type(tbl) == "table" then for k in pairs(tbl) do keys[#keys + 1] = tostring(k) end end
    end)
    table.sort(keys)
    local head = {}
    for i = 1, math.min(#keys, 14) do head[i] = keys[i] end
    return t .. "{" .. table.concat(head, ",") .. (#keys > 14 and ("+" .. (#keys - 14)) or "") .. "}"
  end

  local function member(v, k)
    local ok, r = pcall(function() return v[k] end)
    if ok then return r end
    return nil
  end

  --- probe_saves (M7, docs/testing/MENU_AUTOMATION.md): {name=<save>, timeout=60}. Lists the saves, asks
  --- app.getSavegameInfo for one, polls isCompleted()/get() and logs the shape of the result (info.mods,
  --- metadata.gameModDescs, modParams, path). Read-only. Runs in the --script state, which is not the
  --- menu state of the tile: the result tells the shapes of the app functions, not the state's privileges.
  function ops.probe_saves(step, s)
    if not s.called then
      s.called, s.t0 = true, now()
      local ok, err = pcall(function()
        local app = env.app
        local ns = app.SaveGameNamespace.getSavegame()
        local t0 = now()
        local list = app.findAllSavegames(ns)
        local n, names = 0, {}
        pcall(function()
          for _, e in ipairs(list) do
            n = n + 1
            if n <= 6 then names[#names + 1] = tostring(e.saveName) end
          end
        end)
        emit("M7_LIST", "count", n, "ms", string.format("%.0f", (now() - t0) * 1000), "first", table.concat(names, "|"))
        local first = member(list, 1)
        emit("M7_ENTRY", "shape", shape(first), "path", clean(member(first, "path")))
        local udf = nil
        pcall(function() udf = app.getUserDataFolder() end)
        emit("M7_USERDATA", "folder", udf)
        local id, ferr = find_save(step.name)
        if not id then error(ferr) end
        s.t_ask = now()
        s.async = app.getSavegameInfo(id)
        emit("M7_ASYNC", "shape", shape(s.async))
      end)
      if not ok then return "fail", "probe_saves_" .. clean(err) end
      return "wait"
    end
    local okc, done = pcall(function() return s.async:isCompleted() end)
    if not okc then
      emit("M7_POLL", "ok", false, "err", done)
      return "fail", "isCompleted_failed"
    end
    if done ~= true then
      if now() - s.t0 > (tonumber(step.timeout) or 60) then return "fail", "timeout_save_info" end
      return "wait"
    end
    local okg, data = pcall(function() return s.async:get() end)
    emit("M7_RESULT", "ok", okg, "ms", string.format("%.0f", (now() - s.t_ask) * 1000), "shape", shape(data))
    if not okg then return "fail", "get_failed" end
    local info = member(data, "info") or data
    emit("M7_INFO", "shape", shape(info), "path", clean(member(info, "path")))
    local mods = member(info, "mods")
    local count = nil
    pcall(function() count = #mods end)
    emit("M7_MODS", "shape", shape(mods), "count", count or "n/a", "first", clean(member(mods, 1)))
    local meta = member(info, "metadata")
    local descs = member(meta, "gameModDescs")
    local dcount = nil
    pcall(function() dcount = #descs end)
    emit("M7_DESCS", "meta", shape(meta), "count", dcount or "n/a", "first", shape(member(descs, 1)))
    emit("M7_PARAMS", "shape", shape(member(info, "modParams")))
    return "done"
  end

  --- load_wait_start (M8): {name=<save>, timeout=300, hold=3}. app.setWaitForStartReadyGame(), then loadGame;
  --- logs the progress and whether the load reaches the barrier, whether the world's counter stays still
  --- during `hold` seconds there (the world is quiet), then app.startReadyGame() and whether the counter runs.
  function ops.load_wait_start(step, s)
    local app = env.app
    if not s.called then
      s.called, s.t0 = true, now()
      seen.ready = false
      local ok, err = pcall(function()
        local fn = member(app, "setWaitForStartReadyGame")
        emit("M8_API", "setWait", type(fn), "isWait", type(member(app, "isWaitForStartReadyGame")),
          "startReady", type(member(app, "startReadyGame")), "progressMonitor", type(member(app, "getProgressMonitor")))
        fn()
        local id, ferr = find_save(step.name)
        if not id then error(ferr) end
        app.loadGame(id, false)
      end)
      emit("M8_LOAD", "ok", ok, "err", ok and "-" or err)
      if not ok then return "fail", "load_wait_failed_" .. clean(err) end
      return "wait"
    end
    local function progress()
      local ok, v = pcall(function() return app.getProgressMonitor():getProgress() end)
      if ok then return v end
      return nil
    end
    local function waiting()
      local ok, v = pcall(function() return app.isWaitForStartReadyGame() end)
      if ok then return v end
      return nil
    end
    local p, w = progress(), waiting()
    local key = tostring(p) .. "|" .. tostring(w) .. "|" .. tostring(seen.ready)
    if key ~= s.last_key and (not s.last_log or now() - s.last_log >= 1) then
      s.last_key, s.last_log = key, now()
      emit("M8_PROGRESS", "progress", p, "waitStart", w, "readyEvent", seen.ready)
    end
    if not s.barrier then
      if w == true and (p == nil or (tonumber(p) or 0) >= 1) then
        s.barrier, s.t_barrier = true, now()
        s.uc_barrier = game_counters()
        emit("M8_BARRIER", "t_load", string.format("%.1f", now() - s.t0), "uc", s.uc_barrier or "n/a", "readyEvent", seen.ready)
      elseif now() - s.t0 > (tonumber(step.timeout) or 300) then
        return "fail", "timeout_waiting_for_barrier"
      end
      return "wait"
    end
    if not s.started then
      if now() - s.t_barrier < (tonumber(step.hold) or 3) then return "wait" end
      local uc = game_counters()
      emit("M8_QUIET", "uc_at_barrier", s.uc_barrier or "n/a", "uc_now", uc or "n/a",
        "quiet", (uc == nil or s.uc_barrier == nil or uc == s.uc_barrier), "readyEvent", seen.ready)
      local ok, err = pcall(function() app.startReadyGame() end)
      s.started, s.t_start, s.uc_start = true, now(), uc
      emit("M8_START", "ok", ok, "err", ok and "-" or err)
      if not ok then return "fail", "startReadyGame_failed_" .. clean(err) end
      return "wait"
    end
    local uc = game_counters()
    if seen.ready or (uc ~= nil and s.uc_start ~= nil and uc > s.uc_start) then
      emit("M8_RUNNING", "after_start_sec", string.format("%.1f", now() - s.t_start), "uc", uc or "n/a", "readyEvent", seen.ready)
      return "done"
    end
    if now() - s.t_start > 60 then return "fail", "world_not_running_after_start" end
    return "wait"
  end

  --- reload_save: ponowne wczytanie TEGO SAMEGO zapisu w dzialajacym procesie (zamiast wyjscia do menu,
  --- dopoki nie znamy funkcji wyjscia; `call` z jawna sciezka robi to wprost).
  ops.reload_save = ops.load_save

  --- Whether the bridge's session is in a resync (desynced, receiving or loading the host's save).
  --- Asks `cmd.refuse` (session gate, lua_bridge=1) and then `resync.status` (resync_provider=1);
  --- returns false without a bridge. D-157: a speed command sent into a joiner that loads the
  --- resync save preceded the hang of the large-save run, so the driver holds it back.
  local function bridge_resyncing()
    local function ask(body)
      local raw = "__MF3_IPC_v1__:" .. #body .. ":" .. body
      local ok, reply = pcall(os_.getenv, raw)
      if not ok or reply == nil then return nil end
      return tostring(reply)
    end
    local gate = ask("cmd.refuse")
    if gate ~= nil and gate:match("^OK:%d:resync") then return true, "session_gate" end
    local status = ask("resync.status")
    if status ~= nil and status:find("resyncing=1", 1, true) then return true, "resync_status" end
    return false
  end

  --- set_speed: {speed=0|1|2|4, cycle={..}, times=N, interval_sec=S, resync_wait=600} przez
  --- api.cmd (typ 17). While the bridge reports a resync the command waits (event SPEED_HELD,
  --- once per wait) and fails with `resync_in_progress` after `resync_wait` seconds.
  function ops.set_speed(step, s)
    local busy, why = bridge_resyncing()
    if busy then
      if s.held_since == nil then
        s.held_since = now()
        emit("SPEED_HELD", "reason", why)
      end
      if now() - s.held_since > (tonumber(step.resync_wait) or 600) then
        return "fail", "resync_in_progress"
      end
      return "wait"
    end
    if s.held_since ~= nil then
      emit("SPEED_RELEASED", "held_sec", string.format("%.1f", now() - s.held_since))
      s.held_since = nil
    end
    s.n = (s.n or 0)
    local speed = step.speed
    if type(step.cycle) == "table" and #step.cycle > 0 then speed = step.cycle[(s.n % #step.cycle) + 1] end
    local api = env.api
    local okm, maker = pcall(function() return api.cmd.makeGameSetSpeedCmd end)
    if not okm or maker == nil then return "unsupported", "no_api_cmd_makeGameSetSpeedCmd" end
    local ok, err = pcall(function()
      local cmd = maker(speed)
      local sent, serr = pcall(api.cmd.sendCommand, cmd)
      if not sent then
        -- w GUI sendCommand przyjmuje tez callback; probujemy drugi raz z pustym
        api.cmd.sendCommand(cmd, function() end)
        emit("SPEED_RETRY_CB", "first_err", serr)
      end
    end)
    emit("SPEED", "speed", speed, "ok", ok, "err", ok and "-" or err)
    if not ok then return "fail", "sendCommand_failed_" .. clean(err) end
    return "done"
  end

  --- ensure_running: {timeout=120, probe_sec=4}. Done as soon as the game's update counter advances; while it
  --- stands still (a world that a resync has just loaded comes up paused) the speed command is sent again every
  --- `probe_sec` seconds. Fails when the counter does not advance within `timeout` (D-134). While the bridge
  --- reports a resync no speed command is sent and the time does not count against `timeout` (D-157).
  function ops.ensure_running(step, s)
    s.t0 = s.t0 or now()
    local timeout = tonumber(step.timeout) or 120
    local uc = game_counters()
    if uc ~= nil then
      if s.last_uc ~= nil and uc > s.last_uc then
        emit("RUNNING", "updates", uc, "speed_commands", s.sent or 0)
        return "done"
      end
      s.last_uc = s.last_uc or uc
      s.win = s.win or now()
      if now() - s.win >= (tonumber(step.probe_sec) or 4) then
        s.win = now()
        s.last_uc = uc
        s.speed_state = s.speed_state or {}
        local r, why = ops.set_speed({ speed = 1, resync_wait = step.resync_wait }, s.speed_state)
        if r == "wait" then
          -- Held during a resync (set_speed has its own limit): ask again on the next frame, and
          -- the time held does not count against `timeout`.
          s.held_from = s.held_from or now()
          s.win = now() - (tonumber(step.probe_sec) or 4)
          return "wait"
        end
        if s.held_from ~= nil then
          s.t0 = s.t0 + (now() - s.held_from)
          s.held_from = nil
        end
        s.speed_state = {}
        s.sent = (s.sent or 0) + 1
        if r ~= "done" then return r, why end
      end
    end
    if now() - s.t0 > timeout then return "fail", "game_not_running" end
    return "wait"
  end

  --- wait_speed: {speed=4, ["not"]=false, timeout=900, hold_sec=0}. Done when GameSpeed.speedup equals `speed`
  --- (with not=true: differs from it) for `hold_sec` seconds without a break. Lets an instance that sends no
  --- speed command follow the phases the other instance sets, so both mark them at the same moment (D-159).
  --- Fails on `timeout`; "unsupported" when the component never reads ([HYPOTHESIS] Lua name GAME_SPEED).
  function ops.wait_speed(step, s)
    s.t0 = s.t0 or now()
    local want = tonumber(step.speed) or 0
    local sp = game_speed()
    if sp == nil then
      s.misses = (s.misses or 0) + 1
      if s.misses > 300 then return "unsupported", "no_game_speed" end
    else
      local match = (sp == want)
      if step["not"] then match = not match end
      if match then
        s.since = s.since or now()
        if now() - s.since >= (tonumber(step.hold_sec) or 0) then
          emit("SPEED_SEEN", "speedup", sp, "want", (step["not"] and "not_" or "") .. want)
          return "done"
        end
      else
        s.since = nil
      end
    end
    if now() - s.t0 > (tonumber(step.timeout) or 900) then return "fail", "timeout_game_speed" end
    return "wait"
  end

  --- call: {path="a.b.c", args={...}, method=false}. Wynik trafia do logu (typ:wartosc).
  function ops.call(step)
    local fn, why = resolve(step.path)
    if type(fn) ~= "function" and type(fn) ~= "table" then return "unsupported", "path_" .. clean(why or type(fn)) end
    local args = step.args or {}
    local res = { pcall(fn, unpack_(args)) }
    local ok = table.remove(res, 1)
    emit("CALL", "path", step.path, "ok", ok, "ret", stringify(unpack_(res)))
    if not ok then return "fail", "call_error" end
    return "done"
  end

  --- native: {fn="trigger_resync", args={...}} z require("mf3_native") (dostepne tylko, gdy stan
  --- --script widzi modul mostka: [HIPOTEZA]).
  function ops.native(step)
    local okr, mod = pcall(env.require, "mf3_native")
    if not okr or type(mod) ~= "table" then return "unsupported", "no_mf3_native" end
    local fn = mod[step.fn]
    if type(fn) ~= "function" then return "unsupported", "no_native_fn_" .. clean(step.fn) end
    local res = { pcall(fn, unpack_(step.args or {})) }
    local ok = table.remove(res, 1)
    emit("NATIVE", "fn", step.fn, "ok", ok, "ret", stringify(unpack_(res)))
    if not ok then return "fail", "native_error" end
    return "done"
  end

  --- build: {from={x,y,z}, to={x,y,z}, stage=true, type_index=0}: test PRZEPLYWU budowy (typ 52), bez
  --- klikania narzedziem. Skladamy kanoniczny SimpleProposal z jednym odcinkiem drogi (dwa wezly),
  --- kodujemy go kodekiem mf3_codec, wstawiamy do mostka jak mf3_build_capture (cmd.stage, tylko gdy
  --- stage ~= false) i wysylamy przez codec.replay (api.cmd.sendCommand): komenda przechodzi przez
  --- CommandList::Add, wiec bridge pobiera etap (config stage_match=latest, bo stan --script ma inny
  --- watek niz GUI) i wysyla ja siecia. Czy SILNIK przyjmie droge w tym miejscu, nie jest sprawdzane
  --- (wynik tylko w linii BUILD). Brak kodeka, mostka albo api.type.SimpleProposal*: "unsupported".
  --- [HIPOTEZA]: stan --script widzi moduly mf3_bridge (require po nazwie albo po URI).
  local function first_require(names)
    local last
    for _, name in ipairs(names) do
      local ok, mod = pcall(env.require, name)
      if ok and type(mod) == "table" then return mod end
      last = mod
    end
    return nil, last
  end

  local function point(v, dx)
    local t = type(v) == "table" and v or {}
    return { x = tonumber(t.x or t[1]) or dx, y = tonumber(t.y or t[2]) or 0, z = tonumber(t.z or t[3]) or 0 }
  end

  function ops.build(step)
    local codec, cerr = first_require({ "mf3_codec.codec", "mf3_bridge_1::/mf3_codec/codec.lua" })
    if codec == nil then
      emit("BUILD", "ok", "false", "stage", "-", "why", "no_codec_" .. clean(cerr))
      return "unsupported", "no_codec"
    end
    local native, nerr = first_require({ "mf3_native", "mf3_bridge_1::/mf3_native.lua" })
    if native == nil then
      emit("BUILD", "ok", "false", "stage", "-", "why", "no_native_" .. clean(nerr))
      return "unsupported", "no_native"
    end
    local a, b = point(step.from, 0), point(step.to, 40)
    local tangent = { x = b.x - a.x, y = b.y - a.y, z = b.z - a.z }
    local data = {
      proposal = {
        streetProposal = {
          nodesToAdd = {
            { entity = -1, comp = { position = a, doubleSlipSwitch = false, trafficLightPreference = 0 } },
            { entity = -2, comp = { position = b, doubleSlipSwitch = false, trafficLightPreference = 0 } },
          },
          edgesToAdd = {
            {
              entity = -3,
              type = 0,
              comp = {
                node0 = -1, node1 = -2, tangent0 = tangent, tangent1 = tangent,
                type = 0, typeIndex = tonumber(step.type_index) or -1,
                roadType = 1,
                roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
                roadStyle = "",
                roadDevelopmentLocked = false,
                objects = {},
                laneConfigs = {
                  { speed = 50, width = 4, height = 0.3, forward = false, transportModes = { PERSON = true }, offset = -6 },
                  { speed = 50, width = 4, height = 0.3, forward = false, transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = -2 },
                  { speed = 50, width = 4, height = 0.3, forward = true, transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = 2 },
                  { speed = 50, width = 4, height = 0.3, forward = true, transportModes = { PERSON = true }, offset = 6 },
                },
              },
              precedenceNode0 = -1,
              precedenceNode1 = -1,
              playerOwned = -1,
            },
          },
        },
      },
      context = nil,
      ignoreErrors = false,
      playerInitiated = true,
    }
    local oke, bytes, eerr = pcall(codec.encode, 52, data)
    if not oke or type(bytes) ~= "string" then
      emit("BUILD", "ok", "false", "stage", "-", "why", "encode_" .. clean(oke and eerr or bytes))
      return "fail", "encode_failed"
    end
    local staged = "skipped"
    if step.stage ~= false then
      local oks, sok, serr = pcall(native.stage_cmd, 52, bytes)
      if not oks or not sok then
        staged = "failed_" .. clean(oks and serr or sok)
        emit("BUILD", "ok", "false", "stage", staged, "bytes", #bytes)
        return "unsupported", "stage_" .. clean(oks and serr or sok)
      end
      staged = "ok"
    end
    local okr, sent, rerr = pcall(codec.replay, env.api, bytes, { tick = 0 })
    if not okr or not sent then
      if staged == "ok" and type(native.clear_stage) == "function" then pcall(native.clear_stage) end
      emit("BUILD", "ok", "false", "stage", staged, "bytes", #bytes, "why", "replay_" .. clean(okr and rerr or sent))
      return "unsupported", "replay"
    end
    emit("BUILD", "ok", "true", "stage", staged, "bytes", #bytes, "cmd", clean(rerr))
    return "done"
  end

  --- ipc: {body="resync.trigger:auto", expect="^OK"}: ramka IPC mostka C++ <-> Lua przez os.getenv
  --- (format jak w mod/mf3_bridge/content/mf3_native.lua; dziala w kazdym stanie Lua, bo hook os.getenv
  --- jest wspolny). Bez mostka (lua_bridge=1 / resync_provider=1) os.getenv zwraca nil: "unsupported".
  function ops.ipc(step)
    local body = tostring(step.body)
    local raw = "__MF3_IPC_v1__:" .. #body .. ":" .. body
    local ok, reply = pcall(os_.getenv, raw)
    emit("IPC", "body", body, "ok", ok, "reply", reply == nil and "nil" or reply)
    if not ok then return "fail", "getenv_error" end
    if reply == nil then return "unsupported", "bridge_absent_or_ipc_off" end
    if step.expect and not tostring(reply):find(step.expect) then
      return "fail", "unexpected_reply_" .. clean(reply)
    end
    return "done"
  end

  --- job: {job="site name=R1 kind=road len=70", timeout=120}: a build or probe job for the agent of
  --- mod/mf3_bridge (GUI state, D-122). The line goes through the bridge mailbox (cmd.auto_put_job,
  --- config auto_jobs=1); the agent answers with one result line (cmd.auto_take_res) that is logged as
  --- JOBRES (long results continue in lines with part=N). status=ok -> done, unsupported ->
  --- unsupported, anything else -> fail; the scenario goes on after a failure.
  local job_seq = 0
  local job_results = {}

  local function ipc_call(body)
    local raw = "__MF3_IPC_v1__:" .. #body .. ":" .. body
    local ok, reply = pcall(os_.getenv, raw)
    if not ok then return nil, "getenv_error" end
    if reply == nil then return nil, "bridge_absent_or_ipc_off" end
    return tostring(reply)
  end

  local function emit_job_result(text)
    local id = text:match("id=(%S+)") or "?"
    local part, args, size = 1, {}, 0
    local function flush()
      if #args > 0 then
        emit("JOBRES", "part", part, unpack_(args))
        part, args, size = part + 1, {}, 0
      end
    end
    for k, v in text:gmatch("([%w_]+)=(%S*)") do
      if size + #k + #v + 2 > 120 then flush() end
      args[#args + 1] = k
      args[#args + 1] = v
      size = size + #k + #v + 2
    end
    flush()
    return id
  end

  function ops.job(step, s)
    if not s.called then
      s.called = true
      s.t0 = now()
      job_seq = job_seq + 1
      s.id = "j" .. slot .. "_" .. job_seq
      local text = s.id .. " " .. tostring(step.job or ""):gsub("%s+", " ")
      local reply, err = ipc_call("cmd.auto_put_job:" .. text)
      emit("JOB", "id", s.id, "job", tostring(step.job or ""), "reply", reply or err)
      if reply == nil then return "unsupported", clean(err) end
      if reply ~= "OK" then return "unsupported", "mailbox_" .. clean(reply) end
      return "wait"
    end
    local res = job_results[s.id]
    if res == nil then
      local reply = ipc_call("cmd.auto_take_res")
      if reply ~= nil and reply:sub(1, 4) == "RES:" then
        local text = reply:sub(5)
        local id = emit_job_result(text)
        job_results[id] = text
        res = job_results[s.id]
      end
    end
    if res ~= nil then
      local status = res:match("status=(%S+)") or "?"
      if status == "ok" then return "done" end
      if status == "unsupported" then return "unsupported", clean(res:match("why=(%S+)") or "agent") end
      return "fail", clean(res:match("why=(%S+)") or res:match("verdict=(%S+)") or ("status_" .. status))
    end
    if now() - s.t0 > (tonumber(step.timeout) or 120) then return "fail", "timeout_waiting_for_job_result" end
    return "wait"
  end

  --- save_game: {name=..., timeout=60}: app.saveGame(name, cb, false, true) i czeka na callback.
  function ops.save_game(step, s)
    if not s.called then
      s.called = true
      s.t0 = now()
      local ok, err = pcall(function()
        env.app.saveGame(step.name or "mf3_auto_test", function(...)
          s.cb = true
          emit("SAVE_CB", "args", stringify(...))
        end, false, true)
      end)
      emit("SAVE", "name", step.name or "mf3_auto_test", "ok", ok, "err", ok and "-" or err)
      if not ok then return "fail", "saveGame_failed" end
      return "wait"
    end
    if s.cb then return "done" end
    if now() - s.t0 > (tonumber(step.timeout) or 60) then return "fail", "timeout_save_callback" end
    return "wait"
  end

  function ops.snapshot(step)
    local uc, tc = game_counters()
    emit("SNAP", "label", step.label or "-", "updateCount", uc or "n/a", "tickCount", tc or "n/a", "updates", updates)
    return "done"
  end

  --- discover: {targets={"app","api","api.cmd",...}}: nazwy pol i ich typy (w kawalkach po ~700 znakow).
  function ops.discover(step)
    local targets = step.targets or { "app", "api", "os", "package.loaded" }
    for _, path in ipairs(targets) do
      local node, why = resolve(path)
      if node == nil then
        emit("DISCOVER", "path", path, "state", "missing", "why", why)
      elseif type(node) ~= "table" then
        emit("DISCOVER", "path", path, "state", type(node))
      else
        local keys = sorted_keys(node)
        if keys == nil then
          emit("DISCOVER", "path", path, "state", "not_iterable")
        else
          emit("DISCOVER", "path", path, "state", "table", "count", #keys)
          local chunk, size, part = {}, 0, 1
          local function flush()
            if #chunk > 0 then
              emit("DISCOVER_KEYS", "path", path, "part", part, "keys", table.concat(chunk, ","))
              chunk, size, part = {}, 0, part + 1
            end
          end
          for _, key in ipairs(keys) do
            local ok, t = pcall(function() return type(node[key]) end)
            local item = key .. ":" .. (ok and t or "?")
            if size + #item > 180 then flush() end
            chunk[#chunk + 1] = item
            size = size + #item + 1
          end
          flush()
        end
      end
    end
    return "done"
  end

  function ops.quit(step)
    do_quit(step.reason or "scenario")
    return "done"
  end

  -- ---------------------------------------------------------------------------------------------
  -- Maszyna krokow
  -- ---------------------------------------------------------------------------------------------

  local function begin_step(i)
    idx = i
    st = {}
    local step = steps[i]
    emit("STEP", "i", i, "op", step.op, "label", step.label or "-")
  end

  local function step_result(status, info)
    local step = steps[idx]
    emit("STEP_DONE", "i", idx, "op", step.op, "status", status, "info", info or "-")
    if status == "fail" or status == "unsupported" then
      failures = failures + 1
      if step.required then
        aborted = true
        emit("ABORT", "i", idx, "reason", info or status)
      end
    end
  end

  local function run_step()
    local step = steps[idx]
    if st.repeating then
      -- powtorzenie kroku: najpierw czekamy interwal, potem wolamy krok od nowa
      if now() < (st.wait_until or 0) then return "wait" end
      st.repeating = false
      st.t0, st.u0, st.called, st.cb = nil, nil, nil, nil
    end
    local op = ops[step.op]
    if op == nil then return "unsupported", "unknown_op_" .. clean(step.op) end
    local ok, status, info = pcall(op, step, st)
    if not ok then return "fail", "exception_" .. clean(status) end
    return status, info
  end

  local function advance()
    if idx >= #steps then
      finish(failures == 0 and "ok" or "with_failures")
      return
    end
    begin_step(idx + 1)
  end

  local function tick()
    if finished then return end
    if not started then
      started = true
      if restart_reason == nil then
        local okc, c = pcall(os_.clock)
        if okc and type(c) == "number" and c > restart_guard then restart_reason = "clock" end
      end
      if restart_reason ~= nil then
        emit("RESTART_DETECTED", "reason", restart_reason)
        failures = failures + 1
        finish("restarted")
        return
      end
      emit("START", "steps", #steps, "title", sc.title or "-", "max_total_sec", max_total)
      local c = game_counters()
      emit("ENV", "api", type(env.api), "app", type(env.app), "os_clock", type(os_ and os_.clock),
        "game_time", c ~= nil and "yes" or "no")
    end
    -- czy zegar idzie? (z reseed=1 os.* moze byc zamrozony: wtedy czas liczymy w wywolaniach update)
    if updates == 60 and mode == "clock" then
      local okc, c = pcall(os_.clock)
      local okt, t = pcall(os_.time)
      if okc and (c - c0) <= 0 then
        if okt and (t - t0) > 0 then
          mode = "time"
        else
          mode = "updates"
          offset = (c - c0) - updates / fallback_ups
        end
        emit("CLOCK_FROZEN", "os_clock", "no", "fallback", mode, "ups_assumed", fallback_ups)
      end
    end
    local t = now()
    if t - last_hb >= hb_sec then
      last_hb = t
      local uc, tc = game_counters()
      emit("HB", "step", idx, "updates", updates, "uc", uc or "n/a", "tc", tc or "n/a", "sp", game_speed() or "n/a")
    end
    if t > max_total then
      emit("TIMEOUT", "step", idx, "max_total_sec", max_total)
      failures = failures + 1
      finish("timeout")
      return
    end
    if aborted then
      finish("aborted")
      return
    end
    if idx == 0 then
      if #steps == 0 then finish("ok") return end
      begin_step(1)
    end
    local status, info = run_step()
    if status == "wait" then return end
    local step = steps[idx]
    local times = tonumber(step.times) or 1
    if status == "done" and times > 1 then
      st.n = (st.n or 0) + 1
      if st.n < times then
        emit("REPEAT", "i", idx, "n", st.n, "of", times)
        st.wait_until = now() + (tonumber(step.interval_sec) or 0)
        st.repeating = true
        return
      end
    end
    step_result(status, info)
    if not aborted then advance() end
  end

  function D.update()
    updates = updates + 1
    local ok, err = pcall(tick)
    if not ok then
      emit("DRIVER_ERROR", "err", err)
    end
  end

  function D.handleEvent(a, b, c)
    local name = "?"
    if type(b) == "string" then name = b elseif type(a) == "string" then name = a end
    event_count = event_count + 1
    local first = not seen[name]
    if name == "ready" or name == "mainMenuReady" then seen[name] = true end
    if first or event_count <= 20 then
      emit("EVENT", "name", name, "n", event_count, "a", type(a), "b", type(b), "c", type(c))
    end
  end

  D._state = function()
    return { idx = idx, updates = updates, failures = failures, finished = finished, mode = mode }
  end

  return D
end

local module = { build = build }

if SCENARIO ~= nil then
  -- w grze: SCENARIO wstawil orkiestrator
  local driver = build({
    print = print,
    os = os,
    api = api,
    app = app,
    require = require,
    package = package,
    root = { app = app, api = api, os = os, package = package, string = string, table = table },
  }, SCENARIO)
  function data()
    return { update = driver.update, handleEvent = driver.handleEvent }
  end
end

return module
