-- MF3: test odpowiedzi mostu dluzszych niz 15 znakow (docs/testing/probes_alloc_gametime.md).
-- Pyta mf3_bridge.dll (probe_alloc=1) przez os.getenv o dlugie napisy i sprawdza je.
-- Linie "MF3ALLOCPROBE" trafiaja do stdout.txt. Kod wlasny, clean-room.

local IPC_PREFIX = "__MF3_IPC_v1__:"
local ROUNDS_PER_CALL = 2     -- po 3 pytania (long, mid, huge) na wywolanie
local CALLS_PER_CONTEXT = 1500
local REPORT_EVERY = 250
-- Each Lua state of the game (about 14 to 16) loads this script on its own and gets only its
-- share of the calls, so a count alone may never be reached. A context is done after the
-- calls or after this many seconds of its own first call, whichever comes first.
local TIME_BUDGET_S = 60

local SIZES = { ["probe.long"] = 40, ["probe.mid"] = 200, ["probe.huge"] = 5000 }
local ORDER = { "probe.long", "probe.mid", "probe.huge" }

local function make_text(n)
  local parts = {}
  for i = 1, n do parts[i] = string.char(97 + (i - 1) % 26) end
  return table.concat(parts)
end

local expected = {}
for name, n in pairs(SIZES) do expected[name] = make_text(n) end

-- Tells the Lua states apart in the output (the address of a fresh table is different per state).
local STATE_TAG = tostring({}):sub(-8)

local function say(...)
  local parts = {}
  for i = 1, select("#", ...) do parts[#parts + 1] = tostring((select(i, ...))) end
  pcall(print, "MF3ALLOCPROBE", "state=" .. STATE_TAG, table.concat(parts, " "))
end

local function ask(body)
  local ok, reply = pcall(os.getenv, IPC_PREFIX .. tostring(#body) .. ":" .. body)
  if ok then return reply end
  return nil
end

local state = { started = false, usable = false }
local contexts = {}

local function start()
  state.started = true
  local pong = ask("ping")
  if pong ~= "OK:ipc_v1" then
    say("no IPC answer to ping (got " .. tostring(pong) .. "): is mf3_bridge.dll loaded with probe_alloc=1?")
    return
  end
  say("ping ok; asking for the direct run in the bridge (see bridge.log: 'alloc probe')")
  say("direct run answered: " .. tostring(ask("probe.direct")))
  state.usable = true
end

local function tick(ctx)
  if not state.started then start() end
  if not state.usable then return end
  local c = contexts[ctx]
  if not c then
    c = { calls = 0, ok = 0, bad = 0, missing = 0, done = false, first = os.clock() }
    contexts[ctx] = c
  end
  if c.done then return end
  c.calls = c.calls + 1
  for _ = 1, ROUNDS_PER_CALL do
    for _, name in ipairs(ORDER) do
      local reply = ask(name)
      if reply == nil then
        c.missing = c.missing + 1
      elseif reply == expected[name] then
        c.ok = c.ok + 1
      else
        c.bad = c.bad + 1
        if c.bad <= 5 then
          say(ctx, "BAD reply for " .. name .. ": length " .. #reply .. ", starts " .. reply:sub(1, 20))
        end
      end
    end
  end
  if c.calls % REPORT_EVERY == 0 then
    say(ctx, "calls=" .. c.calls, "ok=" .. c.ok, "bad=" .. c.bad, "missing=" .. c.missing)
  end
  local elapsed = os.clock() - c.first
  if c.calls >= CALLS_PER_CONTEXT or elapsed >= TIME_BUDGET_S then
    c.done = true
    say(ctx, "DONE calls=" .. c.calls, "ok=" .. c.ok, "bad=" .. c.bad, "missing=" .. c.missing,
        "seconds=" .. string.format("%.0f", elapsed))
  end
end

local function guard(f, ...)
  local ok, err = pcall(f, ...)
  if not ok then pcall(print, "MF3ALLOCPROBE", "internal", "error", tostring(err)) end
end

local mod = {}
mod.preRunFn = function() end
mod.runFn = function() end
mod.postRunFn = function() end
mod.gsUpdate = function() guard(tick, "gs_update") end
mod.gsGuiUpdate = function() guard(tick, "gs_guiUpdate") end

function data()
  return mod
end
return mod
