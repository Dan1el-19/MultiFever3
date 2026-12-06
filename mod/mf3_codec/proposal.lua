-- mf3_codec.proposal: normalizacja, walidacja, ekstrakcja i odbudowa WorldBuildProposal (typ 52).
--
-- Czysta Lua 5.2, zero zmiennych globalnych (AGENTS.md §2.6).
-- Obsługuje zarówno natywne `Proposal` z narzędzi gry (toAdd/toRemove/proposal) jak i
-- skryptowe `SimpleProposal` (constructionsToAdd/constructionsToRemove/streetProposal)
-- oraz zapewnia obsługę pułapek silnika TF3 (copy-on-read, playerEntity == -1, sortowane mapy).

local M = {}

local floor = math.floor
local huge = math.huge
local pairs = pairs
local ipairs = ipairs
local pcall = pcall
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
  return {
    fileName = tostring(file),
    params = params,
    transf = transf,
    playerEntity = pe,
    name = name,
    setAsHeadquarterHack = hq == true,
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
local ROAD_TYPES = { path = "RoadType", names = { "STREET", "TRACK" } }
local PRECEDENCE_PREFS = { path = "PrecedencePreference", names = { "YES", "NO", "AUTO" } }
local EDGE_OBJECT_TYPES = { path = "EdgeObjectType", names = { "STOP_LEFT", "STOP_RIGHT", "SIGNAL" } }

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
    },
    precedenceNode0 = p0,
    precedenceNode1 = p1,
    playerOwned = po,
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
    local raw_item = list_at(raw_nca, i, ctx)
    if raw_item ~= nil and type(raw_item) ~= "table" and type(raw_item) ~= "userdata" then
      return nil, "nodeConfigsToAdd wymaga tabel"
    end
    local nc, err = copy_plain(raw_item)
    if err then return nil, err end
    nodeConfigsToAdd[i] = nc ~= nil and nc or {}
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
      if #st.edgesToAdd[i].comp.objects > M.LIMITS.max_objects_per_segment then
        return false, "przekroczony limit obiektów na segmencie"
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
      if type(st.nodeConfigsToAdd[i]) ~= "table" then
        return false, "nodeConfigsToAdd wymaga tabel"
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

function M.rebuild_proposal(api, m, opts)
  opts = opts or {}
  local sp = new_struct(api, { "SimpleProposal" })
  local tick = opts.tick or 0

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
    -- Zachowaj -1 (budynek miejski / niczyi) bez podmiany na bieżącego gracza!
    ce.playerEntity = src.playerEntity
    ce.name = src.name ~= "" and src.name or basename_no_ext(src.fileName)
    pcall(function() ce.setAsHeadquarterHack = src.setAsHeadquarterHack == true end)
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

  if m.streetProposal ~= nil then
    local src_st = m.streetProposal
    -- Copy-on-read w TF3: wczytaj obiekt, zmodyfikuj pola i ZAPISZ z powrotem!
    local ssp = safe_get(sp, "streetProposal")
    if ssp == nil then
      ssp = new_struct(api, { "SimpleStreetProposal" })
    end

    local nodes = {}
    for i = 1, #src_st.nodesToAdd do
      local sn = src_st.nodesToAdd[i]
      local ne = new_struct(api, { "NodeAndEntity", "Proposal.NodeAndEntity" })
      ne.entity = sn.entity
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

    local edges = {}
    for i = 1, #src_st.edgesToAdd do
      local ss = src_st.edgesToAdd[i]
      local se = new_struct(api, { "SegmentAndEntity", "Proposal.SegmentAndEntity" })
      se.entity = ss.entity
      if ss.type >= 0 then
        pcall(function() se.type = ss.type end)
      end
      local comp = safe_get(se, "comp")
      if comp == nil then
        comp = new_struct(api, { "BaseEdge", "api.engine.Component.BaseEdge" })
      end
      local sc = ss.comp
      comp.node0 = sc.node0
      comp.node1 = sc.node1
      comp.tangent0 = make_vec3(api, sc.tangent0)
      comp.tangent1 = make_vec3(api, sc.tangent1)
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
      local objs = {}
      for j = 1, #sc.objects do
        local ref = sc.objects[j]
        objs[j] = { ref.entity, build_enum_or_int(api, EDGE_OBJECT_TYPES, ref.side) }
      end
      comp.objects = objs
      se.comp = comp
      if ss.precedenceNode0 >= 0 or ss.precedenceNode1 >= 0 then
        local ste = safe_get(se, "streetEdge")
        if ste == nil then
          local ctor = resolve_path(api.type, "BaseEdgeStreet")
          if ctor ~= nil and safe_get(ctor, "new") ~= nil then
            local ok_s, res_s = pcall(ctor.new)
            if ok_s then ste = res_s end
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
    ssp.edgesToAdd = edges
    ssp.nodesToRemove = copy_plain(src_st.nodesToRemove) or {}
    ssp.edgesToRemove = copy_plain(src_st.edgesToRemove) or {}

    local eos = {}
    for i = 1, #src_st.edgeObjectsToAdd do
      local seo = src_st.edgeObjectsToAdd[i]
      local eo = new_struct(api, { "SimpleStreetProposal.EdgeObject" })
      eo.edgeEntity = seo.edgeEntity
      eo.name = seo.name
      eo.param = seo.param
      eo.left = seo.left == true
      eo.playerEntity = seo.playerEntity
      eo.model = seo.model
      eos[i] = eo
    end
    pcall(function() ssp.edgeObjectsToAdd = eos end)
    pcall(function() ssp.edgeObjectsToRemove = copy_plain(src_st.edgeObjectsToRemove) or {} end)
    pcall(function() ssp.nodeConfigsToAdd = copy_plain(src_st.nodeConfigsToAdd) or {} end)
    pcall(function() ssp.nodeConfigsToRemove = copy_plain(src_st.nodeConfigsToRemove) or {} end)

    local function rebuild_id_map(entries)
      local mp = {}
      for _, entry in ipairs(entries) do
        mp[entry.key] = copy_plain(entry.values) or {}
      end
      return mp
    end
    for _, k in ipairs({ "new2oldSegments", "old2newSegments", "new2oldNodes", "old2newNodes" }) do
      pcall(function() ssp[k] = rebuild_id_map(src_st[k]) end)
    end
    pcall(function() ssp.frozenNodes = copy_plain(src_st.frozenNodes) or {} end)

    -- Krytyczny zapis z powrotem (copy-on-read w TF3).
    sp.streetProposal = ssp
  end

  return sp
end

function M.rebuild_context(api, c)
  if c == nil then return nil end
  local ctx = new_struct(api, { "Context" })
  ctx.player = c.player
  ctx.checkTerrainAlignment = c.checkTerrainAlignment == true
  ctx.cleanupStreetGraph = c.cleanupStreetGraph == true
  ctx.gatherBuildings = c.gatherBuildings == true
  ctx.gatherFields = c.gatherFields == true
  return ctx
end

function M.rebuild_args(api, values, opts)
  local sp = M.rebuild_proposal(api, values.proposal, opts)
  local ctx = M.rebuild_context(api, values.context)
  return {
    n = 4,
    sp,
    ctx,
    values.ignoreErrors == true,
    values.playerInitiated == true,
  }
end

return M
