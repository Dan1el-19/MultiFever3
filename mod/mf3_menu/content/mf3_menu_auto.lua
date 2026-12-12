-- mf3_menu_auto: automation agent of the main-menu tile (D-145). It lets tools/mf3_auto.ps1 drive the
-- lobby and the menu probes M5-M8 without clicks: the test driver (`--script` state) queues one text line
-- per job in the bridge's menu job queue (`cmd.auto_put_mjob`); this agent, in the menu Lua state, takes
-- it (`cmd.auto_take_mjob`), runs it and answers with one result line (`cmd.auto_put_res`), which the
-- driver logs as JOBRES. Each result is also written to bridge.log (`auto.log:`), tagged with the pid.
--
-- Off unless the bridge answers `cmd.auto_enabled` with OK:1 (config `auto_jobs=1`, with `lua_bridge=1`):
-- the agent asks once and stays idle otherwise. It never throws, owns no globals and needs a step: pump()
-- runs from the lobby controller's step, which the page recipes call (so a page that is never drawn
-- leaves the agent silent, which is itself a finding of probe M5).
--
-- Lobby jobs act through the controller's own entry points (ctl:act, the same dispatch the page's buttons
-- use), so everything but the drawing is exercised. Probe jobs read the menu state's API; none subscribes
-- to Mod Hub, changes a setting or writes a file.
--
-- Job line:    <id> <op> key=value ...   values have no spaces; %XX escapes (%20 for a space)
-- Result line: id=<id> op=<op> status=<ok|fail|unsupported> key=value ... (values: no spaces, `_` instead)
--
-- Ops: hello, state, act, wait, host, join, ready, start, kick, change_save, fetch_save, leave,
--      probe_modhub (M6, read-only), probe_saves (M7), probe_load (M8).
--
-- Install-time probes (no page step needed; called by mf3_menu.install): log_ui_diag (every check of the
-- UI adapter when it does not resolve) and probe_m5 (the UI framework probe, MF3_AUTO_MENU_PROBES=m5).

local M = {}
M.__index = M

local pcall, type, tostring, tonumber, pairs, ipairs = pcall, type, tostring, tonumber, pairs, ipairs
-- [GRA] 2026-12-12 (PR 117 run of M_ui_probe): the menu state has no `rawget` and no `rawset`. They are read
-- under pcall (a strict global table would raise), and the probe loader falls back to plain indexing.
local rawget_fn, rawset_fn
do
  local ok, v = pcall(function() return rawget end)
  if ok and type(v) == "function" then rawget_fn = v end
  ok, v = pcall(function() return rawset end)
  if ok and type(v) == "function" then rawset_fn = v end
end
local fmt = string.format

M.POLL_S = 0.2
M.DEFAULT_TIMEOUT_S = 120
M.FALLBACK_STEPS_PER_S = 4 -- steps per second of the page timer (mf3_menu_ui_game REFRESH_S = 0.25) when the clock stands still
M.MAX_VALUE = 160

local function safe(obj, key)
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function resolve(root, path)
  local node = root
  for key in tostring(path):gmatch("[^.]+") do
    node = safe(node, key)
    if node == nil then return nil end
  end
  return node
end

local function callable(x)
  local t = type(x)
  if t == "function" then return true end
  if t ~= "table" and t ~= "userdata" then return false end
  local ok, mt = pcall(getmetatable, x)
  return ok and type(mt) == "table" and mt.__call ~= nil
end

-- A value for a result line: no spaces or '=', printable ASCII, bounded.
local function clean(v)
  local s = tostring(v)
  s = s:gsub("[%s=]", "_"):gsub("[^%w%p]", "?")
  if #s > M.MAX_VALUE then s = s:sub(1, M.MAX_VALUE) end
  if s == "" then s = "-" end
  return s
end
M.clean = clean

local function unescape(s)
  return (s:gsub("%%(%x%x)", function(h) return string.char(tonumber(h, 16)) end))
end

-- "<id> <op> k=v k=v" -> id, op, args (nil when the line has no id or op)
function M.parse(line)
  if type(line) ~= "string" then return nil end
  local id, op, rest = line:match("^(%S+)%s+(%S+)%s*(.*)$")
  if not id then return nil end
  local args = {}
  for k, v in rest:gmatch("([%w_]+)=(%S*)") do args[k] = unescape(v) end
  return id, op, args
