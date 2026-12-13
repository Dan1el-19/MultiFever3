-- mf3_menu_lobby: lobby controller (state machine) of the Multiplayer tile (menu_tile.md §4.3-§4.5).
--
-- The lobby state itself lives in the bridge (it survives a menu rebuild, menu_tile.md §4.1). This
-- controller owns only what is local to the menu: the page and form state, the save selection with its
-- manifest (host), the mod diff and downloads (join), and the load / start-barrier sequence.
-- It never touches the game directly: all effects go through `deps` (see M.new), so it runs in tests.
--
-- Bridge snapshot (reply of every lobby.* route; docs/research/menu_lobby_lua.md §3):
--   rev, phase = idle|hosting|connecting|lobby|loading|started|closed, role = host|join,
--   error{code,detail}, players{ {name, ready, loaded, self, id} } (id: host only, for lobby.kick), save{id,name,match,stored,transfer}, manifest{rev,...},
--   start_requested (LOBBY_START seen), session_start (SESSION_START seen: the barrier is open).
--   save.stored: the name a join stored the host's save under when its own save of that name differs;
--   save.transfer{state=requested|receiving|done|failed, received, total, error}: the download of the
--   host's save (D-129).

local M = {}
M.__index = M

M.DEFAULT_PORT = 27150
M.POLL_ACTIVE_S = 0.2
M.POLL_IDLE_S = 1.0

local function is_auto_save(name)
  return name:match("^autosave") ~= nil or name:match("^crash") ~= nil
end

-- deps: bridge, manifest (mf3_menu_manifest), modcheck (mf3_menu_modcheck), loader, gate,
--       saves{list(), info(ref, cb)}, lp (local port), hub (hub port), clock(), log(msg),
--       mp_ids (list of MF3 mod ids), defaults{name, port, address},
--       compat (mf3_menu_compat list object, optional: statuses of detected mods, D-110),
--       game_build (integer, optional: build the compatibility entries are matched against)
function M.new(deps)
  local d = deps.defaults or {}
  return setmetatable({
    deps = deps,
    page = "none",
    form = { name = d.name or "Player", port = d.port or M.DEFAULT_PORT, address = d.address or "" },
    options = { show_auto = false, autosave = true, auto_resync = true },
    saves = {}, selected = nil, host_check = nil,
    snapshot = nil, diff = nil, downloader = nil, download_summary = nil,
    allow_downloads = false, verified = {},
    load_state = "idle", message = nil, errors = {},
    last_poll = nil, poll_failures = 0, manifest_rev = nil, last_status_key = nil,
    in_session = false,
    mods_from = "home", scan = nil, compat_cache = nil, last_mp_logged = "",
  }, M)
end

function M:_log(msg)
  if self.deps.log then self.deps.log(msg) end
end

-- Navigation ----------------------------------------------------------------------------------

local ACTIVE = { hosting = true, connecting = true, lobby = true, loading = true }

function M:open()
  if self.page ~= "none" then return end
  if self.in_session then
    self.page = self.load_state == "idle" and "lobby" or "loading"
  else
    self.page = "home"
  end
end

function M:close()
  if self.in_session then return end
  self.page = "none"
end

function M:go(page)
  if self.in_session then return end
  if page == "host" then self:refresh_saves() end
  self.page, self.message = page, nil
end

function M:back()
  if self.page == "mods" then
    self.page, self.message = self.mods_from or "home", nil
    return
  end
  if self.changing_save then -- back to the lobby, the selected save stays
    self.changing_save, self.page, self.message = false, "lobby", nil
    return
  end
  if self.in_session then return self:leave() end
  if self.page == "home" then self.page = "none" else self.page = "home" end
  self.message = nil
end

-- Host ----------------------------------------------------------------------------------------

