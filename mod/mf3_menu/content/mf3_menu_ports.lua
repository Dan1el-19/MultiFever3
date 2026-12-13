-- mf3_menu_ports: adapters from the game's menu-state API to the ports that the lobby controller,
-- modcheck and loader use. Every adapter is a first draft written from tealdef and the prior art; each
-- guesses nothing silently: a missing piece returns nil + a reason and the caller degrades.
-- Not verified in the game: probes M6 (Mod Hub), M7 (save info), M8 (load) of menu_tile.md §7.

local M = {}

local pcall, type = pcall, type

local INSTALL_STATE = { [0] = "None", "Downloading", "UpdatePending", "Installed", "DownloadPending",
  "InstallationPending", "UninstallPending", "Extracting", "InsufficientSpace", "MiscError" } -- api/type/modhub.d.tl:112-123

-- Short text for a value of the game's API (type and, for tables and userdata, a few readable fields).
local function shape(v)
  local t = type(v)
  if t ~= "table" and t ~= "userdata" then return t .. ":" .. tostring(v) end
  local parts = {}
  for _, k in ipairs({ "value", "error", "success", "code", "message", "state", "id" }) do
    local ok, f = pcall(function() return v[k] end)
    if ok and f ~= nil then parts[#parts + 1] = k .. "=" .. tostring(f) end
  end
  return t .. "{" .. table.concat(parts, ",") .. "}"
end
M.shape = shape

-- Where the constructors of api/type/modhub.d.tl live in `api.type`: api/type.d.tl declares the namespace
-- as `modhub` (lower case) inside `record Type`. The other spellings are kept as fallbacks.
local MODID_PATHS = { "modhub.ModId", "Modhub.ModId", "ModhubModId", "ModId_Modhub", "ModHubModId" }
local SUBSCRIBE_PATHS = { "modhub.SubscribeModRequest", "Modhub.SubscribeModRequest", "SubscribeModRequest" }
local UNSUBSCRIBE_PATHS = { "modhub.UnsubscribeModRequest", "Modhub.UnsubscribeModRequest", "UnsubscribeModRequest" }

local function lookup(root, path)
  local cur = root
  for part in path:gmatch("[^.]+") do
    if cur == nil then return nil end
    local ok, v = pcall(function() return cur[part] end)
    if not ok then return nil end
    cur = v
  end
  return cur
end

-- A result of an AsyncResult<T> callback. api/type/modhub.d.tl declares it with the methods isSuccess(),
-- getData() and getError(); the field checks below remain for results without isSuccess.
local function result_ok(result)
  if result == nil then return false, "no_result" end
  local mok, is_success = pcall(function() return result.isSuccess end)
  if mok and type(is_success) == "function" then
    local sok, good = pcall(is_success, result)
    if sok and good == true then return true end
    local eok, err = pcall(function() return result:getError() end)
    return false, eok and tostring(err) or "isSuccess=false"
  end
  local function read(k)
    local ok, v = pcall(function() return result[k] end)
    if ok then return v end
    return nil
  end
  local err = read("error")
  if err ~= nil and err ~= false and err ~= 0 and err ~= "" then return false, tostring(err) end
  if read("success") == false then return false, "success=false" end
  if read("ok") == false then return false, "ok=false" end
  return true
end
M.result_ok = result_ok

-- hub port over api.modhub (privileged: usable in the menu state only). `log(text)` is optional; every
-- constructor variant that works or fails is logged once, because none of them is verified.
function M.hub(api, app, log)
  local mh = api and api.modhub
  if type(mh) ~= "table" then return nil, "no_modhub" end
  log = log or function() end
  local backend
  local function be()
    if backend == nil then
      local ok, v = pcall(mh.getBackendIdForSource, "mod.io")
      if ok then backend = v end
    end
    return backend
  end
  local function find_ctor(paths)
    local at = api.type
    if at == nil then return nil end
    for _, p in ipairs(paths) do
      local c = lookup(at, p)
      if c ~= nil then
        local ok, n = pcall(function() return c.new end)
        if ok and n ~= nil then return c, p end
      end
    end
    return nil
  end
  local noted = {}
  local function note_once(key, text)
    if noted[key] then return end
    noted[key] = true
    log(text)
  end

  -- Modhub.ModId for a decimal id string: the engine's own record, the way the ids of installed mods
  -- come back from getInstalledMods. Variants are tried in order and the first whose `value` reads back wins.
  local modid_variant
  local function make_modid(hub_id)
    local ctor, path = find_ctor(MODID_PATHS)
    if not ctor then return nil, "no_modid_ctor" end
    local variants = {
      { "new(value)", function() return ctor.new(hub_id) end },
      { "new({value})", function() return ctor.new({ value = hub_id }) end },
      { "new()+value", function() local m = ctor.new(); m.value = hub_id; return m end },
    }
    if modid_variant then
      local v = variants[modid_variant]
      local ok, m = pcall(v[2])
      if ok and m ~= nil then return m end
    end
    for i, v in ipairs(variants) do
      local ok, m = pcall(v[2])
      if ok and m ~= nil then
        local rok, val = pcall(function() return m.value end)
        if rok and tostring(val) == tostring(hub_id) then
          modid_variant = i
          note_once("modid", ("modhub ModId from %s %s: value reads back"):format(path, v[1]))
          return m
        end
        note_once("modid_bad" .. i, ("modhub ModId %s %s: value reads %s"):format(path, v[1], shape(val)))
      else
        note_once("modid_err" .. i, ("modhub ModId %s %s failed: %s"):format(path, v[1], tostring(m)))
      end
    end
    return nil, "modid_not_built"
  end

  local function make_request(paths, modid, key)
    local ctor, path = find_ctor(paths)
    if not ctor then return nil, "no_" .. key .. "_ctor" end
    local ok, req = pcall(function() return ctor.new(modid) end)
    if ok and req ~= nil then
      note_once(key, ("modhub %s from %s new(ModId)"):format(key, path))
      return req
    end
    note_once(key .. "_err", ("modhub %s %s new(ModId) failed: %s"):format(key, path, tostring(req)))
    local ok2, blank = pcall(function() return ctor.new() end)
    if ok2 and blank ~= nil then
      for _, field in ipairs({ "modId", "modhubModId", "id" }) do
        local sok = pcall(function() blank[field] = modid end)
        if sok then
          local rok, back = pcall(function() return blank[field] end)
          if rok and back ~= nil then
            note_once(key .. "_blank", ("modhub %s %s new() with .%s"):format(key, path, field))
            return blank
          end
        end
      end
    end
    return nil, key .. "_not_built"
  end

  local hub = {}
  function hub.logged_in()
    local b = be()
    if b == nil then return false end
    local ok, info = pcall(mh.getUserInfo, b)
    return ok and info ~= nil
  end

  local function call_async(fn_name, paths, key, hub_id, cb)
    local b = be()
    if b == nil then cb(false, "no_backend") return end
    local modid, why = make_modid(hub_id)
    if not modid then cb(false, why) return end
    local req, rwhy = make_request(paths, modid, key)
    if not req then cb(false, rwhy) return end
    local fn = mh[fn_name]
    if fn == nil then cb(false, "no_" .. fn_name) return end
    local called = false
    local ok, err = pcall(fn, b, req, function(result)
      called = true
      local good, reason = result_ok(result)
      note_once(key .. "_result", ("modhub %s result %s -> %s"):format(fn_name, shape(result), good and "ok" or tostring(reason)))
      cb(good, reason)
    end)
    if not ok then
      note_once(key .. "_call", ("modhub %s raised: %s"):format(fn_name, tostring(err)))
      if not called then cb(false, "call_failed") end
    end
  end

  function hub.subscribe(hub_id, cb)
    call_async("subscribeModAsync", SUBSCRIBE_PATHS, "subscribe", hub_id, cb)
  end
  -- Removes a subscription (and with it the installed copy). Used only by the test runner's automation to make
  -- a mod "missing" on a machine that already has it; never by the lobby itself.
  function hub.unsubscribe(hub_id, cb)
    call_async("unsubscribeModAsync", UNSUBSCRIBE_PATHS, "unsubscribe", hub_id, cb)
  end
  function hub.install_state(hub_id)
    local b = be()
    if b == nil then return "None" end
    local modid = make_modid(hub_id)
    if modid == nil then return "None" end
    local ok, st = pcall(mh.getModInstallState, b, modid)
    if not ok then
      note_once("state_err", "modhub getModInstallState raised: " .. tostring(st))
      return "None"
    end
    return INSTALL_STATE[st] or st
  end
  -- Text for the log: the engine's own view of the download queue (api.modhub.getModManagementState).
  function hub.management()
    local b = be()
    if b == nil then return "no_backend" end
    local ok, st = pcall(mh.getModManagementState, b)
    if not ok then return "error " .. tostring(st) end
    local parts = {}
    for _, k in ipairs({ "busy", "totalPending", "pending", "finished", "progress", "uploading" }) do
      local rok, v = pcall(function() return st[k] end)
      if rok and v ~= nil then parts[#parts + 1] = k .. "=" .. tostring(v) end
    end
    return table.concat(parts, " ")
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
