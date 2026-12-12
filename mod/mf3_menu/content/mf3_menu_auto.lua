-- mf3_menu_auto: automation of the main-menu tile for tools/mf3_auto.ps1 (D-144). Nothing here runs unless the
-- game process was started with one of the environment variables below, which only the test runner sets; a
-- player's game never loads this file (mf3_menu.install reads the variables first).
--
--   MF3_AUTO_MENU_PROBES   comma list: diag (every check of the ui adapter, not only the first failure),
--                          m6 (read-only Mod Hub and ModRep calls), m5 (the UI framework probe of mod
--                          mf3_ui_probe_1 in the menu state; the tile is not installed in that run)
--   MF3_AUTO_MENU_LOBBY    host | join: drives the lobby controller without clicks
--   MF3_AUTO_MENU_SAVE     name of the save the host selects
--   MF3_AUTO_MENU_NAME / _ADDR / _PORT   player name, host address and port of the form
--   MF3_AUTO_MENU_TIMEOUT  seconds one lobby stage may take (default 120)
--
-- Every result is one line `MF3MENUAUTO <section> <text>` through env.log (the menu prefix sends it to
-- bridge.log of the instance as `auto tid=N: ...`), so the runner checks it like any other log line. A probe
-- never throws and never changes the game: all calls are read-only, under pcall.
--
-- Status: written for the first in-game run; the shapes of the game's menu-state API that it reads are
-- [TO VERIFY] M5, M6, M7 (docs/testing/MENU_AUTOMATION.md).

local M = {}

local pcall, type, tostring, tonumber, ipairs, pairs = pcall, type, tostring, tonumber, ipairs, pairs
local getmetatable, rawget, rawset = getmetatable, rawget, rawset
local sfmt = string.format

M.PROBE_NAMES = { diag = true, m5 = true, m6 = true }

-- Settings --------------------------------------------------------------------------------------------

