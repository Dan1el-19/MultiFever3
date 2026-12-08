-- mf3_ui_probe_core: output sink and read-only reflection helpers of the UI framework probe (M5, D-108).
--
-- Everything here is defensive: the game's UI states hand out proxies, userdata and strict tables, and an
-- error inside the probe must never reach the game. Every access goes through pcall, every walk is bounded.
-- No globals (the menu state forbids creating them); the game's tables arrive through `env`.
--
-- Output line format (one per line, also written to the log file when a file can be opened):
--   MF3UIP|<state>|<section>|<text>
-- `state` is "menu", "game" or "test"; sections are listed in docs/research/ui_framework_probe.md.

local M = {}

local pcall, type, tostring, tonumber = pcall, type, tostring, tonumber
local next, pairs, ipairs, getmetatable, rawget = next, pairs, ipairs, getmetatable, rawget
local sfmt, ssub, sgsub = string.format, string.sub, string.gsub
local concat, sort = table.concat, table.sort

M.MAX_TEXT = 400
M.MAX_LINES = 40000

-- Sink -----------------------------------------------------------------------------------------------
-- opts: state, print (function), open (function(path) -> handle|nil), paths (candidate log files, first that
-- opens wins), max_lines. Lines are flushed one by one: after a crash the log ends at the last thing tried.
function M.sink(opts)
  opts = opts or {}
  local s = { state = opts.state or "test", lines = {}, count = 0, dropped = 0, file = nil, path = nil }
  local print_fn = opts.print
  local max_lines = opts.max_lines or M.MAX_LINES

  if type(opts.open) == "function" then
    for _, p in ipairs(opts.paths or {}) do
      local ok, h = pcall(opts.open, p)
      if ok and h then
        s.file, s.path = h, p
        break
      end
    end
  end

  function s.emit(section, text)
    if s.count >= max_lines then
      s.dropped = s.dropped + 1
      return
    end
    text = tostring(text)
    text = sgsub(text, "[%c]+", " ")
    if #text > M.MAX_TEXT then text = ssub(text, 1, M.MAX_TEXT) .. "..." end
    local line = concat({ "MF3UIP", s.state, tostring(section), text }, "|")
    s.count = s.count + 1
    s.lines[#s.lines + 1] = line
    if print_fn then pcall(print_fn, line) end
    if s.file then
      pcall(function()
        s.file:write(line, "\n")
        s.file:flush()
      end)
    end
  end

  function s.close()
    if s.file then
      pcall(function() s.file:close() end)
      s.file = nil
    end
  end

  return s
end

-- Reflection -----------------------------------------------------------------------------------------

local function sort_key(k)
  return type(k) .. ":" .. tostring(k)
end

-- Keys of a table (or of the __index table behind a proxy/userdata), sorted and bounded. Returns keys, source
-- ("table" | "index" | nil) and a flag when the bound cut the list.
function M.keys_of(v, limit)
  limit = limit or 2000
  local target, source = nil, nil
  if type(v) == "table" then
    target, source = v, "table"
  else
    local ok, mt = pcall(getmetatable, v)
    if ok and type(mt) == "table" then
      local ok2, idx = pcall(function() return rawget(mt, "__index") end)
      if ok2 and type(idx) == "table" then target, source = idx, "index" end
    end
  end
  if target == nil then return {}, nil, false end
  local out, n, cut = {}, 0, false
  pcall(function()
    local k = nil
    while true do
      k = next(target, k)
      if k == nil then break end
      n = n + 1
      if n > limit then cut = true break end
      out[n] = k
    end
  end)
  sort(out, function(a, b) return sort_key(a) < sort_key(b) end)
  return out, source, cut
end

function M.get(t, k)
  local ok, v = pcall(function() return t[k] end)
  if ok then return v, true end
  return nil, false, v
end

-- One-line description of any value. `dbg` is the debug library or nil.
function M.describe(v, dbg)
  local t = type(v)
  if t == "function" then
    local extra = ""
    if type(dbg) == "table" and type(dbg.getinfo) == "function" then
      local ok, info = pcall(dbg.getinfo, v, "uS")
      if ok and type(info) == "table" then
        extra = sfmt(" %s nparams=%s src=%s:%s", tostring(info.what), tostring(info.nparams),
          tostring(info.short_src), tostring(info.linedefined))
      end
    end
    return "function" .. extra
  elseif t == "table" then
    local keys, _, cut = M.keys_of(v, 500)
    return sfmt("table n=%d%s", #keys, cut and "+" or "")
  elseif t == "string" then
    local s = sgsub(v, "[%c]+", " ")
    if #s > 60 then s = ssub(s, 1, 60) .. "..." end
    return 'string "' .. s .. '"'
  elseif t == "number" or t == "boolean" then
    return t .. " " .. tostring(v)
  elseif t == "nil" then
    return "nil"
  end
  local keys, source = M.keys_of(v, 200)
  if source then return sfmt("%s members=%d (via %s)", t, #keys, source) end
  return t
end

-- Bounded, cycle-safe dump of a table tree: one line per entry, `name.key = description`.
-- opts: depth (default 2), max_children (default 300), dbg, descend (function(key, value) -> bool)
function M.walk(sink, section, root, name, opts)
  opts = opts or {}
  local depth = opts.depth or 2
  local max_children = opts.max_children or 300
  local seen = {}
  local function rec(v, path, d)
    local keys, _, cut = M.keys_of(v, max_children)
    if cut then sink.emit(section, path .. " (truncated at " .. max_children .. ")") end
    for _, k in ipairs(keys) do
      local val = M.get(v, k)
      local kp = path .. "." .. tostring(k)
      sink.emit(section, kp .. " = " .. M.describe(val, opts.dbg))
      local descend = type(val) == "table" and d < depth and not seen[val]
      if descend and opts.descend then
        local ok, yes = pcall(opts.descend, k, val)
        descend = ok and yes
      end
      if descend then
        seen[val] = true
        rec(val, kp, d + 1)
      end
    end
  end
  if root == nil then
    sink.emit(section, name .. " = nil")
    return
  end
  sink.emit(section, name .. " = " .. M.describe(root, opts.dbg))
  seen[root] = true
  rec(root, name, 1)
end

-- True when `name` (case-insensitive) contains one of the patterns (plain substrings).
function M.matches(name, patterns)
  local lower = tostring(name):lower()
  for _, p in ipairs(patterns) do
    if lower:find(p, 1, true) then return p end
  end
  return nil
end

return M
