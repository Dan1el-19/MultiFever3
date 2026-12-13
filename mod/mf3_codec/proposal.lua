-- mf3_codec.proposal: normalization, validation, extraction and reconstruction of
-- WorldBuildProposal (type 52).
--
-- Pure Lua 5.2, zero global variables (AGENTS.md §2.6).
-- Handles both native `Proposal` (toAdd/toRemove/proposal) and script `SimpleProposal`
-- (constructionsToAdd/constructionsToRemove/streetProposal).
--
-- Attribution (D-57): TF3 build 40444 SimpleStreetProposal reconstruction rules adapted
-- from dkdknight/MPFever (https://github.com/dkdknight/MPFever, commit a9e75db,
-- mod/mpfever_1/content/mpfever_common.lua lines 738-920, 1004-1084, 1545-1695,
-- 2385-2400 and mpfever_bridge.script.lua line 5919, GPL-3.0-or-later):
--   * BaseEdge.laneConfigs lookup via streetTemplateRep and LaneConfig.new() fallback
--   * transportModesWriteShift() probe for Lua 5.2 lua_next array-vs-0-key ordering
--   * unified disjoint negative entity renumbering (edges -1..-M, nodes -(M+1)..-(M+N))
--     satisfying both scripting.Convert (proposal_util.cpp:189) and street_util.CreateShapes
--     boundingVolumes insertion (construction_util_street.cpp:1496, 1502)
--   * construction-segment filtering when constructionsToAdd and streetProposal coexist
--     (adapted from MPFever a9e75db, mpfever_bridge.script.lua:7134-7140, 8640-8660)
--   * BaseEdge position0/position1/distance/edgeDecorations preservation
--   * BaseNodeLaneConnectionAndEntity (BaseNodeConfig + LaneConnection) reconstruction
--   * cfgGuard check before replacing existing BASE_NODE_CONFIG components
--   * native-tool Context.new() defaults when captured context is omitted
-- MF3 keeps its own binary wire serialization (CODEC_VERSION = 4).

local M = {}

local floor = math.floor
local huge = math.huge
local pairs = pairs
local ipairs = ipairs
local pcall = pcall
local error = error
local tostring = tostring
local type = type
local table_sort = table.sort

M.LIMITS = {
  max_constructions = 64,
  max_nodes = 512,
  max_segments = 512,
  max_edge_objects = 256,
  max_node_configs = 256,
  max_map_entries = 1024,
  max_map_values = 64,
  max_objects_per_segment = 64,
  max_lanes = 64,
  max_edge_decorations = 64,
}

local function safe_get(obj, key)
  if type(obj) == "table" then return obj[key] end
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function is_int(v)
  return type(v) == "number" and v == v and v ~= huge and v ~= -huge and floor(v) == v
end

local function is_finite_num(v)
  return type(v) == "number" and v == v and v ~= huge and v ~= -huge
end

