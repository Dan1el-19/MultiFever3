-- mf3_resync_core: pure Lua 5.2 driver connecting TF3's GUI `app.saveGame` / `app.loadGame`
-- to mf3_bridge's SaveBridgeChannel via framed os.getenv IPC.
-- Clean-room, zero global variables (AGENTS.md §2.6).
--
-- Unambiguous LOAD completion protocol (C++-owned generation & nonce + live world proof):
--   1. `resync.poll:<gen>` -> `LOAD:<tid>:<save>:<role>:<load_nonce>`
--   2. Lua validates save presence and sends `resync.load_begin:<tid>:<load_nonce>:<gen>`
--      BEFORE calling `app.loadGame`.
--   3. After `app.loadGame` recreates the Lua state, `resync.hello` returns
--      `OK:<new_gen>:CONFIRM:<tid>:<load_nonce>:<save>`.
--   4. Lua waits until `api.engine.util.getWorld()` >= 0 and `GameTime` (`updateCount`,
--      `tickCount`) >= 0 (live world, NOT main menu), then sends
--      `resync.loaded:<tid>:<load_nonce>:<new_gen>:<world_entity>:<update_count>:<tick_count>`.
--
-- [GRA 2026-12-04] app.saveGame(name, cb, false, true) calls cb(GameSave, boolean, table);
-- the meaning of the boolean (true = success) is still [HIPOTEZA]. [DO WERYFIKACJI W GRZE]
-- the SaveGameId built from app.findAllSavegames(app.SaveGameNamespace.getSavegame()).

local M = {}

local IPC_PREFIX = "__MF3_IPC_v1__:"

local math_floor = math.floor
local ipairs = ipairs
local math = math
local pairs = pairs
local pcall = pcall
local select = select
local table = table
local tonumber = tonumber
local tostring = tostring
local type = type

local function sanitize(msg)
  local s = tostring(msg or "error")
  s = s:gsub("[%c:]", "_")
  if #s > 160 then s = s:sub(1, 160) end
  return s
end

