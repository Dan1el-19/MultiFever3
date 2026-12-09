-- mf3_world_sums: reads the world sums of the desync check (D-111) and hands them to the bridge.
-- Clean-room, zero global variables (AGENTS.md section 2.6), Lua 5.2 (bit32).
--
-- Three lanes, each an order-independent digest (the sum of one well mixed 32-bit word per entity,
-- twice with different seeds, so the iteration order of the engine does not matter):
--   money : the balance of every entity that has an ACCOUNT component,
--   edges : every BASE_EDGE (entity id, node0, node1, type, typeIndex, both tangents),
--   nodes : every BASE_NODE (entity id, position).
-- The entity ids are part of the digest on purpose: a build that gives the two games different
-- ids is the case this check is for.
--
-- The component and field names are the ones of the official API (type.BaseEdge / BaseNode,
-- ComponentType.ACCOUNT .balance) and of mf3_codec/schema.lua; none has been read in the game
-- yet [DO WERYFIKACJI]. A lane that cannot be read (missing API, an error while reading) is
-- reported as 0, which the bridge turns into "unsampled": it is skipped, never a false desync.
-- Only fields of that list are read (a failed read of an unknown field of a native object can cost
-- a crash dump, docs/re_notes/prior_art_mpfever_feverlink.md section 4).

local M = {}

local bit32 = bit32
local floor = math.floor
local huge = math.huge
local pcall = pcall
local string_format = string.format
local tostring = tostring
local type = type

local TWO32 = 4294967296
local QUANT = 1000 -- floats are compared in millimetres

local SEED_A = 0x811C9DC5
local SEED_B = 0x9E3779B9
local MASK_B = 0xA5A5A5A5

local function mix(h, x)
  -- FNV-1a step on a 32-bit word: h = (h xor x) * 16777619 mod 2^32, the product split so that
  -- every intermediate stays below 2^53 (16777619 = 2^24 + 403).
  h = bit32.bxor(h, x)
  return (h * 403 + bit32.lshift(h, 24)) % TWO32
end

local function mul32(a, b)
  local low = b % 65536
  local high = (b - low) / 65536
  return (a * low + ((a * high) % 65536) * 65536) % TWO32
end

local function fmix(h)
  h = bit32.bxor(h, bit32.rshift(h, 16))
  h = mul32(h, 0x85EBCA6B)
  h = bit32.bxor(h, bit32.rshift(h, 13))
  h = mul32(h, 0xC2B2AE35)
  return bit32.bxor(h, bit32.rshift(h, 16))
end

-- A number as a 32-bit word. Integers wrap, a non-finite value gets a fixed marker.
local function word(v)
  if type(v) ~= "number" or v ~= v or v == huge or v == -huge then
    return 0xFFFFFFFE
  end
  return floor(v) % TWO32
end

local function quantised(v)
  if type(v) ~= "number" or v ~= v or v == huge or v == -huge then
    return nil
  end
  return floor(v * QUANT + 0.5)
end

local function safe_get(obj, key)
  if obj == nil then return nil end
  if type(obj) == "table" then return obj[key] end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

-- One entity: a two-word digest of a list of words, started from the entity id.
local Acc = {}
Acc.__index = Acc

local function new_acc()
  return setmetatable({ sa = 0, sb = 0, count = 0, a = 0, b = 0, n = 0 }, Acc)
end

function Acc:begin(id)
  self.a = mix(SEED_A, word(id))
  self.b = mix(SEED_B, bit32.bxor(word(id), MASK_B))
  self.n = 1
end

function Acc:feed(x)
  self.n = self.n + 1
  self.a = mix(self.a, x)
  self.b = mix(self.b, bit32.bxor(x, MASK_B) + self.n)
  self.b = self.b % TWO32
end

-- Feeds a number that may exceed 32 bits (a balance): low and high word.
function Acc:feed_wide(v)
  if type(v) ~= "number" or v ~= v or v == huge or v == -huge then
    self:feed(0xFFFFFFFE)
    self:feed(0xFFFFFFFE)
    return
  end
  local f = floor(v)
  self:feed(f % TWO32)
  self:feed(floor(f / TWO32) % TWO32)
end

function Acc:feed_quantised(v)
  local q = quantised(v)
  if q == nil then
    self:feed(0xFFFFFFFE)
    self:feed(0xFFFFFFFE)
  else
    self:feed_wide(q)
  end
end

function Acc:finish()
  self.sa = (self.sa + fmix(self.a)) % TWO32
  self.sb = (self.sb + fmix(self.b)) % TWO32
  self.count = self.count + 1
