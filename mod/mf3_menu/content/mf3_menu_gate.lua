-- mf3_menu_gate: start barrier. The game's ProgressPage shows a Start button once the load is done
-- (isWaitForStartReadyGame and progress 1) whose click calls app.startReadyGame() (re_notes/menu_lua_load_40444.md
-- §2.4). The gate wraps app.startReadyGame in the menu state so that a click before the host's
-- SESSION_START does nothing; our own release() calls the original function.
--
-- [HYPOTHESIS] the app table accepts field assignment from Lua and the game's page looks the function up
-- on every click: to be checked in M8. install() reports failure instead of throwing; the page then
-- falls back to hiding the button with an overlay (mf3_menu_page).

local M = {}
M.__index = M

-- The game's functions may be callable tables (mf3_menu_page, probe M4): accept a __call metatable.
local function callable(x)
  local t = type(x)
  if t == "function" then return true end
  if t ~= "table" and t ~= "userdata" then return false end
  -- a metatable the script cannot read (protected, or no getmetatable in this state) says nothing about
  -- __call: such a value is accepted and the call itself, under pcall, decides
  local ok, mt = pcall(getmetatable, x)
  if not ok then return true end
  if mt == nil then return false end
  if type(mt) ~= "table" then return true end
  return mt.__call ~= nil
end

function M.new(app, log)
  return setmetatable({ app = app, log = log or function() end, is_open = false, installed = false, released = false }, M)
end

function M:install()
  if self.installed then return true end
  local orig = self.app.startReadyGame
  if not callable(orig) then return nil, "no_startReadyGame" end
  local gate = self
  local ok = pcall(function()
    self.app.startReadyGame = function(...)
      if gate.is_open then return orig(...) end
      gate.log("blocked early startReadyGame")
      -- [GRA] 2026-12-12: once the world waits for the start, the page's step timer no longer runs, but
      -- a click still runs Lua. The page's frame hook is meant to release the world without a click
      -- (D-151); the click stays as the fallback: its handler reports "loaded" and, when the pump is dead,
      -- waits for the start (gate.on_click, set by the lobby controller).
      local handler = gate.on_click
      if type(handler) == "function" then
        local hok, herr = pcall(handler)
        if not hok then gate.log("start click handler failed: " .. tostring(herr)) end
        if gate.is_open then
          gate.released = true
          return orig(...)
        end
      end
    end
  end)
  if not ok then return nil, "app_readonly" end
  -- some userdata silently ignore writes: confirm the wrapper is in place
  if self.app.startReadyGame == orig then return nil, "app_readonly" end
  self.orig, self.installed = orig, true
  return true
end

function M:set_open(open) self.is_open = open and true or false end

-- Starts the world. Returns true when the original function was called.
function M:release()
  if self.released then return false end
  local fn = self.orig or self.app.startReadyGame
  if not callable(fn) then return nil, "no_startReadyGame" end
  self.is_open, self.released = true, true
  local ok, err = pcall(fn)
  if not ok then
    self.released = false
    return nil, tostring(err)
  end
  return true
end

function M:uninstall()
  if self.installed then
    pcall(function() self.app.startReadyGame = self.orig end)
    self.installed = false
  end
  self.is_open, self.released = false, false
end

return M
