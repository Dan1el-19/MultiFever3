-- mf3_menu_ipc: text codec for the menu <-> bridge channel (lobby.* routes).
--
-- Wire form (one request or reply body, UTF-8 text, LF separated):
--   request: <route>\n<path>=<t>:<value>\n...
--   reply:   ok\n<path>=...   |   err:<code>\n<path>=...
-- <path> is a dotted path of key components. A component made only of digits is an integer key
-- (arrays are 1-based); "~" is the empty string key; any other string key is percent-escaped outside
-- [A-Za-z0-9_-] (so "." in a key never splits the path, and a digit-only string key has its first digit
-- escaped). <t> is s (string), i (integer), b (true/false) or l (empty table). String values are
-- percent-escaped outside [A-Za-z0-9_.~/ -]. No floats (AGENTS.md §3).
-- Pure Lua 5.2, no globals; every function returns (result, err) and never throws.

local M = {}

M.MAX_LINES = 4096
M.MAX_DEPTH = 8
M.MAX_BODY = 65536

local format, gsub, byte, char = string.format, string.gsub, string.byte, string.char
local concat, sort = table.concat, table.sort
local type, tostring, tonumber, pairs = type, tostring, tonumber, pairs
local floor = math.floor

local function esc(s)
  return (gsub(s, "[^%w_%.~/ %-]", function(c) return format("%%%02X", byte(c)) end))
end

local function unesc(s)
  local bad = false
  local out = gsub(s, "%%(%x%x)", function(h) return char(tonumber(h, 16)) end)
  -- a lone '%' that is not followed by two hex digits is malformed
  local probe = gsub(s, "%%%x%x", "")
  if probe:find("%", 1, true) then bad = true end
  if bad then return nil end
  return out
end

local function key_part(k)
  if type(k) == "number" then
    if k ~= floor(k) or k < 0 then return nil, "bad_key" end
    return format("%d", k)
  end
  if type(k) ~= "string" then return nil, "bad_key" end
  if k == "" then return "~" end
  local e = gsub(k, "[^%w_%-]", function(c) return format("%%%02X", byte(c)) end)
  if e:match("^%d+$") then e = format("%%%02X", byte(e, 1)) .. e:sub(2) end
  return e
end

-- inverse of key_part for one path component; returns key or nil
local function parse_key(part)
  if part:match("^%d+$") then return tonumber(part) end
  if part == "~" then return "" end
  return unesc(part)
end