local function frame_request(body)
  return IPC_PREFIX .. tostring(#body) .. ":" .. body
end

local function default_transport(raw)
  if type(os) == "table" and type(os.getenv) == "function" then
    return os.getenv(raw)
  end
  return nil
end

local function safe_get(obj, key)
  local ok, val = pcall(function() return obj[key] end)
  if ok then return val end
  return nil
end

local function non_neg_int(val)
  if type(val) ~= "number" or val ~= val or val < 0 then
    return nil
  end
  return math_floor(val)
end

-- Reads live world entity and GameTime counters from `api.engine`.
-- Returns `(world_entity, update_count, tick_count)` when a world is loaded, or `nil`
-- in main menu / while loading / when api.engine is unavailable.
local function read_world_state(api)
  if api == nil then return nil end
  local engine = safe_get(api, "engine")
  if engine == nil then return nil end
  local util = safe_get(engine, "util")
  local get_world = util ~= nil and safe_get(util, "getWorld") or nil
  local get_comp = safe_get(engine, "getComponent")
  local api_type = safe_get(api, "type")
  local comp_type = api_type ~= nil and safe_get(api_type, "ComponentType") or nil
  local game_time_id = comp_type ~= nil and safe_get(comp_type, "GAME_TIME") or nil
  if get_world == nil or get_comp == nil or game_time_id == nil then
    return nil
  end
  local ok_w, world_entity = pcall(get_world)
  local w = ok_w and non_neg_int(world_entity) or nil
  if w == nil then
    return nil
  end
  local ok_gt, gt = pcall(get_comp, w, game_time_id)
  if not ok_gt or gt == nil then
    return nil
  end
  local update_count = non_neg_int(safe_get(gt, "updateCount"))
  local tick_count = non_neg_int(safe_get(gt, "tickCount"))
  if update_count == nil or tick_count == nil then
    return nil
  end
  return w, update_count, tick_count
end

local function matches_save_name(entry, target)
  if entry == nil then return false end
  local name = safe_get(entry, "saveName") or safe_get(entry, "saveGameName") or
    safe_get(entry, "name")
  if name == target then return true end
  local path = safe_get(entry, "path")
  if type(path) == "string" then
    local normalized = path:gsub("\\", "/")
    if normalized:sub(-(#target + 4)) == (target .. ".sav") then
      local before = #normalized - (#target + 4)
      if before == 0 or normalized:sub(before, before) == "/" then
        return true
      end
    end
  end
  return false
end

-- app.findAllSavegames returns SaveGameInfo {size, timestamp, path, modId, saveName}, but
-- app.loadGame takes a SaveGameId {path, saveGameName, saveGameNamespace} ([STAT] api/tealdef,
-- build 40444; the game's behaviour is still [DO WERYFIKACJI W GRZE]).
-- The id is a typed engine object (`api.type.SavegameId.new()`), not a plain table: MPFever builds it
-- that way and the engine silently drops plain tables given for typed fields (MPFever,
-- mod/mpfever_1/content/mpfever_menu.lua loadSave, GPL-3.0-or-later; see THIRD_PARTY_LICENSES.txt
-- and docs/re_notes/mpfever_blockers_40444.md §6). A plain table stays as the fallback for tests
-- and for a state without `api.type`.
local function to_save_id(info, ns, api)
  local path = safe_get(info, "path")
  local name = safe_get(info, "saveName") or safe_get(info, "saveGameName")
  local types = api ~= nil and safe_get(api, "type") or nil
  local ctor_holder = types ~= nil and (safe_get(types, "SavegameId") or safe_get(types, "SaveGameId")) or nil
  local new_fn = ctor_holder ~= nil and safe_get(ctor_holder, "new") or nil
  if new_fn ~= nil then
    local ok, id = pcall(new_fn)
    if ok and id ~= nil then
      local ok_set = pcall(function()
        id.path = path
        id.saveGameName = name
        id.saveGameNamespace = ns
      end)
      if ok_set then return id end
    end
  end
  return {
    path = path,
    saveGameName = name,
    saveGameNamespace = ns,
  }
end

local function find_save_id(app, save_name, api)
  local find_all = safe_get(app, "findAllSavegames")
  local ns_tbl = safe_get(app, "SaveGameNamespace")
  if find_all == nil then
    return nil, "missing_findAllSavegames"
  end
  local ns = nil
  if ns_tbl ~= nil then
    local getter = safe_get(ns_tbl, "getSavegame")
    if getter ~= nil then
      local ok_ns, res_ns = pcall(getter)
      if ok_ns then ns = res_ns end
    end
  end
  local ok_list, list = pcall(find_all, ns)
  if not ok_list or list == nil then
    return nil, "findAllSavegames_failed"
  end
  local ok_len, n = pcall(function() return #list end)
  if ok_len and type(n) == "number" and n > 0 then
    for i = 1, n do
      local item = safe_get(list, i)
      if matches_save_name(item, save_name) then
        return to_save_id(item, ns, api)
      end
    end
  else
    local ok_pairs, found = pcall(function()
      for _, item in pairs(list) do
        if matches_save_name(item, save_name) then return item end
      end
      return nil
    end)
    if ok_pairs and found ~= nil then
      return to_save_id(found, ns, api)
    end
  end
  return nil, "save_not_found"
end

function M.new(opts)
  opts = opts or {}
  local transport = opts.transport or default_transport
  local log_fn = opts.log or function() end

  local self = {
    gen = nil,
    loading_tid = nil,
    saving_tid = nil,
    pending_confirm = nil,
  }

  local function send(body)
    local ok, reply = pcall(transport, frame_request(body))
    if not ok then return nil end
    return reply
  end

  -- Returns the bridge's reply to `resync.done` (nil when the transport failed).
  local function report_done(tid, op, ok, detail_or_world)
    if ok then
      if type(detail_or_world) == "table" then
        return send("resync.done:" .. tostring(tid) .. ":" .. op .. ":ok:" ..
          tostring(detail_or_world.world) .. ":" ..
          tostring(detail_or_world.update_count) .. ":" ..
          tostring(detail_or_world.tick_count))
      end
      return send("resync.done:" .. tostring(tid) .. ":" .. op .. ":ok")
    end
    return send("resync.done:" .. tostring(tid) .. ":" .. op .. ":err:" .. sanitize(detail_or_world))
  end

  -- Reports a save result and logs it once: `MF3RESYNC save reported tid=.. ok=1|0 reply=..`
  -- (plus ` detail=..` for a failure).
  local function report_save(tid, ok, detail_or_world)
    local reply = report_done(tid, "save", ok, detail_or_world)
    local line = "MF3RESYNC save reported tid=" .. tostring(tid) .. " ok=" .. (ok and "1" or "0") ..
      " reply=" .. tostring(reply)
    if not ok then line = line .. " detail=" .. sanitize(detail_or_world) end
    log_fn(line)
  end

  -- Up to 8 string keys of a table (sorted) with value types, for the diagnostic line:
  -- `k=number`, short strings (<= 40 chars) as `k=string(text)`. Never throws.
  local function summarize_table(tbl)
    local ok, parts = pcall(function()
      local keys = {}
      for k in pairs(tbl) do
        if type(k) == "string" then keys[#keys + 1] = k end
      end
      table.sort(keys)
      local out = {}
      for i = 1, math.min(#keys, 8) do
        local v = tbl[keys[i]]
        local item = sanitize(keys[i]) .. "=" .. type(v)
        if type(v) == "string" and #v <= 40 then item = item .. "(" .. sanitize(v) .. ")" end
        out[#out + 1] = item
      end
      return out
    end)
    if not ok or #parts == 0 then return nil end
    return table.concat(parts, ",")
  end

  -- `MF3RESYNC save cb tid=.. args=<n>[ types=t1,t2,..][ flag=true|false][ keys=k=type,..]`:
  -- what the game passes to the app.saveGame callback. [GRA 2026-12-04] the game calls it as
  -- (GameSave userdata, boolean, table); api/tealdef says `function()` [STAT]. `flag` is the
  -- boolean second argument, `keys` summarizes the first table among arguments 2..n.
  local function log_save_cb(tid, u_before, u_after, ...)
    local n = select("#", ...)
    local line = "MF3RESYNC save cb tid=" .. tostring(tid) .. " args=" .. tostring(n)
    if n > 0 then
      local types = {}
      for i = 1, n do types[i] = type((select(i, ...))) end
      line = line .. " types=" .. table.concat(types, ",")
      local flag = select(2, ...)
      if type(flag) == "boolean" then line = line .. " flag=" .. tostring(flag) end
      for i = 2, n do
        local arg = select(i, ...)
        if type(arg) == "table" then
          local keys = summarize_table(arg)
          if keys ~= nil then line = line .. " keys=" .. keys end
          break
        end
      end
    end
    line = line .. " u_before=" .. tostring(u_before) .. " u_after=" .. tostring(u_after)
    log_fn(line)
  end

  -- Decides the save result from the callback arguments. [GRA] the game passes
  -- (GameSave, boolean, table): a boolean second argument decides. Otherwise (tealdef shape
  -- `function()` or an older error-text shape) a non-empty string first argument is an error
  -- text and everything else is success. Returns `ok, detail`.
  local function interpret_save_cb(...)
    local first, flag, extra = ...
    if type(flag) == "boolean" then
      if flag then return true end
      local detail = "save_flag_false"
      if type(extra) == "table" then
        for _, key in ipairs({ "error", "err", "message", "reason" }) do
          local v = safe_get(extra, key)
          if type(v) == "string" and v ~= "" then
            detail = detail .. "_" .. v
            break
          end
        end
      end
      return false, detail
    end
    if type(first) == "string" and first ~= "" then return false, first end
    return true
  end

  local function handle_save(app, api, tid, save_name)
    self.saving_tid = tid
    log_fn("MF3RESYNC save start tid=" .. tostring(tid) .. " name=" .. tostring(save_name))
    if type(app) ~= "table" and type(app) ~= "userdata" then
      self.saving_tid = nil
      report_save(tid, false, "app_unavailable")
      return
    end
    local save_fn = safe_get(app, "saveGame")
    if save_fn == nil then
      self.saving_tid = nil
      report_save(tid, false, "missing_saveGame")
      return
    end
    local saved_w, saved_u, saved_t = read_world_state(api)
    local completed = false
    -- Vararg on purpose: api/tealdef says `function()`, but log what the game really passes.
    local function on_saved(...)
      if completed then return end
      completed = true
      local _, u_after = read_world_state(api)
      log_save_cb(tid, saved_u, u_after, ...)
      local saved_ok, fail_detail = interpret_save_cb(...)
      if self.saving_tid == tid then self.saving_tid = nil end
      if saved_ok then
        -- The simulation keeps running while the save is written, so the callback-time state
        -- is ahead of the file. The state read before app.saveGame is the lower bound the
        -- saved file satisfies (updateCount >= u_before); use it as the proof.
        local w, u, tc = saved_w, saved_u, saved_t
        if w == nil then
          w, u, tc = read_world_state(api)
        end
        if w ~= nil then
          report_save(tid, true, { world = w, update_count = u, tick_count = tc })
        else
          report_save(tid, true)
        end
      else
        report_save(tid, false, fail_detail)
      end
    end
    local ok, err = pcall(save_fn, save_name, on_saved, false, true)
    if not ok then
      log_fn("MF3RESYNC save pcall failed tid=" .. tostring(tid) .. " err=" .. sanitize(err))
      if not completed then
        completed = true
        self.saving_tid = nil
        report_save(tid, false, err)
      end
    end
  end

  local function handle_load(app, api, tid, save_name, role, load_nonce)
    if type(app) ~= "table" and type(app) ~= "userdata" then
      report_done(tid, "load", false, "app_unavailable")
      return
    end
    local load_fn = safe_get(app, "loadGame")
    if load_fn == nil then
      report_done(tid, "load", false, "missing_loadGame")
      return
    end
    local save_id, find_err = find_save_id(app, save_name, api)
    if save_id == nil then
      report_done(tid, "load", false, find_err or "save_not_found")
      return
    end
    local ack = send("resync.load_begin:" .. tostring(tid) .. ":" .. tostring(load_nonce) .. ":" ..
      tostring(self.gen))
    if ack ~= "OK" then
      log_fn("MF3RESYNC load_begin rejected tid=" .. tostring(tid) .. " reply=" .. tostring(ack))
      report_done(tid, "load", false, ack or "load_begin_failed")
      return
    end
    self.loading_tid = tid
    log_fn("MF3RESYNC loading save=" .. save_name .. " tid=" .. tostring(tid) ..
      " role=" .. tostring(role) .. " nonce=" .. tostring(load_nonce))
    local ok, err = pcall(load_fn, save_id, false)
    if not ok then
      self.loading_tid = nil
      report_done(tid, "load", false, err)
    end
  end

  local function try_confirm_loaded(api)
    local pending = self.pending_confirm
    if pending == nil then
      return true
    end
    local w, u, tc = read_world_state(api)
    if w == nil then
      -- World is not live yet (e.g. main menu or still initializing); wait for next guiUpdate.
      return false
    end
    local reply = send("resync.loaded:" .. pending.tid .. ":" .. pending.nonce .. ":" ..
      tostring(self.gen) .. ":" .. tostring(w) .. ":" .. tostring(u) .. ":" .. tostring(tc))
    if reply == "OK" then
      log_fn("MF3RESYNC load confirmed tid=" .. pending.tid .. " world=" .. tostring(w) ..
        " updateCount=" .. tostring(u) .. " tickCount=" .. tostring(tc))
      self.pending_confirm = nil
      return true
    end
    if reply ~= "ERR:no_world" then
      log_fn("MF3RESYNC load confirm rejected tid=" .. pending.tid .. " reply=" .. tostring(reply) ..
        " updateCount=" .. tostring(u))
      self.pending_confirm = nil
    end
    return false
  end

  function self.gui_update(app, api)
    if self.gen == nil then
      local reply = send("resync.hello")
      if type(reply) ~= "string" then return false end
      local gen, c_tid, c_nonce, c_save =
        reply:match("^OK:(%d+):CONFIRM:(%d+):(%d+):([A-Za-z0-9_%-]+)$")
      if gen then
        self.gen = gen
        self.pending_confirm = { tid = c_tid, nonce = c_nonce, save_name = c_save }
        log_fn("MF3RESYNC connected gen=" .. gen .. " awaiting world proof for tid=" .. c_tid)
      else
        gen = reply:match("^OK:(%d+)$")
        if not gen then return false end
        self.gen = gen
        log_fn("MF3RESYNC connected gen=" .. gen)
      end
    end

    if self.pending_confirm ~= nil then
      if not try_confirm_loaded(api) then
        return true
      end
    end

    local reply = send("resync.poll:" .. self.gen)
    if type(reply) ~= "string" or reply == "NONE" then
      return true
    end

    local cancel_tid = reply:match("^CANCEL:(%d+)$")
    if cancel_tid then
      if self.loading_tid == cancel_tid then self.loading_tid = nil end
      if self.saving_tid == cancel_tid then self.saving_tid = nil end
      if self.pending_confirm and self.pending_confirm.tid == cancel_tid then
        self.pending_confirm = nil
      end
      return true
    end

    local save_tid, save_name = reply:match("^SAVE:(%d+):([A-Za-z0-9_%-]+)$")
    if save_tid and save_name then
      handle_save(app, api, save_tid, save_name)
      return true
    end

    local load_tid, load_name, role, load_nonce =
      reply:match("^LOAD:(%d+):([A-Za-z0-9_%-]+):([a-z]+):(%d+)$")
    if load_tid and load_name and load_nonce then
      handle_load(app, api, load_tid, load_name, role, load_nonce)
      return true
    end

    return true
  end

  function self.trigger_resync(reason)
    local req = "resync.trigger"
    if type(reason) == "string" and reason ~= "" then
      req = "resync.trigger:" .. reason
    end
    local reply = send(req)
    if type(reply) ~= "string" then
      return false, "bridge_absent"
    end
    if reply:sub(1, 3) == "OK:" then
      return true, reply:sub(4)
    end
    return false, reply
  end

  function self.resync_status()
    local reply = send("resync.status")
    if type(reply) ~= "string" then
      return nil, "bridge_absent"
    end
    if reply:sub(1, 3) == "OK:" then
      return reply:sub(4), nil
    end
    return nil, reply
  end

  function self.force_desync()
    local reply = send("resync.force_desync")
    if type(reply) ~= "string" then
      return false, "bridge_absent"
    end
    if reply:sub(1, 3) == "OK:" then
      return true, reply:sub(4)
    end
    return false, reply
  end

  return self
end

return M
