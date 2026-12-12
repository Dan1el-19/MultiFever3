-- mf3_menu_ports: adapters from the game's menu-state API to the ports that the lobby controller,
-- modcheck and loader use. Every adapter is a first draft written from tealdef and the prior art; each
-- guesses nothing silently: a missing piece returns nil + a reason and the caller degrades.
-- Not verified in the game: probes M6 (Mod Hub), M7 (save info), M8 (load) of menu_tile.md §7.

local M = {}

local pcall, type = pcall, type

local INSTALL_STATE = { [0] = "None", "Downloading", "UpdatePending", "Installed", "DownloadPending",
  "InstallationPending", "UninstallPending", "Extracting", "InsufficientSpace", "MiscError" } -- api/type/modhub.d.tl:112-123

-- hub port over api.modhub (privileged: usable in the menu state only)
function M.hub(api, app)
  local mh = api and api.modhub
  if type(mh) ~= "table" then return nil, "no_modhub" end
  local backend
  local function be()
    if backend == nil then
      local ok, v = pcall(mh.getBackendIdForSource, "mod.io")
      if ok then backend = v end
    end
    return backend
  end
  local hub = {}
  function hub.logged_in()
    local b = be()
    if b == nil then return false end
    local ok, info = pcall(mh.getUserInfo, b)
    return ok and info ~= nil
  end
  function hub.subscribe(hub_id, cb)
    local b = be()
    local req = api.type and api.type.SubscribeModRequest -- [TO VERIFY] M6: constructor location and ModId wrapper
    if b == nil or not req then cb(false, "unsupported") return end
    local ok = pcall(mh.subscribeModAsync, b, req.new({ value = hub_id }), function(result)
      cb(result ~= nil and (result.error == nil), result and result.error)
    end)
    if not ok then cb(false, "call_failed") end
  end
  function hub.install_state(hub_id)
    local b = be()
    if b == nil then return "None" end
    local ok, st = pcall(mh.getModInstallState, b, { value = hub_id })
    if not ok then return "None" end
    return INSTALL_STATE[st] or st
  end
  function hub.refresh()
    if app and app.refreshMods then pcall(app.refreshMods) end
  end
  return hub
end