-- getenv(name) -> string | nil. Returns nil when no automation is requested.
function M.settings(getenv)
  if type(getenv) ~= "function" then return nil end
  local function get(k)
    local ok, v = pcall(getenv, k)
    if ok and type(v) == "string" and v ~= "" then return v end
    return nil
  end
  local probes_text, role = get("MF3_AUTO_MENU_PROBES"), get("MF3_AUTO_MENU_LOBBY")
  if not probes_text and not role then return nil end
  local s = { probes = {}, unknown = {}, getenv = getenv }
  for name in tostring(probes_text or ""):gmatch("[^,%s]+") do
    if M.PROBE_NAMES[name] then s.probes[name] = true else s.unknown[#s.unknown + 1] = name end
  end
  if role == "host" or role == "join" then s.role = role elseif role then s.unknown[#s.unknown + 1] = "lobby=" .. role end
  s.save = get("MF3_AUTO_MENU_SAVE")
  s.name = get("MF3_AUTO_MENU_NAME")
  s.address = get("MF3_AUTO_MENU_ADDR")
  s.port = tonumber(get("MF3_AUTO_MENU_PORT") or "")
  s.timeout = tonumber(get("MF3_AUTO_MENU_TIMEOUT") or "") or 120
  return s
end

-- Helpers ---------------------------------------------------------------------------------------------

local function field(t, k)
  if type(t) ~= "table" and type(t) ~= "userdata" then return nil end
  local ok, v = pcall(function() return t[k] end)
  if ok then return v end
  return nil
end

local function clean(v)
  local s = tostring(v)
  s = s:gsub("[%c]+", " ")
  if #s > 160 then s = s:sub(1, 160) .. "..." end
  return s
end

-- Sorted key names of a table or of the __index table behind a proxy (bounded).
local function keys_of(v, limit)
  limit = limit or 24
  local out = {}
  local ok = pcall(function()
    local t = v
    local mt = getmetatable(t)
    if type(mt) == "table" and type(mt.__index) == "table" then t = mt.__index end
    if type(t) ~= "table" then return end
    for k in pairs(t) do out[#out + 1] = tostring(k) end
  end)
  if not ok then return "unreadable" end
  table.sort(out)
  local more = #out > limit and (" +" .. (#out - limit)) or ""
  local head = {}
  for i = 1, math.min(#out, limit) do head[i] = out[i] end
  return table.concat(head, ",") .. more
end
M.keys_of = keys_of

local function describe(v)
  local t = type(v)
  if t == "table" or t == "userdata" then return t .. "{" .. keys_of(v, 12) .. "}" end
  return t .. ":" .. clean(v)
end
M.describe = describe

-- Emitter: "MF3MENUAUTO <section> <text>"
local function emitter(env)
  local log = env.log or function() end
  return function(section, text)
    pcall(log, "MF3MENUAUTO " .. section .. " " .. clean(text))
  end
end

-- Probes ----------------------------------------------------------------------------------------------

-- Every check of the ui adapter (does not stop at the first failure).
function M.probe_diag(env, mods, emit)
  local diagnose = mods and mods.ui_game and mods.ui_game.diagnose
  if type(diagnose) ~= "function" then emit("ui", "diagnose=unavailable") return end
  local ok, lines = pcall(diagnose, env)
  if not ok then emit("ui", "diagnose error: " .. tostring(lines)) return end
  for _, l in ipairs(lines) do emit("ui", l) end
  -- the page hooks detail.makeRecipeId and the originals of the recipes: how the game shows them
  local page = mods and mods.page
  if page and type(page.describe) == "function" then
    local detail = env.detail
    emit("ui", "makeRecipeId is " .. (detail ~= nil and tostring(page.describe(detail.makeRecipeId)) or "no_detail")
      .. " callable=" .. tostring(detail ~= nil and page.callable(detail.makeRecipeId) or false))
  end
end

-- M6, read-only: Mod Hub backend and sign-in state, ModRep. `exists` is asked for ids of this mod only: an
-- unknown id may trip an assertion of the game (ModRep.cpp:338, menu_tile.md M6) and is not asked here.
function M.probe_m6(env, emit)
  local clock = env.clock or function() return 0 end
  local function timed(label, fn)
    local t0 = clock()
    local ok, a, b = pcall(fn)
    local ms = (clock() - t0) * 1000
    if ok then emit("m6", sfmt("%s ok %.1f ms %s%s", label, ms, describe(a), b ~= nil and (" | " .. describe(b)) or ""))
    else emit("m6", sfmt("%s error %.1f ms %s", label, ms, tostring(a))) end
    return ok and a or nil
  end
  local api, app = env.api, env.app
  local mh = field(api, "modhub")
  emit("m6", "api.modhub " .. describe(mh))
  if mh ~= nil then
    local backend = timed("modhub.getBackendIdForSource(mod.io)", function() return mh.getBackendIdForSource("mod.io") end)
    -- isInitialized takes the backend id ([GRA] 2026-12-12: the call without it raises "The lua object can't be cast")
    if backend ~= nil then
      timed("modhub.isInitialized(backend)", function() return mh.isInitialized(backend) end)
      timed("modhub.getUserInfo(backend)", function() return mh.getUserInfo(backend) end)
    end
  end
  local rep = timed("app.getUserProfile():getModRep()", function() return app.getUserProfile():getModRep() end)
  if rep ~= nil then
    local list = timed("rep:getInstalledMods()", function() return rep:getInstalledMods() end)
    if list ~= nil then
      local n = field(list, "n")
      if n == nil then
        local lok, len = pcall(function() return #list end)
        n = lok and len or nil
      end
      emit("m6", "installed mods count=" .. tostring(n))
      local first = field(list, 1)
      emit("m6", "installed mods first=" .. describe(first))
    end
    timed("rep:exists(mf3_menu_1)", function() return rep:exists("mf3_menu_1") end)
    timed("rep:getModSource(mf3_menu_1)", function() return rep:getModSource("mf3_menu_1") end)
  end
  local refresh = field(app, "refreshMods")
  emit("m6", "app.refreshMods " .. type(refresh))
end

-- [GRA] 2026-12-12: the menu state has no `rawget` and no `rawset` (the upvalue was nil in the M5 run).
-- Without them the globals are read and written through the table itself, under pcall.
local function raw_get(t, k)
  if rawget ~= nil then
    local ok, v = pcall(rawget, t, k)
    if ok then return v end
  end
  return field(t, k)
end

local function raw_set(t, k, v)
  if rawset ~= nil and pcall(rawset, t, k, v) then return end
  pcall(function() t[k] = v end)
end

-- Safe require of a mod of another id from the menu state: restores the game's require stack on failure, as
-- the prefix of the bridge does for mf3_menu_1.
local function safe_loader(mod_id)
  return function(name)
    local g = _G
    local rq = field(g, "require")
    if type(rq) ~= "function" then error("no_require") end
    local st = raw_get(g, "_ug_filePathRequireStack")
    local n = type(st) == "table" and #st or 0
    local om = raw_get(g, "_currentModIdTr")
    local ok, res = pcall(rq, mod_id .. "::/" .. name .. ".lua")
    if not ok then
      if type(st) == "table" then
        while #st > n do st[#st] = nil end
      end
      raw_set(g, "_currentModIdTr", om)
      error(res, 0)
    end
    return res
  end
end

-- M5: the UI framework probe (mod mf3_ui_probe_1) in the menu state. Its lines (`MF3UIP|menu|...`) go to the
-- same log, at most `max_lines` of them; MF3_UI_PROBE_* variables choose its mode (the scenario sets them).
-- The inventory writes thousands of lines; the log keeps at most UIP_SECTION_LINES of each bulk section and
-- all of the small ones (run, stage, menu, style: where the verdicts are).
M.UIP_SECTION_LINES = 150
M.UIP_FULL_SECTIONS = { run = true, stage = true, menu = true, style = true, summary = true }
function M.probe_m5(env, emit, settings)
  local loader = safe_loader("mf3_ui_probe_1")
  local ok, menu_host = pcall(loader, "mf3_ui_probe_menu")
  if not ok then emit("m5", "FAIL load mf3_ui_probe_menu: " .. tostring(menu_host)) return false end
  local per_section, dropped = {}, {}
  local sent = 0
  local function sink_print(line)
    line = tostring(line)
    local section = line:match("^MF3UIP|[^|]*|([^|]*)|") or "?"
    local count = (per_section[section] or 0) + 1
    per_section[section] = count
    if M.UIP_FULL_SECTIONS[section] or count <= M.UIP_SECTION_LINES then
      sent = sent + 1
      pcall(env.log or function() end, line)
    else
      dropped[section] = (dropped[section] or 0) + 1
    end
  end
  local g = _G
  local probe_env = {
    load = loader, G = g, api = env.api, app = env.app, react_internal = env.react,
    ug_require = field(g, "ug_require"), require = field(g, "require"), print = sink_print,
    getenv = settings.getenv, clock = env.clock, debug = field(g, "debug"), io = field(g, "io"),
    os = field(g, "os"), package = field(g, "package"), detail = env.detail, mod_id = "mf3_ui_probe_1",
  }
  local iok, report = pcall(menu_host.install, probe_env)
  if not iok then emit("m5", "FAIL install error: " .. tostring(report)) return false end
  local drop_names = {}
  for k, v in pairs(dropped) do drop_names[#drop_names + 1] = k .. "=" .. v end
  table.sort(drop_names)
  emit("m5", sfmt("install ok=%s reason=%s lines=%d dropped=%s", tostring(report and report.ok), clean(report and report.reason or "-"), sent, #drop_names > 0 and table.concat(drop_names, ",") or "0"))
  return report and report.ok == true
end

-- Runs the requested probes. Returns { m5 = bool|nil }.
function M.run_probes(env, settings, mods)
  local emit = emitter(env)
  local result = {}
  emit("start", sfmt("probes=%s lobby=%s unknown=%s", (function()
    local t = {}
    for k in pairs(settings.probes) do t[#t + 1] = k end
    table.sort(t)
    return #t > 0 and table.concat(t, ",") or "-"
  end)(), settings.role or "-", #settings.unknown > 0 and table.concat(settings.unknown, ",") or "-"))
  if settings.probes.diag then pcall(M.probe_diag, env, mods, emit) end
  if settings.probes.m6 then
    local ok, err = pcall(M.probe_m6, env, emit)
    if not ok then emit("m6", "error " .. tostring(err)) end
  end
  if settings.probes.m5 then
    local ok, res = pcall(M.probe_m5, env, emit, settings)
    result.m5 = ok and res or false
    if not ok then emit("m5", "error " .. tostring(res)) end
  end
  return result
end

-- Lobby autoplay --------------------------------------------------------------------------------------
-- One call of tick() per step of the lobby controller. Stages are named in the log (`lobby stage=...`); a
-- stage that does not finish within settings.timeout seconds ends the run with `lobby FAIL`.

local STEP_S = 0.25 -- the page steps the controller on a 0.25 s timer (mf3_menu_ui_game.REFRESH_S)
M.JOIN_RETRY_S = 4

function M.lobby_player(ctl, settings, env)
  local emit = emitter(env)
  local clock = env.clock or function() return 0 end
  local p = { stage = "open", done = false, failed = false, ticks = 0, last_phase = nil }
  local c0 = clock()
  -- the clock of the scripts can stand still (reseed=1 freezes os.clock): count steps as well
  local function elapsed() return math.max(clock() - c0, p.ticks * STEP_S) end
  p.t_stage = 0

  local function go(stage)
    p.stage, p.t_stage = stage, elapsed()
    emit("lobby", sfmt("stage=%s t=%.1f", stage, elapsed()))
  end
  local function fail(reason)
    if p.done then return end
    p.failed, p.done = true, true
    emit("lobby", sfmt("FAIL stage=%s reason=%s", p.stage, clean(reason)))
  end
  local function finish(text)
    if p.done then return end
    p.done = true
    emit("lobby", "DONE " .. text)
  end
  local function waiting_too_long() return elapsed() - p.t_stage > settings.timeout end

  local function note_snapshot()
    local s = ctl.snapshot
    local phase = s and s.phase or "-"
    local key = phase .. "|" .. tostring(s and #(s.players or {}) or 0) .. "|" .. tostring(ctl.load_state)
    if key ~= p.last_phase then
      p.last_phase = key
      local names = {}
      for _, pl in ipairs(s and s.players or {}) do
        names[#names + 1] = clean(pl.name) .. (pl.ready and "+" or "-") .. (pl.loaded and "L" or "")
      end
      emit("lobby", sfmt("snapshot phase=%s role=%s players=%s load=%s page=%s", phase, tostring(s and s.role), table.concat(names, ","), tostring(ctl.load_state), tostring(ctl.page)))
    end
  end

  local function set_form()
    if settings.name then ctl:act("set_field", { name = "name", value = settings.name }) end
    if settings.port then ctl:act("set_field", { name = "port", value = tostring(settings.port) }) end
    if settings.address then ctl:act("set_field", { name = "address", value = settings.address }) end
  end

  local stages = {}

  function stages.open()
    ctl:act("open")
    emit("lobby", "page after open=" .. tostring(ctl.page))
    go(settings.role == "host" and "go_host" or "go_join")
  end

  -- host ---------------------------------------------------------------------------------------------
  function stages.go_host()
    ctl:act("go_host")
    set_form()
    local names = {}
    for i, s in ipairs(ctl.saves) do if i <= 8 then names[#names + 1] = clean(s.name) end end
    emit("lobby", sfmt("saves listed=%d first=%s message=%s", #ctl.saves, table.concat(names, "|"), tostring(ctl.message)))
    local index
    for i, s in ipairs(ctl.saves) do if s.name == settings.save then index = i break end end
    if not index then return fail("save_not_listed " .. tostring(settings.save)) end
    ctl:act("select_save", index)
    go("check")
  end

  function stages.check()
    local c = ctl.host_check
    if c and not c.pending then
      if c.ok then
        local manifest = c.manifest or {}
        emit("lobby", sfmt("host check ok mods=%s dlcs=%s", tostring(manifest.mods and #manifest.mods or "-"), tostring(manifest.dlcs and #manifest.dlcs or "-")))
        return go("host")
      end
      return fail(sfmt("host_check code=%s detail=%s", tostring(c.code), clean(c.detail or "-")))
    end
    if waiting_too_long() then fail("host_check_pending_timeout") end
  end

  function stages.host()
    local ok, err = ctl:host()
    if not ok then return fail(sfmt("host err=%s message=%s", tostring(err), tostring(ctl.message))) end
    go("wait_players")
  end

  function stages.wait_players()
    if ctl:can_start() then return go("start") end
    if waiting_too_long() then fail("no_ready_player_timeout") end
  end

  function stages.start()
    local ok, err = ctl:start()
    if not ok then return fail("start err=" .. tostring(err)) end
    go("loading")
  end

  -- join ---------------------------------------------------------------------------------------------
  function stages.go_join()
    ctl:act("go_join")
    set_form()
    go("join")
  end

  -- The host's lobby opens a few seconds after the join's menu is up. The bridge accepts a join at once and
  -- connects on its own thread ([GRA] 2026-12-12: `phase=connecting`, then `closed` when nobody listens), so a
  -- refusal shows up in two places: the call itself (a bad form) or, later, a session that ends before the
  -- lobby phase (wait_diff). Both are tried again every JOIN_RETRY_S seconds within the timeout counted from
  -- the first attempt; a bad form is final.
  local function join_timed_out() return elapsed() - (p.join_t0 or p.t_stage) > settings.timeout end

  function stages.join()
    if p.next_join and elapsed() < p.next_join then return end
    p.join_t0 = p.join_t0 or elapsed()
    p.join_attempts = (p.join_attempts or 0) + 1
    local ok, err = ctl:join()
    if ok then
      emit("lobby", sfmt("join requested, attempt %d", p.join_attempts))
      return go("wait_diff")
    end
    if err == "bad_form" then return fail("join bad_form message=" .. tostring(ctl.message)) end
    if p.join_attempts == 1 or p.join_attempts % 5 == 0 then
      emit("lobby", sfmt("join attempt %d refused err=%s message=%s", p.join_attempts, tostring(err), tostring(ctl.message)))
    end
    if join_timed_out() then return fail(sfmt("join err=%s message=%s", tostring(err), tostring(ctl.message))) end
    p.next_join = elapsed() + M.JOIN_RETRY_S
  end

  function stages.wait_diff()
    local d = ctl.diff
    local s = ctl.snapshot
    if not p.joined and s and s.phase == "lobby" then
      p.joined = true
      emit("lobby", sfmt("joined after %d attempt(s)", p.join_attempts or 1))
    end
    if not p.joined and not ctl.in_session and s == nil then
      -- the connection ended before the lobby phase (nobody listens yet): try again
      emit("lobby", sfmt("join attempt %d ended before the lobby opened message=%s", p.join_attempts or 1, clean(ctl.message or "-")))
      if join_timed_out() then return fail(sfmt("join_never_connected message=%s", clean(ctl.message or "-"))) end
      p.next_join = elapsed() + M.JOIN_RETRY_S
      return go("join")
    end
    if d and not d.pending then
      local codes = {}
      for _, e in ipairs(d.errors or {}) do codes[#codes + 1] = tostring(e.code) end
      emit("lobby", sfmt("diff ready=%s errors=%s downloadable=%d save_match=%s", tostring(d.ready), #codes > 0 and table.concat(codes, ",") or "-", #(d.downloadable or {}), tostring(s and s.save and s.save.match)))
      if not d.ready then return fail("diff_not_ready " .. table.concat(codes, ",")) end
      if s and s.save and s.save.match == "mismatch" then
        ctl:act("fetch_save")
        return go("wait_save")
      end
      return go("ready")
    end
    if waiting_too_long() then fail("diff_pending_timeout") end
  end

  function stages.wait_save()
    local s = ctl.snapshot
    if s and s.save and s.save.match ~= "mismatch" then return go("ready") end
    if waiting_too_long() then fail("save_download_timeout") end
  end

  function stages.ready()
    if ctl:can_ready() then
      ctl:act("ready")
      return go("loading")
    end
    if waiting_too_long() then fail("cannot_ready") end
  end

  -- both -----------------------------------------------------------------------------------------------
  function stages.loading()
    local s = ctl.snapshot
    if ctl.load_state == "released" then
      return finish("world started")
    elseif ctl.load_state == "failed" then
      return fail("load_failed " .. tostring(ctl.message))
    elseif ctl.load_state == "loaded" then
      if p.last_load ~= "loaded" then emit("lobby", "world loaded, waiting for the start barrier") end
    end
    p.last_load = ctl.load_state
    if p.done == false and s and (s.phase == "idle" or s.phase == "closed") and not ctl.in_session and ctl.load_state ~= "released" then
      return fail("session_ended " .. tostring(ctl.message))
    end
    if waiting_too_long() and ctl.load_state == "idle" then fail("start_not_requested_timeout") end
    if elapsed() - p.t_stage > settings.timeout * 3 then fail("load_timeout") end
  end

  function p.tick()
    if p.done then return end
    p.ticks = p.ticks + 1
    local ok, err = pcall(note_snapshot)
    if not ok then emit("lobby", "note error " .. tostring(err)) end
    local fn = stages[p.stage]
    if not fn then return fail("unknown_stage " .. tostring(p.stage)) end
    local sok, serr = pcall(fn)
    if not sok then fail("error " .. clean(serr)) end
  end

  emit("lobby", sfmt("autoplay role=%s save=%s timeout=%d", settings.role, tostring(settings.save), settings.timeout))
  return p
end

return M
