-- mf3_menu_manifest: host side. Builds the mod manifest of docs/research/mod_sync.md §2 from the
-- SaveGameData that app.getSavegameInfo returns, and classifies every mod (§5 CLASSIFY_SOURCES and
-- REJECT_UNSUPPORTED). Pure: no game calls.
--
-- Field names of the game's SaveGameData / GameModDesc are read tolerantly (several candidate names)
-- because they are not fixed by a probe yet: [TO VERIFY] M7 (docs/research/menu_tile.md §7).

local M = {}

M.CODES = { UNSUPPORTED_LOCAL_MOD = "HOST_UNSUPPORTED_LOCAL_MOD", MODPARAM = "MODPARAM_NOT_INTEGER" }

-- MF3's own mods, present on every PC (manifest part mp_self). Matched by modId.
M.DEFAULT_MP_SELF = {
  mf3_menu_1 = true, mf3_bridge_1 = true, mf3_ui_1 = true, mf3_resync_1 = true, mf3_auto_1 = true,
}

local pcall, type, tostring, floor = pcall, type, tostring, math.floor

local function safe_get(t, k)
  if t == nil then return nil end
  local ok, v = pcall(function() return t[k] end)
  if ok then return v end
  return nil
end

local function pick(t, ...)
  for i = 1, select("#", ...) do
    local v = safe_get(t, (select(i, ...)))
    if v ~= nil then return v end
  end
  return nil
end

-- A Mod.ModId may be a string or a record with a `name` field.
local function id_of(x)
  if type(x) == "string" then return x end
  local n = pick(x, "name", "modId", "id")
  if type(n) == "string" then return n end
  return nil
end

local function hub_id_of(x)
  if x == nil then return nil end
  if type(x) == "string" then return x ~= "" and x or nil end
  local v = pick(x, "value")
  if type(v) == "string" and v ~= "" then return v end
  return nil
end

local function each(list, fn)
  if list == nil then return end
  local n = pick(list, "n") or #list
  local ok = pcall(function()
    for i = 1, n do fn(list[i], i) end
  end)
  return ok
end

function M.classify(source, mod_id, mp_self)
  if mp_self and mp_self[mod_id] then return "mp_self" end
  if source == "BuiltInMods" then return "builtin" end
  if source == "DLC" then return "dlc" end
  if source == "mod.io" then return "modhub" end
  return "local" -- UserMods, StagingArea, anything unknown: not supported in v1
end

-- Reads the pieces the manifest needs. Returns { mods = {ids in load order}, descs = {[id]=desc},
-- dlcs = {names}, mod_params = {[id]={[key]=int}}, bad_param = id|nil }.
function M.normalize(info)
  local out = { mods = {}, descs = {}, dlcs = {}, mod_params = {} }
  local meta = pick(info, "metadata")
  each(pick(meta, "gameModDescs", "modDescs"), function(d)
    local id = id_of(pick(d, "modId", "id", "name"))
    if id then
      out.descs[id] = {
        source = pick(d, "modSource", "source"),
        modhub_mod_id = hub_id_of(pick(d, "modhubModId", "modHubModId")),
        name = pick(d, "name", "title"),
      }
    end
  end)
  each(pick(info, "mods"), function(m)
    local id = id_of(m)
    if id then out.mods[#out.mods + 1] = id end
  end)
  local params = pick(info, "modParams")
  if params ~= nil then
    pcall(function()
      for mod_id, kv in pairs(params) do
        local dst = {}
        for k, v in pairs(kv) do
          if type(v) == "number" then
            if v ~= floor(v) then out.bad_param = out.bad_param or tostring(mod_id) else dst[tostring(k)] = v end
          end
        end
        out.mod_params[tostring(mod_id)] = dst
      end
    end)
  end
  return out
end

-- opts.mp_self (set of modIds, default DEFAULT_MP_SELF), opts.mp_version.
-- Returns { ok, manifest, blocked, code }. `manifest` is sent to the bridge in lobby.host; the
-- bridge adds content hashes (it owns file access).
function M.build(info, opts)
  opts = opts or {}
  local mp_self = opts.mp_self or M.DEFAULT_MP_SELF
  local n = M.normalize(info)
  local manifest = { rev = 1, mods = {}, dlcs = {}, mod_params = n.mod_params, mp_self = { version = opts.mp_version or "" } }
  local blocked = {}
  local seen = {}
  for _, id in ipairs(n.mods) do
    seen[id] = true
    local d = n.descs[id] or {}
    local kind = M.classify(d.source, id, mp_self)
    if kind == "dlc" then
      manifest.dlcs[#manifest.dlcs + 1] = id
    else
      local order = #manifest.mods + 1
      manifest.mods[order] = {
        mod_id = id, kind = kind, source = d.source or "", name = d.name or "",
        modhub_mod_id = d.modhub_mod_id or "", order = order,
      }
      if kind == "local" then blocked[#blocked + 1] = { mod_id = id, source = d.source or "unknown" } end
    end
  end
  -- DLCs are listed in the descriptor vector but may be absent from info.mods
  for id, d in pairs(n.descs) do
    if not seen[id] and d.source == "DLC" then manifest.dlcs[#manifest.dlcs + 1] = id end
  end
  table.sort(manifest.dlcs)
  if #blocked > 0 then return { ok = false, manifest = manifest, blocked = blocked, code = M.CODES.UNSUPPORTED_LOCAL_MOD } end
  if n.bad_param then return { ok = false, manifest = manifest, blocked = {}, code = M.CODES.MODPARAM, detail = n.bad_param } end
  return { ok = true, manifest = manifest, blocked = {} }
end

return M