local function flatten(value, path, depth, lines)
  local t = type(value)
  if t == "string" then
    lines[#lines + 1] = path .. "=s:" .. esc(value)
  elseif t == "number" then
    if value ~= floor(value) or value ~= value or value > 9007199254740992 or value < -9007199254740992 then
      return nil, "float_not_allowed"
    end
    lines[#lines + 1] = path .. "=i:" .. format("%d", value)
  elseif t == "boolean" then
    lines[#lines + 1] = path .. "=b:" .. (value and "true" or "false")
  elseif t == "table" then
    if depth >= M.MAX_DEPTH then return nil, "too_deep" end
    local keys = {}
    for k in pairs(value) do keys[#keys + 1] = k end
    if #keys == 0 then
      lines[#lines + 1] = path .. "=l:"
      return true
    end
    sort(keys, function(a, b)
      local ta, tb = type(a), type(b)
      if ta ~= tb then return ta == "number" end
      return a < b
    end)
    for _, k in ipairs(keys) do
      local part, kerr = key_part(k)
      if not part then return nil, kerr end
      local ok, err = flatten(value[k], path == "" and part or (path .. "." .. part), depth + 1, lines)
      if not ok then return nil, err end
    end
  else
    return nil, "unsupported_type_" .. t
  end
  return true
end

local function encode_fields(tbl)
  local lines = {}
  if tbl == nil then return lines end
  if type(tbl) ~= "table" then return nil, "not_a_table" end
  local keys = {}
  for k in pairs(tbl) do keys[#keys + 1] = k end
  sort(keys, function(a, b)
    local ta, tb = type(a), type(b)
    if ta ~= tb then return ta == "number" end
    return a < b
  end)
  for _, k in ipairs(keys) do
    local part, kerr = key_part(k)
    if not part then return nil, kerr end
    local ok, err = flatten(tbl[k], part, 1, lines)
    if not ok then return nil, err end
  end
  return lines
end

local function decode_fields(lines, first)
  local root = {}
  if #lines - first + 1 > M.MAX_LINES then return nil, "too_many_lines" end
  for i = first, #lines do
    local line = lines[i]
    if line ~= "" then
      local path, tag, raw = line:match("^([%w_%.%%~%-]+)=(%a):(.*)$")
      if not path then return nil, "bad_line" end
      local value
      if tag == "s" then
        value = unesc(raw)
        if value == nil then return nil, "bad_escape" end
      elseif tag == "i" then
        if not raw:match("^%-?%d+$") then return nil, "bad_integer" end
        value = tonumber(raw)
      elseif tag == "b" then
        if raw == "true" then value = true elseif raw == "false" then value = false else return nil, "bad_bool" end
      elseif tag == "l" then
        value = {}
      else
        return nil, "bad_tag"
      end
      local parts = {}
      for p in path:gmatch("[^%.]+") do parts[#parts + 1] = p end
      if #parts == 0 or #parts > M.MAX_DEPTH then return nil, "bad_path" end
      local node = root
      for j = 1, #parts - 1 do
        local k = parse_key(parts[j])
        if k == nil then return nil, "bad_escape" end
        local nxt = node[k]
        if nxt == nil then
          nxt = {}
          node[k] = nxt
        elseif type(nxt) ~= "table" then
          return nil, "path_conflict"
        end
        node = nxt
      end
      local last = parse_key(parts[#parts])
      if last == nil then return nil, "bad_escape" end
      if node[last] ~= nil then return nil, "duplicate_path" end
      node[last] = value
    end
  end
  return root
end

local function split(text)
  local lines = {}
  for l in (text .. "\n"):gmatch("(.-)\n") do lines[#lines + 1] = l end
  return lines
end

function M.encode(route, tbl)
  if type(route) ~= "string" or not route:match("^[%w_%.]+$") then return nil, "bad_route" end
  local lines, err = encode_fields(tbl)
  if not lines then return nil, err end
  local body = route
  if #lines > 0 then body = body .. "\n" .. concat(lines, "\n") end
  if #body > M.MAX_BODY then return nil, "too_large" end
  return body
end

function M.decode(text)
  if type(text) ~= "string" then return nil, "not_a_string" end
  if #text > M.MAX_BODY then return nil, "too_large" end
  local lines = split(text)
  local route = lines[1]
  if not route or not route:match("^[%w_%.]+$") then return nil, "bad_route" end
  local tbl, err = decode_fields(lines, 2)
  if not tbl then return nil, err end
  return route, tbl
end

function M.encode_reply(tbl)
  local lines, err = encode_fields(tbl)
  if not lines then return nil, err end
  if #lines == 0 then return "ok" end
  return "ok\n" .. concat(lines, "\n")
end

function M.encode_error(code, tbl)
  if type(code) ~= "string" or not code:match("^[%w_%.]+$") then return nil, "bad_code" end
  local lines, err = encode_fields(tbl)
  if not lines then return nil, err end
  if #lines == 0 then return "err:" .. code end
  return "err:" .. code .. "\n" .. concat(lines, "\n")
end

-- Returns table on "ok"; nil, code, detail_table on "err:<code>"; nil, "bad_reply" otherwise.
function M.decode_reply(text)
  if type(text) ~= "string" then return nil, "bad_reply" end
  if #text > M.MAX_BODY then return nil, "too_large" end
  local lines = split(text)
  local head = lines[1]
  if head == "ok" then
    local tbl, err = decode_fields(lines, 2)
    if not tbl then return nil, err end
    return tbl
  end
  local code = head and head:match("^err:([%w_%.]+)$")
  if not code then return nil, "bad_reply" end
  local detail = decode_fields(lines, 2)
  return nil, code, detail or {}
end

return M
