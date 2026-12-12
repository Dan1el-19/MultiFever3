-- mf3_menu_modcheck: join side. Compares the host's manifest with the local installation
-- (docs/research/mod_sync.md §5 DIFF_LOCAL_MODS) and drives the Mod Hub downloads of missing mods
-- (§5 MODHUB_SUBSCRIBE, POST_INSTALL_VERIFY). Pure Lua: the game is reached only through the ports below.
--
-- local port `lp`:
--   lp.exists(mod_id) -> bool             ModRep:exists (installed and known to the engine)
--   lp.source(mod_id) -> string|nil       ModRep:getModSource ("mod.io", "StagingArea", ...)
--   lp.content_hash(mod_id) -> hex | "pending" | "unavailable" | nil
--                                         from the bridge (worker thread), never computed here; "unavailable":
--                                         the bridge cannot hash it (installed twice, unreadable)
--   lp.mp_hash(mod_ids) -> hex | "pending" | "unavailable" | nil
--                                         aggregate digest of the local MF3 mods `mod_ids` (the ids of the
--                                         manifest's mp_self entries, so that it covers the host's set)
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
  HASH_MISMATCH = "Mod %s differs from the host's copy. Update it in Mod Hub, or update the game if it is a built-in mod.",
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

-- One installed package against the host's hash. Returns state, detail.
-- `want` is the host's hex (nil or "" when the host sent none), `have` what the local port returned.
function M.compare_hash(want, have, downloaded)
  if have == nil or have == "pending" then return "PENDING" end
  if want == nil or want == "" then return "MATCH", "unverified" end
  if have == "unavailable" then return "HASH_MISMATCH", "unavailable" end
  if have == want then return "MATCH" end
  return downloaded and "HOST_OUTDATED_MOD" or "HASH_MISMATCH"
end

-- opts.mp_version: version string of the local MF3 mods, compared with manifest.mp_self.version.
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

  -- MF3's own mods first: a different build cannot play together. The digest covers the mods the host
  -- lists as mp_self, so the local side hashes exactly those ids.
  -- The version string is compared first (opts.mp_version, when the local build knows its own): a
  -- different version cannot play together even if the digests happened to agree, and it is the
  -- clearer message.
  local want = manifest.mp_self and manifest.mp_self.content_hash
  local want_version = manifest.mp_self and manifest.mp_self.version
  if want_version and want_version ~= "" and opts.mp_version and opts.mp_version ~= ""
      and want_version ~= opts.mp_version then
    add({ mod_id = "mf3", kind = "mp_self", state = "MP_MOD_MISMATCH", detail = "version" })
  elseif want and want ~= "" then
    local mp_ids = {}
    for _, m in ipairs(manifest.mods or {}) do
      if m.kind == "mp_self" then mp_ids[#mp_ids + 1] = m.mod_id end
    end
    local have
    if #mp_ids > 0 and lp.mp_hash then have = lp.mp_hash(mp_ids) end
    if #mp_ids == 0 or have == "unavailable" then
      add({ mod_id = "mf3", kind = "mp_self", state = "MP_MOD_MISMATCH", detail = #mp_ids == 0 and "no_mp_mods" or have })
    elseif have == "pending" or have == nil then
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
      if not lp.exists(id) then
        e.state = "MISSING_BUILTIN"
      elseif m.content_hash == nil or m.content_hash == "" then
        e.state, e.detail = "MATCH", "unverified" -- nothing to compare with: no need to hash
      else
        e.state, e.detail = M.compare_hash(m.content_hash, lp.content_hash(id), false)
      end
    elseif kind == "modhub" then
      if not lp.exists(id) then
        e.state = "MISSING_MODHUB"
        if m.modhub_mod_id and m.modhub_mod_id ~= "" then res.downloadable[#res.downloadable + 1] = e end
      else
        local src = lp.source(id)
        if src ~= nil and src ~= "mod.io" then
          e.state, e.detail = "STAGING_OVERRIDE", src
        else
          e.state, e.detail = M.compare_hash(m.content_hash, lp.content_hash(id), verified[id])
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

-- opts: max_parallel (3), visible_timeout_s (15), none_timeout_s (60: a subscribed mod whose install state stays
-- `None`), download_timeout_s (1800), poll_s (0.5), log(text) (optional: one line per change of
-- an item's state, so that a download that stalls shows where)
function Downloader.new(hub, lp, clock, opts)
  opts = opts or {}
  return setmetatable({
    hub = hub, lp = lp, clock = clock, log = opts.log or function() end,
    max_parallel = opts.max_parallel or 3,
    visible_timeout_s = opts.visible_timeout_s or 15,
    none_timeout_s = opts.none_timeout_s or 60,
    download_timeout_s = opts.download_timeout_s or 1800,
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

local function set_item(self, it, state, detail)
  if it.state == state then return end
  it.state = state
  self.log(("download %s: %s%s"):format(it.mod_id, state, detail and (" (" .. tostring(detail) .. ")") or ""))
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
      set_item(self, it, "subscribing", "hub id " .. tostring(it.hub_id))
      local ok = pcall(self.hub.subscribe, it.hub_id, function(success, reason)
        if it.state == "subscribing" then
          if success then
            it.t_downloading = self.clock()
            set_item(self, it, "downloading")
          else
            it.error, it.detail = "MODHUB_UNAVAILABLE", reason
            set_item(self, it, "failed", reason)
          end
        end
      end)
      if not ok then
        it.error, it.detail = "MODHUB_UNAVAILABLE", "subscribe_raised"
        set_item(self, it, "failed", "subscribe_raised")
      end
    elseif it.state == "downloading" then
      local st = self.hub.install_state(it.hub_id)
      if it.last_install_state ~= st then
        it.last_install_state = st
        self.log(("download %s: install state %s"):format(id, tostring(st)))
      end
      if st == "Installed" then
        it.installed_at = now
        set_item(self, it, "installed")
      elseif st == "MiscError" then
        it.error, it.detail = "MODHUB_UNAVAILABLE", "MiscError"
        set_item(self, it, "failed", "MiscError")
      elseif st == "InsufficientSpace" then
        it.error = "INSUFFICIENT_SPACE"
        set_item(self, it, "failed", "InsufficientSpace")
      else
        local waited = now - (it.t_downloading or now)
        if st == "None" and waited >= self.none_timeout_s then
          it.error, it.detail = "MODHUB_UNAVAILABLE", "install_state_none"
          set_item(self, it, "failed", "install state stayed None for " .. tostring(math.floor(waited)) .. " s")
        elseif waited >= self.download_timeout_s then
          it.error, it.detail = "MODHUB_UNAVAILABLE", "download_timeout"
          set_item(self, it, "failed", "no result after " .. tostring(math.floor(waited)) .. " s")
        end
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
        set_item(self, it, "visible")
      elseif now - it.installed_at >= self.visible_timeout_s then
        it.error = "RESTART_REQUIRED"
        set_item(self, it, "invisible", "not listed by ModRep within " .. tostring(self.visible_timeout_s) .. " s")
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
    if it.error then errors[#errors + 1] = { code = it.error, mod_id = id, detail = it.detail } end
  end
  if self.error then errors[#errors + 1] = { code = self.error.code } end
  return { state = self.state, done = done, total = total, active = active, errors = errors, items = self.items }
end

return M