function M:refresh_saves()
  local ok, list = pcall(self.deps.saves.list)
  self.saves = {}
  if ok and type(list) == "table" then
    for _, s in ipairs(list) do
      if self.options.show_auto or not is_auto_save(s.name) then self.saves[#self.saves + 1] = s end
    end
  else
    self.message = "Could not read the save list."
  end
  self.selected, self.host_check = nil, nil
end

function M:select_save(i)
  local s = self.saves[i]
  if not s then return end
  self.selected, self.host_check = i, { pending = true }
  local ok = pcall(self.deps.saves.info, s.id, function(info, err)
    if self.selected ~= i then return end -- selection changed while the info was loading
    if info == nil then
      self.host_check = { ok = false, code = "SAVE_INFO_FAILED", detail = err }
      return
    end
    local r = self.deps.manifest.build(info, { mp_self = self.deps.mp_self, mp_version = self.deps.mp_version })
    self.host_check = r
  end)
  if not ok then self.host_check = { ok = false, code = "SAVE_INFO_FAILED" } end
end

function M:can_host()
  local c = self.host_check
  return self.selected ~= nil and c ~= nil and c.ok == true and not c.pending
end

function M:host()
  if not self:can_host() then return nil, "not_ready" end
  local s = self.saves[self.selected]
  if self.changing_save then
    local snap, err, detail = self.deps.bridge:change_save({ save = { name = s.name }, manifest = self.host_check.manifest })
    if not snap then
      self.message = "Could not change the save: " .. tostring(detail and detail.detail or err)
      return nil, err
    end
    self.snapshot, self.changing_save, self.page, self.message = snap, false, "lobby", nil
    return true
  end
  -- the form keeps what the text field gave (a string): the bridge's route wants an integer
  -- ([GRA] 2026-12-12: `bad_request port` for the string "27150")
  local port = tonumber(self.form.port)
  if not port or port < 1 or port > 65535 or port % 1 ~= 0 then
    self.message = "Enter a port between 1 and 65535."
    return nil, "bad_port"
  end
  local snap, err, detail = self.deps.bridge:host({
    name = self.form.name, port = port,
    save = { name = s.name }, manifest = self.host_check.manifest,
    options = { autosave = self.options.autosave, auto_resync = self.options.auto_resync },
  })
  if not snap then
    self.message = "Could not open the lobby: " .. tostring(detail and detail.detail or err)
    return nil, err
  end
  self.snapshot, self.in_session, self.page, self.message = snap, true, "lobby", nil
  self.load_state, self.diff, self.manifest_rev = "idle", nil, nil
  return true
end

-- Join ----------------------------------------------------------------------------------------

function M:join()
  local port = tonumber(self.form.port)
  if self.form.address == "" or not port or port < 1 or port > 65535 then
    self.message = "Enter the host address and a port between 1 and 65535."
    return nil, "bad_form"
  end
  local snap, err, detail = self.deps.bridge:join({ name = self.form.name, address = self.form.address, port = port })
  if not snap then
    self.message = "Could not connect: " .. tostring(detail and detail.detail or err)
    return nil, err
  end
  self.snapshot, self.in_session, self.page, self.message = snap, true, "lobby", nil
  self.load_state, self.diff, self.manifest_rev, self.allow_downloads = "idle", nil, nil, false
  self.downloader, self.download_summary, self.verified = nil, nil, {}
  return true
end

function M:allow_download()
  self.allow_downloads = true
  self:_maybe_start_downloads()
end

function M:set_ready(ready)
  local snap = self.deps.bridge:set_ready(ready)
  if snap then self.snapshot = snap end
end

function M:self_ready()
  for _, p in ipairs(self.snapshot and self.snapshot.players or {}) do
    if p.self then return p.ready == true end
  end
  return false
end

function M:can_ready()
  local s = self.snapshot
  if s == nil or s.role ~= "join" or self.diff == nil or self.diff.ready ~= true then return false end
  -- a differing save desyncs the first tick: wait for the host's copy (D-129)
  return not (type(s.save) == "table" and s.save.match == "mismatch")
end

function M:can_kick()
  local s = self.snapshot
  return s ~= nil and s.role == "host" and s.phase == "lobby" and not s.start_requested
end

function M:kick(id)
  if not self:can_kick() or type(id) ~= "number" then return nil, "not_allowed" end
  local snap, err = self.deps.bridge:kick(id)
  if snap then self.snapshot = snap else self.message = "Could not remove the player: " .. tostring(err) end
  return snap ~= nil
end

-- Host: pick another save while the lobby is open (D-131). Every player is marked not ready again
-- and the joins check their mods and save against the new one.
function M:can_change_save()
  return self:can_kick()
end

function M:begin_change_save()
  if not self:can_change_save() then return nil, "not_allowed" end
  self:refresh_saves()
  self.changing_save, self.page, self.message = true, "host", nil
  return true
end

function M:fetch_save()
  local snap, err = self.deps.bridge:fetch_save()
  if snap then self.snapshot = snap else self.message = "Could not download the host's save: " .. tostring(err) end
end

function M:can_start()
  local s = self.snapshot
  if not s or s.role ~= "host" or s.phase ~= "lobby" then return false end
  if #(s.players or {}) < 2 then return false end
  for _, p in ipairs(s.players) do
    if not p.self and not p.ready then return false end
  end
  return true
end

function M:start()
  if not self:can_start() then return nil, "not_ready" end
  local snap, err = self.deps.bridge:start()
  if snap then self.snapshot = snap end
  return snap and true or nil, err
end

function M:leave()
  self.deps.bridge:leave()
  self:_end_session("You left the lobby.")
end

function M:_end_session(message)
  if self.deps.gate then self.deps.gate:uninstall() end
  self.in_session, self.snapshot, self.diff, self.downloader, self.download_summary = false, nil, nil, nil, nil
  self.load_state, self.manifest_rev, self.last_status_key, self.allow_downloads = "idle", nil, nil, false
  self.verified, self.changing_save = {}, false
  self.page, self.message = "home", message
end

-- Detected mods (D-110) -------------------------------------------------------------------------

M.SCAN_TTL_S = 10

-- Installed mods that are another multiplayer mod. The installed list comes from lp.installed() (a port
-- that is optional: [TO VERIFY] M6) and is cached, because ModRep can hold hundreds of mods.
function M:_scan_installed()
  local compat, lp = self.deps.compat, self.deps.lp
  if not compat or type(lp) ~= "table" or type(lp.installed) ~= "function" then return {} end
  local now = self.deps.clock()
  if self.scan and now - self.scan.at < M.SCAN_TTL_S then return self.scan.list end
  local found = {}
  local ok, ids = pcall(lp.installed)
  if ok and type(ids) == "table" then
    for _, id in ipairs(ids) do
      local mp, info = compat:is_multiplayer(id)
      if mp then found[#found + 1] = { mod_id = id, name = info.name, kind = nil, where = "installed" } end
    end
  end
  self.scan = { at = now, list = found, stamp = (self.scan and self.scan.stamp or 0) + 1 }
  return found
end

-- The mod list of the save in play: the host's manifest in a joined lobby, the checked save on the host page.
function M:_session_manifest()
  local snap = self.snapshot
  if self.in_session and snap and type(snap.manifest) == "table" then return snap.manifest end
  local chk = self.host_check
  if chk and chk.manifest and (self.page == "host" or self.page == "mods" or self.in_session) then return chk.manifest end
  return nil
end

-- Report of mf3_menu_compat over the session's mods and the installed multiplayer mods; nil without
-- a compatibility list. Cached until the manifest, the scan or the build changes.
function M:compat_report()
  local compat = self.deps.compat
  if not compat then return nil end
  local manifest = self:_session_manifest()
  local installed = self:_scan_installed()
  local key_a, key_b = manifest, self.scan and self.scan.stamp
  local c = self.compat_cache
  if c and c.manifest == key_a and c.stamp == key_b and c.rev == (manifest and manifest.rev) then return c.report end
  local cands, have = {}, {}
  if manifest then
    for _, m in ipairs(manifest.mods or {}) do
      if type(m) == "table" and type(m.mod_id) == "string" then
        cands[#cands + 1] = { mod_id = m.mod_id, name = m.name, kind = m.kind, where = "save" }
        have[m.mod_id] = true
      end
    end
    for _, d in ipairs(manifest.dlcs or {}) do
      if type(d) == "string" then cands[#cands + 1] = { mod_id = d, kind = "dlc", where = "save" } end
    end
  end
  for _, m in ipairs(installed) do
    if not have[m.mod_id] then cands[#cands + 1] = m end
  end
  local report = compat:report(cands, { build = self.deps.game_build })
  report.has_manifest = manifest ~= nil
  self.compat_cache = { manifest = key_a, stamp = key_b, rev = manifest and manifest.rev, report = report }
  local names = compat.multiplayer_names(report)
  if names ~= self.last_mp_logged then
    self.last_mp_logged = names
    if names ~= "" then self:_log("other multiplayer mod detected: " .. names) end
  end
  return report
end

-- "MPFever, TPF3-MP" when another multiplayer mod is installed or in the save, else "".
function M:multiplayer_names()
  local rep = self:compat_report()
  if not rep then return "" end
  return self.deps.compat.multiplayer_names(rep)
end

function M:show_mods()
  if not self.deps.compat then
    self.message = self.deps.compat_message or "The compatibility list is unavailable."
    return
  end
  if self.page == "mods" then return end
  self.mods_from, self.page, self.message = self.page, "mods", nil
end

-- Per-frame work ------------------------------------------------------------------------------

function M:_poll()
  local now = self.deps.clock()
  local every = self.in_session and M.POLL_ACTIVE_S or M.POLL_IDLE_S
  if self.last_poll and now - self.last_poll < every then return false end
  self.last_poll = now
  local snap, err = self.deps.bridge:snapshot()
  if snap then
    self.poll_failures, self.bridge_error = 0, nil
    self.snapshot = snap
  else
    self.poll_failures = self.poll_failures + 1
    if self.poll_failures >= 3 then self.bridge_error = err end
  end
  return true
end

-- One snapshot at once, whatever the poll interval.
function M:_poll_now()
  self.last_poll = nil
  return self:_poll()
end

function M:_run_diff()
  local snap = self.snapshot
  self.diff = self.deps.modcheck.diff(snap.manifest, self.deps.lp, { verified = self.verified, mp_version = self.deps.mp_version })
  self.manifest_rev = snap.manifest.rev
  self:_report_status()
  self:_maybe_start_downloads()
end

function M:_maybe_start_downloads()
  if not (self.allow_downloads and self.diff and #self.diff.downloadable > 0) then return end
  if self.downloader and self.downloader.state == "running" then return end
  local dl = self.deps.modcheck.Downloader.new(self.deps.hub, self.deps.lp, self.deps.clock, {
    log = function(text) self:_log(text) end,
  })
  self.downloader = dl
  local ids = {}
  for i, e in ipairs(self.diff.downloadable) do ids[i] = tostring(e.mod_id) end
  local logged = self.deps.hub and self.deps.hub.logged_in and self.deps.hub.logged_in()
  self:_log(("downloads started: %d mod(s) %s, logged_in=%s, hub: %s"):format(#ids, table.concat(ids, ","), tostring(logged),
    self.deps.hub and self.deps.hub.management and self.deps.hub.management() or "-"))
  local started, why = dl:start(self.diff.downloadable)
  if not started then self:_log("downloads not started: " .. tostring(why)) end
  self.download_summary = dl:summary()
end

-- Repeats the mod check from scratch: forgets the cached hashes (and the bridge's scan, so that mods installed
-- or removed outside the lobby are seen) and diffs again. The join's "Check again" button; the test runner's
-- automation after it removed a mod.
function M:recheck()
  local snap = self.snapshot
  if not (self.in_session and snap and snap.role == "join" and snap.manifest) then return nil, "no_manifest" end
  if self.deps.lp.forget then self.deps.lp.forget() end
  self.verified = {}
  if not (self.downloader and self.downloader.state == "running") then self.downloader, self.download_summary = nil, nil end
  self.last_status_key = nil
  self:_run_diff()
  return true
end

-- Tells the host how the local check stands; sent only when it changed.
function M:_report_status()
  local diff, dl = self.diff, self.download_summary
  if not diff then return end
  local state
  if dl and dl.state == "running" then
    state = "DOWNLOADING"
  elseif diff.pending then
    state = "CHECKING"
  elseif diff.ready then
    state = "READY"
  else
    state = "FAILED"
  end
  local codes = {}
  for i, e in ipairs(diff.errors) do codes[i] = e.code end
  if dl then
    for _, e in ipairs(dl.errors) do codes[#codes + 1] = e.code end
  end
  local key = table.concat({ state, dl and dl.done or 0, dl and dl.total or 0, table.concat(codes, ",") }, "|")
  if key == self.last_status_key then return end
  self.last_status_key = key
  self.deps.bridge:report_mod_status({
    state = state, completed = dl and dl.done or 0, total = dl and dl.total or 0,
    active = dl and dl.active or "", errors = codes,
  })
end

function M:_tick_downloads()
  local dl = self.downloader
  if not dl or dl.state ~= "running" then return end
  local sum = dl:step()
  self.download_summary = sum
  for id, it in pairs(sum.items) do
    if it.state == "visible" then self.verified[id] = true end
  end
  if dl.state ~= "running" then
    local parts = {}
    for id, it in pairs(sum.items) do parts[#parts + 1] = id .. "=" .. it.state .. (it.error and ("/" .. it.error .. (it.detail and (":" .. tostring(it.detail)) or "")) or "") end
    table.sort(parts)
    self:_log(("downloads finished: state=%s done=%d/%d %s"):format(dl.state, sum.done, sum.total, table.concat(parts, " ")))
    -- re-diff so hashes of the new installs are checked (POST_INSTALL_VERIFY); the bridge scanned its
    -- packages before the download, so it rescans first and the diff stays pending until then
    local installed = false
    for _, it in pairs(sum.items) do
      if it.state == "visible" then installed = true end
    end
    if installed and self.deps.lp.forget then self.deps.lp.forget() end
    self.diff = self.deps.modcheck.diff(self.snapshot.manifest, self.deps.lp, { verified = self.verified, mp_version = self.deps.mp_version })
    if dl.state == "restart_required" then self.restart_required = true end
  end
  self:_report_status()
end

function M:_begin_load()
  local snap = self.snapshot
  local save
  if snap.role == "host" then
    -- the save the bridge has selected: a change of save may have been refused (D-131)
    local name = snap.save and snap.save.name
    for _, s in ipairs(self.saves) do
      if s.name == name then save = { id = s.id, name = s.name } break end
    end
    save = save or { name = name }
  else
    -- a downloaded copy is stored next to a differing save of the same name (D-129)
    save = { name = snap.save and (snap.save.stored or snap.save.name) }
  end
  local gok, gerr
  if self.deps.gate then
    gok, gerr = self.deps.gate:install()
    self.deps.gate.on_click = function() self:_on_start_click() end
  end
  local ok, err = self.deps.loader:begin(save, snap.manifest, self.deps.mp_ids)
  self:_log(("start requested: role=%s save=%s gate=%s loader=%s"):format(
    tostring(snap.role), tostring(save.name), self.deps.gate and (gok and "installed" or tostring(gerr)) or "none",
    ok and "begun" or tostring(err)))
  if ok then
    self.load_state, self.page = "begun", "loading"
  else
    self.load_state = "failed"
    self.message = "Could not start loading: " .. tostring(err)
    self.deps.bridge:report_mod_status({ state = "FAILED", completed = 0, total = 0, active = "", errors = { "LOAD_FAILED" } })
  end
end

-- The game's Start button was clicked while the barrier is closed. The step timer of the page stops once the
-- world waits for the start ([GRA] 2026-12-12), so this click is where the lobby reports "loaded" and waits
-- for the other players: it asks the bridge for the snapshot in a loop (this blocks the window for up to
-- CLICK_WAIT_S; a click after that waits again) and opens the gate when SESSION_START has arrived.
M.CLICK_WAIT_S = 60
M.CLICK_MAX_SPINS = 20000
-- A step that ran within this many seconds says the page's pump is alive (D-151).
M.PUMP_ALIVE_S = 2
function M:pump_alive()
  local at = self.last_step_at
  if at == nil then return false end
  local now = self.deps.clock()
  return now >= at and now - at <= M.PUMP_ALIVE_S
end

function M:_on_start_click()
  if not self.in_session or (self.load_state ~= "begun" and self.load_state ~= "loaded") then return end
  if self.load_state == "begun" then
    self.load_state = "loaded"
    local rok, rerr = self.deps.bridge:report_loaded()
    self:_log("start clicked: world loaded, reported to the bridge: " .. tostring(rok ~= nil) .. (rerr and (" " .. tostring(rerr)) or ""))
  end
  -- D-151: while the page's pump runs (it is stepped per frame), the pump releases the world on SESSION_START
  -- and a click must not block the window; the blocking wait below is the fallback for a stalled pump
  if self:pump_alive() then
    self:_poll_now()
    local snap = self.snapshot
    if snap and snap.session_start then
      self.deps.gate:set_open(true)
      self.load_state, self.page, self.in_session = "released", "none", false
      self:_log("start clicked: session start seen, releasing the world")
    else
      self:_log("start clicked: the pump is running, no wait in the click")
    end
    return
  end
  local t0, spins = self.deps.clock(), 0
  repeat
    self.last_poll = nil
    self:_poll()
    local snap = self.snapshot
    if snap and snap.session_start then
      self.deps.gate:set_open(true)
      self.load_state, self.page, self.in_session = "released", "none", false
      self:_log("start clicked: session start seen, releasing the world")
      return
    end
    if snap and (snap.phase == "idle" or snap.phase == "closed") then
      self:_log("start clicked: the session ended while waiting")
      return
    end
    spins = spins + 1
  until self.deps.clock() - t0 >= M.CLICK_WAIT_S or spins >= M.CLICK_MAX_SPINS
  self:_log("start clicked: still waiting for the other players")
end

-- source: "frame" (react.onStep, main thread) or "timer" (react.onStepTimer, worker thread) when the page's
-- pump says so (mf3_menu_ui_game, D-151); nil in tests and without the adapter.
function M:step(source)
  self.last_step_at = self.deps.clock()
  if source ~= nil then
    self.step_sources = self.step_sources or {}
    self.step_sources[source] = (self.step_sources[source] or 0) + 1
  end
  local polled = self:_poll()
  local snap = self.snapshot
  if not snap then return end
  -- heartbeat while a world loads: tells a stalled load from a step timer that no longer runs
  if self.load_state ~= "idle" and self.load_state ~= "released" then
    self.beat = (self.beat or 0) + 1
    if self.beat % 20 == 1 then
      local src = self.step_sources or {}
      self:_log(("step alive: n=%d load_state=%s phase=%s session_start=%s src=frame:%d,timer:%d"):format(
        self.beat, tostring(self.load_state), tostring(snap.phase), tostring(snap.session_start),
        src.frame or 0, src.timer or 0))
    end
  end

  -- the menu state was rebuilt (language change, return from a world) while the bridge kept its session
  if not self.in_session and ACTIVE[snap.phase] then self.in_session = true end

  if self.in_session and (snap.phase == "idle" or snap.phase == "closed") then
    local e = snap.error
    if e and type(e.detail) == "string" and e.detail:sub(1, 6) == "KICKED" then
      self:_end_session("The host removed you from the lobby.")
      return
    end
    self:_end_session(e and ("Session ended: " .. tostring(e.code) .. (e.detail and (" (" .. tostring(e.detail) .. ")") or ""))
      or "The session ended.")
    return
  end
  if not self.in_session then return end

  if snap.role == "join" and snap.manifest and snap.manifest.rev ~= self.manifest_rev then
    if self.manifest_rev ~= nil then
      -- the host selected another save (D-131): it cleared every status, so report again
      self.last_status_key, self.downloader, self.download_summary = nil, nil, nil
      self.message = "The host selected another save."
    end
    self:_run_diff()
  elseif polled and self.diff and self.diff.pending then
    self:_run_diff() -- hashes arrive from the bridge's worker thread
  end
  self:_tick_downloads()

  if snap.start_requested and self.load_state == "idle" then
    self:_begin_load()
  end
  if self.load_state == "begun" then
    local status, err = self.deps.loader:poll()
    if status == "error" then
      self.load_state, self.message = "failed", "Loading failed: " .. tostring(err)
      self.deps.bridge:report_mod_status({ state = "FAILED", completed = 0, total = 0, active = "", errors = { "LOAD_FAILED" } })
    elseif status == "ready" then
      self.load_state = "loaded"
      local rok, rerr = self.deps.bridge:report_loaded()
      self:_log("world loaded, reported to the bridge: " .. tostring(rok) .. (rerr and (" " .. tostring(rerr)) or ""))
    end
  end
  if self.deps.gate then self.deps.gate:set_open(snap.session_start == true) end
  if snap.session_start and not self.logged_session_start then
    self.logged_session_start = true
    self:_log("session start seen, load_state=" .. tostring(self.load_state))
  end
  if self.load_state == "loaded" and snap.session_start then
    local ok, err = self.deps.gate:release()
    if ok then
      self.load_state, self.page, self.in_session = "released", "none", false
      self:_log("session start seen, world released by the step" .. (source and (" source=" .. source) or ""))
    else
      self:_log("startReadyGame failed: " .. tostring(err))
      self.message = "Could not start the world: " .. tostring(err)
    end
  end
end

-- Single dispatch point for the page: id is a button id of the view model.
function M:act(id, arg)
  if id == "open" then self:open()
  elseif id == "close" then self:close()
  elseif id == "back" then self:back()
  elseif id == "go_host" then self:go("host")
  elseif id == "go_join" then self:go("join")
  elseif id == "go_options" then self:go("options")
  elseif id == "select_save" then self:select_save(arg)
  elseif id == "host" then self:host()
  elseif id == "join" then self:join()
  elseif id == "ready" then self:set_ready(true)
  elseif id == "unready" then self:set_ready(false)
  elseif id == "fetch_save" then self:fetch_save()
  elseif id == "kick" then self:kick(arg)
  elseif id == "change_save" then self:begin_change_save()
  elseif id == "start" then self:start()
  elseif id == "leave" then self:leave()
  elseif id == "download" then self:allow_download()
  elseif id == "recheck" then self:recheck()
  elseif id == "go_mods" then self:show_mods()
  elseif id == "toggle_show_auto" then self.options.show_auto = not self.options.show_auto; self:refresh_saves()
  elseif id == "toggle_autosave" then self.options.autosave = not self.options.autosave
  elseif id == "toggle_auto_resync" then self.options.auto_resync = not self.options.auto_resync
  elseif id == "set_field" then self.form[arg.name] = arg.value
  else return nil, "unknown_action" end
  return true
end

return M
