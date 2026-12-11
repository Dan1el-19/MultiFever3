-- mf3_world_sums: reads the world sums of the desync check (D-112) and hands them to the bridge.
-- Clean-room, zero global variables (AGENTS.md section 2.6), Lua 5.2 (bit32).
--
-- Three lanes, each an order-independent digest (the sum of one well mixed 32-bit word per entity,
-- twice with different seeds, so the iteration order of the engine does not matter):
--   money : the balance and loan of the player's company account (ACCOUNT component),
--   edges : every road/rail segment of the street graph (entity id, node0, node1, type, typeIndex,
--           both tangents; BASE_EDGE component),
--   nodes : every node of the street graph (entity id, position; BASE_NODE component).
-- The entity ids are part of the digest on purpose: a build that gives the two games different
-- ids is the case this check is for.
--
-- Where the data comes from (build 40444, in-game test of 2026-12-09 showed that the first version,
-- which used `engine.forEachEntityWithComponent` for all three lanes, read nothing):
--   * the engine enumeration refuses BASE_EDGE and BASE_NODE ("Cannot loop over this component
--     type"), so the street graph is taken from `api.engine.system.streetSystem
--     .getNode2SegmentMap()` (node -> segment ids) and the components are read per entity id;
--   * the account is read from the player entity (`api.engine.util.getPlayer()`).
--   Both access paths were learned from MPFever (mpfever_refs.lua `R.allEdges`, `R.allNodes`,
--   mpfever_bridge.script.lua money check, commit a9e75db; no code copied); they are not yet
--   confirmed by a run of this module in the game [DO WERYFIKACJI]. `M.inventory` lists what the
--   game offers, so a failed run still shows the right names.
-- A lane that cannot be read (missing API, an error while reading) is reported as 0, which the
-- bridge turns into "unsampled": it is skipped, never a false desync. A field that returns nothing
-- for the first few objects is not read again (a failed read of an unknown field of a native object
-- can cost a crash dump, docs/re_notes/prior_art_mpfever_feverlink.md section 4).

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

-- The highest ids of a sorted id list as text ("1,2,3"): the entities that a build has just created, logged next to
-- the lanes so that a DESYNC on a lane that includes the ids can be read as "the two games numbered a new entity
-- differently" or not (D-134).
function M.tail_ids(list, n)
  local out = {}
  for i = math.max(1, #list - n + 1), #list do out[#out + 1] = tostring(list[i]) end
  return table.concat(out, ",")
end

-- Whether the road lanes digest the entity ids. They do not (D-135): the two games are not stepped, so the free-id
-- queues differ after a while of running and a new edge or node gets a different number on each game although the
-- network is the same (in-game run of 2026-12-11, PR 112 `cde51d0`: newest edges 27234 and 27229, newest nodes
-- 26501 and 27096 for the same road). An edge is digested through the positions of its two nodes, a node through its
-- position; the ids are only logged (`world_sums ids`). Set to true once the ids are deterministic (task 8).
M.HASH_ROAD_IDS = false

-- One entity: a two-word digest of a list of words, started from the entity id.
local Acc = {}
Acc.__index = Acc

local function new_acc()
  return setmetatable({ sa = 0, sb = 0, count = 0, a = 0, b = 0, n = 0 }, Acc)
end

function Acc:begin(id)
  -- `id` is nil for an entity whose number is left out of the digest (the road lanes, see HASH_ROAD_IDS)
  local w = id ~= nil and word(id) or 0x9E3779B9
  self.a = mix(SEED_A, w)
  self.b = mix(SEED_B, bit32.bxor(w, MASK_B))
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

-- A field guard: a failed read of an unknown field of a native object costs a crash dump (about
-- 0.1 s each, docs/re_notes/prior_art_mpfever_feverlink.md section 4), so a field that returned
-- nothing for the first FIELD_MISS_LIMIT objects and never a value is not read again in this pass.
local FIELD_MISS_LIMIT = 3

local function new_guard()
  return { hits = {}, misses = {}, bad = {}, bad_list = {} }
end

local function guarded(guard, obj, key)
  if guard.bad[key] then return nil end
  local v = safe_get(obj, key)
  if v == nil then
    local m = (guard.misses[key] or 0) + 1
    guard.misses[key] = m
    if m >= FIELD_MISS_LIMIT and (guard.hits[key] or 0) == 0 then
      guard.bad[key] = true
      guard.bad_list[#guard.bad_list + 1] = key
    end
  else
    guard.hits[key] = (guard.hits[key] or 0) + 1
  end
  return v
end

local function feed_vec3(acc, v)
  if v == nil then
    for _ = 1, 3 do acc:feed_quantised(nil) end
    return
  end
  acc:feed_quantised(safe_get(v, "x"))
  acc:feed_quantised(safe_get(v, "y"))
  acc:feed_quantised(safe_get(v, "z"))
end

-- The engine functions of build 40444 are not plain Lua functions: `type()` reports "table" for
-- `getComponent`, `forEachEntityWithComponent`, `getPlayer`, `getNode2SegmentMap` (in-game run of
-- 2026-12-09, PR 91 `1840f2a`: a `type(fn) == "function"` test made every lane blind). They are
-- callable objects, so they are only tested for presence and called under `pcall`.
local function safe_call(fn, ...)
  if fn == nil then return false, "not_callable" end
  local ok, a = pcall(fn, ...)
  if ok then return true, a end
  return false, "error:" .. tostring(a):sub(1, 80)
end

local function component_type(api, name)
  local ctype = api ~= nil and api.type ~= nil and api.type.ComponentType or nil
  if ctype == nil then return nil end
  return safe_get(ctype, name)
end

-- Entities with `component_name` through the engine's own enumeration. The game refuses some
-- component types ("Cannot loop over this component type": BASE_EDGE and BASE_NODE, which is why
-- the street graph is read from the street system below). Calls fn(entity_id, component_value).
-- Tries `forEachEntityWithComponent`, then `getEntitiesWithComponent`.
local function each_with(api, component_name, fn)
  local engine = api ~= nil and api.engine or nil
  if engine == nil then return false, "no_api" end
  local ct = component_type(api, component_name)
  local get = safe_get(engine, "getComponent")
  if get == nil or ct == nil then return false, "no_" .. component_name end
  local each = safe_get(engine, "forEachEntityWithComponent")
  local ok, err = false, "no_forEachEntityWithComponent"
  if each ~= nil then
    ok, err = safe_call(each, function(entity)
      local comp = get(entity, ct)
      if comp ~= nil then fn(entity, comp) end
    end, ct)
    if ok then return true end
  end
  local list_fn = safe_get(engine, "getEntitiesWithComponent")
  if list_fn ~= nil then
    local lok, list = safe_call(list_fn, ct)
    if lok and type(list) == "table" then
      local iok, ierr = safe_call(function()
        for i = 1, #list do
          local entity = list[i]
          local comp = get(entity, ct)
          if comp ~= nil then fn(entity, comp) end
        end
      end)
      if iok then return true end
      return false, ierr
    end
  end
  return false, err
end

-- The street graph: node -> list of segment (edge) ids, from the street system. Returns the
-- sorted list of node ids and the sorted, de-duplicated list of edge ids, or nil and a reason.
local function street_graph(api)
  local engine = api ~= nil and api.engine or nil
  local system = engine ~= nil and safe_get(engine, "system") or nil
  local street = system ~= nil and safe_get(system, "streetSystem") or nil
  local getter = street ~= nil and safe_get(street, "getNode2SegmentMap") or nil
  if getter == nil then return nil, "no_getNode2SegmentMap" end
  local ok, map = safe_call(getter)
  if not ok then return nil, map end
  if map == nil then return nil, "no_map" end
  local nodes, edges, seen = {}, {}, {}
  local iok, ierr = safe_call(function()
    for node, segs in pairs(map) do
      if type(node) == "number" then nodes[#nodes + 1] = node end
      local n = 0
      local lok, len = pcall(function() return #segs end)
      if lok and type(len) == "number" then n = len end
      for i = 1, n do
        local e = segs[i]
        if type(e) == "number" and not seen[e] then
          seen[e] = true
          edges[#edges + 1] = e
        end
      end
    end
  end)
  if not iok then return nil, ierr end
  table.sort(nodes)
  table.sort(edges)
  return nodes, edges
end

-- The street graph is also used by the test automation agent (mf3_auto_agent).
M.street_graph = street_graph

-- Reads the three lanes. Returns a table with the lane digests (hex), the counts and `notes`
-- (why a lane is 0). Never throws.
--   money : the ACCOUNT of the player's company (`api.engine.util.getPlayer()`; MPFever reads the
--           same way), falling back to the engine enumeration when that is unavailable,
--   edges / nodes : the street graph of `streetSystem.getNode2SegmentMap()` with the BASE_EDGE and
--           BASE_NODE components read per entity (the engine enumeration refuses those types).
function M.collect(api)
  local report = { money = ZERO, edges = ZERO, nodes = ZERO,
                   accounts = 0, edge_count = 0, node_count = 0, notes = {} }
  local guard = new_guard()

  local function note(s) report.notes[#report.notes + 1] = s end

  local ok = pcall(function()
    -- money ---------------------------------------------------------------------------------
    local engine = api ~= nil and api.engine or nil
    local get = engine ~= nil and safe_get(engine, "getComponent") or nil
    local account_ct = component_type(api, "ACCOUNT")
    local acc = new_acc()
    local read_money = false
    if get ~= nil and account_ct ~= nil then
      local util = safe_get(engine, "util")
      local player_fn = util ~= nil and safe_get(util, "getPlayer") or nil
      local pok, player = safe_call(player_fn)
      if pok and player ~= nil then
        local cok, comp = safe_call(get, player, account_ct)
        if cok and comp ~= nil then
          acc:begin(player)
          acc:feed_wide(guarded(guard, comp, "balance"))
          acc:feed_wide(guarded(guard, comp, "loan"))
          acc:finish()
          read_money = true
        else
          note("money:player_account_" .. (cok and "nil" or tostring(comp)))
        end
      else
        note("money:no_player_" .. tostring(pok and "nil" or player))
      end
    end
    if not read_money then
      acc = new_acc()
      local eok, why = each_with(api, "ACCOUNT", function(entity, comp)
        acc:begin(entity)
        acc:feed_wide(guarded(guard, comp, "balance"))
        acc:feed_wide(guarded(guard, comp, "loan"))
        acc:finish()
      end)
      read_money = eok
      if not eok then note("money:" .. tostring(why)) end
    end
    if read_money then
      report.money, report.accounts = acc:digest(), acc.count
    end

    -- streets ------------------------------------------------------------------------------
    local nodes, edges = street_graph(api)
    if nodes == nil then
      note("edges:" .. tostring(edges))
      note("nodes:" .. tostring(edges))
      return
    end
    local edge_ct = component_type(api, "BASE_EDGE")
    local node_ct = component_type(api, "BASE_NODE")

    -- nodes first: an edge is digested through the positions of its two nodes (HASH_ROAD_IDS is off)
    local node_pos = {}
    local ids_on = M.HASH_ROAD_IDS == true
    if get == nil or node_ct == nil then
      note("nodes:no_BASE_NODE")
    else
      local nacc = new_acc()
      for i = 1, #nodes do
        local id = nodes[i]
        local cok, comp = safe_call(get, id, node_ct)
        if not cok then comp = nil end
        nacc:begin(ids_on and id or nil)
        if comp == nil then
          nacc:feed(0xFFFFFFFD)
        else
          local pos = guarded(guard, comp, "position")
          if pos ~= nil then
            node_pos[id] = { safe_get(pos, "x"), safe_get(pos, "y"), safe_get(pos, "z") }
          end
          feed_vec3(nacc, pos)
        end
        nacc:finish()
      end
      report.nodes, report.node_count = nacc:digest(), nacc.count
      report.node_tail = M.tail_ids(nodes, 4)
    end

    local function feed_node_ref(acc, node_id)
      if ids_on then
        acc:feed(word(node_id))
        return
      end
      local p = node_pos[node_id]
      if p == nil then
        for _ = 1, 3 do acc:feed_quantised(nil) end
      else
        for k = 1, 3 do acc:feed_quantised(p[k]) end
      end
    end

    if get == nil or edge_ct == nil then
      note("edges:no_BASE_EDGE")
    else
      local eacc = new_acc()
      for i = 1, #edges do
        local id = edges[i]
        local cok, comp = safe_call(get, id, edge_ct)
        if not cok then comp = nil end
        eacc:begin(ids_on and id or nil)
        if comp == nil then
          eacc:feed(0xFFFFFFFD) -- a segment without a component: distinct from any real value
        else
          feed_node_ref(eacc, guarded(guard, comp, "node0"))
          feed_node_ref(eacc, guarded(guard, comp, "node1"))
          eacc:feed(word(guarded(guard, comp, "type")))
          eacc:feed(word(guarded(guard, comp, "typeIndex")))
          feed_vec3(eacc, guarded(guard, comp, "tangent0"))
          feed_vec3(eacc, guarded(guard, comp, "tangent1"))
        end
        eacc:finish()
      end
      report.edges, report.edge_count = eacc:digest(), eacc.count
      report.edge_tail = M.tail_ids(edges, 4)
    end
  end)
  if not ok then note("collect_failed") end
  if #guard.bad_list > 0 then note("unreadable_fields:" .. table.concat(guard.bad_list, "/")) end
  return report
end

-- Diagnostics for a failed or doubtful run: the names the game really offers. Returns a list of
-- text lines (each at most ~200 characters, well below the cut of one bridge log line). Never throws; every
-- native access is protected. Run once per process, whatever the lanes did.
local function key_list(obj)
  local keys, how = {}, nil
  if obj == nil then return keys, "nil" end
  local function add(k)
    if type(k) == "string" then keys[#keys + 1] = k end
  end
  local function from_members(m)
    if type(m) ~= "table" then return false end
    local n = 0
    for k, v in pairs(m) do
      n = n + 1
      if type(v) == "string" then add(v) else add(k) end
    end
    return n > 0
  end
  pcall(function() for k in pairs(obj) do add(k) end end)
  if #keys > 0 then
    how = "pairs"
  else
    local mok, members = pcall(function() return obj.__members end)
    if mok and from_members(members) then
      how = "__members"
    else
      local mt_ok, mt = pcall(getmetatable, obj)
      if mt_ok and type(mt) == "table" then
        if from_members(mt.__members) then
          how = "mt.__members"
        else
          local idx = mt.__index
          if type(idx) == "table" then
            for k in pairs(idx) do add(k) end
            how = "mt.__index"
          end
        end
      end
    end
  end
  table.sort(keys)
  return keys, how or ("none:" .. type(obj))
end

-- The bridge log cuts a line at about 256 characters in the game (the driver adds a prefix of
-- about 31), so the payload of one line stays well below that.
local CHUNK_MAX = 190

local function chunked(prefix, keys, how, out)
  local head = prefix .. "(" .. tostring(#keys) .. "," .. tostring(how) .. ")"
  if #keys == 0 then
    out[#out + 1] = head
    return
  end
  local line, part = head .. " ", 1
  for i = 1, #keys do
    if #line + #keys[i] + 1 > CHUNK_MAX then
      out[#out + 1] = line
      part = part + 1
      line = prefix .. "#" .. tostring(part) .. " "
    end
    line = line .. keys[i] .. ","
  end
  out[#out + 1] = line
end

function M.inventory(api)
  local out = {}
  local function add(s) out[#out + 1] = s end
  local ok, err = pcall(function()
    local engine = api ~= nil and api.engine or nil
    local ctype = api ~= nil and api.type ~= nil and api.type.ComponentType or nil
    add("types api=" .. type(api) .. " engine=" .. type(engine) .. " ComponentType=" .. type(ctype))
    local keys, how = key_list(ctype)
    chunked("ComponentType", keys, how, out)
    local want = { "ACCOUNT", "BASE_EDGE", "BASE_NODE", "GAME_TIME", "BASE_NODE_CONFIG" }
    local found = {}
    for _, name in ipairs(want) do
      found[#found + 1] = name .. "=" .. (safe_get(ctype, name) ~= nil and "yes" or "no")
    end
    add("component types " .. table.concat(found, " "))
    local ekeys, ehow = key_list(engine)
    chunked("api.engine", ekeys, ehow, out)
    local util = engine ~= nil and safe_get(engine, "util") or nil
    local ukeys, uhow = key_list(util)
    chunked("api.engine.util", ukeys, uhow, out)
    local system = engine ~= nil and safe_get(engine, "system") or nil
    local skeys, show = key_list(system)
    chunked("api.engine.system", skeys, show, out)
    local street = system ~= nil and safe_get(system, "streetSystem") or nil
    local stkeys, sthow = key_list(street)
    chunked("streetSystem", stkeys, sthow, out)
    add("functions forEachEntityWithComponent=" ..
      type(engine ~= nil and safe_get(engine, "forEachEntityWithComponent") or nil) ..
      " getEntitiesWithComponent=" ..
      type(engine ~= nil and safe_get(engine, "getEntitiesWithComponent") or nil) ..
      " getComponent=" .. type(engine ~= nil and safe_get(engine, "getComponent") or nil) ..
      " getPlayer=" .. type(util ~= nil and safe_get(util, "getPlayer") or nil) ..
      " getNode2SegmentMap=" ..
      type(street ~= nil and safe_get(street, "getNode2SegmentMap") or nil))

    -- Probes of the two ways to reach the data.
    local nodes, edges = street_graph(api)
    if nodes == nil then
      add("probe street_graph failed: " .. tostring(edges))
    else
      add("probe street_graph nodes=" .. tostring(#nodes) .. " edges=" .. tostring(#edges))
    end
    for _, name in ipairs({ "ACCOUNT", "BASE_EDGE", "BASE_NODE" }) do
      local n = 0
      local eok, why = each_with(api, name, function() n = n + 1 end)
      add("probe enumeration " .. name .. " ok=" .. tostring(eok) .. " entities=" .. tostring(n) ..
        (eok and "" or (" why=" .. tostring(why))))
    end
  end)
  if not ok then add("inventory failed: " .. tostring(err):sub(1, 200)) end
  return out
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
    if not self.inventoried then
      self.inventoried = true
      for _, line in ipairs(M.inventory(api)) do
        diag("MF3BRIDGE world_sums_inventory " .. line)
      end
    end
    local report = M.collect(api)
    local ok, err = native.state_report(epoch, report)
    if ok then
      self.reports = self.reports + 1
    else
      self.rejected = self.rejected + 1
    end
    local tail = tostring(report.edge_tail) .. "/" .. tostring(report.node_tail)
    if tail ~= self.last_tail then
      self.last_tail = tail
      diag("MF3BRIDGE world_sums ids epoch=" .. tostring(epoch) .. " edges=" .. tostring(report.edge_count) ..
        " newest_edges=" .. tostring(report.edge_tail) .. " nodes=" .. tostring(report.node_count) ..
        " newest_nodes=" .. tostring(report.node_tail))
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
