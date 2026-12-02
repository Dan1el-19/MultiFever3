-- MF3 spike: sonda sandboxa Lua (SPIKE.md, czesci A/B/C). Tylko odczyt i print, bez zmian w grze.
-- Wyniki: linie "MF3PROBE" w stdout.txt (userdata/crash_dump). Kod wlasny, clean-room.

-- BEGIN PROBE
local done = {}
local wrap = { tried = false, calls = 0 }

local function say(ctx, key, ...)
  local parts = {}
  for i = 1, select("#", ...) do
    parts[#parts + 1] = tostring((select(i, ...)))
  end
  pcall(print, "MF3PROBE", ctx, key, table.concat(parts, " "))
end

local function G(name)
  local ok, v = pcall(function() return _G[name] end)
  if ok then return v end
  return nil
end

local function safeType(f)
  local ok, v = pcall(f)
  if not ok then return "ERR:" .. tostring(v) end
  return type(v)
end

local function keysOf(t)
  local ks = {}
  local ok, err = pcall(function()
    for k in pairs(t) do
      if #ks >= 400 then break end
      ks[#ks + 1] = tostring(k)
    end
  end)
  table.sort(ks)
  if not ok then ks[#ks + 1] = "ERR:" .. tostring(err) end
  return table.concat(ks, ",")
end

local function pairsOrder()
  local keys = {}
  for i = 1, 64 do keys[#keys + 1] = "k" .. (i * 7919 % 1000) end
  local tbl = {}
  for _, k in ipairs(keys) do tbl[k] = true end
  local order = {}
  for k in pairs(tbl) do order[#order + 1] = k end
  return table.concat(order, ",")
end

local function probeApi(ctx)
  local okA, A = pcall(function() return api end)
  say(ctx, "api_type", okA and type(A) or ("ERR:" .. tostring(A)))
  if not okA or A == nil then return end
  say(ctx, "api_keys", keysOf(A))
  for _, name in ipairs({ "cmd", "engine", "gui", "res", "util", "event", "base", "game" }) do
    local ok, sub = pcall(function() return A[name] end)
    if ok and sub ~= nil then
      say(ctx, "api." .. name .. ".keys", type(sub), keysOf(sub))
    end
  end

  local okC, cmd = pcall(function() return A.cmd end)
  if okC and cmd ~= nil then
    say(ctx, "api.cmd.metatable", type(getmetatable(cmd)))
    local orig = cmd.sendCommand
    say(ctx, "api.cmd.sendCommand", type(orig))
    if type(orig) == "function" and not wrap.tried then
      wrap.tried = true
      local okW, errW = pcall(function()
        cmd.sendCommand = function(...)
          if wrap.calls < 30 then
            wrap.calls = wrap.calls + 1
            say("wrap", "sendCommand_call", wrap.calls, "argc=" .. select("#", ...))
          end
          return orig(...)
        end
      end)
      say(ctx, "wrap_api.cmd.sendCommand", okW, errW)
      say(ctx, "wrap_effective", tostring(cmd.sendCommand ~= orig))
    end
  end
end

local function runProbe(ctx)
  if done[ctx] then return end
  done[ctx] = true
  say(ctx, "begin")
  say(ctx, "_VERSION", pcall(function() return _VERSION end))
  for _, n in ipairs({ "io", "os", "package", "debug", "require", "ug_require", "load", "loadstring",
                       "loadfile", "dofile", "socket", "jit", "bit32", "coroutine", "string", "math", "table" }) do
    say(ctx, "global_type", n, safeType(function() return _G[n] end), "raw=" .. safeType(function() return rawget(_G, n) end))
  end
  say(ctx, "string.dump", safeType(function() return string.dump end))
  say(ctx, "io.keys", keysOf(G("io") or {}))
  say(ctx, "os.keys", keysOf(G("os") or {}))
  say(ctx, "package.keys", keysOf(G("package") or {}))
  say(ctx, "global_write", pcall(function() _G.mf3_global_test = 1 end))
  pcall(function() _G.mf3_global_test = nil end)
  probeApi(ctx)
  say(ctx, "rnd", math.random(), math.random(), math.random(1, 1000000))
  say(ctx, "pairs_order", pairsOrder())
  say(ctx, "end")
end
-- END PROBE

local counters = {}

local function tick(ctx)
  local n = (counters[ctx] or 0) + 1
  counters[ctx] = n
  if n == 1 then runProbe(ctx) end
  if n == 1 or n == 10 or n == 100 or n == 1000 or n == 10000 then
    local ok, c = pcall(function() return os.clock() end)
    say(ctx, "calls", n, ok and c or "no_os_clock")
  end
end

local function logEvent(ctx, ...)
  local n = (counters[ctx] or 0) + 1
  counters[ctx] = n
  if n <= 25 then
    local parts = {}
    local argc = select("#", ...)
    for i = 1, math.min(argc, 4) do
      local v = select(i, ...)
      parts[#parts + 1] = type(v) .. "=" .. tostring(v)
    end
    say(ctx, "event", n, "argc=" .. argc, table.concat(parts, " | "))
  end
  if n == 1 then runProbe(ctx) end
end

local function guard(f, ...)
  local ok, err = pcall(f, ...)
  if not ok then pcall(print, "MF3PROBE", "internal", "error", tostring(err)) end
end

function data()
  return {
    preRunFn = function(...) guard(runProbe, "preRun") end,
    runFn = function(...) guard(runProbe, "run") end,
    postRunFn = function(...) guard(runProbe, "postRun") end,
    gsUpdate = function(...) guard(tick, "gs_update") end,
    gsPostUpdate = function(...) guard(tick, "gs_postUpdate") end,
    gsHandleEvent = function(...) guard(logEvent, "gs_handleEvent", ...) end,
    gsGuiUpdate = function(...) guard(tick, "gs_guiUpdate") end,
    gsGuiHandleEvent = function(...) guard(logEvent, "gs_guiHandleEvent", ...) end,
  }
end
