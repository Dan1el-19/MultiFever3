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
--   MF3_AUTO_MENU_DOWNLOAD 1 = the join presses "Download N missing mods" itself (the player's consent; a
--                          player's game never subscribes to a mod without that click, D-152)
--   MF3_AUTO_MENU_DROP     join only: `smallest` or a mod id of the host's manifest (kind modhub). Once the
--                          join sees that all mods match, it makes that mod missing on this machine, so that
--                          the download path runs on a PC that has every mod (two instances share the mods)
--   MF3_AUTO_MENU_DROP_MODE  unsubscribe (default: really removes the mod and downloads it again) | hide (the
--                          mod stays installed but ModRep is not asked about it until the subscribe call
--                          returns; tests the subscribe path without touching the installation)
--   MF3_AUTO_MENU_END      ready = the script ends when the lobby is ready (the join reported ready, the host
--                          can start) and does not start the world
--   MF3_AUTO_MENU_KICK     host only: name of a player the host removes (lobby.kick, D-130) once, the first
--                          time every player is ready; the host then waits for the lobby to be complete again
--   MF3_AUTO_MENU_SAVE2    host only: name of a save the host selects in the open lobby (lobby.change_save,
--                          D-131) once, the first time every player is ready; the joins check it and mark
--                          ready again, and the start loads it
--   MF3_AUTO_MENU_REJOIN   join only: 1 = when the host removes this player, it joins again once (without it
--                          a removal ends the run with FAIL)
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

M.PROBE_NAMES = { diag = true, m5 = true, m6 = true, m8 = true }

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
  s.download = get("MF3_AUTO_MENU_DOWNLOAD") == "1"
  s.drop = get("MF3_AUTO_MENU_DROP")
  s.drop_mode = get("MF3_AUTO_MENU_DROP_MODE") or "unsubscribe"
  if s.drop_mode ~= "unsubscribe" and s.drop_mode ~= "hide" then
    s.unknown[#s.unknown + 1] = "drop_mode=" .. s.drop_mode
    s.drop_mode = "unsubscribe"
  end
  s.kick = get("MF3_AUTO_MENU_KICK")
  s.save2 = get("MF3_AUTO_MENU_SAVE2")
  s.rejoin = get("MF3_AUTO_MENU_REJOIN") == "1"
  local stop = get("MF3_AUTO_MENU_END")
  if stop == "ready" then s.stop_at_ready = true elseif stop then s.unknown[#s.unknown + 1] = "end=" .. stop end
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
  -- soft: an attempt that may fail by design (constructor shapes being tried); logged as "rejected", not "error",
  -- so that the checks for unexpected errors do not count it
  local function timed(label, fn, soft)
    local t0 = clock()
    local ok, a, b = pcall(fn)
    local ms = (clock() - t0) * 1000
    if ok then emit("m6", sfmt("%s ok %.1f ms %s%s", label, ms, describe(a), b ~= nil and (" | " .. describe(b)) or ""))
    else emit("m6", sfmt("%s %s %.1f ms %s", label, soft and "rejected" or "error", ms, tostring(a))) end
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
      -- the names the lobby's mod check looks up (built-ins, DLCs, MF3 mods): are they in the list, and spelled how
      local names = {}
      for i = 1, math.min(type(n) == "number" and n or 0, 60) do
        local nm = field(field(list, i), "name")
        if type(nm) == "string" then names[#names + 1] = nm end
      end
      emit("m6", "installed names (first 60) " .. table.concat(names, ","))
    end
    -- [GRA] 2026-12-12: exists() wants a ModId, not a string ("const ModId expected, got string"); the ids of
    -- the installed list (userdata) are the ones to hand back
    local any_id = list ~= nil and field(list, 1) or nil
    if any_id ~= nil then
      timed("rep:exists(first installed id)", function() return rep:exists(any_id) end)
      timed("rep:getModSource(first installed id)", function() return rep:getModSource(any_id) end)
      -- what a ModId is and how a string becomes one (the lobby's mod check asks by name): shape of the
      -- installed id, its readable fields, and the constructor candidates under api.type
      emit("m6", "modid shape " .. describe(any_id) .. " str=" .. tostring(any_id))
      for _, k in ipairs({ "name", "value", "id", "modId", "source" }) do
        local v = field(any_id, k)
        if v ~= nil then emit("m6", "modid." .. k .. "=" .. describe(v) .. " " .. tostring(v)) end
      end
    else
      emit("m6", "rep:exists skipped: no installed id to hand back")
    end
    local at = field(api, "type")
    for _, k in ipairs({ "ModId", "Mod", "ModInfo" }) do
      local ctor = field(at, k)
      emit("m6", "api.type." .. k .. " " .. describe(ctor))
    end
    local made = field(field(at, "ModId"), "new")
    if made ~= nil then
      local built = timed("api.type.ModId.new('mf3_menu_1')", function() return made("mf3_menu_1") end, true)
      if built ~= nil then
        timed("rep:exists(ModId.new('mf3_menu_1'))", function() return rep:exists(built) end, true)
      else
        local blank = timed("api.type.ModId.new()", function() return made() end, true)
        if blank ~= nil then
          timed("ModId.new().name = 'mf3_menu_1'", function() blank.name = "mf3_menu_1" return blank.name end, true)
          timed("rep:exists(ModId.new() with name)", function() return rep:exists(blank) end, true)
        end
      end
    end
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
    local rev = s and type(s.manifest) == "table" and s.manifest.rev or "-"
    local key = phase .. "|" .. tostring(s and #(s.players or {}) or 0) .. "|" .. tostring(ctl.load_state) .. "|" .. tostring(rev)
    if key ~= p.last_phase then
      p.last_phase = key
      local names = {}
      for _, pl in ipairs(s and s.players or {}) do
        names[#names + 1] = clean(pl.name) .. (pl.ready and "+" or "-") .. (pl.loaded and "L" or "")
      end
      emit("lobby", sfmt("snapshot phase=%s role=%s players=%s load=%s page=%s rev=%s", phase, tostring(s and s.role), table.concat(names, ","), tostring(ctl.load_state), tostring(ctl.page), tostring(rev)))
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
  -- Lists the saves and selects `name`; false when it is not listed (the run has failed then).
  local function select_listed(name)
    local names = {}
    for i, s in ipairs(ctl.saves) do if i <= 8 then names[#names + 1] = clean(s.name) end end
    emit("lobby", sfmt("saves listed=%d first=%s message=%s", #ctl.saves, table.concat(names, "|"), tostring(ctl.message)))
    local index
    for i, s in ipairs(ctl.saves) do if s.name == name then index = i break end end
    if not index then fail("save_not_listed " .. tostring(name)) return false end
    ctl:act("select_save", index)
    return true
  end

  -- The save info and the manifest of the selected save: true once the check passed, nil while it runs.
  local function host_check_done()
    local c = ctl.host_check
    if c and not c.pending then
      if c.ok then
        local manifest = c.manifest or {}
        local hub_n = 0
        for _, m in ipairs(manifest.mods or {}) do
          if type(m) == "table" and m.kind == "modhub" then hub_n = hub_n + 1 end
        end
        emit("lobby", sfmt("host check ok mods=%s dlcs=%s modhub=%d", tostring(manifest.mods and #manifest.mods or "-"), tostring(manifest.dlcs and #manifest.dlcs or "-"), hub_n))
        return true
      end
      fail(sfmt("host_check code=%s detail=%s", tostring(c.code), clean(c.detail or "-")))
      return false
    end
    if waiting_too_long() then fail("host_check_pending_timeout") return false end
    return nil
  end

  function stages.go_host()
    ctl:act("go_host")
    set_form()
    if select_listed(settings.save) then go("check") end
  end

  function stages.check()
    if host_check_done() then go("host") end
  end

  function stages.host()
    local ok, err = ctl:host()
    if not ok then return fail(sfmt("host err=%s message=%s", tostring(err), tostring(ctl.message))) end
    go("wait_players")
  end

  local function manifest_rev()
    local s = ctl.snapshot
    return s and type(s.manifest) == "table" and s.manifest.rev or nil
  end

  function stages.wait_players()
    -- After a save change the snapshot can still show the old revision with the old ready marks,
    -- which the host then resets; a start requested from it is refused with not_ready.
    if p.rev_before ~= nil then
      local rev = manifest_rev()
      if rev == nil or rev == p.rev_before then
        if waiting_too_long() then fail("save_revision_timeout") end
        return
      end
    end
    if ctl:can_start() then
      if settings.kick and not p.kicked then return go("kick") end
      if settings.save2 and not p.changed then return go("change_save") end
      if settings.stop_at_ready then return finish("lobby ready, start skipped") end
      return go("start")
    end
    if waiting_too_long() then fail("no_ready_player_timeout") end
  end

  local function lobby_players()
    local s = ctl.snapshot
    return s and s.players or {}
  end

  local function ready_marks()
    local marks = {}
    for _, pl in ipairs(lobby_players()) do marks[#marks + 1] = clean(pl.name) .. (pl.ready and "+" or "-") end
    return table.concat(marks, ",")
  end

  -- lobby.kick (D-130): the player named by MF3_AUTO_MENU_KICK, by the id the host's snapshot gives it
  function stages.kick()
    local target
    for _, pl in ipairs(lobby_players()) do
      if not pl.self and pl.name == settings.kick then target = pl break end
    end
    if not target then return fail("kick_no_player " .. clean(settings.kick)) end
    if type(target.id) ~= "number" then return fail("kick_no_id " .. clean(settings.kick)) end
    if not ctl:kick(target.id) then return fail("kick err message=" .. tostring(ctl.message)) end
    p.kicked, p.kick_id = true, target.id
    emit("lobby", sfmt("kick sent player=%s id=%d", clean(target.name), target.id))
    go("wait_gone")
  end

  function stages.wait_gone()
    for _, pl in ipairs(lobby_players()) do
      if pl.id == p.kick_id then
        if waiting_too_long() then fail("kicked_player_still_listed") end
        return
      end
    end
    emit("lobby", sfmt("kick done: player %s is no longer listed after %.1f s, players=%d", clean(settings.kick), elapsed() - p.t_stage, #lobby_players()))
    go("wait_players")
  end

  -- lobby.change_save (D-131): the same host page, the save of MF3_AUTO_MENU_SAVE2, its own check
  function stages.change_save()
    local ok, err = ctl:begin_change_save()
    if not ok then return fail("change_save err=" .. tostring(err)) end
    if select_listed(settings.save2) then go("check_save2") end
  end

  function stages.check_save2()
    if not host_check_done() then return end
    local rev_before = manifest_rev()
    local ok, err = ctl:host()
    if not ok then return fail(sfmt("change_save host err=%s message=%s", tostring(err), tostring(ctl.message))) end
    p.changed, p.rev_before = true, rev_before
    local s = ctl.snapshot
    emit("lobby", sfmt("save changed to %s rev=%s players=%s", clean(settings.save2), tostring(s and type(s.manifest) == "table" and s.manifest.rev or "-"), ready_marks()))
    go("wait_players")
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
      if d.ready and settings.drop and not p.drop_done and not p.drop then return go("drop") end
      if not d.ready and #(d.downloadable or {}) > 0 and settings.download then return go("download") end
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
      local s = ctl.snapshot
      p.ready_rev = s and type(s.manifest) == "table" and s.manifest.rev or nil
      p.ready_count = (p.ready_count or 0) + 1
      emit("lobby", sfmt("ready sent rev=%s count=%d", tostring(p.ready_rev or "-"), p.ready_count))
      if settings.stop_at_ready then return finish("lobby ready, world skipped") end
      return go("loading")
    end
    if waiting_too_long() then fail("cannot_ready") end
  end

  -- mod download (D-152) -----------------------------------------------------------------------------
  -- The Mod Hub mod the script makes missing: the named one, or the smallest of the host's manifest that is
  -- installed here (`size` is the package size the host measured).
  local function pick_drop()
    local manifest = ctl.snapshot and ctl.snapshot.manifest
    local lp = ctl.deps.lp
    local best, best_size
    for _, m in ipairs(manifest and manifest.mods or {}) do
      if m.kind == "modhub" and m.modhub_mod_id and m.modhub_mod_id ~= "" and lp.exists(m.mod_id)
          and (settings.drop == "smallest" or settings.drop == m.mod_id) then
        local size = tonumber(m.size) or math.huge
        if best == nil or size < best_size then best, best_size = m, size end
      end
    end
    return best
  end

  -- Brings the dropped mod back when the script ends without having downloaded it again.
  local function restore_drop()
    local d = p.drop
    if not d or d.restored or settings.drop_mode ~= "unsubscribe" or not d.removed then return end
    d.restored = true
    local lp = ctl.deps.lp
    local present = false
    for _, name in ipairs(lp.installed and lp.installed() or {}) do
      if name == d.id then present = true end
    end
    if present then return end
    emit("lobby", sfmt("restore: %s is not installed, subscribing again", d.id))
    ctl.deps.hub.subscribe(d.hub_id, function(ok, reason)
      emit("lobby", sfmt("restore: subscribe %s ok=%s reason=%s", d.id, tostring(ok), clean(reason or "-")))
    end)
  end
  local plain_fail, plain_finish = fail, finish
  fail = function(reason) restore_drop() return plain_fail(reason) end
  finish = function(text) restore_drop() return plain_finish(text) end

  -- "hide" mode: the mod stays installed, ModRep is not asked about it until the subscribe call returns
  local function hide_mod(id)
    local lp, hub = ctl.deps.lp, ctl.deps.hub
    local hidden = { [id] = true }
    local exists, source, hash = lp.exists, lp.source, lp.content_hash
    lp.exists = function(name) if hidden[name] then return false end return exists(name) end
    lp.source = function(name) if hidden[name] then return nil end return source(name) end
    lp.content_hash = function(name) if hidden[name] then return nil end return hash(name) end
    local subscribe = hub.subscribe
    hub.subscribe = function(hub_id, cb)
      return subscribe(hub_id, function(ok, reason)
        if ok then hidden[id] = nil end
        return cb(ok, reason)
      end)
    end
  end

  function stages.drop()
    local lp, hub = ctl.deps.lp, ctl.deps.hub
    local d = p.drop
    if not d then
      local m = pick_drop()
      if not m then return fail("drop_no_candidate " .. tostring(settings.drop)) end
      d = { id = m.mod_id, hub_id = m.modhub_mod_id, t0 = elapsed(), mode = settings.drop_mode }
      p.drop = d
      emit("lobby", sfmt("drop mod=%s hub_id=%s size=%s mode=%s", d.id, d.hub_id, tostring(m.size), d.mode))
      emit("lobby", "drop modhub logged_in=" .. tostring(hub.logged_in()) .. " management: " .. tostring(hub.management and hub.management() or "-"))
      if d.mode == "hide" then
        hide_mod(d.id)
        d.removed = true
        emit("lobby", "drop hidden from the mod check")
        ctl:act("recheck")
        return go("wait_missing")
      end
      hub.unsubscribe(d.hub_id, function(ok, reason)
        d.unsub_done, d.unsub_ok = true, ok
        emit("lobby", sfmt("drop unsubscribe ok=%s reason=%s after %.1f s", tostring(ok), clean(reason or "-"), elapsed() - d.t0))
      end)
      return
    end
    if d.unsub_done and not d.unsub_ok then return fail("drop_unsubscribe_failed") end
    -- the engine lists the mod until the mods are refreshed
    if elapsed() >= (d.next_refresh or 0) and (d.unsub_done or elapsed() - d.t0 > 5) then
      d.next_refresh = elapsed() + 10
      hub.refresh()
      emit("lobby", "drop install state=" .. tostring(hub.install_state(d.hub_id)) .. " refreshMods called")
    end
    local present = false
    for _, name in ipairs(lp.installed and lp.installed() or {}) do
      if name == d.id then present = true end
    end
    if not present then
      d.removed = true
      emit("lobby", sfmt("drop done: %s is no longer installed after %.1f s", d.id, elapsed() - d.t0))
      ctl:act("recheck")
      return go("wait_missing")
    end
    if elapsed() - d.t0 > settings.timeout then
      d.removed = true -- may be half removed: restore looks at the installed list
      fail("drop_still_installed " .. d.id)
    end
  end

  function stages.wait_missing()
    local d = ctl.diff
    if not d or d.pending then
      if waiting_too_long() then fail("diff_after_drop_pending_timeout") end
      return
    end
    local codes = {}
    for _, e in ipairs(d.errors or {}) do codes[#codes + 1] = tostring(e.code) end
    emit("lobby", sfmt("diff after drop ready=%s errors=%s downloadable=%d", tostring(d.ready), #codes > 0 and table.concat(codes, ",") or "-", #(d.downloadable or {})))
    if #(d.downloadable or {}) == 0 then return fail("drop_not_seen_as_missing") end
    if not settings.download then return fail("download_not_allowed (MF3_AUTO_MENU_DOWNLOAD is not 1)") end
    go("download")
  end

  function stages.download()
    if not p.dl_started then
      p.dl_started = true
      local d = ctl.diff
      ctl:act("download")
      emit("lobby", sfmt("download requested downloadable=%d downloader=%s", #(d and d.downloadable or {}), ctl.downloader and ctl.downloader.state or "none"))
    end
    local dl = ctl.downloader
    if not dl then return fail("download_no_downloader") end
    local sum = ctl.download_summary or dl:summary()
    local key = sum.state .. "|" .. sum.done .. "|" .. tostring(sum.active)
    if key ~= p.dl_key then
      p.dl_key = key
      emit("lobby", sfmt("download state=%s done=%d/%d active=%s hub: %s", sum.state, sum.done, sum.total, tostring(sum.active),
        tostring(ctl.deps.hub.management and ctl.deps.hub.management() or "-")))
    end
    if dl.state == "failed" then
      local errs = {}
      for _, e in ipairs(sum.errors or {}) do errs[#errs + 1] = tostring(e.code) .. (e.detail and (":" .. clean(e.detail)) or "") end
      return fail("download_failed " .. table.concat(errs, ","))
    elseif dl.state == "restart_required" then
      return fail("download_restart_required")
    elseif dl.state == "done" then
      local d = ctl.diff
      if d and not d.pending then
        local codes = {}
        for _, e in ipairs(d.errors or {}) do codes[#codes + 1] = tostring(e.code) end
        emit("lobby", sfmt("download done ready=%s errors=%s after %.1f s", tostring(d.ready), #codes > 0 and table.concat(codes, ",") or "-", elapsed() - p.t_stage))
        if not d.ready then return fail("diff_after_download " .. table.concat(codes, ",")) end
        p.drop_done = true
        return go("ready")
      end
    end
    if elapsed() - p.t_stage > settings.timeout * 4 then fail("download_timeout") end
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

  -- join: the host removed this player (D-130) or selected another save (D-131) while it waited for the start.
  -- Returns true when the stage changed.
  local JOINED_STAGES = { wait_diff = true, wait_save = true, ready = true, loading = true }
  local function join_events()
    if settings.role ~= "join" or not p.joined or not JOINED_STAGES[p.stage] then return false end
    if not ctl.in_session and ctl.load_state ~= "released" then
      local msg = tostring(ctl.message or "")
      if not msg:find("removed you", 1, true) then return false end
      emit("lobby", sfmt("removed by the host message=%s", clean(msg)))
      if not settings.rejoin or p.rejoined then fail("removed_by_host") return true end
      p.rejoined, p.joined, p.join_t0, p.join_attempts, p.next_join, p.ready_rev = true, false, nil, 0, nil, nil
      ctl:act("go_join")
      set_form()
      go("join")
      return true
    end
    local s = ctl.snapshot
    local rev = s and type(s.manifest) == "table" and s.manifest.rev or nil
    if p.ready_rev ~= nil and rev ~= nil and rev ~= p.ready_rev and not s.start_requested and ctl.load_state == "idle" then
      emit("lobby", sfmt("host changed the save rev=%s->%s self_ready=%s", tostring(p.ready_rev), tostring(rev), tostring(ctl.self_ready and ctl:self_ready() or "-")))
      p.ready_rev = nil
      go("wait_diff")
      return true
    end
    return false
  end

  function p.tick()
    if p.done then return end
    p.ticks = p.ticks + 1
    local ok, err = pcall(note_snapshot)
    if not ok then emit("lobby", "note error " .. tostring(err)) end
    local jok, jerr = pcall(join_events)
    if not jok then fail("error " .. clean(jerr)) return end
    if p.done then return end
    local fn = stages[p.stage]
    if not fn then return fail("unknown_stage " .. tostring(p.stage)) end
    local sok, serr = pcall(fn)
    if not sok then fail("error " .. clean(serr)) end
  end

  emit("lobby", sfmt("autoplay role=%s save=%s timeout=%d%s%s%s", settings.role, tostring(settings.save), settings.timeout,
    settings.kick and (" kick=" .. clean(settings.kick)) or "", settings.save2 and (" save2=" .. clean(settings.save2)) or "",
    settings.rejoin and " rejoin=1" or ""))
  return p
end


-- M8 in the menu state ------------------------------------------------------------------------------------
-- [GRA] 2026-12-12: the --script driver is not stepped while a world loads, so it cannot see the start
-- barrier or press Start (the run stalled at progress 0.79). The menu's own page steps the controller on a
-- timer through the ProgressPage as well, so the barrier is driven from here: setWaitForStartReadyGame,
-- loadGame, wait for `isWaitForStartReadyGame() and progress >= 1`, hold, startReadyGame. The driver
-- afterwards sees the world run (it is stepped again once the simulation runs).
-- deps: { app, saves (find(name) -> ref), log, clock }
function M.m8_player(settings, deps)
  local emit = emitter(deps)
  local clock = deps.clock or function() return 0 end
  local app = deps.app
  local p = { stage = "wait", ticks = 0, done = false, failed = false }
  local c0 = clock()
  local function elapsed() return math.max(clock() - c0, p.ticks * STEP_S) end
  local function fail(reason)
    if p.done then return end
    p.failed, p.done = true, true
    emit("m8", "FAIL stage=" .. p.stage .. " reason=" .. clean(reason))
  end
  local function member(name)
    return field(app, name)
  end
  local function read(fn)
    local ok, v = pcall(fn)
    if ok then return v end
    return nil
  end

  local function begin_load()
    emit("m8", sfmt("api setWait=%s isWait=%s startReady=%s progressMonitor=%s", type(member("setWaitForStartReadyGame")),
      type(member("isWaitForStartReadyGame")), type(member("startReadyGame")), type(member("getProgressMonitor"))))
    local ref = deps.saves and deps.saves.find and deps.saves.find(settings.save)
    if ref == nil then return fail("save_not_found " .. tostring(settings.save)) end
    local ok, err = pcall(function()
      app.setWaitForStartReadyGame()
      app.loadGame(ref, false)
    end)
    emit("m8", sfmt("load ok=%s err=%s", tostring(ok), ok and "-" or tostring(err)))
    if not ok then return fail("load_failed") end
    p.stage, p.t0 = "load", elapsed()
    -- [GRA] 2026-12-12: once the world waits for the start the page's step timer stops, but a click on the
    -- game's Start button still runs Lua. The click (the runner injects one) is therefore the moment that
    -- logs the barrier and the start when the tick cannot.
    p.orig_start = member("startReadyGame")
    if p.orig_start ~= nil then
      pcall(function()
        app.startReadyGame = function(...)
          if p.done then return p.orig_start(...) end
          if not p.t_barrier then
            p.stage, p.t_barrier = "hold", elapsed()
            emit("m8", sfmt("barrier t_load=%.1f via=click", p.t_barrier - p.t0))
          end
          local sok, serr = pcall(p.orig_start, ...)
          emit("m8", sfmt("start ok=%s err=%s via=click", tostring(sok), sok and "-" or tostring(serr)))
          p.done, p.failed = true, not sok
        end
      end)
    end
  end

  function p.tick()
    if p.done then return end
    p.ticks = p.ticks + 1
    if p.stage == "wait" then
      if p.ticks >= 8 then begin_load() end -- let the menu settle first
      return
    end
    local progress = read(function() return app.getProgressMonitor():getProgress() end)
    local waiting = read(function() return app.isWaitForStartReadyGame() end)
    local key = tostring(progress) .. "|" .. tostring(waiting)
    if key ~= p.last_key and (not p.last_log or elapsed() - p.last_log >= 1) then
      p.last_key, p.last_log = key, elapsed()
      emit("m8", sfmt("progress progress=%s waitStart=%s", tostring(progress), tostring(waiting)))
    end
    if p.ticks % 20 == 0 then
      emit("m8", sfmt("alive tick=%d stage=%s progress=%s waitStart=%s", p.ticks, p.stage, tostring(progress), tostring(waiting)))
    end
    if p.stage == "load" then
      if waiting == true and (tonumber(progress) or 0) >= 1 then
        p.stage, p.t_barrier = "hold", elapsed()
        emit("m8", sfmt("barrier t_load=%.1f", p.t_barrier - p.t0))
      elseif elapsed() - p.t0 > settings.timeout then
        fail("timeout_waiting_for_barrier")
      end
      return
    end
    if p.stage == "hold" and elapsed() - p.t_barrier >= 3 then
      local ok, err = pcall(function() (p.orig_start or app.startReadyGame)() end)
      emit("m8", sfmt("start ok=%s err=%s", tostring(ok), ok and "-" or tostring(err)))
      p.done, p.failed = true, not ok
    end
  end
  return p
end

return M