-- local port over ModRep and the bridge's hash worker
function M.local_port(app, bridge, mod_ids_provider)
  local lp = {}
  local function rep()
    local ok, r = pcall(function() return app.getUserProfile():getModRep() end)
    return ok and r or nil
  end
  -- [GRA] 2026-12-12 (M6, lobby run): ModRep:exists and :getModSource take a ModId, not a string ("const ModId
  -- expected, got string"), and the ids returned by getInstalledMods are the ModIds themselves. The mod
  -- check works with names (the manifest carries strings), so the installed list is indexed by name once
  -- and a name is turned back into the engine's own ModId before every call. The name of a ModId is read
  -- from its `name` field (the way the manifest reads the ids of a save's mods, mf3_menu_manifest.id_of).
  local function name_of(v)
    if type(v) == "string" then return v end
    if v == nil then return nil end
    for _, key in ipairs({ "name", "modId", "id" }) do
      local ok, n = pcall(function() return v[key] end)
      if ok and type(n) == "string" and n ~= "" then return n end
    end
    return nil
  end
  local index -- name -> ModId as the engine returned it
  local function installed_list()
    local r = rep()
    if not r then return nil end
    local ok, list = pcall(r.getInstalledMods, r)
    if not ok or type(list) ~= "table" then return nil end
    local okn, n = pcall(function() return list.n or #list end)
    if not okn or type(n) ~= "number" then return nil end
    local out = {}
    for i = 1, n do
      local okv, v = pcall(function() return list[i] end)
      local name = okv and name_of(v) or nil
      if name then out[#out + 1] = { name = name, id = v } end
    end
    return out
  end
  local function rebuild()
    local list = installed_list()
    if not list then return false end
    index = {}
    for _, e in ipairs(list) do index[e.name] = e.id end
    return true
  end
  -- The engine's ModId for `id` (a name or a ModId already); nil when the mod is not installed. A miss
  -- rescans the list once, because a mod that was just downloaded becomes visible only there.
  local function resolve(id)
    if type(id) ~= "string" then return id end
    if index == nil then rebuild() end
    local hit = index and index[id]
    if hit == nil and rebuild() then hit = index[id] end
    return hit
  end
  lp.mod_id = function(id)
    local hit = resolve(id)
    if hit ~= nil then return hit end
    return id -- unknown: hand the name back, the caller degrades
  end
  function lp.exists(id)
    local r = rep()
    if not r then return false end
    local key = resolve(id)
    if key == nil then return false end
    local ok, v = pcall(r.exists, r, key)
    return ok and v == true
  end
  function lp.source(id)
    local r = rep()
    if not r then return nil end
    local key = resolve(id)
    if key == nil then return nil end
    local ok, v = pcall(r.getModSource, r, key)
    return ok and v or nil
  end
  -- names of every installed mod (ModRep:getInstalledMods); nil when the call is unavailable. Used by the
  -- detected-mods screen to find other multiplayer mods (D-110); the caller caches the result.
  function lp.installed()
    local list = installed_list()
    if not list then return nil end
    local out = {}
    for _, e in ipairs(list) do out[#out + 1] = e.name end
    return out
  end
  local cache = {}
  local function listed(res, id)
    for _, u in ipairs(res.unavailable or {}) do
      if u == id then return true end
    end
    return false
  end
  function lp.content_hash(id)
    local hit = cache[id]
    if hit then return hit end
    local res = bridge:hashes({ id })
    if not res then return nil end
    local h = res.hashes and res.hashes[id]
    if h and h ~= "" then
      cache[id] = h
      return h
    end
    if listed(res, id) then return "unavailable" end
    return "pending"
  end
  -- After mods were installed (Mod Hub downloads): drop the cached hashes and have the bridge rescan
  -- its package index, so the new packages are hashed instead of reported unavailable.
  function lp.forget()
    cache = {}
    index = nil
    if bridge.refresh_index then bridge:refresh_index() end
  end
  -- Aggregate digest of the MF3 mods `ids` (the manifest's mp_self entries). Not cached: it is cheap
  -- once the bridge has hashed the packages.
  function lp.mp_hash(ids)
    local res = bridge:hashes({}, ids or (mod_ids_provider and mod_ids_provider()) or {})
    if not res then return nil end
    if res.mp_self and res.mp_self ~= "" then return res.mp_self end
    if res.unavailable and #res.unavailable > 0 then return "unavailable" end
    return "pending"
  end
  return lp
end

-- save list and info. app.getSavegameInfo returns an asynchronous object whose shape is not
-- established ([TO VERIFY] M7), so waiting for it goes through env.await_info(async, cb) when supplied.
function M.saves(app, api, await_info)
  local s = {}
  local function make_id(entry)
    local id = api.type.SavegameId.new()
    id.path = entry.path
    id.saveGameName = entry.saveName
    id.saveGameNamespace = app.SaveGameNamespace.getSavegame()
    return id
  end
  function s.list()
    local out = {}
    local entries = app.findAllSavegames(app.SaveGameNamespace.getSavegame())
    for _, e in ipairs(entries) do out[#out + 1] = { name = e.saveName, id = make_id(e) } end
    return out
  end
  function s.find(name)
    for _, e in ipairs(app.findAllSavegames(app.SaveGameNamespace.getSavegame())) do
      if e.saveName == name then return make_id(e) end
    end
    return nil
  end
  function s.info(ref, cb)
    if type(await_info) ~= "function" then cb(nil, "async_adapter_missing") return end
    await_info(app.getSavegameInfo(ref), cb)
  end
  return s
end

-- await_info adapter for the object that app.getSavegameInfo returns. MPFever's save tile polls
-- `isCompleted()` and reads `get()` once per step [THEIR CODE]; whether build 40444 has the same methods
-- and what `get()` returns is [TO VERIFY] M7, so every step of the adapter is logged through `on_event`
-- (kind, text) and a failure reaches the callback as a reason instead of being guessed away. The result
-- is `get().info` when that field exists, else `get()` itself. poll() must be called on every step of
-- the lobby controller (mf3_menu installs it); entries older than `timeout` seconds fail with "timeout".
function M.info_awaiter(clock, on_event)
  local a = { pending = {}, timeout = 30 }
  local note = on_event or function() end
  local function method(obj, name)
    local ok, f = pcall(function() return obj[name] end)
    if not ok or f == nil then return false, "no_" .. name end
    return pcall(f, obj)
  end
  local function field(obj, name)
    local ok, v = pcall(function() return obj[name] end)
    if ok then return v end
    return nil
  end
  function a.await(async, cb)
    if async == nil then cb(nil, "no_async") return end
    if field(async, "isCompleted") == nil then
      -- not an asynchronous object: the value itself, as a synchronous API would return it
      note("info", "value without isCompleted, type=" .. type(async))
      cb(field(async, "info") or async)
      return
    end
    a.pending[#a.pending + 1] = { async = async, cb = cb, t0 = clock() }
  end
  function a.poll()
    local i = 1
    while i <= #a.pending do
      local e = a.pending[i]
      local done, finished, res = false, nil, nil
      local ok, completed = method(e.async, "isCompleted")
      if not ok then
        done, finished, res = true, nil, "isCompleted: " .. tostring(completed)
      elseif completed == true then
        local gok, got = method(e.async, "get")
        done = true
        if gok then
          finished = field(got, "info") or got
          note("info", "completed after " .. string.format("%.2f", clock() - e.t0) .. " s, get() type=" .. type(got))
        else
          res = "get: " .. tostring(got)
        end
      elseif clock() - e.t0 > a.timeout then
        done, res = true, "timeout"
      end
      if done then
        table.remove(a.pending, i)
        local cok, cerr = pcall(e.cb, finished, res)
        if not cok then note("info", "callback failed: " .. tostring(cerr)) end
      else
        i = i + 1
      end
    end
  end
  return a
end

return M