end

local function count(t)
  local n = 0
  for _ in pairs(t or {}) do n = n + 1 end
  return n
end

-- deps: transport(body) -> reply, clock() -> s, ctl (lobby controller), app, api, saves (ports.saves),
--       report (the install report, read at hello time), waiter (mf3_menu_async instance, optional),
--       log(msg) optional (stdout fallback)
function M.new(deps)
  local self = setmetatable({ deps = deps, enabled = false, steps = 0, current = nil, last_poll = nil,
    clock_seen = nil, clock_still = 0, done = 0 }, M)
  local reply = self:_ipc("cmd.auto_enabled")
  self.enabled = reply == "OK:1"
  if self.enabled then self:_log("menu_auto armed") end
  return self
end

function M:_ipc(body)
  local tx = self.deps.transport
  if type(tx) ~= "function" then return nil end
  local ok, reply = pcall(tx, body)
  if not ok then return nil end
  return reply
end

function M:_log(msg)
  if self:_ipc("auto.log:" .. msg) == nil and self.deps.log then pcall(self.deps.log, "MF3MENU " .. msg) end
end

-- Seconds since the agent started; falls back to counted steps when the clock stands still.
function M:now()
  local c = 0
  if self.deps.clock then
    local ok, v = pcall(self.deps.clock)
    if ok and type(v) == "number" then c = v end
  end
  if self.clock_seen == c then
    self.clock_still = self.clock_still + 1
  else
    self.clock_seen, self.clock_still = c, 0
  end
  if self.clock_still > 3 * M.FALLBACK_STEPS_PER_S then
    self.frozen_base = self.frozen_base or c
    self.frozen_steps = (self.frozen_steps or 0) + 1
    return self.frozen_base + self.frozen_steps / M.FALLBACK_STEPS_PER_S
  end
  if self.frozen_steps then -- the clock moves again: keep the time monotonic
    local fb = self.frozen_base + self.frozen_steps / M.FALLBACK_STEPS_PER_S
    if c < fb then return fb end
  end
  return c
end

