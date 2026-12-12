-- mf3_codec.tree: generic binary serialization of plain Lua value trees with a session string
-- dictionary (Lua 5.2, zero globals, AGENTS.md §2.6).
--
-- Purpose (D-113): carry a *complete* reflective dump of a native object (every field the engine
-- reports) without a hand-written schema per field. Field names and asset names are strings that
-- repeat thousands of times in a large build, so every string is sent once per session as a
-- definition (full text + assigned number) and afterwards only as its number.
--
-- Body layout (all integers are base-128 varints, little-endian groups; negative integers are
-- zigzag encoded):
--   varint  definition_count
--   repeat  { varint id, varint byte_len, bytes }
--   value
-- value tags (u8):
--   1 false | 2 true | 3 int (zigzag varint) | 4 f64 (8 raw IEEE-754 bytes, canonical NaN)
--   5 string (varint id) | 6 array (varint n, n values) | 7 map (varint n, n x key value)
-- A map key is an int (tag 3) or a string (tag 5); keys are written ints ascending, then strings in
-- byte order, so equal trees give equal bytes and the decoder can insist on canonical order.
--
-- Dictionary sync (no acknowledgement channel exists): the sender defines, in every message, each
-- string that message uses and that is not *committed*. A string becomes committed only when the
-- caller reports that the message was really consumed (commit(info.pending)). A message that is
-- encoded and then dropped (a mouse-move preview) therefore never makes the sender assume the
-- receiver knows something it was never told. The receiver treats definitions as idempotent,
-- last writer wins, so a restarted sender is always re-learned. A reference to an unknown id is a
-- decode error (never a guess).
--
-- Pure data: no api, no native objects, no clocks.

local wire = (function()
  local ok, mod = pcall(require, "mf3_codec.wire")
  if ok and type(mod) == "table" then return mod end
  local ok_game, mod_game = pcall(require, "mf3_bridge_1::/mf3_codec/wire.lua")
  if ok_game and type(mod_game) == "table" then return mod_game end
  error("mf3_codec.wire not found: " .. tostring(mod) .. " | " .. tostring(mod_game), 0)
end)()

local M = {}

M.LIMITS = {
  max_depth = 32,
  max_nodes = 400000,
  max_string = 4096,
  max_dict = 262144,
  max_defs_per_message = 65536,
}

local TAG_FALSE, TAG_TRUE, TAG_INT, TAG_F64, TAG_STR, TAG_ARRAY, TAG_MAP = 1, 2, 3, 4, 5, 6, 7
local C_FALSE, C_TRUE, C_INT, C_F64, C_STR, C_ARRAY, C_MAP =
  string.char(1), string.char(2), string.char(3), string.char(4), string.char(5), string.char(6), string.char(7)

local floor, huge = math.floor, math.huge
local char = string.char
local concat = table.concat
local sort = table.sort
local type, pairs, next, pcall, error, setmetatable = type, pairs, next, pcall, error, setmetatable

local TWO52 = 4503599627370496
local TWO53 = 9007199254740992

-- ---------------------------------------------------------------- varints

