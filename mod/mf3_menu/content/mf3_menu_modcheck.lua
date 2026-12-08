-- mf3_menu_modcheck: join side. Compares the host's manifest with the local installation
-- (docs/research/mod_sync.md §5 DIFF_LOCAL_MODS) and drives the Mod Hub downloads of missing mods
-- (§5 MODHUB_SUBSCRIBE, POST_INSTALL_VERIFY). Pure Lua: the game is reached only through the ports below.
--
-- local port `lp`:
--   lp.exists(mod_id) -> bool             ModRep:exists (installed and known to the engine)
--   lp.source(mod_id) -> string|nil       ModRep:getModSource ("mod.io", "StagingArea", ...)
--   lp.content_hash(mod_id) -> hex | "pending" | nil     from the bridge (worker thread), never computed here
--   lp.mp_hash() -> hex | "pending" | nil               hash of the local MF3 mods (manifest part mp_self)
-- hub port (api.modhub, privileged, menu state only):
--   hub.logged_in() -> bool
--   hub.subscribe(modhub_mod_id, cb(ok, err))
--   hub.install_state(modhub_mod_id) -> "None"|"Downloading"|"Installed"|"MiscError"|"InsufficientSpace"|...
--   hub.refresh()                          app.refreshMods
-- Whether an installed mod becomes visible without a refresh or a restart is [TO VERIFY] M6.

local M = {}

M.MESSAGES = {
  HOST_UNSUPPORTED_LOCAL_MOD = "The selected save uses unsupported local mods: %s. Disable them before starting a session.",
  MP_MOD_MISMATCH = "Incompatible multiplayer mod version. Update to the version the host uses.",
  MISSING_DLC = "Missing required DLCs: %s. Enable them or load a save without those DLCs.",
  MODHUB_NOT_LOGGED_IN = "Log in to Mod Hub (Main Menu -> Mods) to download %s missing mods.",
  MODHUB_UNAVAILABLE = "Unable to download %s from Mod Hub: the mod may have been removed or the network failed.",
  STAGING_OVERRIDE = "Mod %s exists outside Mod Hub (staging area or local folder) and overrides the Mod Hub version. Remove or move it temporarily.",
  HOST_OUTDATED_MOD = "Version mismatch for %s: the downloaded Mod Hub version differs from the host's. The host must update the mod.",
  HASH_MISMATCH = "Mod %s differs from the host's copy. Update it from Mod Hub.",
  RESTART_REQUIRED = "Downloaded mods are not visible yet. A one-time game restart is required.",
  MISSING_BUILTIN = "Built-in mod %s is missing.",
  LOCAL_UNSUPPORTED = "Mod %s is a local mod and cannot be synchronized in v1.",
  INSUFFICIENT_SPACE = "Not enough disk space to download %s.",
}

function M.message(code, arg)
  local t = M.MESSAGES[code]
  if not t then return code end
  if t:find("%%s", 1, false) then return (t:format(tostring(arg or "?"))) end
  return t
end

local BLOCKING = {
  MISSING_DLC = "MISSING_DLC", STAGING_OVERRIDE = "STAGING_OVERRIDE", HASH_MISMATCH = "HASH_MISMATCH",
  HOST_OUTDATED_MOD = "HOST_OUTDATED_MOD", MP_MOD_MISMATCH = "MP_MOD_MISMATCH",
  MISSING_BUILTIN = "MISSING_BUILTIN", LOCAL_UNSUPPORTED = "LOCAL_UNSUPPORTED",
}

