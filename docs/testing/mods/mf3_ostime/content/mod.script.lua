-- MF3: sonda os.time/os.clock/os.date/os.getenv (docs/re_notes/lua_os_time_40444.md).
-- Tylko odczyt i print: linie "MF3OSTIME" w stdout.txt. Kod wlasny, clean-room.

local counters = {}

local function str(v)
  if v == nil then return "nil" end
  return tostring(v)
end

local function try(f)
  local ok, v = pcall(f)
  if ok then return str(v) end
  return "ERR:" .. str(v)
end

local function say(ctx, n, ...)
  local parts = {}
  for i = 1, select("#", ...) do parts[#parts + 1] = str((select(i, ...))) end
  pcall(print, "MF3OSTIME", ctx, "n=" .. n, table.concat(parts, " "))
end

local function updateCount()
  return try(function()
    local w = api.engine.util.getWorld()
    return api.engine.getComponent(w, api.type.ComponentType.GAME_TIME).updateCount
  end)
end

local function sample(ctx, n)
  local t1, t2 = try(os.time), try(os.time)
  local c1, c2 = try(os.clock), try(os.clock)
  local table_time = try(function()
    local t = { year = 2024, month = 1, day = 32, hour = 12 }
    local v = os.time(t)
    return v .. " norm=" .. t.year .. "-" .. t.month .. "-" .. t.day .. " wday=" .. t.wday .. " yday=" .. t.yday
  end)
  say(ctx, n,
    "updateCount=" .. updateCount(),
    "time=" .. t1, "time2=" .. t2, "clock=" .. c1, "clock2=" .. c2,
    "utc=" .. try(function() return os.date("!%Y-%m-%d %H:%M:%S") end),
    "local=" .. try(function() return os.date("%Y-%m-%d %H:%M:%S") end),
    "zone=" .. try(function() return os.date("%Z|%z") end),
    "star_t=" .. try(function() local d = os.date("*t"); return d.year .. "-" .. d.month .. "-" .. d.day .. " " .. d.hour .. ":" .. d.min .. ":" .. d.sec .. " isdst=" .. str(d.isdst) end),
    "table=" .. table_time,
    "difftime=" .. try(function() return os.difftime(os.time(), os.time()) end),
    "getenv_PATH=" .. try(function() return os.getenv("PATH") end),
    "getenv_USERNAME=" .. try(function() return os.getenv("USERNAME") end),
    "getLocalTime=" .. try(function() return api.util.getLocalTime() end))
end

local function tick(ctx)
  local n = (counters[ctx] or 0) + 1
  counters[ctx] = n
  if n <= 3 or (n % 50 == 0 and n <= 6000) then sample(ctx, n) end
end

local function guard(f, ...)
  local ok, err = pcall(f, ...)
  if not ok then pcall(print, "MF3OSTIME", "internal", "error", str(err)) end
end

local mod = {}
mod.preRunFn = function() guard(sample, "preRun", 0) end
mod.runFn = function() guard(sample, "run", 0) end
mod.postRunFn = function() guard(sample, "postRun", 0) end
mod.gsUpdate = function() guard(tick, "gs_update") end
mod.gsGuiUpdate = function() guard(tick, "gs_guiUpdate") end

function data()
  return mod
end
return mod
