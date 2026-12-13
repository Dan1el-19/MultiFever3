-- mf3_menu_loader: menu -> world. Builds the SavegameId and SaveGameDetails, then
-- app.setWaitForStartReadyGame() + app.loadGame(id, false, details) (menu_tile.md §4.3 H5, §4.4 J7).
-- The world then waits for app.startReadyGame(), which only the gate releases.
--
-- Everything that touches game types goes through `env` so tests can fake it:
--   env.app, env.api (api.type.SavegameId.new, api.type.SaveGameDetails.new),
--   env.saves.find(name) -> save ref {id fields} | nil     (app.findAllSavegames, filtered by name)
--   env.saves.info(ref, cb(info|nil, err))                 (app.getSavegameInfo is asynchronous)
--   env.make_mod_id(name) -> value stored in details.mods  (identity by default; [TO VERIFY] M8)
-- Mods in `details` come from the host's manifest (load order and modParams); MF3's own mods are
-- appended when the save does not list them, as the game's load screen and MPFever do.

local M = {}
M.__index = M

function M.new(env)
  return setmetatable({ env = env, status = "idle" }, M)
end

local function ensure_mp(ids, present, mp_ids)
  for _, id in ipairs(mp_ids or {}) do
    if not present[id] then
      ids[#ids + 1] = id
      present[id] = true
    end
  end
end

-- Pure helper (tested): list of mod ids for details.mods.
function M.mod_list(manifest, mp_ids)
  local ids, present = {}, {}
  for _, d in ipairs(manifest and manifest.dlcs or {}) do
    ids[#ids + 1] = d
    present[d] = true
  end
  for _, m in ipairs(manifest and manifest.mods or {}) do
    if not present[m.mod_id] then
      ids[#ids + 1] = m.mod_id
      present[m.mod_id] = true
    end
  end
  ensure_mp(ids, present, mp_ids)
  return ids
end

-- save: { id = <ref given back by env.saves>, name = "..." } for the host (its own selection) or
-- { name = "..." } for a joiner (looked up locally by name).
function M:begin(save, manifest, mp_ids)
  local env = self.env
  if self.status ~= "idle" and self.status ~= "error" then return nil, "busy" end
  self.error, self.status = nil, "resolving"
  local ref = save.id
  if ref == nil then
    ref = env.saves.find(save.name)
    if ref == nil then
      self.status, self.error = "error", "SAVE_NOT_FOUND"
      return nil, "SAVE_NOT_FOUND"
    end
  end
  local ok, err = pcall(env.saves.info, ref, function(info, ierr)
    if self.status ~= "resolving" then return end
    if info == nil then
      self.status, self.error = "error", ierr or "SAVE_INFO_FAILED"
      return
    end
    local cok, cerr = pcall(function()
      local details = env.api.type.SaveGameDetails.new(info)
      local mk = env.make_mod_id or function(n) return n end
      local mods = {}
      for i, id in ipairs(M.mod_list(manifest, mp_ids)) do mods[i] = mk(id) end
      details.mods = mods
      if manifest and manifest.mod_params then details.modParams = manifest.mod_params end
      env.app.setWaitForStartReadyGame()
      env.app.loadGame(ref, false, details)
    end)
    if cok then
      self.status = "loading"
    else
      self.status, self.error = "error", "LOAD_FAILED:" .. tostring(cerr)
    end
  end)
  if not ok then
    self.status, self.error = "error", "SAVE_INFO_FAILED"
    return nil, "SAVE_INFO_FAILED"
  end
  return true
end

-- "idle" | "resolving" | "loading" | "ready" | "error"
-- While loading, what the poll reads is logged when it changes (waiting flag, progress in steps of 5 %,
-- an error of the call), so that a load that never reports ready can be told from one that was never polled.
function M:poll()
  if self.status == "loading" then
    local env = self.env
    local log = env.log or function() end
    local wok, waiting, pok, progress
    wok, waiting = pcall(function() return env.app.isWaitForStartReadyGame() end)
    pok, progress = pcall(function() return env.app.getProgressMonitor():getProgress() end)
    local key = tostring(wok and waiting) .. "|" .. tostring(pok and type(progress) == "number" and math.floor(progress * 20) or progress)
    if key ~= self.poll_key then
      self.poll_key = key
      log(("load poll: waiting=%s progress=%s"):format(
        wok and tostring(waiting) or ("error " .. tostring(waiting)),
        pok and tostring(progress) or ("error " .. tostring(progress))))
    end
    if wok and pok and waiting and type(progress) == "number" and progress >= 1 then self.status = "ready" end
  end
  return self.status, self.error
end

return M