-- opts.verified: set of mod ids that were installed by the downloader in this lobby; a hash mismatch
-- on those means the host's copy is older than Mod Hub's (HOST_OUTDATED_MOD).
-- Returns { entries, errors, ready, pending, downloadable, counts }.
function M.diff(manifest, lp, opts)
  opts = opts or {}
  local verified = opts.verified or {}
  local res = { entries = {}, errors = {}, downloadable = {}, pending = false, counts = {} }
  local err_seen = {}
  local function add(entry)
    res.entries[#res.entries + 1] = entry
    res.counts[entry.state] = (res.counts[entry.state] or 0) + 1
    local code = BLOCKING[entry.state]
    if code and not err_seen[code .. (entry.mod_id or "")] then
      err_seen[code .. (entry.mod_id or "")] = true
      res.errors[#res.errors + 1] = { code = code, mod_id = entry.mod_id }
    end
    if entry.state == "PENDING" then res.pending = true end
  end
  if type(manifest) ~= "table" then
    res.ready = false
    return res
  end

  -- MF3's own mods first: a different build cannot play together.
  local want = manifest.mp_self and manifest.mp_self.content_hash
  local have = lp.mp_hash and lp.mp_hash()
  if want and want ~= "" then
    if have == "pending" or have == nil then
      add({ mod_id = "mf3", kind = "mp_self", state = "PENDING" })
    elseif have ~= want then
      add({ mod_id = "mf3", kind = "mp_self", state = "MP_MOD_MISMATCH" })
    else
      add({ mod_id = "mf3", kind = "mp_self", state = "MATCH" })
    end
  end

  for _, name in ipairs(manifest.dlcs or {}) do
    add({ mod_id = name, kind = "dlc", state = lp.exists(name) and "DLC_OK" or "MISSING_DLC" })
  end

  for _, m in ipairs(manifest.mods or {}) do
    local id, kind = m.mod_id, m.kind
    local e = { mod_id = id, kind = kind, modhub_mod_id = m.modhub_mod_id, name = m.name }
    if kind == "mp_self" then
      -- covered by the aggregate check above; a missing file is reported there
      e.state = lp.exists(id) and "MATCH" or "MP_MOD_MISMATCH"
    elseif kind == "builtin" then
      e.state = lp.exists(id) and "MATCH" or "MISSING_BUILTIN"
    elseif kind == "modhub" then
      if not lp.exists(id) then
        e.state = "MISSING_MODHUB"
        if m.modhub_mod_id and m.modhub_mod_id ~= "" then res.downloadable[#res.downloadable + 1] = e end
      else
        local src = lp.source(id)
        if src ~= nil and src ~= "mod.io" then
          e.state, e.detail = "STAGING_OVERRIDE", src
        else
          local h = lp.content_hash(id)
          if h == nil or h == "pending" then
            e.state = "PENDING"
          elseif m.content_hash == nil or m.content_hash == "" then
            e.state, e.detail = "MATCH", "unverified"
          elseif h == m.content_hash then
            e.state = "MATCH"
          else
            e.state = verified[id] and "HOST_OUTDATED_MOD" or "HASH_MISMATCH"
          end
        end
      end
    else
      e.state = "LOCAL_UNSUPPORTED"
    end
    add(e)
  end

  local ok = not res.pending and #res.errors == 0
  for _, e in ipairs(res.entries) do
    if e.state == "MISSING_MODHUB" then ok = false end
  end
  res.ready = ok
  return res
end

-- Downloader ---------------------------------------------------------------------------------

local Downloader = {}
Downloader.__index = Downloader
M.Downloader = Downloader

-- opts: max_parallel (3), visible_timeout_s (15), poll_s (0.5)
function Downloader.new(hub, lp, clock, opts)
  opts = opts or {}
  return setmetatable({
    hub = hub, lp = lp, clock = clock,
    max_parallel = opts.max_parallel or 3,
    visible_timeout_s = opts.visible_timeout_s or 15,
    poll_s = opts.poll_s or 0.5,
    items = {}, order = {}, state = "idle",
  }, Downloader)
end

function Downloader:start(entries)
  self.items, self.order, self.state, self.last_poll, self.refreshed = {}, {}, "idle", nil, false
  if #entries == 0 then
    self.state = "done"
    return true
  end
  if not self.hub.logged_in() then
    self.state, self.error = "failed", { code = "MODHUB_NOT_LOGGED_IN", count = #entries }
    return nil, "MODHUB_NOT_LOGGED_IN"
  end
  for _, e in ipairs(entries) do
    self.order[#self.order + 1] = e.mod_id
    self.items[e.mod_id] = { mod_id = e.mod_id, hub_id = e.modhub_mod_id, state = "queued" }
  end
  self.state = "running"
  return true
end

local function count_active(self)
  local n = 0
  for _, id in ipairs(self.order) do
    local s = self.items[id].state
    if s == "subscribing" or s == "downloading" then n = n + 1 end
  end
  return n
end

function Downloader:step()
  if self.state ~= "running" then return self:summary() end
  local now = self.clock()
  if self.last_poll and now - self.last_poll < self.poll_s then return self:summary() end
  self.last_poll = now

  for _, id in ipairs(self.order) do
    local it = self.items[id]
    if it.state == "queued" and count_active(self) < self.max_parallel then
      it.state = "subscribing"
      local ok = pcall(self.hub.subscribe, it.hub_id, function(success)
        if it.state == "subscribing" then
          if success then it.state = "downloading" else it.state, it.error = "failed", "MODHUB_UNAVAILABLE" end
        end
      end)
      if not ok then it.state, it.error = "failed", "MODHUB_UNAVAILABLE" end
    elseif it.state == "downloading" then
      local st = self.hub.install_state(it.hub_id)
      if st == "Installed" then
        it.state, it.installed_at = "installed", now
      elseif st == "MiscError" then
        it.state, it.error = "failed", "MODHUB_UNAVAILABLE"
      elseif st == "InsufficientSpace" then
        it.state, it.error = "failed", "INSUFFICIENT_SPACE"
      end
    end
  end

  -- refresh once when the first mod reports Installed, then wait for ModRep to list the mods
  local any_installed, all_final = false, true
  for _, id in ipairs(self.order) do
    local it = self.items[id]
    if it.state == "installed" then any_installed = true end
    if it.state ~= "visible" and it.state ~= "failed" then all_final = all_final and (it.state == "installed") end
  end
  if any_installed and not self.refreshed then
    self.refreshed = true
    pcall(self.hub.refresh)
  end
  for _, id in ipairs(self.order) do
    local it = self.items[id]
    if it.state == "installed" then
      if self.lp.exists(id) then
        it.state = "visible"
      elseif now - it.installed_at >= self.visible_timeout_s then
        it.state, it.error = "invisible", "RESTART_REQUIRED"
      end
    end
  end

  local running, failed, invisible = false, false, false
  for _, id in ipairs(self.order) do
    local s = self.items[id].state
    if s == "failed" then failed = true
    elseif s == "invisible" then invisible = true
    elseif s ~= "visible" then running = true end
  end
  if not running then
    if invisible then self.state = "restart_required"
    elseif failed then self.state = "failed"
    else self.state = "done" end
  end
  return self:summary()
end

function Downloader:summary()
  local done, total, active = 0, #self.order, nil
  local errors = {}
  for _, id in ipairs(self.order) do
    local it = self.items[id]
    if it.state == "visible" then done = done + 1 end
    if (it.state == "downloading" or it.state == "subscribing") and not active then active = id end
    if it.error then errors[#errors + 1] = { code = it.error, mod_id = id } end
  end
  if self.error then errors[#errors + 1] = { code = self.error.code } end
  return { state = self.state, done = done, total = total, active = active, errors = errors, items = self.items }
end

return M
