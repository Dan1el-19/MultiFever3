-- mf3_speed_clamp: keeps the game's speed buttons from lowering the session speed on their own.
--
-- The game's speed control (GameSpeedHelper, gui/main/game.tl) clamps the chosen speed to
-- api.gui.game.getEstimatedMaximumGameSpeed() and commits the clamped speed again on every GUI step while
-- the engine's speed differs, without any player input. In a session on a heavy save this sent a
-- GameSetSpeed (type 17) with a value outside 0/1/2/4 about 23 times a second (suppressed by the gate,
-- `unsupported_speed`) and, when the estimate fell to 2, a real session speed change from 4x to 2x
-- (docs/testing/wyniki_2026-12-13_v1_large_save.md [GRA]; mechanism [HYPOTHESIS] for build 40444, taken
-- from the two projects below, which observed it on builds 40425 and later).
--
-- While the bridge reports a running session (`cmd.refuse` -> session ~= "inactive"), the estimate reads 4,
-- so the helper keeps whichever of 0/1/2/4 the players chose; outside a session the game's own estimate is
-- returned unchanged. The process variable MF3_SPEED_CLAMP=1 keeps the game's clamp in a session too.
-- Zero is never returned (the helper would then commit on every step).
--
-- Adapted (D-154) from:
--   MPFever, mod/mpfever_1/content/mpfever_ui.script.lua, lines 465-482, commit 035b8c2
--   (https://github.com/dkdknight/MPFever, GPL-3.0-or-later, arthur (dkdknight) and contributors);
--   TPF3-MP, mod/tpf3mp_1/content/gui/tpf3mp/speed_control.script.lua, lines 177-187, commit 6c63639
--   (https://github.com/Juliansgith/Transport-Fever-3-Multiplayer-Mod, MIT, Julian Cooper).
-- Changes: the session test is the bridge's `cmd.refuse` answer, cached for REFRESH_S; logging through the
-- bridge log; idempotent install; no environment override of the estimate. THIRD_PARTY_LICENSES.txt.
--
-- Zero global variables (AGENTS.md §2.6).

local M = {}

local pcall = pcall
local tostring = tostring
local type = type
local setmetatable = setmetatable

M.SESSION_MAX = 4
M.REFRESH_S = 0.5
-- without a usable clock the session state is read again after this many calls
M.REFRESH_CALLS = 30

local function safe_get(obj, key)
  local ok, val = pcall(function() return obj[key] end)
  if ok then return val end
  return nil
end

local function safe_set(obj, key, val)
  local ok = pcall(function() obj[key] = val end)
  if ok then return true end
  if type(rawset) == "function" then
    return pcall(rawset, obj, key, val)
  end
  return false
end

local function default_clock()
  if type(os) == "table" and type(os.clock) == "function" then
    local ok, t = pcall(os.clock)
    if ok and type(t) == "number" then return t end
  end
  return nil
end

local function default_getenv(name)
  if type(os) == "table" and type(os.getenv) == "function" then
    local ok, v = pcall(os.getenv, name)
    if ok then return v end
  end
  return nil
end

-- Wraps api.gui.game.getEstimatedMaximumGameSpeed (idempotent per api.gui.game table).
-- `deps`: { native = { refuse_state = fn }, log = fn (optional), clock = fn (optional, seconds),
--           getenv = fn (optional) }.
-- Returns a stats table or (nil, err).
function M.install(api, deps)
  if api == nil then return nil, "missing_api" end
  if type(deps) ~= "table" or type(deps.native) ~= "table" then return nil, "missing_deps" end
  local gui = safe_get(api, "gui")
  local game = gui ~= nil and safe_get(gui, "game") or nil
  if game == nil then return nil, "missing_api_gui_game" end
  local orig = safe_get(game, "getEstimatedMaximumGameSpeed")
  if orig == nil then return nil, "missing_getEstimatedMaximumGameSpeed" end

  M._installed = M._installed or setmetatable({}, { __mode = "k" })
  if M._installed[game] then return M._installed[game], nil end

  local native = deps.native
  local log_fn = deps.log or function() end
  local clock = deps.clock or default_clock
  local getenv = deps.getenv or default_getenv
  local keep_clamp = getenv("MF3_SPEED_CLAMP") == "1"

  local stats = {
    calls = 0,
    overridden = 0,
    state_reads = 0,
    state_errors = 0,
    keep_clamp = keep_clamp,
  }
  local session_on = false
  local read_at = nil
  local calls_since_read = 0
  local logged_estimate = nil
  local logged_session = nil

  local function refresh_session()
    local now = clock()
    calls_since_read = calls_since_read + 1
    local due
    if read_at == nil then
      due = true
    elseif now ~= nil and read_at ~= false then
      due = (now - read_at) >= M.REFRESH_S or now < read_at
    else
      due = calls_since_read >= M.REFRESH_CALLS
    end
    if not due then return end
    calls_since_read = 0
    read_at = now or false
    stats.state_reads = stats.state_reads + 1
    local on = false
    if type(native.refuse_state) == "function" then
      local ok, st = pcall(native.refuse_state)
      if ok and type(st) == "table" and type(st.session) == "string" then
        on = st.session ~= "inactive"
      else
        stats.state_errors = stats.state_errors + 1
      end
    end
    if on ~= logged_session then
      logged_session = on
      log_fn("MF3BRIDGE speed clamp: " .. (on and "session, estimate held at " .. tostring(M.SESSION_MAX)
        .. (keep_clamp and " (off: MF3_SPEED_CLAMP=1)" or "") or "no session, game estimate"))
    end
    session_on = on
  end

  local wrapped = function(...)
    stats.calls = stats.calls + 1
    local m = orig(...)
    refresh_session()
    if not session_on or keep_clamp then return m end
    if type(m) == "number" and m < M.SESSION_MAX and logged_estimate ~= m then
      logged_estimate = m
      log_fn("MF3BRIDGE speed clamp: game estimate " .. tostring(m) .. " not applied in the session")
    end
    stats.overridden = stats.overridden + 1
    return M.SESSION_MAX
  end

  if not safe_set(game, "getEstimatedMaximumGameSpeed", wrapped) then
    return nil, "cannot_wrap_getEstimatedMaximumGameSpeed"
  end
  M._installed[game] = stats
  return stats, nil
end

return M