end

-- The lane value: 16 hex digits; never 0 for a lane that was read (0 means "not read").
function Acc:digest()
  local lo = fmix(mix(self.sa, self.count % TWO32))
  local hi = fmix(mix(self.sb, self.count % TWO32))
  if lo == 0 and hi == 0 then lo = 1 end
  return string_format("%08x%08x", hi, lo)
end

local ZERO = "0000000000000000"

local function feed_vec3(acc, v)
  acc:feed_quantised(safe_get(v, "x"))
  acc:feed_quantised(safe_get(v, "y"))
  acc:feed_quantised(safe_get(v, "z"))
end

-- Goes over the entities that have `component` and calls fn(entity_id, component_value).
local function each_with(api, component_name, fn)
  local engine = api ~= nil and api.engine or nil
  local ctype = api ~= nil and api.type ~= nil and api.type.ComponentType or nil
  if engine == nil or ctype == nil then return false, "no_api" end
  local each = engine.forEachEntityWithComponent
  local get = engine.getComponent
  local ct = safe_get(ctype, component_name)
  if type(each) ~= "function" or type(get) ~= "function" or ct == nil then
    return false, "no_" .. component_name
  end
  local ok, err = pcall(each, function(entity)
    local comp = get(entity, ct)
    if comp ~= nil then fn(entity, comp) end
  end, ct)
  if not ok then return false, "error:" .. tostring(err):sub(1, 80) end
  return true
end

local function read_lane(api, component_name, feed)
  local acc = new_acc()
  local ok, why = each_with(api, component_name, function(entity, comp)
    acc:begin(entity)
    feed(acc, comp)
    acc:finish()
  end)
  if not ok then return ZERO, 0, why end
  return acc:digest(), acc.count, nil
end

-- Reads the three lanes. Returns a table with the lane digests (hex), the counts and `notes`
-- (why a lane is 0). Never throws.
function M.collect(api)
  local report = { money = ZERO, edges = ZERO, nodes = ZERO,
                   accounts = 0, edge_count = 0, node_count = 0, notes = {} }

  local ok = pcall(function()
    local v, n, why = read_lane(api, "ACCOUNT", function(acc, comp)
      acc:feed_wide(safe_get(comp, "balance"))
    end)
    report.money, report.accounts = v, n
    if why then report.notes[#report.notes + 1] = "money:" .. why end

    v, n, why = read_lane(api, "BASE_EDGE", function(acc, comp)
      acc:feed(word(safe_get(comp, "node0")))
      acc:feed(word(safe_get(comp, "node1")))
      acc:feed(word(safe_get(comp, "type")))
      acc:feed(word(safe_get(comp, "typeIndex")))
      feed_vec3(acc, safe_get(comp, "tangent0"))
      feed_vec3(acc, safe_get(comp, "tangent1"))
    end)
    report.edges, report.edge_count = v, n
    if why then report.notes[#report.notes + 1] = "edges:" .. why end

    v, n, why = read_lane(api, "BASE_NODE", function(acc, comp)
      feed_vec3(acc, safe_get(comp, "position"))
    end)
    report.nodes, report.node_count = v, n
    if why then report.notes[#report.notes + 1] = "nodes:" .. why end
  end)
  if not ok then
    report.notes[#report.notes + 1] = "collect_failed"
  end
  return report
end

-- The driver: asks the bridge whether to read (`state_want`), reads once, reports the lanes.
-- `deps.native` is mf3_native, `deps.diag` writes a diagnostic line.
function M.new(deps)
  local native = deps.native
  local diag = deps.diag or function() end
  local self = { off = false, reports = 0, rejected = 0, last_epoch = nil }

  function self.pump(api)
    if self.off or api == nil then return false end
    if type(native.state_want) ~= "function" then
      self.off = true
      return false
    end
    local state, epoch = native.state_want()
    if state == "off" then
      self.off = true
      return false
    end
    if state ~= "want" or epoch == nil or epoch == self.last_epoch then return false end
    self.last_epoch = epoch
    local report = M.collect(api)
    local ok, err = native.state_report(epoch, report)
    if ok then
      self.reports = self.reports + 1
    else
      self.rejected = self.rejected + 1
    end
    if #report.notes > 0 or not ok then
      diag("MF3BRIDGE world_sums epoch=" .. tostring(epoch) .. " reported=" .. tostring(ok) ..
        " err=" .. tostring(err) .. " notes=" .. table.concat(report.notes, ","))
    end
    return ok == true
  end

  return self
end

return M
