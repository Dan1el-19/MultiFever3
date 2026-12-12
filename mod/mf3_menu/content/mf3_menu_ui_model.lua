-- mf3_menu_ui_model: pure view-model helpers of the MF3 UI kit (D-106). They turn the bridge snapshot
-- and the mod check results into plain tables that the kit components draw. No game calls and no ui
-- calls, so every rule here is covered by tests/lua/test_menu.lua. Nothing throws on malformed input:
-- unknown or missing data degrades to the "unknown" presentation.

local M = {}

local type, tostring, floor = type, tostring, math.floor

-- Ping --------------------------------------------------------------------------------------------

local function valid_ms(ms)
  return type(ms) == "number" and ms == ms and ms >= 0 and ms < 2 ^ 53 and ms == floor(ms)
end

-- Returns level ("good"|"fair"|"poor"|"unknown") and number of lit bars (0 for unknown).
function M.ping_level(theme, ms)
  if not valid_ms(ms) then return "unknown", 0 end
  local p = theme.PING
  if ms <= p.good_ms then return "good", p.bars end
  if ms <= p.fair_ms then return "fair", p.bars - 2 end
  return "poor", 1
end

function M.ping_text(theme, ms)
  if not valid_ms(ms) then return theme.GLYPH.unknown .. " ms" end
  if ms > theme.PING.display_max_ms then return theme.PING.display_max_ms .. "+ ms" end
  return ms .. " ms"
end

-- ASCII bars, e.g. "[|||.]"; used when the adapter has no bar primitive.
function M.ping_ascii(theme, bars)
  local g, n = theme.GLYPH, theme.PING.bars
  bars = type(bars) == "number" and math.max(0, math.min(n, floor(bars))) or 0
  return "[" .. g.bar_on:rep(bars) .. g.bar_off:rep(n - bars) .. "]"
end

function M.ping(theme, ms)
  local level, bars = M.ping_level(theme, ms)
  return {
    level = level, bars = bars, max_bars = theme.PING.bars, tone = theme.PING_TONE[level],
    text = M.ping_text(theme, ms), ascii = M.ping_ascii(theme, bars),
  }
end

-- Names ---------------------------------------------------------------------------------------------

-- Cuts at a UTF-8 character boundary (never inside a multi-byte sequence).
function M.short_name(theme, name)
  name = type(name) == "string" and name or "?"
  if name == "" then return "?" end
  local max = theme.NAME_MAX_BYTES
  if #name <= max then return name end
  local cut = max
  while cut > 0 do
    local b = name:byte(cut + 1)
    if b and b >= 0x80 and b < 0xC0 then cut = cut - 1 else break end
  end
  return name:sub(1, cut) .. theme.GLYPH.ellipsis
end

-- Players -------------------------------------------------------------------------------------------

-- players: snapshot.players ({ name, ready, loaded, self, ping_ms }); phase: snapshot.phase.
-- Order is kept as the bridge reports it (the bridge decides the order, the host first).
function M.player_rows(theme, players, phase)
  local rows = {}
  if type(players) ~= "table" then return rows end
  for i, p in ipairs(players) do
    if type(p) == "table" then
      local status, tone
      if phase == "loading" or phase == "started" then
        if p.loaded == true then status, tone = "loaded", "ok" else status, tone = "loading", "warn" end
      elseif p.ready == true then
        status, tone = "ready", "ok"
      else
        status, tone = "waiting", "muted"
      end
      rows[#rows + 1] = {
        index = i, name = M.short_name(theme, p.name), self = p.self == true,
        marker = p.self == true and theme.GLYPH.self or theme.GLYPH.other,
        status = status, tone = tone, ping = M.ping(theme, p.ping_ms),
      }
    end
  end
  return rows
end

-- Mods ----------------------------------------------------------------------------------------------

local OK_STATES = { MATCH = true, DLC_OK = true }
local BAD_STATES = {
  MISSING_MODHUB = true, MISSING_DLC = true, MISSING_BUILTIN = true, HASH_MISMATCH = true,
  HOST_OUTDATED_MOD = true, STAGING_OVERRIDE = true, MP_MOD_MISMATCH = true, LOCAL_UNSUPPORTED = true,
}
local DOWNLOADING = { queued = true, subscribing = true, downloading = true, installed = true }