local function list_len(v, ctx)
  if v == nil then return 0 end
  if ctx and type(ctx.list_len) == "function" then
    local ok, n = pcall(ctx.list_len, v)
    if ok and type(n) == "number" then return n end
  end
  if type(v) == "table" then return #v end
  local ok, n = pcall(function() return #v end)
  if ok and type(n) == "number" then return n end
  return 0
end

local function list_at(v, i, ctx)
  if ctx and type(ctx.list_get) == "function" then
    local ok, x = pcall(ctx.list_get, v, i)
    if ok then return x end
  end
  return safe_get(v, i)
end

local function copy_plain(v, depth)
  depth = depth or 0
  if depth > 16 then return nil, "za głębokie kopiowanie" end
  local tv = type(v)
  if tv == "nil" or tv == "boolean" or tv == "number" or tv == "string" then
    return v
  elseif tv ~= "table" then
    return nil
  end
  local out = {}
  local keys_num, keys_str = {}, {}
  for k in pairs(v) do
    if type(k) == "number" then
      keys_num[#keys_num + 1] = k
    elseif type(k) == "string" then
      keys_str[#keys_str + 1] = k
    end
  end
  table_sort(keys_num)
  table_sort(keys_str)
  for _, k in ipairs(keys_num) do
    local cv, err = copy_plain(v[k], depth + 1)
    if err then return nil, err end
    out[k] = cv
  end
  for _, k in ipairs(keys_str) do
    local cv, err = copy_plain(v[k], depth + 1)
    if err then return nil, err end
    out[k] = cv
  end
  return out
end

local function is_canonical_pair_array(t, is_list_values)
  if type(t) ~= "table" then return false end
  local n = #t
  if n == 0 then return next(t) == nil end
  for k in pairs(t) do
    if not is_int(k) or k < 1 or k > n then return false end
  end
  local e1 = t[1]
  if type(e1) ~= "table" or e1.key == nil then return false end
  if is_list_values then
    return type(e1.values) == "table"
  else
    return e1.value ~= nil
  end
end

local function is_sorted_pairs(entries, is_list_values)
  if type(entries) ~= "table" then return false, "mapa musi być tabelą" end
  if #entries > M.LIMITS.max_map_entries then
    return false, "przekroczony limit wpisów mapy"
  end
  local prev = nil
  for i = 1, #entries do
    local e = entries[i]
    if type(e) ~= "table" or not is_int(e.key) then
      return false, "błędny klucz w mapie"
    end
    if prev ~= nil and e.key <= prev then
      return false, "klucze mapy muszą rosnąć ściśle"
    end
    prev = e.key
    if is_list_values then
      if type(e.values) ~= "table" or #e.values > M.LIMITS.max_map_values then
        return false, "błędna lista wartości w mapie"
      end
      for j = 1, #e.values do
        if not is_int(e.values[j]) then return false, "błędna encja w wartościach mapy" end
      end
    else
      if not is_int(e.value) then return false, "błędna wartość int w mapie" end
    end
  end
  return true
end

function M.extract_map_pairs(t, is_list_values)
  if t == nil then return {} end
  if is_canonical_pair_array(t, is_list_values) then
    local out = {}
    for i = 1, #t do
      local e = t[i]
      if not is_int(e.key) then return nil, "klucz mapy nie jest całkowity" end
      if is_list_values then
        if type(e.values) ~= "table" then return nil, "brak listy values w IdMapEntry" end
        local vals = {}
        for j = 1, #e.values do
          if not is_int(e.values[j]) then return nil, "niecałkowity element IdMapEntry.values" end
          vals[j] = e.values[j]
        end
        out[i] = { key = e.key, values = vals }
      else
        if not is_int(e.value) then return nil, "niecałkowita wartość EntityPair" end
        out[i] = { key = e.key, value = e.value }
      end
    end
    table_sort(out, function(a, b) return a.key < b.key end)
    local ok, err = is_sorted_pairs(out, is_list_values)
    if not ok then return nil, err end
    return out
  end

  if type(t) ~= "table" and type(t) ~= "userdata" then
    return nil, "oczekiwano mapy, jest " .. type(t)
  end
  local keys = {}
  local raw_vals = {}
  local okp, perr = pcall(function()
    for k, v in pairs(t) do
      if not is_int(k) then error("niecałkowity klucz mapy: " .. tostring(k)) end
      keys[#keys + 1] = k
      raw_vals[k] = v
    end
  end)
  if not okp then return nil, tostring(perr) end
  if #keys > M.LIMITS.max_map_entries then
    return nil, "przekroczony limit wpisów mapy (" .. #keys .. ")"
  end
  table_sort(keys)
  local out = {}
  for i = 1, #keys do
    local k = keys[i]
    local v = raw_vals[k]
    if is_list_values then
      if type(v) ~= "table" and type(v) ~= "userdata" then
        return nil, "wartość IdMapEntry nie jest listą"
      end
      local n = list_len(v)
      if n > M.LIMITS.max_map_values then
        return nil, "za dużo elementów w IdMapEntry (" .. n .. ")"
      end
      local vals = {}
      for j = 1, n do
        local ev = list_at(v, j)
        if not is_int(ev) then return nil, "encja IdMapEntry nie jest całkowita" end
        vals[j] = ev
      end
      out[i] = { key = k, values = vals }
    else
      if not is_int(v) then return nil, "wartość mapy nie jest całkowita" end
      out[i] = { key = k, value = v }
    end
  end
  return out
end

local function extract_vec3(v)
  if v == nil then return { x = 0, y = 0, z = 0 } end
  local x = safe_get(v, "x")
  local y = safe_get(v, "y")
  local z = safe_get(v, "z")
  if type(x) ~= "number" or type(y) ~= "number" or type(z) ~= "number" then
    return nil, "Vec3f wymaga liczb x, y, z"
  end
  return { x = x, y = y, z = z }
end

local function extract_transf(tr)
  if tr == nil then return {} end
  local len = 0
  if type(tr) == "table" then
    len = #tr
  else
    local ok16, v16 = pcall(function() return tr[16] end)
    if ok16 and type(v16) == "number" then len = 16 end
  end
  if len == 0 then return {} end
  if len ~= 16 then return nil, "transf musi mieć 0 lub 16 liczb, ma " .. tostring(len) end
  local out = {}
  for i = 1, 16 do
    local val = safe_get(tr, i)
    if not is_finite_num(val) then return nil, "transf[" .. i .. "] musi być skończoną liczbą" end
    out[i] = val
  end
  return out
end

local function has_nonempty_list(obj, key, ctx)
  local v = safe_get(obj, key)
  return v ~= nil and list_len(v, ctx) > 0
end

function M.is_terrain_proposal(p, ctx)
  if type(p) ~= "table" and type(p) ~= "userdata" then return false end
  local has_terrain = safe_get(p, "terrain") ~= nil
    or safe_get(p, "terrainProposal") ~= nil
    or safe_get(p, "brush") ~= nil
  if not has_terrain then return false end
  if has_nonempty_list(p, "constructionsToAdd", ctx) or has_nonempty_list(p, "toAdd", ctx) then
    return false
  end
  if has_nonempty_list(p, "constructionsToRemove", ctx) or has_nonempty_list(p, "toRemove", ctx) then
    return false
  end
  local st = safe_get(p, "streetProposal") or safe_get(p, "proposal")
  if st ~= nil then
    local keys = { "nodesToAdd", "addedNodes", "edgesToAdd", "addedSegments", "nodesToRemove", "removedNodes", "edgesToRemove", "removedSegments" }
    for _, k in ipairs(keys) do
      if has_nonempty_list(st, k, ctx) then return false end
    end
  end
  return true
end

local function extract_entity_list(v, max_count, ctx)
  if v == nil then return {} end
  local n = list_len(v, ctx)
  if n > max_count then return nil, "przekroczony limit listy encji (" .. n .. ")" end
  local out = {}
  for i = 1, n do
    local item = list_at(v, i, ctx)
    if type(item) == "table" or type(item) == "userdata" then
      local ent = safe_get(item, "entity")
      if not is_int(ent) then return nil, "brak pola entity w elemencie #" .. i end
      out[i] = ent
    elseif is_int(item) then
      out[i] = item
    else
      return nil, "nieprawidłowa encja #" .. i
    end
  end
  return out
end

local function extract_construction(ce)
  local file = safe_get(ce, "fileName")
  if file == nil then return nil, "ConstructionEntity bez fileName" end
  local raw_params = safe_get(ce, "params")
  if raw_params == nil then
    local con = safe_get(ce, "construction")
    if con ~= nil then raw_params = safe_get(con, "params") end
  end
  if raw_params ~= nil and type(raw_params) ~= "table" and type(raw_params) ~= "userdata" then
    return nil, "params musi być tabelą"
  end
  local params, perr = copy_plain(raw_params)
  if perr then return nil, perr end
  if params == nil then params = {} end
  local transf, terr = extract_transf(safe_get(ce, "transf"))
  if not transf then return nil, terr end
  local pe = safe_get(ce, "playerEntity")
  if pe == nil then
    pe = -1 -- bez przypisania zachowaj -1 (nie przejmuj na gracza)
  elseif not is_int(pe) then
    return nil, "playerEntity musi być całkowite"
  end
  local name = safe_get(ce, "name")
  if name == nil then name = "" else name = tostring(name) end
  local hq = safe_get(ce, "setAsHeadquarterHack")
  if hq == nil then hq = safe_get(ce, "hq") end
  -- The nodes the construction is attached to (0-based indices into the proposal's added nodes, the
  -- free end of its own entrance that the tool stretched to the street) and the number of segments
  -- before it: without them the engine rejected a station attached to a track (`Budowa niemozliwa`,
  -- 2026-12-09). Prior art carries both per construction (MPFever C.frozenNodesOf).
  local frozen = {}
  local raw_fz = safe_get(ce, "frozenNodes")
  if raw_fz ~= nil then
    local okn, nfz = pcall(list_len, raw_fz, ctx)
    if okn and type(nfz) == "number" and nfz <= M.LIMITS.max_nodes then
      for i = 1, nfz do
        local okv, fv = pcall(list_at, raw_fz, i, ctx)
        if okv and is_int(fv) then frozen[#frozen + 1] = fv end
      end
    end
  end
  local sb = safe_get(ce, "segmentsBefore")
  if not is_int(sb) then sb = 0 end
  return {
    fileName = tostring(file),
    params = params,
    transf = transf,
    playerEntity = pe,
    name = name,
    setAsHeadquarterHack = hq == true,
    frozenNodes = frozen,
    segmentsBefore = sb,
  }
end

local function extract_node(n)
  local ent = safe_get(n, "entity")
  if ent == nil then ent = -1 end
  if not is_int(ent) then return nil, "entity węzła musi być całkowite" end
  local raw_comp = safe_get(n, "comp") or n
  local pos, perr = extract_vec3(safe_get(raw_comp, "position"))
  if not pos then return nil, perr end
  local dss = safe_get(raw_comp, "doubleSlipSwitch") == true
  local tlp = safe_get(raw_comp, "trafficLightPreference")
  if tlp == nil then tlp = 0 elseif not is_int(tlp) then return nil, "trafficLightPreference niecałkowite" end
  return {
    entity = ent,
    comp = {
      position = pos,
      doubleSlipSwitch = dss,
      trafficLightPreference = tlp,
    },
  }
end

local BASE_EDGE_TYPES = { path = "BaseEdgeType", names = { "NORMAL", "BRIDGE", "TUNNEL" } }
-- [BIN] TF3 40444 RegisterUsertypesTransport (FUN_1422de450): TRACK = 0, STREET = 1.
local ROAD_TYPES = { path = "RoadType", names = { "TRACK", "STREET" } }
local PRECEDENCE_PREFS = { path = "PrecedencePreference", names = { "YES", "NO", "AUTO" } }
-- [BIN] TF3 40444 RegisterUsertypesTransport (FUN_1422de450): YES = 0, NO = 1, AUTO = 2.
local TRAFFIC_LIGHT_PREFS = { path = "TrafficLightPreference", names = { "YES", "NO", "AUTO" } }
local EDGE_OBJECT_TYPES = { path = "EdgeObjectType", names = { "STOP_LEFT", "STOP_RIGHT", "SIGNAL" } }
local TRANSPORT_MODES = {
  "PERSON", "CARGO", "CAR", "BUS", "TRUCK", "TRAM", "ELECTRIC_TRAM", "TRAIN",
  "ELECTRIC_TRAIN", "AIRCRAFT", "SHIP", "SMALL_AIRCRAFT", "SMALL_SHIP", "HELICOPTER",
  "TRAM_TRACK", "ELECTRIC_TRAM_TRACK",
}

local function resolve_enum_holder(api, path)
  if api == nil or api.type == nil then return nil end
  local enum_tbl = safe_get(api.type, "enum")
  if enum_tbl ~= nil then
    local h = safe_get(enum_tbl, path)
    if h ~= nil then return h end
  end
  return safe_get(api.type, path)
end

local function extract_enum_or_int(val, def, api, default_val)
  if val == nil then return default_val end
  if is_int(val) then return val end
  if type(val) == "string" then
    for i = 1, #def.names do
      if def.names[i] == val then return i - 1 end
    end
  end
  local holder = resolve_enum_holder(api, def.path)
  if holder ~= nil then
    for i = 1, #def.names do
      if val == safe_get(holder, def.names[i]) then return i - 1 end
    end
  end
  return nil, "invalid " .. def.path .. " (type=" .. type(val) .. ")"
end

local function build_enum_or_int(api, def, idx)
  local name = def.names[idx + 1]
  if name ~= nil then
    local holder = resolve_enum_holder(api, def.path)
    if holder ~= nil then
      local v = safe_get(holder, name)
      if v ~= nil then return v end
    end
  end
  return idx
end

local function extract_objects_list(raw_objs, ctx)
  if raw_objs == nil then return {} end
  local n = list_len(raw_objs, ctx)
  if n > M.LIMITS.max_objects_per_segment then
    return nil, "za dużo obiektów na segmencie (" .. n .. ")"
  end
  local api = ctx and ctx.api or nil
  local out = {}
  for i = 1, n do
    local item = list_at(raw_objs, i, ctx)
    if type(item) ~= "table" and type(item) ~= "userdata" then
      return nil, "EdgeObjectRef musi być tabelą"
    end
    local ent = safe_get(item, "entity")
    local side = safe_get(item, "side")
    if ent == nil and side == nil then
      ent = safe_get(item, 1)
      side = safe_get(item, 2)
    end
    local side_val, serr = extract_enum_or_int(side, EDGE_OBJECT_TYPES, api, nil)
    if not is_int(ent) or side_val == nil then
      return nil, serr or "EdgeObjectRef wymaga całkowitych entity i side"
    end
    out[i] = { entity = ent, side = side_val }
  end
  return out
end

local function extract_lane_configs(raw_lcs, ctx)
  if raw_lcs == nil then return {} end
  local n = list_len(raw_lcs, ctx)
  if n > M.LIMITS.max_lanes then
    return nil, "za dużo pasów na segmencie (" .. n .. ")"
  end
  local api = ctx and ctx.api or nil
  local tm_holder = resolve_enum_holder(api, "TransportMode")
  local out = {}
  for i = 1, n do
    local item = list_at(raw_lcs, i, ctx)
    if type(item) ~= "table" and type(item) ~= "userdata" then
      return nil, "LaneConfig musi być tabelą"
    end
    local speed = safe_get(item, "speed")
    if speed == nil then speed = 0 end
    if not is_finite_num(speed) then return nil, "LaneConfig.speed musi być liczbą" end
    local width = safe_get(item, "width")
    if width == nil then width = 0 end
    if not is_finite_num(width) then return nil, "LaneConfig.width musi być liczbą" end
    local height = safe_get(item, "height")
    if height == nil then height = 0 end
    if not is_finite_num(height) then return nil, "LaneConfig.height musi być liczbą" end
    local offset = safe_get(item, "offset")
    if offset == nil then offset = 0 end
    if not is_finite_num(offset) then return nil, "LaneConfig.offset musi być liczbą" end
    local raw_tm = safe_get(item, "transportModes")
    local tm_flags = {}
    for m = 1, #TRANSPORT_MODES do
      local mname = TRANSPORT_MODES[m]
      local on = false
      if raw_tm ~= nil then
        if safe_get(raw_tm, m - 1) == true or safe_get(raw_tm, mname) == true then
          on = true
        elseif tm_holder ~= nil then
          local tok = safe_get(tm_holder, mname)
          if tok ~= nil and safe_get(raw_tm, tok) == true then on = true end
        end
      end
      tm_flags[mname] = on
    end
    out[i] = {
      speed = speed,
      width = width,
      height = height,
      forward = safe_get(item, "forward") == true,
      transportModes = tm_flags,
      offset = offset,
    }
  end
  return out
end

local function extract_edge_decorations(raw_decos, ctx)
  if raw_decos == nil then return {} end
  local n = list_len(raw_decos, ctx)
  if n > M.LIMITS.max_edge_decorations then
    return nil, "za dużo dekoracji na segmencie (" .. n .. ")"
  end
  local out = {}
  for i = 1, n do
    local item = list_at(raw_decos, i, ctx)
    if type(item) ~= "table" and type(item) ~= "userdata" then
      return nil, "EdgeDecoration musi być tabelą"
    end
    local id = safe_get(item, "id")
    if id == nil then id = safe_get(item, 1) end
    if not is_int(id) then return nil, "EdgeDecoration.id musi być całkowite" end
    local flag = safe_get(item, "flag")
    if flag == nil then flag = safe_get(item, 2) end
    out[i] = { id = id, flag = flag == true }
  end
  return out
end

local function extract_segment(s, ctx)
  local api = ctx and ctx.api or nil
  local ent = safe_get(s, "entity")
  if ent == nil then ent = -1 end
  if not is_int(ent) then return nil, "entity segmentu musi być całkowite" end
  local c = safe_get(s, "comp")
  local seg_type = -1
  if c ~= nil then
    local raw_st = safe_get(s, "type")
    if raw_st ~= nil then
      if not is_int(raw_st) then return nil, "SegmentAndEntity.type must be integer" end
      seg_type = raw_st
    end
  end
  local bc = c or s
  local node0 = safe_get(bc, "node0") or 0
  local node1 = safe_get(bc, "node1") or 0
  if not is_int(node0) or not is_int(node1) then return nil, "node0/node1 muszą być całkowite" end
  local t0, err0 = extract_vec3(safe_get(bc, "tangent0"))
  if not t0 then return nil, err0 end
  local t1, err1 = extract_vec3(safe_get(bc, "tangent1"))
  if not t1 then return nil, err1 end

  local edge_type, et_err = extract_enum_or_int(safe_get(bc, "type"), BASE_EDGE_TYPES, api, 0)
  if edge_type == nil then return nil, "BaseEdge.type: " .. et_err end
  local type_index = safe_get(bc, "typeIndex")
  if type_index == nil then
    type_index = -1
  elseif not is_int(type_index) then
    return nil, "BaseEdge.typeIndex must be integer"
  end
  local road_type, rt_err = extract_enum_or_int(safe_get(bc, "roadType"), ROAD_TYPES, api, -1)
  if road_type == nil then return nil, "BaseEdge.roadType: " .. rt_err end
  local road_template = safe_get(bc, "roadTemplate")
  if road_template == nil then
    road_template = ""
  elseif type(road_template) ~= "string" then
    return nil, "BaseEdge.roadTemplate must be string"
  end
  local road_style = safe_get(bc, "roadStyle")
  if road_style == nil then
    road_style = ""
  elseif type(road_style) ~= "string" then
    return nil, "BaseEdge.roadStyle must be string"
  end
  local road_locked = safe_get(bc, "roadDevelopmentLocked") == true

  local objs, oerr = extract_objects_list(safe_get(bc, "objects"), ctx)
  if not objs then return nil, oerr end

  local ste = safe_get(s, "streetEdge")
  local raw_p0 = (ste ~= nil and safe_get(ste, "precedenceNode0")) or safe_get(s, "precedenceNode0")
  local p0, p0_err = extract_enum_or_int(raw_p0, PRECEDENCE_PREFS, api, -1)
  if p0 == nil then return nil, "streetEdge.precedenceNode0: " .. p0_err end
  local raw_p1 = (ste ~= nil and safe_get(ste, "precedenceNode1")) or safe_get(s, "precedenceNode1")
  local p1, p1_err = extract_enum_or_int(raw_p1, PRECEDENCE_PREFS, api, -1)
  if p1 == nil then return nil, "streetEdge.precedenceNode1: " .. p1_err end

  local raw_po = safe_get(s, "playerOwned")
  if raw_po == nil and c ~= nil then raw_po = safe_get(c, "playerOwned") end
  local po = -1
  if raw_po ~= nil then
    if is_int(raw_po) then
      po = raw_po
    elseif type(raw_po) == "table" or type(raw_po) == "userdata" then
      local pe = safe_get(raw_po, "player")
      if pe == nil then
        po = -1
      elseif is_int(pe) then
        po = pe
      else
        return nil, "playerOwned.player must be integer"
      end
    else
      return nil, "playerOwned must be integer or PlayerOwned"
    end
  end

  local raw_p0 = safe_get(bc, "position0")
  local pos0 = nil
  if raw_p0 ~= nil then
    local pv0, perr0 = extract_vec3(raw_p0)
    if not pv0 then return nil, "BaseEdge.position0: " .. perr0 end
    pos0 = pv0
  end
  local raw_p1 = safe_get(bc, "position1")
  local pos1 = nil
  if raw_p1 ~= nil then
    local pv1, perr1 = extract_vec3(raw_p1)
    if not pv1 then return nil, "BaseEdge.position1: " .. perr1 end
    pos1 = pv1
  end
  local dist = safe_get(bc, "distance")
  if dist == nil then
    dist = 0
  elseif not is_finite_num(dist) then
    return nil, "BaseEdge.distance musi być skończoną liczbą"
  end
  local raw_lanes = safe_get(bc, "laneConfigs")
  if raw_lanes == nil then raw_lanes = safe_get(bc, "laneConfig") end
  local lane_configs, lerr = extract_lane_configs(raw_lanes, ctx)
  if not lane_configs then return nil, "BaseEdge.laneConfigs: " .. lerr end
  local edge_decorations, derr = extract_edge_decorations(safe_get(bc, "edgeDecorations"), ctx)
  if not edge_decorations then return nil, "BaseEdge.edgeDecorations: " .. derr end

  return {
    entity = ent,
    type = seg_type,
    comp = {
      node0 = node0,
      node1 = node1,
      tangent0 = t0,
      tangent1 = t1,
      type = edge_type,
      typeIndex = type_index,
      roadType = road_type,
      roadTemplate = road_template,
      roadStyle = road_style,
      roadDevelopmentLocked = road_locked,
      objects = objs,
      position0 = pos0,
      position1 = pos1,
      distance = dist,
      laneConfigs = lane_configs,
      edgeDecorations = edge_decorations,
    },
    precedenceNode0 = p0,
    precedenceNode1 = p1,
    playerOwned = po,
  }
end

local function extract_lane_connection(raw_lc)
  if type(raw_lc) ~= "table" and type(raw_lc) ~= "userdata" then
    return nil, "LaneConnection wymaga tabeli"
  end
  local s0 = safe_get(raw_lc, "segment0") or 0
  local l0 = safe_get(raw_lc, "lane0") or 0
  local s1 = safe_get(raw_lc, "segment1") or 0
  local l1 = safe_get(raw_lc, "lane1") or 0
  if not is_int(s0) or not is_int(l0) or not is_int(s1) or not is_int(l1) then
    return nil, "LaneConnection wymaga całkowitych segment/lane"
  end
  return {
    segment0 = s0,
    lane0 = l0,
    segment1 = s1,
    lane1 = l1,
    withRoad = safe_get(raw_lc, "withRoad") == true,
    withTram = safe_get(raw_lc, "withTram") == true,
  }
end

local function extract_traffic_light_config(raw_tlc, ctx)
  if raw_tlc == nil then return nil end
  if type(raw_tlc) ~= "table" and type(raw_tlc) ~= "userdata" then
    return nil, "TrafficLightConfig wymaga tabeli"
  end
  local tl_type = safe_get(raw_tlc, "trafficLightType")
  if tl_type == nil then tl_type = 0 elseif not is_int(tl_type) then return nil, "trafficLightType musi być całkowite" end
  local raw_states = safe_get(raw_tlc, "states")
  local ns = list_len(raw_states, ctx)
  if ns > M.LIMITS.max_lanes then return nil, "za dużo stanów sygnalizacji" end
  local states = {}
  for i = 1, ns do
    local st = list_at(raw_states, i, ctx)
    if type(st) ~= "table" and type(st) ~= "userdata" then
      return nil, "TrafficLightState wymaga tabeli"
    end
    local raw_ll = safe_get(st, "lockedLanes")
    local nll = list_len(raw_ll, ctx)
    if nll > M.LIMITS.max_lanes then return nil, "za dużo lockedLanes" end
    local locked = {}
    for j = 1, nll do
      local lv = list_at(raw_ll, j, ctx)
      if not is_int(lv) then return nil, "lockedLanes wymaga liczb całkowitych" end
      locked[j] = lv
    end
    local dur = safe_get(st, "duration")
    if dur == nil then dur = 0 elseif not is_finite_num(dur) then return nil, "duration musi być liczbą" end
    local mdur = safe_get(st, "minDuration")
    if mdur == nil then mdur = 0 elseif not is_finite_num(mdur) then return nil, "minDuration musi być liczbą" end
    states[i] = {
      lockedLanes = locked,
      duration = dur,
      minDuration = mdur,
      canSkip = safe_get(st, "canSkip") == true,
    }
  end
  return {
    trafficLightType = tl_type,
    states = states,
  }
end

local function extract_node_config(nc, ctx)
  if type(nc) ~= "table" and type(nc) ~= "userdata" then
    return nil, "nodeConfigsToAdd wymaga tabel"
  end
  local api = ctx and ctx.api or nil
  local ent = safe_get(nc, "entity")
  if ent == nil then ent = -1 end
  if not is_int(ent) then return nil, "NodeConfig.entity musi być całkowite" end
  local raw_comp = safe_get(nc, "comp") or nc
  local raw_lcs = safe_get(raw_comp, "laneConnections")
  local nlc = list_len(raw_lcs, ctx)
  if nlc > M.LIMITS.max_node_configs then return nil, "przekroczony limit laneConnections" end
  local lane_conns = {}
  for i = 1, nlc do
    local item, err = extract_lane_connection(list_at(raw_lcs, i, ctx))
    if not item then return nil, "laneConnections[" .. i .. "]: " .. err end
    lane_conns[i] = item
  end
  local crosswalks, cwerr = extract_entity_list(safe_get(raw_comp, "crosswalks"), M.LIMITS.max_nodes, ctx)
  if not crosswalks then return nil, "crosswalks: " .. cwerr end
  local tlp, tlperr = extract_enum_or_int(safe_get(raw_comp, "trafficLightPreference"), TRAFFIC_LIGHT_PREFS, api, 2)
  if tlp == nil then return nil, "BaseNodeConfig.trafficLightPreference: " .. tlperr end
  local mod_tl = safe_get(raw_comp, "userModifiedTrafficLightStates") == true
  local tl_cfg = nil
  if mod_tl then
    local raw_tlc = safe_get(raw_comp, "trafficLightConfig")
    if raw_tlc ~= nil then
      local parsed_tlc, tlc_err = extract_traffic_light_config(raw_tlc, ctx)
      if not parsed_tlc then return nil, tlc_err end
      tl_cfg = parsed_tlc
    end
  end
  return {
    entity = ent,
    comp = {
      laneConnections = lane_conns,
      crosswalks = crosswalks,
      trafficLightPreference = tlp,
      doubleSlipSwitch = safe_get(raw_comp, "doubleSlipSwitch") == true,
      userModifiedLaneConnections = safe_get(raw_comp, "userModifiedLaneConnections") == true,
      userModifiedTrafficLightStates = mod_tl,
      trafficLightConfig = tl_cfg,
    },
  }
end

local function extract_edge_object(eo)
  local edgeEntity = safe_get(eo, "edgeEntity")
  if edgeEntity == nil then edgeEntity = safe_get(eo, "segmentEntity") end
  if edgeEntity == nil then edgeEntity = -1 end
  if not is_int(edgeEntity) then return nil, "EdgeObject.edgeEntity musi być całkowite" end
  local name = safe_get(eo, "name")
  name = name == nil and "" or tostring(name)
  local param = safe_get(eo, "param")
  if param == nil then param = 0 end
  if type(param) ~= "number" then return nil, "EdgeObject.param musi być liczbą" end
  local pe = safe_get(eo, "playerEntity")
  if pe == nil then pe = -1 end
  if not is_int(pe) then return nil, "EdgeObject.playerEntity musi być całkowite" end
  local model = safe_get(eo, "model")
  model = model == nil and "" or tostring(model)
  return {
    edgeEntity = edgeEntity,
    name = name,
    param = param,
    left = safe_get(eo, "left") == true,
    playerEntity = pe,
    model = model,
  }
end

local function extract_street_proposal(st, ctx)
  local raw_nodes = safe_get(st, "nodesToAdd") or safe_get(st, "addedNodes")
  local raw_edges = safe_get(st, "edgesToAdd") or safe_get(st, "addedSegments")
  local raw_rnodes = safe_get(st, "nodesToRemove") or safe_get(st, "removedNodes")
  local raw_redges = safe_get(st, "edgesToRemove") or safe_get(st, "removedSegments")
  local raw_eoa = safe_get(st, "edgeObjectsToAdd")
  local raw_eor = safe_get(st, "edgeObjectsToRemove")
  local raw_nca = safe_get(st, "nodeConfigsToAdd")
  local raw_ncr = safe_get(st, "nodeConfigsToRemove")
  local raw_frozen = safe_get(st, "frozenNodes")

  local nn = list_len(raw_nodes, ctx)
  if nn > M.LIMITS.max_nodes then return nil, "przekroczony limit węzłów (" .. nn .. ")" end
  local nodesToAdd = {}
  for i = 1, nn do
    local n, err = extract_node(list_at(raw_nodes, i, ctx))
    if not n then return nil, "nodesToAdd[" .. i .. "]: " .. err end
    nodesToAdd[i] = n
  end

  local ne = list_len(raw_edges, ctx)
  if ne > M.LIMITS.max_segments then return nil, "przekroczony limit segmentów (" .. ne .. ")" end
  local edgesToAdd = {}
  for i = 1, ne do
    local s, err = extract_segment(list_at(raw_edges, i, ctx), ctx)
    if not s then return nil, "edgesToAdd[" .. i .. "]: " .. err end
    edgesToAdd[i] = s
  end

  local nodesToRemove, rnerr = extract_entity_list(raw_rnodes, M.LIMITS.max_nodes, ctx)
  if not nodesToRemove then return nil, rnerr end
  local edgesToRemove, reerr = extract_entity_list(raw_redges, M.LIMITS.max_segments, ctx)
  if not edgesToRemove then return nil, reerr end

  local neo = list_len(raw_eoa, ctx)
  if neo > M.LIMITS.max_edge_objects then return nil, "przekroczony limit obiektów krawędzi" end
  local edgeObjectsToAdd = {}
  for i = 1, neo do
    local eo, err = extract_edge_object(list_at(raw_eoa, i, ctx))
    if not eo then return nil, "edgeObjectsToAdd[" .. i .. "]: " .. err end
    edgeObjectsToAdd[i] = eo
  end

  local edgeObjectsToRemove, eorerr = extract_entity_list(raw_eor, M.LIMITS.max_edge_objects, ctx)
  if not edgeObjectsToRemove then return nil, eorerr end

  local nnc = list_len(raw_nca, ctx)
  if nnc > M.LIMITS.max_node_configs then return nil, "przekroczony limit nodeConfigsToAdd" end
  local nodeConfigsToAdd = {}
  for i = 1, nnc do
    local nc, err = extract_node_config(list_at(raw_nca, i, ctx), ctx)
    if not nc then return nil, "nodeConfigsToAdd[" .. i .. "]: " .. err end
    nodeConfigsToAdd[i] = nc
  end

  local nodeConfigsToRemove, ncrr = extract_entity_list(raw_ncr, M.LIMITS.max_node_configs, ctx)
  if not nodeConfigsToRemove then return nil, ncrr end

  local function map_field(k)
    local mp, merr = M.extract_map_pairs(safe_get(st, k), true)
    if not mp then return nil, k .. ": " .. merr end
    return mp
  end
  local n2os, e1 = map_field("new2oldSegments")
  if not n2os then return nil, e1 end
  local o2ns, e2 = map_field("old2newSegments")
  if not o2ns then return nil, e2 end
  local n2on, e3 = map_field("new2oldNodes")
  if not n2on then return nil, e3 end
  local o2nn, e4 = map_field("old2newNodes")
  if not o2nn then return nil, e4 end

  local nf = list_len(raw_frozen, ctx)
  if nf > M.LIMITS.max_nodes then return nil, "przekroczony limit frozenNodes" end
  local frozenNodes = {}
  for i = 1, nf do
    local fv = list_at(raw_frozen, i, ctx)
    if not is_int(fv) then return nil, "frozenNodes wymaga liczb całkowitych" end
    frozenNodes[i] = fv
  end

  return {
    nodesToAdd = nodesToAdd,
    edgesToAdd = edgesToAdd,
    nodesToRemove = nodesToRemove,
    edgesToRemove = edgesToRemove,
    edgeObjectsToAdd = edgeObjectsToAdd,
    edgeObjectsToRemove = edgeObjectsToRemove,
    nodeConfigsToAdd = nodeConfigsToAdd,
    nodeConfigsToRemove = nodeConfigsToRemove,
    new2oldSegments = n2os,
    old2newSegments = o2ns,
    new2oldNodes = n2on,
    old2newNodes = o2nn,
    frozenNodes = frozenNodes,
  }
end

function M.extract_proposal(p, ctx)
  if p == nil then return nil, "brak obiektu proposal" end
  if M.is_terrain_proposal(p, ctx) then
    return nil, "terrain proposal nieobsługiwane w WorldBuildProposal"
  end

  local raw_add = safe_get(p, "constructionsToAdd") or safe_get(p, "toAdd")
  local na = list_len(raw_add, ctx)
  if na > M.LIMITS.max_constructions then
    return nil, "przekroczony limit konstrukcji (" .. na .. ")"
  end
  local constructionsToAdd = {}
  for i = 1, na do
    local ce, err = extract_construction(list_at(raw_add, i, ctx))
    if not ce then return nil, "constructionsToAdd[" .. i .. "]: " .. err end
    constructionsToAdd[i] = ce
  end

  local raw_rm = safe_get(p, "constructionsToRemove") or safe_get(p, "toRemove")
  local constructionsToRemove, rerr = extract_entity_list(raw_rm, M.LIMITS.max_constructions, ctx)
  if not constructionsToRemove then return nil, rerr end

  local old2new, o2nerr = M.extract_map_pairs(safe_get(p, "old2new"), false)
  if not old2new then return nil, "old2new: " .. o2nerr end

  local raw_by_rank = safe_get(p, "old2newByRank")
  local old2newByRank
  if raw_by_rank ~= nil then
    local br, brerr = M.extract_map_pairs(raw_by_rank, false)
    if not br then return nil, "old2newByRank: " .. brerr end
    old2newByRank = br
  else
    old2newByRank = {}
    if #old2new > 0 and #constructionsToRemove > 0 then
      local by_ent = {}
      for _, e in ipairs(old2new) do by_ent[e.key] = e.value end
      for rank, ent in ipairs(constructionsToRemove) do
        if by_ent[ent] ~= nil then
          old2newByRank[#old2newByRank + 1] = { key = rank, value = by_ent[ent] }
        end
      end
    end
  end

  local raw_st = safe_get(p, "streetProposal") or safe_get(p, "proposal")
  local streetProposal = nil
  if raw_st ~= nil then
    local st, sterr = extract_street_proposal(raw_st, ctx)
    if not st then return nil, sterr end
    streetProposal = st
  end

  return {
    constructionsToAdd = constructionsToAdd,
    constructionsToRemove = constructionsToRemove,
    old2new = old2new,
    old2newByRank = old2newByRank,
    streetProposal = streetProposal,
  }
end

function M.extract_context(c)
  if c == nil then return nil end
  local player = safe_get(c, "player")
  if player == nil then player = -1 end
  if not is_int(player) then return nil, "Context.player musi być całkowite" end
  return {
    player = player,
    checkTerrainAlignment = safe_get(c, "checkTerrainAlignment") == true,
    cleanupStreetGraph = safe_get(c, "cleanupStreetGraph") == true,
    gatherBuildings = safe_get(c, "gatherBuildings") == true,
    gatherFields = safe_get(c, "gatherFields") == true,
  }
end

function M.normalize_command(data, ctx)
  if type(data) ~= "table" and type(data) ~= "userdata" then
    return nil, "oczekiwano tabeli danych WorldBuildProposal"
  end
  local raw_prop = safe_get(data, "proposal")
  local prop, perr = M.extract_proposal(raw_prop, ctx)
  if not prop then return nil, perr end

  local raw_ctx = safe_get(data, "context")
  local bctx, cerr = M.extract_context(raw_ctx)
  if cerr then return nil, cerr end

  local ie = safe_get(data, "ignoreErrors")
  if type(ie) ~= "boolean" then return nil, "ignoreErrors: expected bool" end
  local pi = safe_get(data, "playerInitiated")
  if pi == nil then
    pi = true
  elseif type(pi) ~= "boolean" then
    return nil, "playerInitiated: expected bool"
  end

  return {
    proposal = prop,
    context = bctx,
    ignoreErrors = ie,
    playerInitiated = pi,
  }
end

function M.validate_decoded(values)
  if type(values) ~= "table" or type(values.proposal) ~= "table" then
    return false, "brak zdekodowanego proposal"
  end
  local p = values.proposal
  if #p.constructionsToAdd > M.LIMITS.max_constructions then
    return false, "przekroczony limit konstrukcji"
  end
  for i = 1, #p.constructionsToAdd do
    local ce = p.constructionsToAdd[i]
    if type(ce.params) ~= "table" then return false, "params musi być tabelą" end
    local tr = ce.transf
    if #tr ~= 0 and #tr ~= 16 then return false, "błędna długość transf" end
    for j = 1, #tr do
      if not is_finite_num(tr[j]) then return false, "transf musi zawierać skończone liczby" end
    end
  end
  if #p.constructionsToRemove > M.LIMITS.max_constructions then
    return false, "przekroczony limit constructionsToRemove"
  end
  local ok1, e1 = is_sorted_pairs(p.old2new, false)
  if not ok1 then return false, "old2new: " .. e1 end
  local ok2, e2 = is_sorted_pairs(p.old2newByRank, false)
  if not ok2 then return false, "old2newByRank: " .. e2 end

  local st = p.streetProposal
  if st ~= nil then
    if #st.nodesToAdd > M.LIMITS.max_nodes or #st.nodesToRemove > M.LIMITS.max_nodes then
      return false, "przekroczony limit węzłów"
    end
    if #st.edgesToAdd > M.LIMITS.max_segments or #st.edgesToRemove > M.LIMITS.max_segments then
      return false, "przekroczony limit segmentów"
    end
    for i = 1, #st.edgesToAdd do
      local ec = st.edgesToAdd[i].comp
      if #ec.objects > M.LIMITS.max_objects_per_segment then
        return false, "przekroczony limit obiektów na segmencie"
      end
      if #ec.laneConfigs > M.LIMITS.max_lanes then
        return false, "przekroczony limit pasów na segmencie"
      end
      if not is_finite_num(ec.distance) then
        return false, "BaseEdge.distance musi być liczbą"
      end
      if #ec.edgeDecorations > M.LIMITS.max_edge_decorations then
        return false, "przekroczony limit dekoracji na segmencie"
      end
    end
    if #st.edgeObjectsToAdd > M.LIMITS.max_edge_objects or
       #st.edgeObjectsToRemove > M.LIMITS.max_edge_objects then
      return false, "przekroczony limit edgeObjects"
    end
    if #st.nodeConfigsToAdd > M.LIMITS.max_node_configs or
       #st.nodeConfigsToRemove > M.LIMITS.max_node_configs then
      return false, "przekroczony limit nodeConfigs"
    end
    for i = 1, #st.nodeConfigsToAdd do
      local nc = st.nodeConfigsToAdd[i]
      if type(nc) ~= "table" or not is_int(nc.entity) or type(nc.comp) ~= "table" then
        return false, "nodeConfigsToAdd wymaga struktur BaseNodeConfig"
      end
      if type(nc.comp.laneConnections) ~= "table" or #nc.comp.laneConnections > M.LIMITS.max_node_configs then
        return false, "przekroczony limit laneConnections"
      end
      if type(nc.comp.crosswalks) ~= "table" or #nc.comp.crosswalks > M.LIMITS.max_nodes then
        return false, "przekroczony limit crosswalks"
      end
    end
    if #st.frozenNodes > M.LIMITS.max_nodes then
      return false, "przekroczony limit frozenNodes"
    end
    for _, k in ipairs({ "new2oldSegments", "old2newSegments", "new2oldNodes", "old2newNodes" }) do
      local okm, em = is_sorted_pairs(st[k], true)
      if not okm then return false, k .. ": " .. em end
    end
  end
  return true
end

local function resolve_path(root, dotted)
  local cur = root
  for part in dotted:gmatch("[^.]+") do
    if type(cur) ~= "table" and type(cur) ~= "userdata" then return nil end
    local ok, nxt = pcall(function() return cur[part] end)
    if not ok or nxt == nil then return nil end
    cur = nxt
  end
  return cur
end

local function new_struct(api, paths)
  for i = 1, #paths do
    local ctor = resolve_path(api.type, paths[i])
    if ctor ~= nil and safe_get(ctor, "new") ~= nil then
      local ok, obj = pcall(ctor.new)
      if ok and obj ~= nil then return obj end
    end
  end
  error("brak konstruktora api.type." .. tostring(paths[1]))
end

local function make_vec3(api, v)
  local ctor = resolve_path(api.type, "Vec3f")
  if ctor ~= nil and safe_get(ctor, "new") ~= nil then
    return ctor.new(v.x, v.y, v.z)
  end
  return { x = v.x, y = v.y, z = v.z }
end

local function basename_no_ext(file)
  local b = tostring(file or ""):match("([^/\\]+)$") or ""
  b = b:gsub("%.con$", "")
  if b == "" then return "construction" end
  return b
end

local api_cache = setmetatable({}, { __mode = "k" })

local function get_api_cache(api)
  if api == nil then return {} end
  local c = api_cache[api]
  if c == nil then
    c = {}
    api_cache[api] = c
  end
  return c
end

local function resolve_local_player(api)
  if api == nil then return -1 end
  local ok, lp = pcall(function() return api.engine.util.getPlayer() end)
  if ok and is_int(lp) and lp >= 0 then return lp end
  return -1
end

-- Adapted from MPFever (a9e75db, mpfever_common.lua:785-800):
-- Probe whether assigning integer keys to LaneConfig.transportModes shifts by -1 during
-- Lua 5.2 lua_next traversal (array keys 1..15 precede hash key 0).
local function transport_modes_write_shift(api)
  if api == nil or api.type == nil then return 0 end
  local cache = get_api_cache(api)
  if cache.tm_shift ~= nil then return cache.tm_shift end
  local shift = 0
  pcall(function()
    local ctor = resolve_path(api.type, "LaneConfig")
    if ctor == nil or safe_get(ctor, "new") == nil then return end
    local lc = ctor.new()
    local tm = safe_get(lc, "transportModes")
    if tm == nil then return end
    for j = 0, 15 do tm[j] = false end
    tm[3] = true
    lc.transportModes = tm
    local back = safe_get(lc, "transportModes")
    if back ~= nil then
      if back[3] == true then
        shift = 0
      elseif back[2] == true then
        shift = 1
      end
    end
  end)
  cache.tm_shift = shift
  return shift
end

-- Adapted from MPFever (a9e75db, mpfever_common.lua:739-753).
local function template_lanes(api, road_template)
  if api == nil or type(road_template) ~= "string" or road_template == "" then return nil end
  local cache = get_api_cache(api)
  cache.tpl_lanes = cache.tpl_lanes or {}
  local cached = cache.tpl_lanes[road_template]
  if cached ~= nil then return cached or nil end
  local lanes = false
  pcall(function()
    local rep = api.res and safe_get(api.res, "streetTemplateRep") or nil
    if rep == nil then return end
    local find_fn = safe_get(rep, "find")
    local get_fn = safe_get(rep, "get")
    if type(find_fn) ~= "function" or type(get_fn) ~= "function" then return end
    local idx = find_fn(road_template)
    if idx == nil or idx < 0 then
      local stripped = road_template:gsub("^::/", "")
      if stripped ~= road_template then idx = find_fn(stripped) end
    end
    if idx ~= nil and idx >= 0 then
      local t = get_fn(idx)
      local tl = t ~= nil and safe_get(t, "laneConfigs") or nil
      if tl ~= nil and list_len(tl) > 0 then lanes = tl end
    end
  end)
  cache.tpl_lanes[road_template] = lanes
  return lanes or nil
end

local function lane_signature(lanes, api)
  if lanes == nil then return nil end
  local parts = {}
  local tm_holder = resolve_enum_holder(api, "TransportMode")
  local ok = pcall(function()
    local n = list_len(lanes)
    for i = 1, n do
      local l = list_at(lanes, i)
      local raw_tm = safe_get(l, "transportModes")
      local modes = {}
      for j = 1, #TRANSPORT_MODES do
        local name = TRANSPORT_MODES[j]
        local on = false
        if raw_tm ~= nil then
          if safe_get(raw_tm, j - 1) == true or safe_get(raw_tm, name) == true then
            on = true
          elseif tm_holder ~= nil then
            local tok = safe_get(tm_holder, name)
            if tok ~= nil and safe_get(raw_tm, tok) == true then on = true end
          end
        end
        if on then modes[#modes + 1] = j - 1 end
      end
      parts[#parts + 1] = tostring(safe_get(l, "forward") == true) .. ":" .. table.concat(modes, ",")
    end
  end)
  return ok and table.concat(parts, "|") or nil
end

local function rebuild_lanes(api, list)
  local out = {}
  if type(list) ~= "table" or #list == 0 then return out end
  local lc_ctor = resolve_path(api.type, "LaneConfig")
  local has_ctor = lc_ctor ~= nil and safe_get(lc_ctor, "new") ~= nil
  local shift = has_ctor and transport_modes_write_shift(api) or 0
  local tm_holder = resolve_enum_holder(api, "TransportMode")
  for i = 1, #list do
    local m = list[i]
    local lc = has_ctor and lc_ctor.new() or {}
    lc.speed = m.speed
    lc.width = m.width
    lc.height = m.height
    lc.forward = m.forward == true
    lc.offset = m.offset
    local src_tm = type(m.transportModes) == "table" and m.transportModes or {}
    if has_ctor then
      local tm = safe_get(lc, "transportModes")
      if type(tm) ~= "table" and type(tm) ~= "userdata" then tm = {} end
      for j = 1, #TRANSPORT_MODES do
        local idx = j - 1
        local name = TRANSPORT_MODES[j]
        local on = src_tm[name] == true
        pcall(function() tm[idx + shift] = on end)
      end
      lc.transportModes = tm
    else
      local tm = {}
      for j = 1, #TRANSPORT_MODES do
        local idx = j - 1
        local name = TRANSPORT_MODES[j]
        local on = src_tm[name] == true
        local tok = tm_holder ~= nil and safe_get(tm_holder, name) or nil
        if tok ~= nil then tm[tok] = on end
        tm[idx] = on
        tm[name] = on
      end
      lc.transportModes = tm
    end
    out[i] = lc
  end
  return out
end

-- Unified disjoint negative entity renumbering across edges and nodes.
-- [BIN] TF3 40444:
--   1. street_util.CreateShapes (FUN_14265f4a0, construction_util_street.cpp:1496 & 1502)
--      inserts every node in nodeShapes AND every edge in edgeShapes into the same
--      boundingVolumes unordered_map<ecs.Entity, BoundingVolume> (FUN_142654260) and asserts
--      `pr.second`. Node and edge entity IDs must therefore be mutually disjoint.
--   2. scripting.Convert (FUN_1410d9570, proposal_util.cpp:189) asserts for edgeObjectsToAdd:
--      `eo.edgeEntity.GetId() < 0 && eo.edgeEntity.GetId() >= -(int)addedSegments.size()`.
-- Numbering added edges first (-1..-M) and added nodes next (-(M+1)..-(M+N)) satisfies both
-- invariants simultaneously (unlike MPFever's fallback C.renumberStreet which overlapped -1..-N
-- and -1..-M while its primary REPLAY_FORMS used raw=true to keep native disjoint IDs).
local function renumber_street(src_st)
  local node_map, edge_map = {}, {}
  local k = 0
  for _, e in ipairs(src_st.edgesToAdd or {}) do
    if type(e.entity) == "number" and e.entity < 0 and edge_map[e.entity] == nil then
      k = k + 1
      edge_map[e.entity] = -k
    end
  end
  for _, n in ipairs(src_st.nodesToAdd or {}) do
    if type(n.entity) == "number" and n.entity < 0 and node_map[n.entity] == nil then
      k = k + 1
      node_map[n.entity] = -k
    end
  end
  return node_map, edge_map
end

-- Adapted from MPFever (a9e75db, mpfever_bridge.script.lua:7134-7140, 8640-8660):
-- scripting.Convert (FUN_1410d9570) runs MakeProposalAdd on each constructionsToAdd entry,
-- regenerating the construction's own internal street/track geometry. Passing the native tool's
-- already-generated construction segments alongside constructionsToAdd duplicates them.
local function is_construction_segment(sg)
  local tpl = tostring(sg and sg.comp and sg.comp.roadTemplate or "")
  return tpl:find("/constructions/", 1, true) ~= nil
    or tpl:find("/track/simple/simple[%w_]*%.street_template") ~= nil
    or tpl:find("/street/airport/", 1, true) ~= nil
    or tpl:find("/rail_depot[%w_]*%.street_template") ~= nil
end

-- Keeping the construction segment that starts at an existing node (D-120) made a snapped station
-- vanish: in round 6 (fd4ae89, conf=23/1/24) the factory accepted the proposal and the join had no
-- station at all, while without it (round 5) the station was built, unconnected. The kept node
-- duplicates the entrance node that MakeProposalAdd regenerates. Off until the connection is made
-- the way MPFever does it (the engine's own conversion of the construction, then the tool's
-- complete street part).
M.KEEP_STRETCH = false

local function filter_construction_street(m)
  local st = m.streetProposal
  if st == nil or #(m.constructionsToAdd or {}) == 0 then
    return st, false
  end
  local has_world_touch = #(m.constructionsToRemove or {}) > 0
    or #(st.nodesToRemove or {}) > 0
    or #(st.edgesToRemove or {}) > 0
    or #(st.edgeObjectsToAdd or {}) > 0
    or #(st.edgeObjectsToRemove or {}) > 0
  if not has_world_touch then
    for _, sg in ipairs(st.edgesToAdd or {}) do
      local c = sg.comp or {}
      if (type(c.node0) == "number" and c.node0 >= 0)
         or (type(c.node1) == "number" and c.node1 >= 0) then
        has_world_touch = true
        break
      end
    end
  end
  if not has_world_touch then
    -- Standalone new construction (e.g. a small station placed on open terrain):
    -- omit streetProposal so MakeProposalAdd generates its internal street/track parts once.
    return nil, false
  end
  local keep_edges, dropped, kept_touch = {}, 0, 0
  for _, sg in ipairs(st.edgesToAdd or {}) do
    if is_construction_segment(sg) then
      -- (D-120) A construction segment that starts at an existing node is the stretch that joins the
      -- construction to the network (0f0dd73: a station snapped to a track end was built, but not
      -- connected, once these were dropped with the rest). MakeProposalAdd cannot regenerate it, as it
      -- does not know the node, so it is kept; the construction's other segments are still regenerated.
      local c = sg.comp or {}
      if M.KEEP_STRETCH
         and ((type(c.node0) == "number" and c.node0 >= 0) or (type(c.node1) == "number" and c.node1 >= 0)) then
        kept_touch = kept_touch + 1
        keep_edges[#keep_edges + 1] = sg
      else
        dropped = dropped + 1
      end
    else
      keep_edges[#keep_edges + 1] = sg
    end
  end
  M.last_con_filter = { dropped = dropped, kept_touch = kept_touch, total = #(st.edgesToAdd or {}) }
  if dropped == 0 then
    return st, true
  end
  local used_nodes = {}
  for _, sg in ipairs(keep_edges) do
    local c = sg.comp or {}
    if c.node0 ~= nil then used_nodes[c.node0] = true end
    if c.node1 ~= nil then used_nodes[c.node1] = true end
  end
  local keep_nodes = {}
  for _, nd in ipairs(st.nodesToAdd or {}) do
    if used_nodes[nd.entity] then
      keep_nodes[#keep_nodes + 1] = nd
    end
  end
  local filtered = {}
  for k, v in pairs(st) do filtered[k] = v end
  filtered.edgesToAdd = keep_edges
  filtered.nodesToAdd = keep_nodes
  -- Lane connections computed around the construction entrance are left to the engine.
  filtered.nodeConfigsToAdd = {}
  return filtered, true
end

-- True for a build whose construction is attached to the existing network (a station whose street part touches
-- the world): the case that the script forms could not connect (rounds 5 and 6).
function M.station_plan(values)
  local m = values and values.proposal
  if m == nil or #(m.constructionsToAdd or {}) == 0 or m.streetProposal == nil then return false end
  if #(m.streetProposal.edgeObjectsToAdd or {}) > 0 then return false end
  local saved = M.last_con_filter
  M.last_con_filter = nil -- the filter leaves it untouched when the build does not reach the world
  filter_construction_street(m)
  local f = M.last_con_filter
  M.last_con_filter = saved
  if f == nil then return false end
  if f.dropped > 0 then return true end
  -- The tool's own form (a construction with frozen nodes: its street part is already in the proposal, with the
  -- stretch from the world) keeps the construction's tracks on a plain track template that the filter does not
  -- recognise ([GRA] 2026-12-12, `03c2da2`: nothing dropped, so the script variants sent the construction twice
  -- and the engine refused: duplicate base nodes). It takes the native route as well.
  for _, ce in ipairs(m.constructionsToAdd) do
    if #(ce.frozenNodes or {}) > 0 then return true end
  end
  return false
end

-- Replay variants of the street part (D-120). In the game the native-id numbering (nodes -1..-N,
-- edges -(N+1)..) and the node configurations of NEW nodes were never verified against the
-- engine's script conversion: on 0f0dd73 every street with new-node configurations failed in
-- the factory with one `map_util.h:22` assertion per configuration (5, 6, 8, 5 for nc=5, 6, 8, 5),
-- while a track without configurations passed. MPFever sends no configuration for a new node
-- in its script forms (the engine derives it) and keeps native ids in its raw forms. The
-- factory throws without side effects, so the receiver tries the variants in order and logs
-- which one the engine accepted.
--   nc  = "drop_new": configurations of new nodes are not sent; "full": every configuration;
--         "none": no configuration at all
--   ids = "renum": edges -1..-M then nodes -(M+1).. ; "native": ids as the host's tool made them
-- Marker returned instead of an error by a variant that does not apply to the proposal (the replay
-- skips it without counting it as a failed attempt).
M.NA = "variant not applicable"

--   kind = "removal": the engine's own removal proposal (pure removals only)
--   native = true: a native `Proposal` (the type the building tools produce) instead of a
--            `SimpleProposal`; nomaps = true: without the replacement maps
M.REPLAY_VARIANTS = {
  -- MPFever replays a pure removal (bulldozer) with the engine's own removal proposal, never with the tool's:
  -- every game's engine makes the same merge of the remaining segments (round 6: the tool's removal built as a
  -- script proposal failed on the join with `map_util.h:22`).
  { name = "engine_removal", kind = "removal" },
  { name = "dropnew_renum", nc = "drop_new", ids = "renum" },
  { name = "full_native", nc = "full", ids = "native" },
  { name = "dropnew_native", nc = "drop_new", ids = "native" },
  -- MPFever's main form for streets (replayNativeStreet): a native Proposal with the tool's ids, node
  -- configurations and replacement maps, the removed segments from the engine's own removal proposal
  -- ("a SimpleProposal replacing existing segments is refused"). Round 6: a road from a node of another road
  -- failed in every script variant.
  { name = "native_full", nc = "full", ids = "native", native = true },
  { name = "native_noconf", nc = "none", ids = "native", native = true },
  { name = "native_nomaps", nc = "none", ids = "native", native = true, nomaps = true },
  -- Last resort, MPFever's default script form: no configuration is sent at all and the engine derives a
  -- plain one for every node whose configuration is removed.
  { name = "nonc_renum", nc = "none", ids = "renum" },
}

M.DEFAULT_VARIANT = M.REPLAY_VARIANTS[2]

-- Station route (D-121), not part of the plain list: the dry run that lets the engine convert the
-- construction, and the native proposal built from that conversion.
M.STATION_DRY = { name = "station_dry", kind = "dry" }
M.STATION_NATIVE = { name = "station_native", nc = "full", ids = "native", native = true, station = true }

-- Configurations that are sent for the given variant. Returns the list and the number dropped.
local function select_node_configs(list, variant, gone_nodes)
  if variant ~= nil and variant.nc == "none" then return {}, #(list or {}) end
  if variant == nil or variant.nc ~= "drop_new" then return list or {}, 0 end
  local kept, dropped = {}, 0
  for _, m in ipairs(list or {}) do
    if type(m.entity) == "number" and m.entity < 0 then
      dropped = dropped + 1
    elseif not (gone_nodes and gone_nodes[m.entity]) then
      kept[#kept + 1] = m
    end
  end
  return kept, dropped
end

local function rebuild_node_configs(api, list, node_map, edge_map)
  local cfgs = {}
  local bnce_ctor = resolve_path(api.type, "BaseNodeLaneConnectionAndEntity")
    or resolve_path(api.type, "Proposal.BaseNodeLaneConnectionAndEntity")
  local has_bnce = bnce_ctor ~= nil and safe_get(bnce_ctor, "new") ~= nil
  local lc_ctor = resolve_path(api.type, "LaneConnection")
  local has_lc = lc_ctor ~= nil and safe_get(lc_ctor, "new") ~= nil
  local bnc_ctor = resolve_path(api.type, "BaseNodeConfig")
    or (api.engine and resolve_path(api.engine, "Component.BaseNodeConfig") or nil)
  for i = 1, #(list or {}) do
    local m = list[i]
    local mc = m.comp or {}
    local o = has_bnce and bnce_ctor.new() or {}
    o.entity = (node_map and node_map[m.entity]) or m.entity
    local cfg = has_bnce and safe_get(o, "comp") or nil
    if cfg == nil then
      if bnc_ctor ~= nil and safe_get(bnc_ctor, "new") ~= nil then
        local okb, created = pcall(bnc_ctor.new)
        cfg = okb and created or {}
      else
        cfg = {}
      end
    end
    local lcs = {}
    for j = 1, #(mc.laneConnections or {}) do
      local src_lc = mc.laneConnections[j]
      local lc = has_lc and lc_ctor.new() or {}
      lc.segment0 = (edge_map and edge_map[src_lc.segment0]) or src_lc.segment0
      lc.lane0 = src_lc.lane0
      lc.segment1 = (edge_map and edge_map[src_lc.segment1]) or src_lc.segment1
      lc.lane1 = src_lc.lane1
      lc.withRoad = src_lc.withRoad == true
      lc.withTram = src_lc.withTram == true
      lcs[j] = lc
    end
    cfg.laneConnections = lcs
    cfg.crosswalks = copy_plain(mc.crosswalks) or {}
    pcall(function()
      cfg.trafficLightPreference = build_enum_or_int(api, TRAFFIC_LIGHT_PREFS, mc.trafficLightPreference)
    end)
    pcall(function() cfg.doubleSlipSwitch = mc.doubleSlipSwitch == true end)
    pcall(function() cfg.userModifiedLaneConnections = mc.userModifiedLaneConnections == true end)
    pcall(function() cfg.userModifiedTrafficLightStates = mc.userModifiedTrafficLightStates == true end)
    if mc.userModifiedTrafficLightStates == true and type(mc.trafficLightConfig) == "table" then
      pcall(function()
        local src_tl = mc.trafficLightConfig
        local tlc_ctor = resolve_path(api.type, "TrafficLightConfig")
          or (api.engine and resolve_path(api.engine, "Component.TrafficLightConfig") or nil)
        local tls_ctor = resolve_path(api.type, "TrafficLightState")
          or (api.engine and resolve_path(api.engine, "Component.TrafficLightState") or nil)
        if tlc_ctor ~= nil and safe_get(tlc_ctor, "new") ~= nil then
          local tl = tlc_ctor.new()
          tl.trafficLightType = src_tl.trafficLightType
          local states = {}
          for k = 1, #(src_tl.states or {}) do
            local ss = src_tl.states[k]
            local st = (tls_ctor ~= nil and safe_get(tls_ctor, "new") ~= nil) and tls_ctor.new() or {}
            st.lockedLanes = copy_plain(ss.lockedLanes) or {}
            st.duration = ss.duration
            st.minDuration = ss.minDuration
            st.canSkip = ss.canSkip == true
            states[k] = st
          end
          tl.states = states
          cfg.trafficLightConfig = tl
        end
      end)
    end
    o.comp = cfg
    cfgs[i] = o
  end
  return cfgs
end

-- Adapted from MPFever (a9e75db, mpfever_common.lua:1070-1084): ensure existing BASE_NODE_CONFIG
-- entries on touched nodes are listed in nodeConfigsToRemove and missing ones are omitted.
local function apply_node_config_guard(api, add_list, rm_list, gone_nodes)
  local has_fn = nil
  local ct = api.type and safe_get(api.type, "ComponentType") or nil
  local bnc_type = ct ~= nil and safe_get(ct, "BASE_NODE_CONFIG") or nil
  local get_comp = api.engine and safe_get(api.engine, "getComponent") or nil
  if bnc_type == nil or type(get_comp) ~= "function" then
    return rm_list
  end
  has_fn = function(ent)
    local ok, comp = pcall(get_comp, ent, bnc_type)
    return ok and comp ~= nil
  end
  local filtered, seen = {}, {}
  local gone_cfgs = 0
  for i = 1, #(rm_list or {}) do
    local ent = rm_list[i]
    if is_int(ent) and ent >= 0 and not seen[ent] and has_fn(ent) then
      if gone_nodes and gone_nodes[ent] then
        -- the node goes with its configuration, so listing the configuration as well would remove the component
        -- of an entity that the same proposal removes [HYPOTHESIS, D-156: the order in which the engine removes the
        -- two is not established, and a second removal is the assertion of `PostRemoveComponent`]
        gone_cfgs = gone_cfgs + 1
      else
        filtered[#filtered + 1] = ent
      end
      seen[ent] = true
    end
  end
  for i = 1, #(add_list or {}) do
    local item = add_list[i]
    local ent = type(item) == "table" and item.entity or safe_get(item, "entity")
    if is_int(ent) and ent >= 0 and not seen[ent] and not (gone_nodes and gone_nodes[ent]) then
      if has_fn(ent) then
        filtered[#filtered + 1] = ent
        seen[ent] = true
      end
    end
  end
  return filtered, gone_cfgs
end

function M.rebuild_context(api, c, opts)
  local ctor = resolve_path(api.type, "Context")
  if ctor == nil or safe_get(ctor, "new") == nil then
    if c == nil then return nil end
    error("brak konstruktora api.type.Context")
  end
  local ctx = ctor.new()
  local player
  if c ~= nil then
    player = c.player ~= nil and c.player or -1
    ctx.checkTerrainAlignment = c.checkTerrainAlignment == true
    ctx.cleanupStreetGraph = c.cleanupStreetGraph == true
    ctx.gatherBuildings = c.gatherBuildings == true
    ctx.gatherFields = c.gatherFields == true
  else
    -- Native tool defaults from TF3 / MPFever when Context was omitted by capture.
    local local_p = resolve_local_player(api)
    if local_p >= 0 then
      player = local_p
    elseif opts and is_int(opts.acting_company_id) and opts.acting_company_id >= 0 then
      player = opts.acting_company_id
    else
      player = -1
    end
    ctx.checkTerrainAlignment = true
    ctx.cleanupStreetGraph = false
    ctx.gatherBuildings = true
    ctx.gatherFields = true
  end
  ctx.player = player
  return ctx
end

local function make_proposal_summary(m, opts)
  local st = m and m.streetProposal or nil
  local s1 = st and st.edgesToAdd and st.edgesToAdd[1] or nil
  local nc1 = st and st.nodeConfigsToAdd and st.nodeConfigsToAdd[1] or nil
  return {
    cons = m and #(m.constructionsToAdd or {}) or 0,
    cons_rm = m and #(m.constructionsToRemove or {}) or 0,
    nodes = st and #(st.nodesToAdd or {}) or 0,
    edges = st and #(st.edgesToAdd or {}) or 0,
    nrm = st and #(st.nodesToRemove or {}) or 0,
    erm = st and #(st.edgesToRemove or {}) or 0,
    eoa = st and #(st.edgeObjectsToAdd or {}) or 0,
    eor = st and #(st.edgeObjectsToRemove or {}) or 0,
    nca = st and #(st.nodeConfigsToAdd or {}) or 0,
    ncr = st and #(st.nodeConfigsToRemove or {}) or 0,
    lc1_src = s1 and #(s1.comp.laneConfigs or {}) or 0,
    lc1_built = 0,
    lc1_mode = "none",
    seg1_type = s1 and s1.type or -9,
    seg1_rt = s1 and s1.comp.roadType or -9,
    seg1_tmpl = s1 and s1.comp.roadTemplate or "",
    nc1_ent = nc1 and nc1.entity or -9,
    nc1_lc = (nc1 and nc1.comp and nc1.comp.laneConnections) and #nc1.comp.laneConnections or 0,
    tick = opts and opts.tick or 0,
  }
end


-- ------------------------------------------------------------------ removals of existing street entities (D-156)

--- True when the street part removes existing segments or nodes (a pure bulldozer build, a junction that
--- splits a track, a crossover). Such a build is never replayed as a script `SimpleProposal` (D-156).
function M.removes_existing(st)
  if type(st) ~= "table" then return false end
  return #(st.edgesToRemove or {}) > 0 or #(st.nodesToRemove or {}) > 0
end

--- True when a native `Proposal` can be made for this build in this game: the type exists, the engine's own
--- removal proposal exists when segments are removed, and the build adds no construction or edge object (those
--- keep the script or station routes).
function M.native_form_possible(api, m, st)
  if type(st) ~= "table" or type(m) ~= "table" then return false end
  if #(m.constructionsToAdd or {}) > 0 or #(st.edgeObjectsToAdd or {}) > 0 then return false end
  local pctor = resolve_path(api, "type.Proposal")
  if pctor == nil or safe_get(pctor, "new") == nil then return false end
  if #(st.edgesToRemove or {}) > 0 then
    local mk = resolve_path(api, "engine.util.proposal.makeSegmentsRemoveProposal")
    if type(mk) ~= "function" and type(mk) ~= "table" then return false end
  end
  return true
end

-- ------------------------------------------------------------------ engine removal and native form
-- (D-121) Ported from MPFever (mpfever_bridge.script.lua `removalPlan` / `engineReplay` / `replayNativeStreet`,
-- mpfever_common.lua `C.rebuildNativeWithConstruction`), re-written for this codec's normalized values.

local function id_list(list)
  local out = {}
  for _, e in ipairs(list or {}) do
    if is_int(e) then out[#out + 1] = e end
  end
  return out
end

local function make_removal_proposal(api, ids)
  local mk = resolve_path(api, "engine.util.proposal.makeSegmentsRemoveProposal")
  if type(mk) ~= "function" and type(mk) ~= "table" then return nil, "no makeSegmentsRemoveProposal" end
  local ok, rm = pcall(mk, ids)
  if not ok or rm == nil then return nil, "removal proposal: " .. tostring(rm) end
  return rm
end

local function make_construction_remove_proposal(api, entity, ctx)
  local mk = resolve_path(api, "engine.util.proposal.createProposalRemove")
  if mk == nil or (type(mk) ~= "function" and type(mk) ~= "table" and type(mk) ~= "userdata") then
    return nil, "no createProposalRemove"
  end
  local ok, rm = pcall(mk, entity, ctx)
  if not ok or rm == nil then return nil, "construction removal proposal: " .. tostring(rm) end
  return rm
end

-- A bulldozer build: nothing added, only segments or a construction removed. Replayed with the engine's own removal proposal.
local function build_removal_args(api, values, opts, summary, variant)
  local m = values.proposal
  local st = m and m.streetProposal
  local native_forms = opts and opts.build_native_forms == true
  if not native_forms then
    if st == nil or #(st.nodesToAdd or {}) > 0 or #(st.edgesToAdd or {}) > 0
       or #(m.constructionsToAdd or {}) > 0 or #(st.edgeObjectsToAdd or {}) > 0
       or #(st.edgesToRemove or {}) == 0 then
      return nil, M.NA, summary
    end
    local ids = id_list(st.edgesToRemove)
    for _, e in ipairs(ids) do
      if e < 0 then return nil, M.NA, summary end
    end
    summary.variant = variant.name
    local rm, rerr = make_removal_proposal(api, ids)
    if rm == nil then return nil, rerr, summary end
    -- Constructions the tool removed with the segments (town buildings, a station) are removed too.
    local cons = id_list(m.constructionsToRemove)
    if #cons > 0 then
      local ok_c, err_c = pcall(function()
        local have, list = {}, {}
        local cur = safe_get(rm, "toRemove")
        for i = 1, list_len(cur) do
          local e = cur[i]
          list[#list + 1] = e
          have[e] = true
        end
        for _, e in ipairs(cons) do
          if not have[e] then list[#list + 1] = e end
        end
        rm.toRemove = list
      end)
      if not ok_c then return nil, "toRemove: " .. tostring(err_c), summary end
    end
    local ctx = M.rebuild_context(api, values.context, opts)
    if ctx == nil then return nil, "no Context constructor", summary end
    if values.context == nil then
      -- the bulldozer's defaults when no context travelled
      ctx.checkTerrainAlignment = false
      ctx.cleanupStreetGraph = true
      ctx.gatherBuildings = false
    end
    return { n = 4, rm, ctx, false, true }, nil, summary
  end

  if st == nil or #(st.nodesToAdd or {}) > 0 or #(st.edgesToAdd or {}) > 0
     or #(m.constructionsToAdd or {}) > 0 or #(st.edgeObjectsToAdd or {}) > 0
     or #(st.edgeObjectsToRemove or {}) > 0 then
    return nil, M.NA, summary
  end
  if #(st.edgesToRemove or {}) == 0 and #(m.constructionsToRemove or {}) ~= 1 then
    return nil, M.NA, summary
  end
  local ids = id_list(st.edgesToRemove)
  for _, e in ipairs(ids) do
    if e < 0 then return nil, M.NA, summary end
  end
  local cons = id_list(m.constructionsToRemove)
  if #ids == 0 and #cons ~= 1 then
    return nil, M.NA, summary
  end

  local is_building_rm = #cons == 1
    and (#ids == 0 or (values.context ~= nil and values.context.cleanupStreetGraph == false))
  if is_building_rm then
    local ctx = M.rebuild_context(api, values.context, opts)
    if ctx == nil then return nil, "no Context constructor", summary end
    if values.context == nil then
      ctx.checkTerrainAlignment = false
      ctx.cleanupStreetGraph = false
      ctx.gatherBuildings = false
      ctx.gatherFields = true
    end
    local rm = make_construction_remove_proposal(api, cons[1], ctx)
    if rm ~= nil then
      summary.variant = variant.name
      summary.rm_tool = "building_remove"
      return { n = 4, rm, ctx, false, true }, nil, summary
    end
    if #ids == 0 then
      return nil, M.NA, summary
    end
  end

  summary.variant = variant.name
  local rm, rerr = make_removal_proposal(api, ids)
  if rm == nil then return nil, rerr, summary end
  if #cons > 0 then
    local ok_c, err_c = pcall(function()
      local have, list = {}, {}
      local cur = safe_get(rm, "toRemove")
      for i = 1, list_len(cur) do
        local e = cur[i]
        list[#list + 1] = e
        have[e] = true
      end
      for _, e in ipairs(cons) do
        if not have[e] then list[#list + 1] = e end
      end
      rm.toRemove = list
    end)
    if not ok_c then return nil, "toRemove: " .. tostring(err_c), summary end
  end
  local ctx = M.rebuild_context(api, values.context, opts)
  if ctx == nil then return nil, "no Context constructor", summary end
  if values.context == nil then
    ctx.checkTerrainAlignment = false
    ctx.cleanupStreetGraph = true
    ctx.gatherBuildings = false
    ctx.gatherFields = true
  end
  summary.rm_tool = "street_remove"
  return { n = 4, rm, ctx, false, true }, nil, summary
end

-- The street part of `sp` (a rebuilt SimpleProposal) as a native Proposal, MPFever's form for streets.
local function native_from_simple(api, sp, variant, src_st, m, summary, conv, opts)
  local pctor = resolve_path(api.type, "Proposal")
  if pctor == nil or safe_get(pctor, "new") == nil then return nil, "no api.type.Proposal" end
  local P = pctor.new()
  local ssp = safe_get(sp, "streetProposal")
  local nsp = safe_get(P, "proposal")
  if ssp == nil or nsp == nil then return nil, "no street part" end
  nsp.addedNodes = safe_get(ssp, "nodesToAdd") or {}
  nsp.addedSegments = safe_get(ssp, "edgesToAdd") or {}

  -- Removed segments and nodes come from the engine's own removal proposal (this game's components), not from
  -- the host's capture.
  local rm_ids = id_list(src_st.edgesToRemove)
  if #rm_ids > 0 then
    local rm, rerr = make_removal_proposal(api, rm_ids)
    if rm == nil then return nil, rerr end
    local rsp = safe_get(rm, "proposal")
    if rsp == nil then return nil, "removal proposal without street part" end
    local rsegs, rnodes = safe_get(rsp, "removedSegments") or {}, safe_get(rsp, "removedNodes") or {}
    local n_seg, n_nodes = list_len(rsegs), list_len(rnodes)
    local want, only = {}, false
    for _, e in ipairs(rm_ids) do want[e] = true end
    if n_seg > #rm_ids then
      -- the engine removes more than the tool did: only if it contains every segment of the tool
      local has = {}
      for i = 1, n_seg do has[rsegs[i].entity] = true end
      for _, e in ipairs(rm_ids) do
        if not has[e] then return nil, "the engine's removal lacks segment " .. e end
      end
      only = true
      local keep = {}
      for i = 1, n_seg do
        if want[rsegs[i].entity] then keep[#keep + 1] = rsegs[i] end
      end
      rsegs = keep
    elseif n_seg ~= #rm_ids then
      return nil, "the engine's removal (" .. n_seg .. " segments) differs from the tool's (" .. #rm_ids .. ")"
    end
    local native_forms = opts and opts.build_native_forms == true
    local cap_nodes = id_list(src_st.nodesToRemove)
    if native_forms or only or n_nodes ~= #cap_nodes then
      -- the tool's own removed nodes, with this game's current components
      local get_comp = resolve_path(api, "engine.getComponent")
      local bn = resolve_path(api, "type.ComponentType.BASE_NODE")
      local list = {}
      for i, e in ipairs(cap_nodes) do
        local ne = new_struct(api, { "NodeAndEntity", "Proposal.NodeAndEntity" })
        ne.entity = e
        if (type(get_comp) == "function" or type(get_comp) == "table") and bn ~= nil then
          local okc, comp = pcall(get_comp, e, bn)
          if okc and comp ~= nil then
            pcall(function() ne.comp = comp end)
          else
            -- a removed node without its component would reach the engine as an empty node (D-156)
            return nil, "removed node " .. tostring(e) .. " does not exist in this world"
          end
        end
        list[i] = ne
      end
      rnodes = list
    end
    nsp.removedSegments = rsegs
    nsp.removedNodes = rnodes
    summary.rm_seg = #rm_ids
    if native_forms then summary.rm_tool = "native_seg" end
  end

  if variant.nc ~= "none" then
    local ncr = safe_get(ssp, "nodeConfigsToRemove")
    if ncr ~= nil and list_len(ncr) > 0 then pcall(function() nsp.nodeConfigsToRemove = ncr end) end
    local nca = safe_get(ssp, "nodeConfigsToAdd")
    if nca ~= nil and list_len(nca) > 0 then pcall(function() nsp.nodeConfigsToAdd = nca end) end
  end
  local frozen = safe_get(ssp, "frozenNodes")
  if frozen ~= nil and list_len(frozen) > 0 then pcall(function() nsp.frozenNodes = frozen end) end
  if not variant.nomaps then
    for _, k in ipairs({ "new2oldSegments", "old2newSegments", "new2oldNodes", "old2newNodes" }) do
      local mp = safe_get(ssp, k)
      if mp ~= nil then pcall(function() nsp[k] = mp end) end
    end
  end
  P.proposal = nsp

  local rm_cons = id_list(m.constructionsToRemove)
  if #rm_cons > 0 then pcall(function() P.toRemove = rm_cons end) end

  if conv ~= nil then
    -- The constructions as the engine converted them, with the nodes the tool froze (MPFever
    -- `C.rebuildNativeWithConstruction`: the conversion numbers the construction's nodes in its own proposal).
    local list = {}
    local ta = safe_get(conv, "toAdd")
    -- only the tool's own constructions: the conversion also holds the first one again (the collision of the dry
    -- run), which would put its tracks into the build twice (round 7: duplicate base nodes -1 and -50)
    local n_conv = math.min(list_len(ta), #(m.constructionsToAdd or {}))
    for i = 1, n_conv do
      local ce = safe_get(ta, i)
      local src = m.constructionsToAdd and m.constructionsToAdd[i]
      if ce ~= nil and src ~= nil and type(src.frozenNodes) == "table"
         and (#src.frozenNodes > 0 or (src.segmentsBefore or 0) > 0) then
        pcall(function()
          local l = {}
          for k, v in ipairs(src.frozenNodes) do l[k] = v end
          ce.frozenNodes = l
          ce.segmentsBefore = src.segmentsBefore or 0
        end)
      end
      list[i] = ce
    end
    if #list == 0 then return nil, "the conversion holds no construction" end
    local okl, el = pcall(function() P.toAdd = list end)
    if not okl then return nil, "toAdd: " .. tostring(el) end
    if #rm_cons > 0 and type(m.old2newByRank) == "table" and #m.old2newByRank > 0 then
      pcall(function()
        local map = {}
        for _, pair in ipairs(m.old2newByRank) do
          local old_ent = rm_cons[pair.key]
          if old_ent ~= nil then map[old_ent] = pair.value end
        end
        P.old2new = map
      end)
    end
    summary.conv = #list
  end
  return P
end

-- The dry run that lets the engine convert the constructions of a build (MPFever replayNativeConstruction):
-- every construction of the build in the tool's order, then the first one again, a guaranteed collision, so that
-- nothing is built; the conversion comes back in the command's callback.
local function build_station_dry(api, values, opts)
  local m = values.proposal
  local m2 = {}
  for k, v in pairs(m) do m2[k] = v end
  m2.streetProposal = nil
  local v2 = {}
  for k, v in pairs(values) do v2[k] = v end
  v2.proposal = m2
  local o2 = setmetatable({ variant = M.DEFAULT_VARIANT, conv = false }, { __index = opts })
  local a1, e1, s1 = M.rebuild_args_staged(api, v2, o2)
  if a1 == nil then return nil, e1, s1 end
  local a2, e2 = M.rebuild_args_staged(api, v2, o2)
  if a2 == nil then return nil, e2, s1 end
  local sp1, sp2 = a1[1], a2[1]
  local ok, err = pcall(function()
    local one, two = sp1.constructionsToAdd, sp2.constructionsToAdd
    local list = {}
    for i = 1, list_len(one) do list[i] = safe_get(one, i) end
    list[#list + 1] = safe_get(two, 1)
    sp1.constructionsToAdd = list
  end)
  if not ok then return nil, "dry list: " .. tostring(err), s1 end
  local ctx = M.rebuild_context(api, nil, opts)
  if ctx == nil then return nil, "no Context constructor", s1 end
  ctx.checkTerrainAlignment = false
  ctx.cleanupStreetGraph = false
  ctx.gatherBuildings = true
  ctx.gatherFields = true
  s1.variant = M.STATION_DRY.name
  return { n = 4, sp1, ctx, false, true }, nil, s1
end

function M.rebuild_args_staged(api, values, opts)
  opts = opts or {}
  local variant = opts.variant or M.DEFAULT_VARIANT
  local m = values.proposal
  M.last_con_filter = nil
  if variant.kind == "dry" then return build_station_dry(api, values, opts) end
  local effective_st, combine_ignore_errors = filter_construction_street(m)
  if variant.station then
    -- the tool's complete street part (D-121): nothing is filtered, the construction comes from the conversion
    effective_st, combine_ignore_errors = m.streetProposal, false
  end
  local summary = make_proposal_summary({
    constructionsToAdd = m.constructionsToAdd,
    constructionsToRemove = m.constructionsToRemove,
    streetProposal = effective_st,
  }, opts)
  local tick = opts.tick or 0
  local sp = nil
  summary.con_filter = M.last_con_filter
    and (M.last_con_filter.dropped .. "/" .. M.last_con_filter.kept_touch .. "/" .. M.last_con_filter.total) or "-"
  if variant.kind == "removal" then
    return build_removal_args(api, values, opts, summary, variant)
  end
  if not variant.native and M.removes_existing(effective_st) and M.native_form_possible(api, m, effective_st) then
    -- D-156: a script SimpleProposal that replaces existing segments is accepted by the factory but the engine
    -- asserts when it executes it (`PostRemoveComponent`, 2026-12-13, host crash); only the engine's own
    -- removal and the native forms apply to such a build
    return nil, M.NA, summary
  end
  if variant.native and variant.station then
    if opts.conv == nil or effective_st == nil or #(m.constructionsToAdd or {}) == 0
        or #(effective_st.edgeObjectsToAdd or {}) > 0 then
      return nil, M.NA, summary
    end
  elseif variant.native and (effective_st == nil or #(m.constructionsToAdd or {}) > 0
      or #(effective_st.edgeObjectsToAdd or {}) > 0) then
    return nil, M.NA, summary
  end

  local ok_c, err_c = pcall(function()
    sp = new_struct(api, { "SimpleProposal" })
    local cons = {}
    for i = 1, #m.constructionsToAdd do
      local src = m.constructionsToAdd[i]
      local ce = new_struct(api, { "SimpleProposal.ConstructionEntity" })
      ce.fileName = src.fileName
      local params = copy_plain(src.params) or {}
      if params.seed == nil then
        params.seed = tick * 1000 + i
      end
      ce.params = params
      if #src.transf == 16 then
        local m4 = resolve_path(api.type, "Mat4f")
        local v4 = resolve_path(api.type, "Vec4f")
        if m4 ~= nil and safe_get(m4, "new") ~= nil and v4 ~= nil and safe_get(v4, "new") ~= nil then
          local t = src.transf
          local okm, mat = pcall(
            m4.new,
            v4.new(t[1], t[2], t[3], t[4]),
            v4.new(t[5], t[6], t[7], t[8]),
            v4.new(t[9], t[10], t[11], t[12]),
            v4.new(t[13], t[14], t[15], t[16])
          )
          ce.transf = okm and mat or copy_plain(src.transf)
        else
          ce.transf = copy_plain(src.transf)
        end
      else
        ce.transf = {}
      end
      -- Preserve -1 (town / unowned construction) without reassigning to local player.
      ce.playerEntity = src.playerEntity
      ce.name = src.name ~= "" and src.name or basename_no_ext(src.fileName)
      pcall(function() ce.setAsHeadquarterHack = src.setAsHeadquarterHack == true end)
      if type(src.frozenNodes) == "table" and (#src.frozenNodes > 0 or (src.segmentsBefore or 0) > 0) then
        pcall(function()
          local l = {}
          for k, v in ipairs(src.frozenNodes) do l[k] = v end
          ce.frozenNodes = l
          ce.segmentsBefore = src.segmentsBefore or 0
        end)
      end
      cons[i] = ce
    end
    sp.constructionsToAdd = cons

    local rm = copy_plain(m.constructionsToRemove) or {}
    sp.constructionsToRemove = rm

    if #m.old2newByRank > 0 then
      pcall(function()
        local o2n = {}
        for _, pair in ipairs(m.old2newByRank) do
          local old_ent = rm[pair.key]
          if old_ent ~= nil then o2n[old_ent] = pair.value end
        end
        sp.old2new = o2n
      end)
    else
      pcall(function()
        local o2n = {}
        for _, pair in ipairs(m.old2new) do o2n[pair.key] = pair.value end
        sp.old2new = o2n
      end)
    end
    pcall(function() sp.old2newByRank = copy_plain(m.old2newByRank) end)
  end)
  if not ok_c then return nil, "constructions: " .. tostring(err_c), summary end

  if effective_st ~= nil then
    local src_st = effective_st
    local node_map, edge_map = renumber_street(src_st)
    if variant.ids == "native" then node_map, edge_map = {}, {} end
    summary.variant = variant.name
    local ssp = nil
    local edges = {}
    local gone_nodes = {}
    for _, ent in ipairs(src_st.nodesToRemove or {}) do gone_nodes[ent] = true end

    local ok_n, err_n = pcall(function()
      -- Copy-on-read in TF3: read streetProposal, mutate fields, and write back.
      ssp = safe_get(sp, "streetProposal")
      if ssp == nil then
        ssp = new_struct(api, { "SimpleStreetProposal" })
      end
      local nodes = {}
      for i = 1, #src_st.nodesToAdd do
        local sn = src_st.nodesToAdd[i]
        local ne = new_struct(api, { "NodeAndEntity", "Proposal.NodeAndEntity" })
        ne.entity = node_map[sn.entity] or sn.entity
        local comp = safe_get(ne, "comp")
        if comp == nil then
          comp = new_struct(api, { "BaseNode", "api.engine.Component.BaseNode" })
        end
        comp.position = make_vec3(api, sn.comp.position)
        pcall(function() comp.doubleSlipSwitch = sn.comp.doubleSlipSwitch == true end)
        pcall(function() comp.trafficLightPreference = sn.comp.trafficLightPreference end)
        ne.comp = comp
        nodes[i] = ne
      end
      ssp.nodesToAdd = nodes
      ssp.nodesToRemove = copy_plain(src_st.nodesToRemove) or {}
    end)
    if not ok_n then return nil, "nodes: " .. tostring(err_n), summary end

    local ok_s, err_s = pcall(function()
      for i = 1, #src_st.edgesToAdd do
        local ss = src_st.edgesToAdd[i]
        local se = new_struct(api, { "SegmentAndEntity", "Proposal.SegmentAndEntity" })
        se.entity = edge_map[ss.entity] or ss.entity
        if ss.type >= 0 then
          pcall(function() se.type = ss.type end)
        end
        local comp = safe_get(se, "comp")
        if comp == nil then
          comp = new_struct(api, { "BaseEdge", "api.engine.Component.BaseEdge" })
        end
        local sc = ss.comp
        comp.node0 = node_map[sc.node0] or sc.node0
        comp.node1 = node_map[sc.node1] or sc.node1
        comp.tangent0 = make_vec3(api, sc.tangent0)
        comp.tangent1 = make_vec3(api, sc.tangent1)
        if sc.position0 ~= nil then
          pcall(function() comp.position0 = make_vec3(api, sc.position0) end)
        end
        if sc.position1 ~= nil then
          pcall(function() comp.position1 = make_vec3(api, sc.position1) end)
        end
        comp.type = build_enum_or_int(api, BASE_EDGE_TYPES, sc.type)
        comp.typeIndex = sc.typeIndex
        if sc.roadType >= 0 then
          pcall(function() comp.roadType = build_enum_or_int(api, ROAD_TYPES, sc.roadType) end)
        end
        if sc.roadTemplate ~= "" then
          pcall(function() comp.roadTemplate = sc.roadTemplate end)
        end
        if sc.roadStyle ~= "" then
          pcall(function() comp.roadStyle = sc.roadStyle end)
        end
        pcall(function() comp.roadDevelopmentLocked = sc.roadDevelopmentLocked == true end)
        if type(sc.distance) == "number" and sc.distance ~= 0 then
          pcall(function() comp.distance = sc.distance end)
        end
        if type(sc.edgeDecorations) == "table" and #sc.edgeDecorations > 0 then
          local decos = {}
          for d = 1, #sc.edgeDecorations do
            decos[d] = { sc.edgeDecorations[d].id, sc.edgeDecorations[d].flag == true }
          end
          pcall(function() comp.edgeDecorations = decos end)
        end
        local objs = {}
        for j = 1, #sc.objects do
          local ref = sc.objects[j]
          if ref.entity >= 0 or (#src_st.edgeObjectsToAdd == 0 and ref.entity <= -400000000) then
            objs[#objs + 1] = { ref.entity, build_enum_or_int(api, EDGE_OBJECT_TYPES, ref.side) }
          end
        end
        comp.objects = objs
        se.comp = comp
        if ss.precedenceNode0 >= 0 or ss.precedenceNode1 >= 0 then
          local ste = safe_get(se, "streetEdge")
          if ste == nil then
            local ctor = resolve_path(api.type, "BaseEdgeStreet")
            if ctor ~= nil and safe_get(ctor, "new") ~= nil then
              local ok_st, res_st = pcall(ctor.new)
              if ok_st then ste = res_st end
            end
          end
          if ste ~= nil then
            if ss.precedenceNode0 >= 0 then
              pcall(function()
                ste.precedenceNode0 = build_enum_or_int(api, PRECEDENCE_PREFS, ss.precedenceNode0)
              end)
            end
            if ss.precedenceNode1 >= 0 then
              pcall(function()
                ste.precedenceNode1 = build_enum_or_int(api, PRECEDENCE_PREFS, ss.precedenceNode1)
              end)
            end
            pcall(function() se.streetEdge = ste end)
          end
        end
        if ss.playerOwned >= 0 then
          local po = nil
          local ctor = resolve_path(api.type, "PlayerOwned")
          if ctor ~= nil and safe_get(ctor, "new") ~= nil then
            local ok_p, res_p = pcall(ctor.new)
            if ok_p then po = res_p end
          end
          if po ~= nil then
            po.player = ss.playerOwned
            pcall(function() se.playerOwned = po end)
          else
            pcall(function() se.playerOwned = ss.playerOwned end)
          end
        end
        edges[i] = se
      end
      ssp.edgesToRemove = copy_plain(src_st.edgesToRemove) or {}
    end)
    if not ok_s then return nil, "segments: " .. tostring(err_s), summary end

    local ok_lc, err_lc = pcall(function()
      for i = 1, #src_st.edgesToAdd do
        local ss = src_st.edgesToAdd[i]
        local sc = ss.comp
        local se = edges[i]
        local tl = template_lanes(api, sc.roadTemplate)
        local captured_lanes = type(sc.laneConfigs) == "table" and sc.laneConfigs or {}
        local lanes = nil
        local mode = "none"
        if tl ~= nil then
          local match_sig = (#captured_lanes == 0)
            or (lane_signature(captured_lanes, api) == lane_signature(tl, api))
          if match_sig then
            lanes = tl
            mode = "template"
          end
        end
        if lanes == nil and #captured_lanes > 0 then
          lanes = rebuild_lanes(api, captured_lanes)
          mode = "rebuilt"
        end
        if lanes ~= nil then
          local comp = safe_get(se, "comp") or {}
          comp.laneConfigs = lanes
          se.comp = comp
          if i == 1 then
            summary.lc1_built = list_len(lanes)
            summary.lc1_mode = mode
          end
        else
          local needs_lanes = (ss.type == 0) or (ss.type < 0 and sc.roadType == 1)
          if needs_lanes then
            error("edgesToAdd[" .. i .. "]: empty laneConfigs for street segment (roadTemplate='" ..
              tostring(sc.roadTemplate) .. "')", 0)
          end
        end
      end
      ssp.edgesToAdd = edges
    end)
    if not ok_lc then return nil, "laneConfigs: " .. tostring(err_lc), summary end

    local ok_eo, err_eo = pcall(function()
      local eos = {}
      local edge_objs_updated = false
      for i = 1, #src_st.edgeObjectsToAdd do
        local seo = src_st.edgeObjectsToAdd[i]
        local eo = new_struct(api, { "SimpleStreetProposal.EdgeObject" })
        local mapped_edge = edge_map[seo.edgeEntity] or seo.edgeEntity
        eo.edgeEntity = mapped_edge
        eo.name = seo.name
        eo.param = seo.param
        eo.left = seo.left == true
        eo.playerEntity = seo.playerEntity
        eo.model = seo.model
        eos[i] = eo

        local ph_id = -400000000 - (i - 1)
        for j = 1, #src_st.edgesToAdd do
          if src_st.edgesToAdd[j].entity == seo.edgeEntity and edges[j] ~= nil then
            local comp = safe_get(edges[j], "comp")
            local cur_objs = comp ~= nil and safe_get(comp, "objects") or nil
            local list = {}
            local has_ph = false
            local n_cur = list_len(cur_objs)
            for q = 1, n_cur do
              local item = list_at(cur_objs, q)
              local oid = safe_get(item, 1)
              local oside = safe_get(item, 2)
              if oid == ph_id then has_ph = true end
              list[#list + 1] = { oid, oside }
            end
            if not has_ph then
              -- Infer EdgeObjectType from captured native reference or fallback left/right.
              local side_idx = seo.left and 0 or 1
              for _, raw_ref in ipairs(src_st.edgesToAdd[j].comp.objects or {}) do
                if raw_ref.entity == ph_id then
                  side_idx = raw_ref.side
                  break
                end
              end
              list[#list + 1] = { ph_id, build_enum_or_int(api, EDGE_OBJECT_TYPES, side_idx) }
            end
            comp.objects = list
            edges[j].comp = comp
            edge_objs_updated = true
          end
        end
      end
      if edge_objs_updated then
        ssp.edgesToAdd = edges
      end
      pcall(function() ssp.edgeObjectsToAdd = eos end)
      pcall(function() ssp.edgeObjectsToRemove = copy_plain(src_st.edgeObjectsToRemove) or {} end)
    end)
    if not ok_eo then return nil, "edgeObjects: " .. tostring(err_eo), summary end

    local ok_nc, err_nc = pcall(function()
      local sent_nc, dropped_nc = select_node_configs(src_st.nodeConfigsToAdd, variant, gone_nodes)
      summary.nc_sent = #sent_nc
      summary.nc_dropped = dropped_nc
      local built_nc = rebuild_node_configs(api, sent_nc, node_map, edge_map)
      local guarded_rm, gone_cfgs = apply_node_config_guard(
        api, sent_nc, copy_plain(src_st.nodeConfigsToRemove) or {}, gone_nodes)
      summary.ncr_gone = gone_cfgs
      pcall(function() ssp.nodeConfigsToAdd = built_nc end)
      pcall(function() ssp.nodeConfigsToRemove = guarded_rm end)
    end)
    if not ok_nc then return nil, "nodeConfigs: " .. tostring(err_nc), summary end

    local ok_sa, err_sa = pcall(function()
      local function remap_id(id, id_map)
        if id_map ~= nil and id_map[id] ~= nil then return id_map[id] end
        return id
      end
      local function rebuild_id_map(entries, key_map, val_map)
        local mp = {}
        for _, entry in ipairs(entries or {}) do
          local rk = remap_id(entry.key, key_map)
          local rvals = {}
          for j, v in ipairs(entry.values or {}) do
            rvals[j] = remap_id(v, val_map)
          end
          mp[rk] = rvals
        end
        return mp
      end
      pcall(function() ssp.new2oldSegments = rebuild_id_map(src_st.new2oldSegments, edge_map, nil) end)
      pcall(function() ssp.old2newSegments = rebuild_id_map(src_st.old2newSegments, nil, edge_map) end)
      pcall(function() ssp.new2oldNodes = rebuild_id_map(src_st.new2oldNodes, node_map, nil) end)
      pcall(function() ssp.old2newNodes = rebuild_id_map(src_st.old2newNodes, nil, node_map) end)
      local frozen = {}
      for i, fn in ipairs(src_st.frozenNodes or {}) do
        frozen[i] = remap_id(fn, node_map)
      end
      pcall(function() ssp.frozenNodes = frozen end)
      -- Copy-on-read write-back onto SimpleProposal.
      sp.streetProposal = ssp
    end)
    if not ok_sa then return nil, "streetAssign: " .. tostring(err_sa), summary end
  end

  local bctx = nil
  local ok_ctx, err_ctx = pcall(function()
    bctx = M.rebuild_context(api, values.context, opts)
  end)
  if not ok_ctx then return nil, "context: " .. tostring(err_ctx), summary end
  if bctx ~= nil then
    pcall(function()
      summary.ctx_player = safe_get(bctx, "player")
      summary.ctx_cta = safe_get(bctx, "checkTerrainAlignment") == true
      summary.ctx_csg = safe_get(bctx, "cleanupStreetGraph") == true
    end)
  end

  local ignore_errors = (values.ignoreErrors == true) or combine_ignore_errors
  local player_initiated = values.playerInitiated == true
  if combine_ignore_errors then
    player_initiated = false
  end

  if variant.native then
    local nat, nerr = native_from_simple(api, sp, variant, effective_st, m, summary, opts.conv, opts)
    if nat == nil then return nil, "native: " .. tostring(nerr), summary end
    -- MPFever builds the native street proposal with the cleanup of the street graph switched off.
    if bctx ~= nil then pcall(function() bctx.cleanupStreetGraph = false end) end
    summary.native = true
    return { n = 4, nat, bctx, ignore_errors, player_initiated }, nil, summary
  end

  return {
    n = 4,
    sp,
    bctx,
    ignore_errors,
    player_initiated,
  }, nil, summary
end

function M.rebuild_proposal(api, m, opts)
  local args, err = M.rebuild_args_staged(api, {
    proposal = m,
    context = nil,
    ignoreErrors = false,
    playerInitiated = true,
  }, opts)
  if not args then error(err, 0) end
  return args[1]
end

function M.rebuild_args(api, values, opts)
  local args, err = M.rebuild_args_staged(api, values, opts)
  if not args then error(err, 0) end
  return args
end

-- Dry non-sent single-edge factory probe used only for failure diagnostics on type 52.
function M.probe_min_edge(api, maker, values, opts)
  if api == nil or type(maker) ~= "function" then
    return false, 0, "missing_maker"
  end
  local lc_count = 0
  local ok, res = pcall(function()
    local src_st = values and values.proposal and values.proposal.streetProposal or nil
    local src_edge = src_st and src_st.edgesToAdd and src_st.edgesToAdd[1] or nil
    local tmpl = src_edge and src_edge.comp and src_edge.comp.roadTemplate or ""
    if type(tmpl) ~= "string" or tmpl == "" then
      tmpl = "standard/town_small_new.lua"
    end
    local src_lanes = src_edge and src_edge.comp and src_edge.comp.laneConfigs or {}
    local lanes = template_lanes(api, tmpl)
    if lanes == nil and #src_lanes > 0 then
      lanes = rebuild_lanes(api, src_lanes)
    end
    if lanes == nil then
      lanes = rebuild_lanes(api, {
        { speed = 50, width = 4, height = 0.3, forward = false,
          transportModes = { PERSON = true }, offset = -6 },
        { speed = 50, width = 4, height = 0.3, forward = false,
          transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = -2 },
        { speed = 50, width = 4, height = 0.3, forward = true,
          transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = 2 },
        { speed = 50, width = 4, height = 0.3, forward = true,
          transportModes = { PERSON = true }, offset = 6 },
      })
    end
    lc_count = list_len(lanes)

    local sp = new_struct(api, { "SimpleProposal" })
    local ssp = safe_get(sp, "streetProposal") or new_struct(api, { "SimpleStreetProposal" })
    local n1 = new_struct(api, { "NodeAndEntity", "Proposal.NodeAndEntity" })
    n1.entity = -2
    local c1 = safe_get(n1, "comp") or new_struct(api, { "BaseNode", "api.engine.Component.BaseNode" })
    c1.position = make_vec3(api, { x = 0, y = 0, z = 0 })
    n1.comp = c1

    local n2 = new_struct(api, { "NodeAndEntity", "Proposal.NodeAndEntity" })
    n2.entity = -3
    local c2 = safe_get(n2, "comp") or new_struct(api, { "BaseNode", "api.engine.Component.BaseNode" })
    c2.position = make_vec3(api, { x = 10, y = 0, z = 0 })
    n2.comp = c2

    local se = new_struct(api, { "SegmentAndEntity", "Proposal.SegmentAndEntity" })
    se.entity = -1
    pcall(function() se.type = 0 end)
    local comp = safe_get(se, "comp") or new_struct(api, { "BaseEdge", "api.engine.Component.BaseEdge" })
    comp.node0 = -2
    comp.node1 = -3
    comp.tangent0 = make_vec3(api, { x = 10, y = 0, z = 0 })
    comp.tangent1 = make_vec3(api, { x = 10, y = 0, z = 0 })
    comp.type = build_enum_or_int(api, BASE_EDGE_TYPES, 0)
    comp.typeIndex = -1
    pcall(function() comp.roadType = build_enum_or_int(api, ROAD_TYPES, 1) end)
    if tmpl ~= "" then pcall(function() comp.roadTemplate = tmpl end) end
    comp.laneConfigs = lanes
    se.comp = comp

    ssp.nodesToAdd = { n1, n2 }
    ssp.edgesToAdd = { se }
    sp.streetProposal = ssp
    local ctx = M.rebuild_context(api, nil, opts)
    return maker(sp, ctx, false, true)
  end)
  return ok and res ~= nil, lc_count, ok and (res ~= nil and "ok" or "nil_cmd") or tostring(res)
end

-- exposed for the in-game build agent (lanes of an existing edge, normalized like a capture)
M.extract_lane_configs = extract_lane_configs

return M
