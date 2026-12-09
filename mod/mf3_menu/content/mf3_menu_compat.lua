-- mf3_menu_compat: status of detected mods for the lobby ("detected mods" screen, D-110). Pure Lua: the
-- list is data (mf3_menu_compat_data, generated from docs/compat/compatibility.json), the game is reached
-- by nobody here. Every lookup is total: malformed input degrades to "untested", nothing throws.
--
-- Statuses (docs/COMPATIBILITY.md):
--   compatible  an entry says it works for the game build and mod version
--   untested    not listed, or listed only for another game build / mod version
--   broken      an entry says it does not work, or the mod is another multiplayer mod (unsupported)
-- Mod ids are matched without their revision suffix ("mpfever_1" -> "mpfever") and case-insensitively.

local M = {}
M.__index = M

local type, tostring, ipairs, pairs, pcall = type, tostring, ipairs, pairs, pcall
local setmetatable = setmetatable

M.STATUSES = { "compatible", "untested", "broken" }
M.TONE = { compatible = "ok", untested = "warn", broken = "error" }

M.MESSAGES = {
  MULTIPLAYER_MOD = "%s is another multiplayer mod. Running MultiFever3 together with it is not supported. Disable it before starting a session.",
  MULTIPLAYER_MODS = "Other multiplayer mods detected: %s. Running MultiFever3 together with them is not supported. Disable them before starting a session.",
  DATA_MISSING = "The compatibility list could not be read; mod statuses are unavailable.",
}

local REASON_TEXT = {
  MULTIPLAYER_MOD = "other multiplayer mod, unsupported",
  LISTED = "listed",
  BUILD_UNKNOWN = "game build not recorded for this entry",
  BUILD_OTHER = "listed for another game build",
  VERSION_UNKNOWN = "mod version unknown",
  VERSION_OTHER = "listed for another mod version",
  NOT_LISTED = "not in the compatibility list",
}

-- "Mod_Name_12" -> "mod_name"; non-strings give nil.
function M.base_id(id)
  if type(id) ~= "string" or id == "" then return nil end
  local base = id:lower():gsub("_%d+$", "")
  if base == "" then return nil end
  return base
end

local function valid_data(data)
  if type(data) ~= "table" or data.schema ~= 1 then return false end
  if type(data.multiplayer_mods) ~= "table" or type(data.entries) ~= "table" then return false end
  return true
end