function M:_answer(job, status, fields)
  local parts = { "id=" .. clean(job.id), "op=" .. clean(job.op), "status=" .. status }
  local keys = {}
  for k in pairs(fields or {}) do keys[#keys + 1] = k end
  table.sort(keys)
  for _, k in ipairs(keys) do parts[#parts + 1] = k .. "=" .. clean(fields[k]) end
  local line = table.concat(parts, " ")
  self:_ipc("cmd.auto_put_res:" .. line)
  self:_log("menu_auto res " .. line)
  self.done = self.done + 1
end

-- Called once per controller step.
function M:pump()
  self.steps = self.steps + 1
  if not self.enabled then return end
  local now = self:now()
  if self.current then
    self:_run(self.current, now)
    return
  end
  if self.last_poll and now - self.last_poll < M.POLL_S then return end
  self.last_poll = now
  local reply = self:_ipc("cmd.auto_take_mjob")
  if type(reply) ~= "string" or reply:sub(1, 4) ~= "JOB:" then return end
  local id, op, args = M.parse(reply:sub(5))
  if not id then
    self:_log("menu_auto bad job " .. clean(reply))
    return
  end
  local job = { id = id, op = op, args = args, t0 = now, s = {} }
  self:_log("menu_auto job " .. clean(id) .. " " .. clean(op))
  self.current = job
  self:_run(job, now)
end

function M:_run(job, now)
  local handler = M.ops[job.op]
  local status, fields
  if handler == nil then
    status, fields = "unsupported", { why = "unknown_op" }
  else
    local ok, st, fl = pcall(handler, self, job, now)
    if not ok then
      status, fields = "fail", { why = "error", err = st }
    else
      status, fields = st, fl
    end
  end
  if status == "wait" then
    local limit = tonumber(job.args.timeout) or M.DEFAULT_TIMEOUT_S
    if now - job.t0 <= limit then return end
    status = "fail"
    fields = fields or {}
    fields.why = fields.why or "timeout"
    for k, v in pairs(self:summary()) do if fields[k] == nil then fields[k] = v end end
  end
  self.current = nil
  self:_answer(job, status, fields)
end

-- State summary -----------------------------------------------------------------------------------

function M:summary()
  local ctl = self.deps.ctl
  local out = { agent_steps = self.steps }
  if ctl == nil then
    out.ctl = "none"
    return out
  end
  local snap = ctl.snapshot or {}
  local players = snap.players or {}
  local names, ready, loaded = {}, 0, 0
  for _, p in ipairs(players) do
    names[#names + 1] = tostring(p.name) .. (p.self and "*" or "")
    if p.ready then ready = ready + 1 end
    if p.loaded then loaded = loaded + 1 end
  end
  out.page = ctl.page
  out.session = ctl.in_session and 1 or 0
  out.phase = snap.phase or "none"
  out.role = snap.role or "none"
  out.players = #players
  out.names = #names > 0 and table.concat(names, ",") or "-"
  out.ready = ready
  out.loaded = loaded
  out.self_ready = ctl.self_ready and (ctl:self_ready() and 1 or 0) or 0
  local save = type(snap.save) == "table" and snap.save or {}
  out.save = save.name or "-"
  out.save_match = save.match or "-"
  out.transfer = type(save.transfer) == "table" and (save.transfer.state or "-") or "-"
  out.stored = save.stored or "-"
  out.changing = save.changing and 1 or 0
  out.manifest_rev = type(snap.manifest) == "table" and snap.manifest.rev or "-"
  local diff = ctl.diff
  out.diff = diff == nil and "none" or (diff.pending and "pending" or (diff.ready and "ready" or "blocked"))
  if diff and type(diff.errors) == "table" and #diff.errors > 0 then
    local codes = {}
    for i, e in ipairs(diff.errors) do codes[i] = tostring(e.code) end
    out.diff_errors = table.concat(codes, ",")
  end
  out.load = ctl.load_state
  out.start_requested = snap.start_requested and 1 or 0
  out.session_start = snap.session_start and 1 or 0
  out.can_host = ctl.can_host and (ctl:can_host() and 1 or 0) or 0
  out.can_ready = ctl.can_ready and (ctl:can_ready() and 1 or 0) or 0
  out.can_start = ctl.can_start and (ctl:can_start() and 1 or 0) or 0
  local hc = ctl.host_check
  out.host_check = hc == nil and "none" or (hc.pending and "pending" or (hc.ok and "ok" or tostring(hc.code)))
  if type(snap.error) == "table" then out.error = tostring(snap.error.code) .. ":" .. tostring(snap.error.detail) end
  if ctl.message then out.msg = ctl.message end
  if ctl.bridge_error then out.bridge_error = ctl.bridge_error end
  return out
end

local function matches(sum, args)
  local missing = {}
  for k, want in pairs(args) do
    if k ~= "timeout" then
      local have = sum[k]
      local num_min = want:match("^>=(%-?%d+)$")
      local ok
      if num_min then
        ok = tonumber(have) ~= nil and tonumber(have) >= tonumber(num_min)
      else
        ok = tostring(have) == want
      end
      if not ok then missing[#missing + 1] = k end
    end
  end
  return #missing == 0, missing
end

-- Helpers for the lobby jobs ----------------------------------------------------------------------

local function save_index(ctl, name)
  for i, s in ipairs(ctl.saves or {}) do
    if s.name == name then return i end
  end
  return nil
end

-- Selects the save by name and waits for the host check; returns status for the caller's state machine.
local function select_and_check(ctl, s, name)
  if not s.selected then
    local i = save_index(ctl, name)
    if i == nil then
      -- autosaves are hidden by default
      if not ctl.options.show_auto then
        ctl:act("toggle_show_auto")
        i = save_index(ctl, name)
      end
      if i == nil then return "fail", { why = "save_not_found", save = name, saves = #(ctl.saves or {}) } end
    end
    ctl:act("select_save", i)
    s.selected = true
  end
  local hc = ctl.host_check
  if hc == nil or hc.pending then return "wait", { why = "host_check_pending" } end
  if not hc.ok then return "fail", { why = "host_check_" .. tostring(hc.code), detail = hc.detail or "-" } end
  return "checked"
end

M.ops = {}
local ops = M.ops

function ops.hello(self)
  local r = self.deps.report or {}
  local page = type(r.page) == "table" and r.page or {}
  return "ok", {
    install = r.ok and "ok" or "pending", stage = r.stage or "-", reason = r.reason or "-",
    ui_reason = r.ui_reason or "-", kit_reason = r.kit_reason or "-", compat_reason = r.compat_reason or "-",
    page_ok = page.ok and 1 or 0, installed = type(page.installed) == "table" and table.concat(page.installed, ",") or "-",
    async = self.deps.waiter and (self.deps.waiter.shape or "unused") or "external",
    page = self.deps.ctl and self.deps.ctl.page or "-", agent_steps = self.steps,
  }
end

function ops.state(self)
  return "ok", self:summary()
end

-- act id=<action> [arg=<value>] [name=<field> value=<v> for set_field]
function ops.act(self, job)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  local a = job.args
  local arg = a.arg
  if arg ~= nil and tonumber(arg) ~= nil then arg = tonumber(arg) end
  if a.id == "set_field" then arg = { name = a.name, value = a.value } end
  local ok, err = ctl:act(a.id, arg)
  local fields = self:summary()
  if not ok then
    fields.why = err or "act_failed"
    return "fail", fields
  end
  return "ok", fields
end

-- wait key=value ... [timeout=s]: until the summary matches every key (value or >=N)
function ops.wait(self, job)
  local sum = self:summary()
  local ok, missing = matches(sum, job.args)
  if ok then return "ok", sum end
  sum.why = "waiting_for_" .. table.concat(missing, ",")
  return "wait", sum
end

-- host save=<name> [player=<name>] [port=<n>]
function ops.host(self, job)
  local ctl, a, s = self.deps.ctl, job.args, job.s
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  if not a.save or a.save == "" then return "fail", { why = "no_save_arg" } end
  if not s.opened then
    if a.player then ctl.form.name = a.player end
    if a.port then ctl.form.port = tonumber(a.port) or ctl.form.port end
    ctl:act("open")
    ctl:act("go_host")
    s.opened = true
  end
  local st, fl = select_and_check(ctl, s, a.save)
  if st ~= "checked" then return st, fl end
  local ok, err = ctl:host()
  local fields = self:summary()
  if not ok then
    fields.why = "host_" .. tostring(err)
    return "fail", fields
  end
  return "ok", fields
end

-- join address=<ip> [port=<n>] [player=<name>] [retry_s=2]: retried until the host answers or the timeout
function ops.join(self, job, now)
  local ctl, a, s = self.deps.ctl, job.args, job.s
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  if not s.opened then
    if a.player then ctl.form.name = a.player end
    ctl.form.address = a.address or "127.0.0.1"
    if a.port then ctl.form.port = tonumber(a.port) or ctl.form.port end
    ctl:act("open")
    ctl:act("go_join")
    s.opened, s.tries = true, 0
  end
  local every = tonumber(a.retry_s) or 2
  if s.last and now - s.last < every then return "wait", { why = "retry_pause", tries = s.tries } end
  s.last, s.tries = now, s.tries + 1
  local ok, err = ctl:join()
  if ok then
    local fields = self:summary()
    fields.tries = s.tries
    return "ok", fields
  end
  if ctl.page ~= "join" then ctl:act("go_join") end
  return "wait", { why = "join_" .. tostring(err), tries = s.tries, msg = ctl.message or "-" }
end

-- ready [value=0]: waits until the join may be ready (mods checked, save matching), then marks it
function ops.ready(self, job)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  if job.args.value == "0" then
    ctl:act("unready")
    return "ok", self:summary()
  end
  if not ctl:can_ready() then
    local sum = self:summary()
    sum.why = "cannot_ready_yet"
    return "wait", sum
  end
  ctl:act("ready")
  return "ok", self:summary()
end

-- start: waits until every other player is ready, then starts (host)
function ops.start(self)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  if not ctl:can_start() then
    local sum = self:summary()
    sum.why = "cannot_start_yet"
    return "wait", sum
  end
  local ok, err = ctl:start()
  local fields = self:summary()
  if not ok then
    fields.why = "start_" .. tostring(err)
    return "fail", fields
  end
  return "ok", fields
end

-- kick player=<name> (host): the first other player of that name; any other player without a name
function ops.kick(self, job)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  local target
  for _, p in ipairs(ctl.snapshot and ctl.snapshot.players or {}) do
    if not p.self and (job.args.player == nil or p.name == job.args.player) then
      target = p
      break
    end
  end
  if target == nil then
    local sum = self:summary()
    sum.why = "player_not_found"
    return "wait", sum
  end
  if type(target.id) ~= "number" then return "fail", { why = "player_without_id" } end
  local ok, err = ctl:kick(target.id)
  local fields = self:summary()
  fields.kicked = target.name
  if not ok then
    fields.why = "kick_" .. tostring(err)
    return "fail", fields
  end
  return "ok", fields
end

-- change_save save=<name> (host, open lobby)
function ops.change_save(self, job)
  local ctl, a, s = self.deps.ctl, job.args, job.s
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  if not a.save or a.save == "" then return "fail", { why = "no_save_arg" } end
  if not s.begun then
    local ok, err = ctl:begin_change_save()
    if not ok then return "fail", { why = "change_" .. tostring(err) } end
    s.begun = true
  end
  local st, fl = select_and_check(ctl, s, a.save)
  if st ~= "checked" then return st, fl end
  local ok, err = ctl:host()
  local fields = self:summary()
  if not ok then
    fields.why = "change_save_" .. tostring(err)
    return "fail", fields
  end
  return "ok", fields
end

function ops.fetch_save(self)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  ctl:act("fetch_save")
  return "ok", self:summary()
end

function ops.leave(self)
  local ctl = self.deps.ctl
  if ctl == nil then return "unsupported", { why = "no_controller" } end
  ctl:act("leave")
  return "ok", self:summary()
end

-- Probes ------------------------------------------------------------------------------------------

local function timed(self, fn, ...)
  local t0 = self:now()
  local ok, v = pcall(fn, ...)
  return ok, v, self:now() - t0
end

local function ms(dt)
  return fmt("%d", (dt or 0) * 1000)
end

local function list_len(list)
  if list == nil then return nil end
  local ok, n = pcall(function() return list.n or #list end)
  if ok and type(n) == "number" then return n end
  return nil
end

local function id_name(v)
  if type(v) == "string" then return v end
  local n = safe(v, "name") or safe(v, "modId") or safe(v, "id")
  if type(n) == "string" then return n end
  return nil
end

-- M6: probe_modhub [known=<mod id>] [unknown=1]. Read-only: no subscription, no refresh.
-- `unknown=1` also asks ModRep:exists for an id that is not installed, which is where the menu_tile.md M6
-- note expects a possible ModRep.cpp:338 assertion: only on request.
function ops.probe_modhub(self, job)
  local api, app, a = self.deps.api, self.deps.app, job.args
  local f = {}
  local mh = safe(api, "modhub")
  f.modhub = type(mh)
  if mh ~= nil then
    local fn = safe(mh, "getBackendIdForSource")
    local ok, be, dt = timed(self, function() return fn("mod.io") end)
    f.backend = ok and tostring(be) or ("error:" .. tostring(be))
    f.backend_ms = ms(dt)
    local okI, init = pcall(function() return safe(mh, "isInitialized")(be) end)
    f.initialized = okI and tostring(init) or "error"
    local okU, info = pcall(function() return safe(mh, "getUserInfo")(be) end)
    f.user_info = okU and (info == nil and "nil" or type(info)) or "error"
  end
  local okR, rep = pcall(function() return app.getUserProfile():getModRep() end)
  f.modrep = okR and type(rep) or "error"
  if okR and rep ~= nil then
    local okL, list, dt = timed(self, function() return rep:getInstalledMods() end)
    f.installed_ms = ms(dt)
    f.installed = okL and (list_len(list) or type(list)) or "error"
    local first = okL and list_len(list) and list_len(list) > 0 and id_name(safe(list, 1)) or nil
    f.first_installed = first or "-"
    local known = a.known or first
    if known then
      local okE, ex, dtE = timed(self, function() return rep:exists(known) end)
      f.exists_known = okE and tostring(ex) or "error"
      f.exists_known_ms = ms(dtE)
      local okS, src = pcall(function() return rep:getModSource(known) end)
      f.source_known = okS and tostring(src) or "error"
    end
    if a.unknown == "1" then
      local okE, ex = pcall(function() return rep:exists("mf3_no_such_mod_1") end)
      f.exists_unknown = okE and tostring(ex) or "error"
    end
  end
  return "ok", f
end

local function describe_info(info, f)
  f.info = type(info)
  if info == nil then return end
  local mods = safe(info, "mods")
  f.mods = list_len(mods) or type(mods)
  local first = mods and list_len(mods) and list_len(mods) > 0 and safe(mods, 1)
  f.mods_first = first and (id_name(first) or type(first)) or "-"
  local descs = resolve(info, "metadata.gameModDescs")
  f.gameModDescs = list_len(descs) or type(descs)
  local d1 = descs and list_len(descs) and list_len(descs) > 0 and safe(descs, 1)
  if d1 then
    f.desc_fields = table.concat((function()
      local out = {}
      for _, k in ipairs({ "id", "modId", "name", "source", "steamId", "modioId", "minorVersion", "majorVersion" }) do
        if safe(d1, k) ~= nil then out[#out + 1] = k end
      end
      return out
    end)(), ",")
  end
  local params = safe(info, "modParams")
  f.modParams = type(params)
  if type(params) == "table" then
    f.modParams_keys = count(params)
    f.modParams_base = params[""] ~= nil and 1 or 0
  end
  local path = safe(info, "path")
  f.info_path = path == nil and "nil" or (path == "" and "empty" or "set")
end

-- M7: probe_saves [save=<name>]: the save list, then getSavegameInfo of the named save (or the first one)
-- through the menu's async adapter; reports the async shape and the fields the manifest reads.
function ops.probe_saves(self, job, now)
  local app, s, a = self.deps.app, job.s, job.args
  if not s.started then
    s.started = true
    local f = {}
    local okN, ns = pcall(function() return app.SaveGameNamespace.getSavegame() end)
    local okL, list, dt = timed(self, function() return app.findAllSavegames(ns) end)
    f.list_ms = ms(dt)
    f.saves = okL and (list_len(list) or type(list)) or ("error:" .. tostring(list))
    if not okN then f.namespace = "error" end
    local okD, dir = pcall(function() return app.getUserDataFolder() end)
    f.userdata = okD and (type(dir) == "string" and "set" or type(dir)) or "error"
    local entry
    if okL and type(list) == "table" then
      for _, e in ipairs(list) do
        if entry == nil and (a.save == nil or safe(e, "saveName") == a.save) then entry = e end
      end
    end
    if entry == nil then
      f.why = a.save and "save_not_found" or "no_saves"
      return "fail", f
    end
    f.entry_path = safe(entry, "path") == nil and "nil" or (safe(entry, "path") == "" and "empty" or "set")
    local ref = self.deps.saves and self.deps.saves.find and self.deps.saves.find(safe(entry, "saveName"))
    if ref == nil then
      f.why = "no_savegame_id"
      return "fail", f
    end
    local okA, async = pcall(function() return app.getSavegameInfo(ref) end)
    f.async_type = okA and type(async) or ("error:" .. tostring(async))
    s.fields, s.t0 = f, now
    if not okA then
      f.why = "getSavegameInfo_failed"
      return "fail", f
    end
    local waiter = self.deps.waiter
    if waiter == nil then
      f.why = "no_async_adapter"
      return "fail", f
    end
    waiter:await(async, function(info, err)
      s.info, s.err, s.finished = info, err, true
    end)
  end
  if not s.finished then
    s.fields.why = "waiting_for_info"
    return "wait", s.fields
  end
  local f = s.fields
  f.why = nil
  f.info_ms = ms(now - s.t0)
  f.async_shape = self.deps.waiter.shape or "-"
  if s.info == nil then
    f.why = "info_" .. tostring(s.err)
    return "fail", f
  end
  describe_info(s.info, f)
  return "ok", f
end

-- M8: probe_load save=<name> [details=0|1] [start=1]: app.setWaitForStartReadyGame(), app.loadGame(ref,
-- false[, details]) from the menu state, then the wait flag and the progress on every step; with start=1
-- app.startReadyGame() once the progress reaches 1. Reports what was seen. details=1 passes the save's
-- own SaveGameDetails (the info through the async adapter) unchanged.
function ops.probe_load(self, job, now)
  local app, api, s, a = self.deps.app, self.deps.api, job.s, job.args
  if not s.ref then
    local ref = self.deps.saves and a.save and self.deps.saves.find(a.save)
    if ref == nil then return "fail", { why = "save_not_found", save = a.save or "-" } end
    s.ref, s.samples, s.f = ref, 0, {}
    if a.details == "1" then
      local okA, async = pcall(function() return app.getSavegameInfo(ref) end)
      if not okA or not self.deps.waiter then return "fail", { why = "no_info_for_details" } end
      self.deps.waiter:await(async, function(info, err) s.info, s.info_err, s.info_done = info, err, true end)
    else
      s.info_done = true
    end
  end
  local f = s.f
  if not s.info_done then return "wait", { why = "waiting_for_info" } end
  if not s.loaded then
    s.loaded = true
    local details
    if s.info ~= nil then
      local okD, d = pcall(function() return api.type.SaveGameDetails.new(s.info) end)
      if not okD then return "fail", { why = "details_failed", err = d } end
      details = d
    elseif a.details == "1" then
      return "fail", { why = "info_" .. tostring(s.info_err) }
    end
    local okW = pcall(function() app.setWaitForStartReadyGame() end)
    f.set_wait = okW and 1 or 0
    local okL, err = pcall(function()
      if details ~= nil then app.loadGame(s.ref, false, details) else app.loadGame(s.ref, false) end
    end)
    f.load_call = okL and "ok" or clean(err)
    if not okL then
      f.why = "loadGame_failed"
      return "fail", f
    end
    s.t_load = now
    self:_log("menu_auto load called save=" .. clean(a.save))
    return "wait", f
  end
  s.samples = s.samples + 1
  local okW, waiting = pcall(function() return app.isWaitForStartReadyGame() end)
  local okP, prog = pcall(function() return app.getProgressMonitor():getProgress() end)
  f.wait_flag = okW and tostring(waiting) or "error"
  f.progress = okP and (type(prog) == "number" and fmt("%.3f", prog) or tostring(prog)) or "error"
  f.samples = s.samples
  f.load_s = fmt("%.1f", now - s.t_load)
  if s.samples % 30 == 1 then
    self:_log("menu_auto load sample wait=" .. f.wait_flag .. " progress=" .. f.progress .. " t=" .. f.load_s)
  end
  if okP and type(prog) == "number" and prog >= 1 then
    f.ready_s = f.ready_s or f.load_s
    if a.start == "1" and not s.started then
      s.started = true
      local okS, err = pcall(function() app.startReadyGame() end)
      f.start_call = okS and "ok" or clean(err)
    end
    return "ok", f
  end
  return "wait", f
end

-- Install-time probes -----------------------------------------------------------------------------
-- These run inside mf3_menu.install, before the tile replaces MainPage, so they work even when the
-- page never steps (the agent above needs the page). They come from the former PR 117 and are D-145.

-- Every check of the UI adapter (mf3_menu_ui_game.diagnose), one line each: `MF3MENUAUTO ui <what>=<ok|reason>`.
-- mf3_menu.install calls it when the adapter does not resolve, so the log names every missing member.
function M.log_ui_diag(ui_game, env, log)
  if type(log) ~= "function" then return end
  local diagnose = ui_game and ui_game.diagnose
  if type(diagnose) ~= "function" then pcall(log, "MF3MENUAUTO ui diagnose=unavailable") return end
  local ok, lines = pcall(diagnose, env)
  if not ok then pcall(log, "MF3MENUAUTO ui diagnose_error=" .. clean(lines)) return end
  for _, l in ipairs(lines) do pcall(log, "MF3MENUAUTO ui " .. tostring(l)) end
end

-- Probes requested through the process environment, which only the test runner sets (scenario field
-- `env`): MF3_AUTO_MENU_PROBES is a comma list; `m5` is the only probe today. Returns a set or nil.
function M.env_probes(getenv)
  if type(getenv) ~= "function" then return nil end
  local ok, v = pcall(getenv, "MF3_AUTO_MENU_PROBES")
  if not ok or type(v) ~= "string" or v == "" then return nil end
  local set, any = {}, false
  for name in v:gmatch("[^,%s]+") do set[name], any = true, true end
  return any and set or nil
end

-- require of a module of another mod from the menu state; restores the game's require stack on failure,
-- as the bridge's menu prefix does for mf3_menu_1.
local function raw_get(t, k)
  if rawget_fn ~= nil then
    local ok, v = pcall(rawget_fn, t, k)
    if ok then return v end
  end
  return safe(t, k)
end

local function raw_set(t, k, v)
  if rawset_fn ~= nil and pcall(rawset_fn, t, k, v) then return end
  pcall(function() t[k] = v end)
end

local function safe_loader(mod_id, G)
  return function(name)
    local rq = safe(G, "require")
    if type(rq) ~= "function" then error("no_require") end
    local st = raw_get(G, "_ug_filePathRequireStack")
    local n = type(st) == "table" and #st or 0
    local om = raw_get(G, "_currentModIdTr")
    local ok, res = pcall(rq, mod_id .. "::/" .. name .. ".lua")
    if not ok then
      if type(st) == "table" then
        while #st > n do st[#st] = nil end
      end
      raw_set(G, "_currentModIdTr", om)
      error(res, 0)
    end
    return res
  end
end
M.safe_loader = safe_loader

-- M5 through the UI framework probe (mod mf3_ui_probe_1) in the menu state. The PR 76 prefix requires
-- only mf3_menu_1, so the tile loads the probe itself when MF3_AUTO_MENU_PROBES has `m5`; the probe and
-- the tile both replace MainPage, so the tile is not installed in that run. The probe's own lines
-- (`MF3UIP|menu|<section>|...`) go to `log`, the bulk sections capped at UIP_SECTION_LINES each.
M.UIP_SECTION_LINES = 150
M.UIP_FULL_SECTIONS = { run = true, stage = true, menu = true, style = true, summary = true }
function M.probe_m5(env, getenv, G)
  G = G or _G
  local log = type(env.log) == "function" and env.log or function() end
  local function emit(text) pcall(log, "MF3MENUAUTO m5 " .. text) end
  local loader = safe_loader("mf3_ui_probe_1", G)
  local ok, menu_host = pcall(loader, "mf3_ui_probe_menu")
  if not ok or type(menu_host) ~= "table" or type(menu_host.install) ~= "function" then
    emit("FAIL load mf3_ui_probe_menu: " .. clean(menu_host))
    return false
  end
  local per_section, dropped, sent = {}, {}, 0
  local function sink_print(line)
    line = tostring(line)
    local section = line:match("^MF3UIP|[^|]*|([^|]*)|") or "?"
    local n = (per_section[section] or 0) + 1
    per_section[section] = n
    if M.UIP_FULL_SECTIONS[section] or n <= M.UIP_SECTION_LINES then
      sent = sent + 1
      pcall(log, line)
    else
      dropped[section] = (dropped[section] or 0) + 1
    end
  end
  local probe_env = {
    load = loader, G = G, api = env.api, app = env.app, react_internal = env.react,
    ug_require = safe(G, "ug_require"), require = safe(G, "require"), print = sink_print,
    getenv = getenv, clock = env.clock, debug = safe(G, "debug"), io = safe(G, "io"),
    os = safe(G, "os"), package = safe(G, "package"), detail = env.detail, mod_id = "mf3_ui_probe_1",
  }
  local iok, rep = pcall(menu_host.install, probe_env)
  if not iok then emit("FAIL install error: " .. clean(rep)) return false end
  local names = {}
  for k, v in pairs(dropped) do names[#names + 1] = k .. "=" .. v end
  table.sort(names)
  emit(fmt("install ok=%s reason=%s lines=%d dropped=%s", tostring(type(rep) == "table" and rep.ok),
    clean(type(rep) == "table" and rep.reason or "-"), sent, #names > 0 and table.concat(names, ",") or "0"))
  return type(rep) == "table" and rep.ok == true
end

M.callable = callable

return M