-- diff: modcheck.diff result (nil before the manifest arrived); dl: Downloader summary or nil.
-- Returns counts, a state ("waiting"|"checking"|"ready"|"downloading"|"blocked"|"restart") and a tone.
function M.mod_summary(diff, dl)
  local s = { total = 0, ok = 0, pending = 0, downloading = 0, problems = 0, state = "waiting", tone = "muted" }
  if type(diff) ~= "table" or type(diff.entries) ~= "table" then
    s.text = "Mods: waiting for the host's list"
    return s
  end
  local items = type(dl) == "table" and type(dl.items) == "table" and dl.items or {}
  for _, e in ipairs(diff.entries) do
    s.total = s.total + 1
    local it = items[e.mod_id]
    if OK_STATES[e.state] or (it and it.state == "visible") then
      s.ok = s.ok + 1
    elseif it and DOWNLOADING[it.state] then
      s.downloading = s.downloading + 1
    elseif e.state == "PENDING" then
      s.pending = s.pending + 1
    elseif BAD_STATES[e.state] or (it and (it.state == "failed" or it.state == "invisible")) then
      s.problems = s.problems + 1
    else
      s.pending = s.pending + 1
    end
  end
  if type(dl) == "table" and dl.state == "restart_required" then
    s.state, s.tone = "restart", "error"
  elseif s.problems > 0 then
    s.state, s.tone = "blocked", "error"
  elseif s.downloading > 0 then
    s.state, s.tone = "downloading", "accent"
  elseif s.pending > 0 then
    s.state, s.tone = "checking", "warn"
  else
    s.state, s.tone = "ready", "ok"
  end
  local label = {
    ready = "all match the host", checking = "checking", downloading = "downloading",
    blocked = s.problems .. " need attention", restart = "restart required",
  }
  s.text = "Mods: " .. s.ok .. "/" .. s.total .. " " .. label[s.state]
  return s
end

-- Detected mods (D-110) ---------------------------------------------------------------------------

local COMPAT_TONE = { compatible = "ok", untested = "warn", broken = "error" }

-- rep: mf3_menu_compat report (nil tolerated). Returns { rows, text, tone, empty }; a row is
-- { name, status, status_tone, detail }. Names are shortened like player names.
function M.compat_view(theme, rep)
  local v = { rows = {}, text = "Mods: no list", tone = "muted", empty = true }
  if type(rep) ~= "table" or type(rep.rows) ~= "table" then return v end
  v.text, v.tone = type(rep.text) == "string" and rep.text or v.text, type(rep.tone) == "string" and rep.tone or "muted"
  for _, r in ipairs(rep.rows) do
    if type(r) == "table" then
      local status = COMPAT_TONE[r.status] and r.status or "untested"
      local detail = ""
      if type(r.issue) == "string" and r.issue ~= "" then detail = r.issue
      elseif status ~= "compatible" and type(r.text) == "string" then detail = r.text end
      v.rows[#v.rows + 1] = {
        name = M.short_name(theme, r.name or r.mod_id), status = status, status_tone = COMPAT_TONE[status],
        detail = detail, where = r.where,
      }
    end
  end
  v.empty = #v.rows == 0
  return v
end

-- Session --------------------------------------------------------------------------------------------

local PHASE = {
  idle = { "idle", "muted" }, hosting = { "hosting", "accent" }, connecting = { "connecting", "warn" },
  lobby = { "lobby", "ok" }, loading = { "loading", "warn" }, started = { "running", "ok" },
  closed = { "closed", "muted" },
}

-- snap: bridge snapshot or nil; bridge_error: string or nil.
function M.session_summary(snap, bridge_error)
  if bridge_error then
    return { phase = "offline", text = "Bridge unavailable", tone = "error", role = nil, players = 0 }
  end
  if type(snap) ~= "table" then
    return { phase = "idle", text = "Not in a session", tone = "muted", role = nil, players = 0 }
  end
  local p = PHASE[snap.phase] or { tostring(snap.phase or "idle"), "muted" }
  local s = {
    phase = snap.phase or "idle", text = p[1], tone = p[2], role = snap.role,
    players = type(snap.players) == "table" and #snap.players or 0,
  }
  if type(snap.error) == "table" and snap.error.code then
    s.tone, s.error = "error", tostring(snap.error.code)
  end
  if type(snap.save) == "table" then
    s.save = type(snap.save.name) == "string" and snap.save.name or nil
    if snap.save.match == "mismatch" then s.save_warn = "save differs from the host's" end
    local t = snap.save.transfer
    if type(t) == "table" and (t.state == "requested" or t.state == "receiving") then
      s.save_warn = "downloading the host's save"
    end
  end
  return s
end

return M