-- Returns the list object or nil + a reason; the caller keeps working without statuses.
function M.new(data)
  if not valid_data(data) then return nil, "bad_data" end
  local self = setmetatable({ rev = tostring(data.rev or data.data_rev or ""), mp = {}, by_id = {} }, M)
  for _, m in ipairs(data.multiplayer_mods) do
    if type(m) == "table" and type(m.id) == "string" then
      self.mp[m.id] = { id = m.id, name = type(m.name) == "string" and m.name or m.id }
    end
  end
  for _, e in ipairs(data.entries) do
    if type(e) == "table" and type(e.id) == "string" and (e.status == "compatible" or e.status == "broken") then
      local list = self.by_id[e.id]
      if not list then list = {}; self.by_id[e.id] = list end
      list[#list + 1] = e
    end
  end
  return self
end

function M.message(code, arg)
  local t = M.MESSAGES[code]
  if not t then return code end
  if t:find("%%s") then return (t:format(tostring(arg or "?"))) end
  return t
end

function M:is_multiplayer(mod_id)
  local b = M.base_id(mod_id)
  return b ~= nil and self.mp[b] ~= nil, b and self.mp[b] or nil
end

local function number_or_nil(v)
  if type(v) == "number" and v == v then return v end
  return nil
end

-- ctx: { build = integer|nil, version = string|nil } for the mod being looked up.
-- Returns { status, reason, text, name, note, issue, multiplayer }.
function M:lookup(mod_id, ctx)
  ctx = type(ctx) == "table" and ctx or {}
  local base = M.base_id(mod_id)
  local res = { status = "untested", reason = "NOT_LISTED", multiplayer = false }
  if not base then
    res.text = REASON_TEXT.NOT_LISTED
    return res
  end
  local mp = self.mp[base]
  if mp then
    res.status, res.reason, res.multiplayer, res.name = "broken", "MULTIPLAYER_MOD", true, mp.name
    res.text = REASON_TEXT.MULTIPLAYER_MOD
    return res
  end
  local build, version = number_or_nil(ctx.build), type(ctx.version) == "string" and ctx.version or nil
  for _, e in ipairs(self.by_id[base] or {}) do
    local reason
    local lo, hi = number_or_nil(e.build_min), number_or_nil(e.build_max)
    if lo or hi then
      if build == nil then reason = "BUILD_UNKNOWN"
      elseif (lo and build < lo) or (hi and build > hi) then reason = "BUILD_OTHER" end
    end
    if not reason and type(e.version) == "string" and e.version ~= "" then
      if version == nil then reason = "VERSION_UNKNOWN"
      elseif version ~= e.version then reason = "VERSION_OTHER" end
    end
    if not reason then
      res.status, res.reason, res.name, res.note, res.issue = e.status, "LISTED", e.name, e.note, e.issue
      res.text = e.status == "broken" and (e.note ~= nil and e.note ~= "" and e.note or "recorded as not working") or REASON_TEXT.LISTED
      return res
    end
    if res.reason == "NOT_LISTED" then res.reason = reason end -- first near miss explains the "untested"
  end
  res.text = REASON_TEXT[res.reason]
  return res
end

local ORDER = { broken = 1, untested = 2, compatible = 3 }

-- Third-party kinds get a status; the game's own and MF3's mods are only counted.
local COUNTED_ONLY = { builtin = "builtin", mp_self = "mf3", dlc = "dlc" }

-- candidates: list of { mod_id, name?, kind?, version?, where? }
-- ctx: { build = integer|nil }
-- Returns { rows, counts, multiplayer, hidden, total, text, tone }:
--   rows         third-party mods, broken first, then untested, then compatible, then by name
--   counts       { compatible, untested, broken } over rows
--   multiplayer  rows that are another multiplayer mod (subset of rows, also when only installed)
--   hidden       { builtin, mf3, dlc } counts of mods that carry no status
function M:report(candidates, ctx)
  ctx = type(ctx) == "table" and ctx or {}
  local rep = {
    rows = {}, counts = { compatible = 0, untested = 0, broken = 0 }, multiplayer = {},
    hidden = { builtin = 0, mf3 = 0, dlc = 0 }, total = 0,
  }
  local seen = {}
  for _, c in ipairs(type(candidates) == "table" and candidates or {}) do
    if type(c) == "table" and type(c.mod_id) == "string" and not seen[c.mod_id] then
      seen[c.mod_id] = true
      rep.total = rep.total + 1
      local hide = COUNTED_ONLY[c.kind]
      if hide and not self:is_multiplayer(c.mod_id) then
        rep.hidden[hide] = rep.hidden[hide] + 1
      else
        local r = self:lookup(c.mod_id, { build = ctx.build, version = c.version })
        local row = {
          mod_id = c.mod_id, name = (type(c.name) == "string" and c.name ~= "") and c.name or (r.name or c.mod_id),
          kind = c.kind, where = c.where, status = r.status, reason = r.reason, text = r.text,
          note = r.note, issue = r.issue, multiplayer = r.multiplayer,
        }
        rep.rows[#rep.rows + 1] = row
        rep.counts[r.status] = rep.counts[r.status] + 1
        if r.multiplayer then rep.multiplayer[#rep.multiplayer + 1] = row end
      end
    end
  end
  table.sort(rep.rows, function(a, b)
    if ORDER[a.status] ~= ORDER[b.status] then return ORDER[a.status] < ORDER[b.status] end
    if a.name:lower() ~= b.name:lower() then return a.name:lower() < b.name:lower() end
    return a.mod_id < b.mod_id
  end)
  local c = rep.counts
  rep.text = ("Mods: %d compatible, %d untested, %d broken"):format(c.compatible, c.untested, c.broken)
  rep.tone = c.broken > 0 and "error" or (c.untested > 0 and "warn" or "ok")
  return rep
end

-- Names of the detected multiplayer mods in a report, e.g. "MPFever, TPF3-MP".
function M.multiplayer_names(rep)
  local names = {}
  for i, r in ipairs(rep and rep.multiplayer or {}) do names[i] = r.name end
  return table.concat(names, ", ")
end

return M