local function put_varint(parts, n)
  while n >= 128 do
    local b = n % 128
    parts[#parts + 1] = char(b + 128)
    n = (n - b) / 128
  end
  parts[#parts + 1] = char(n)
end

local function get_varint(r)
  local v, mult = 0, 1
  for _ = 1, 8 do
    local b = r:u8()
    if b == nil then return nil end
    if b < 128 then
      v = v + b * mult
      if v > TWO53 then return r:fail("varint beyond 2^53") end
      return v
    end
    v = v + (b - 128) * mult
    mult = mult * 128
  end
  return r:fail("varint longer than 8 bytes")
end

local function zigzag(n)
  if n >= 0 then return n * 2 end
  return -n * 2 - 1
end

local function unzigzag(z)
  if z % 2 == 0 then return z / 2 end
  return -(z + 1) / 2
end

local function is_plain_int(v)
  if v ~= floor(v) or v >= TWO52 or v <= -TWO52 then return false end
  if v == 0 and 1 / v < 0 then return false end -- -0 keeps its sign as f64
  return true
end

-- ---------------------------------------------------------------- sender

local Dict = {}
Dict.__index = Dict

--- New sender dictionary.
function M.new_dict()
  return setmetatable({ ids = {}, count = 0, committed = {} }, Dict)
end

local function key_order(a, b)
  local ta, tb = type(a), type(b)
  if ta ~= tb then return ta == "number" end
  return a < b
end

--- Encodes `tree`. Returns bytes, info or nil, error.
--- info = { pending = { id, ... }, nodes = n, defs = k, strings = s, size = #bytes }.
function Dict:encode(tree)
  local limits = M.LIMITS
  if self.count > limits.max_dict then
    -- unbounded growth guard: start over (the receiver re-learns every id from the definitions)
    self.ids, self.count, self.committed = {}, 0, {}
  end
  local body = {}
  local used, used_list = {}, {}
  local nodes = 0

  local function str_id(s)
    local id = self.ids[s]
    if id == nil then
      self.count = self.count + 1
      id = self.count
      self.ids[s] = id
    end
    if not used[id] then
      used[id] = s
      used_list[#used_list + 1] = id
    end
    return id
  end

  local enc
  enc = function(v, depth, path)
    nodes = nodes + 1
    if nodes > limits.max_nodes then return nil, "tree too large (" .. nodes .. " nodes)" end
    local tv = type(v)
    if tv == "boolean" then
      body[#body + 1] = (v and C_TRUE or C_FALSE)
    elseif tv == "number" then
      if v ~= v then
        body[#body + 1] = C_F64 .. wire.f64_bytes(v)
      elseif is_plain_int(v) then
        body[#body + 1] = C_INT
        put_varint(body, zigzag(v))
      else
        body[#body + 1] = C_F64 .. wire.f64_bytes(v)
      end
    elseif tv == "string" then
      if #v > limits.max_string then return nil, path .. ": string longer than " .. limits.max_string end
      body[#body + 1] = C_STR
      put_varint(body, str_id(v))
    elseif tv == "table" then
      if depth >= limits.max_depth then return nil, path .. ": nesting deeper than " .. limits.max_depth end
      local n = #v
      local total, str_keys = 0, 0
      for k in pairs(v) do
        total = total + 1
        if type(k) == "string" then str_keys = str_keys + 1 end
      end
      if total == n then
        body[#body + 1] = C_ARRAY
        put_varint(body, n)
        for i = 1, n do
          local ok, err = enc(v[i], depth + 1, path .. "[" .. i .. "]")
          if not ok then return nil, err end
        end
      else
        local keys = {}
        for k in pairs(v) do
          local tk = type(k)
          if tk == "string" then
            keys[#keys + 1] = k
          elseif tk == "number" and k == floor(k) and is_plain_int(k) then
            keys[#keys + 1] = k
          else
            return nil, path .. ": unsupported key " .. tostring(k)
          end
        end
        if str_keys == total then sort(keys) else sort(keys, key_order) end
        body[#body + 1] = C_MAP
        put_varint(body, #keys)
        for _, k in ipairs(keys) do
          if type(k) == "number" then
            body[#body + 1] = C_INT
            put_varint(body, zigzag(k))
          else
            if #k > limits.max_string then return nil, path .. ": key longer than " .. limits.max_string end
            body[#body + 1] = C_STR
            put_varint(body, str_id(k))
          end
          local ok, err = enc(v[k], depth + 1, path .. "." .. tostring(k))
          if not ok then return nil, err end
        end
      end
    else
      return nil, path .. ": unsupported value of type " .. tv
    end
    return true
  end

  local ok, err = enc(tree, 0, "$")
  if not ok then return nil, err end

  local head, pending, defs = {}, {}, 0
  local def_parts = {}
  for _, id in ipairs(used_list) do
    pending[#pending + 1] = id
    if not self.committed[id] then
      defs = defs + 1
      put_varint(def_parts, id)
      put_varint(def_parts, #used[id])
      def_parts[#def_parts + 1] = used[id]
    end
  end
  put_varint(head, defs)
  local bytes = concat(head) .. concat(def_parts) .. concat(body)
  return bytes, { pending = pending, nodes = nodes, defs = defs, strings = #used_list, size = #bytes }
end

--- Marks the strings of a consumed message as known to the receiver.
function Dict:commit(pending)
  if type(pending) ~= "table" then return 0 end
  local n = 0
  for _, id in ipairs(pending) do
    if not self.committed[id] then
      self.committed[id] = true
      n = n + 1
    end
  end
  return n
end

--- Forgets everything (new session): every string is defined again on next use.
function Dict:reset()
  self.ids, self.count, self.committed = {}, 0, {}
end

-- --------------------------------------------------------------- receiver

local Registry = {}
Registry.__index = Registry

--- New receiver registry (id -> string).
function M.new_registry()
  return setmetatable({ names = {}, count = 0 }, Registry)
end

--- Decodes a body produced by Dict:encode. `data` may carry a prefix: pass `pos` (1-based).
--- Returns tree, or nil, error. Consumes exactly the rest of the buffer.
function Registry:decode(data, pos)
  local limits = M.LIMITS
  local r = wire.reader(data, pos)
  local ndefs = get_varint(r)
  if ndefs == nil then return nil, r.err end
  if ndefs > limits.max_defs_per_message or ndefs * 3 > r:remaining() then
    return nil, "definition count " .. tostring(ndefs) .. " exceeds the data"
  end
  for _ = 1, ndefs do
    local id = get_varint(r)
    local len = id ~= nil and get_varint(r) or nil
    if id == nil or len == nil then return nil, r.err end
    if id < 1 or id > limits.max_dict + 1 then return nil, "definition id out of range" end
    if len > limits.max_string then return nil, "definition longer than " .. limits.max_string end
    if not r:need(len) then return nil, r.err end
    local s = data:sub(r.pos, r.pos + len - 1)
    r.pos = r.pos + len
    if self.names[id] == nil then self.count = self.count + 1 end
    self.names[id] = s
  end

  local nodes = 0
  local dec
  dec = function(depth)
    nodes = nodes + 1
    if nodes > limits.max_nodes then return nil, "tree too large" end
    local tag = r:u8()
    if tag == nil then return nil, r.err end
    if tag == TAG_FALSE then return false
    elseif tag == TAG_TRUE then return true
    elseif tag == TAG_INT then
      local z = get_varint(r)
      if z == nil then return nil, r.err end
      return unzigzag(z)
    elseif tag == TAG_F64 then
      local x = r:f64()
      if x == nil then return nil, r.err end
      return x
    elseif tag == TAG_STR then
      local id = get_varint(r)
      if id == nil then return nil, r.err end
      local s = self.names[id]
      if s == nil then return nil, "unknown dictionary id " .. tostring(id) end
      return s
    elseif tag == TAG_ARRAY then
      if depth >= limits.max_depth then return nil, "nesting too deep" end
      local n = get_varint(r)
      if n == nil then return nil, r.err end
      if n > r:remaining() then return nil, "array count " .. n .. " exceeds the data" end
      local out = {}
      for i = 1, n do
        local v, err = dec(depth + 1)
        if v == nil then return nil, err or r.err end
        out[i] = v
      end
      return out
    elseif tag == TAG_MAP then
      if depth >= limits.max_depth then return nil, "nesting too deep" end
      local n = get_varint(r)
      if n == nil then return nil, r.err end
      if n * 2 > r:remaining() then return nil, "map count " .. n .. " exceeds the data" end
      local out = {}
      local prev = nil
      for _ = 1, n do
        local ktag = r:u8()
        if ktag == nil then return nil, r.err end
        local k
        if ktag == TAG_INT then
          local z = get_varint(r)
          if z == nil then return nil, r.err end
          k = unzigzag(z)
        elseif ktag == TAG_STR then
          local id = get_varint(r)
          if id == nil then return nil, r.err end
          k = self.names[id]
          if k == nil then return nil, "unknown dictionary id " .. tostring(id) end
        else
          return nil, "map key must be an int or a string"
        end
        if prev ~= nil and not key_order(prev, k) then return nil, "map keys not in canonical order" end
        prev = k
        local v, err = dec(depth + 1)
        if v == nil then return nil, err or r.err end
        out[k] = v
      end
      return out
    end
    return nil, "unknown tag " .. tostring(tag)
  end

  local tree, err = dec(0)
  if tree == nil then return nil, err or r.err end
  if r:remaining() ~= 0 then return nil, r:remaining() .. " trailing bytes" end
  return tree
end

--- Number of known strings (diagnostics).
function Registry:size()
  return self.count
end

-- Quick self-check used by tests.
function M.roundtrip(tree)
  local d, rg = M.new_dict(), M.new_registry()
  local bytes, info = d:encode(tree)
  if not bytes then return nil, info end
  return rg:decode(bytes)
end

local _ = next, huge, pcall, error
return M
