-- mf3_codec.refs: entity references of a WorldBuildProposal that survive a different id allocation
-- on the other instance (Lua 5.2, zero globals, AGENTS.md §2.6). Decision D-119.
--
-- Why: entity ids are not the same on both instances. The UI of the building player allocates
-- entities the other instance never sees (previews, tool state), so every entity created afterwards
-- can get a different id. In the in-game run of 2026-12-09 a station and a second track that
-- referred to the first track by its host id failed on the join (`GetComponentDataIndex`,
-- `Entity: 27176`). Prior art (MPFever, `mpfever_refs.lua`, a9e75db) never sends a raw id of
-- something built during the session; it sends a description (road node = position, road edge =
-- positions of its ends, construction = file and position) that the receiver resolves in its own
-- world. This module is an own implementation of the same idea.
--
-- Sender: `collect(norm, api)` looks at the normalized proposal, finds every reference to an
-- existing entity (id > 0), reads that entity from the engine and returns one descriptor per id.
-- Receiver: `apply(norm, descs, api)` resolves every descriptor to the id of the local entity (the
-- same id is kept when it still describes the same thing, which is the case for everything that came
-- from the save) and rewrites the ids of the normalized proposal in place.
--
-- A descriptor is a plain table (tree mode carries it as `mf3refs`):
--   node: { id, k = "node", p = {x,y,z} }
--   edge: { id, k = "edge", p0 = {x,y,z}, p1 = {x,y,z} }
--   eo  : { id, k = "eo", p0, p1 (ends of the edge that carries the object), i (index in its objects) }
--   con : { id, k = "con", f = file name, p = {x,y,z} (position of its transformation) }
-- Anything that cannot be described or resolved keeps its id and is reported, never guessed.

local M = {}

M.MAX_REFS = 4096
M.POS_TOL = 0.5       -- metres: "the same id still describes the same thing"
M.NEAR_TOL = 1.0      -- metres: how far a search for a node or an edge end may reach
M.CON_TOL = 3.0       -- metres: construction position tolerance when searching by file

local type, pairs, ipairs, pcall, tostring, tonumber, next = type, pairs, ipairs, pcall, tostring, tonumber, next
local math_floor, math_sqrt, math_huge = math.floor, math.sqrt, math.huge

local KINDS = { node = true, edge = true, eo = true, con = true }

-- ---------------------------------------------------------------------------- slot walker

-- Calls fn(kind, id) for every reference to an existing entity (id > 0) of the normalized command
-- values and stores the returned id (when it is a number) back into the slot. Returns the number
-- of slots visited. The same walker serves the sender (fn only records) and the receiver (fn
-- translates), so both sides agree on what a reference is.
function M.walk(norm, fn)
  local visited = 0
  local function slot(container, key, kind, path)
    local id = container[key]
    if type(id) == "number" and id > 0 then
      visited = visited + 1
      local new = fn(kind, id, path .. "[" .. tostring(key) .. "]")
      if type(new) == "number" and new ~= id then container[key] = new end
    end
  end
  local function list(t, kind, path)
    if type(t) ~= "table" then return end
    for i = 1, #t do slot(t, i, kind, path) end
  end
  local function pairs_list(entries, key_kind, value_kind, path)
    if type(entries) ~= "table" then return end
    for i, e in ipairs(entries) do
      if type(e) == "table" then
        local at = path .. "#" .. i
        if key_kind then slot(e, "key", key_kind, at) end
        if value_kind then
          if type(e.values) == "table" then list(e.values, value_kind, at .. ".values") end
          if e.value ~= nil then slot(e, "value", value_kind, at) end
        end
      end
    end
  end

  local p = type(norm) == "table" and norm.proposal or nil
  if type(p) ~= "table" then return 0 end
  list(p.constructionsToRemove, "con", "consRm")
  pairs_list(p.old2new, "con", "con", "old2new")
  local st = p.streetProposal
  if type(st) ~= "table" then return visited end
  for i, n in ipairs(st.nodesToAdd or {}) do slot(n, "entity", "node", "nodeAdd#" .. i) end
  for i, e in ipairs(st.edgesToAdd or {}) do
    slot(e, "entity", "edge", "edgeAdd#" .. i)
    local c = e.comp
    if type(c) == "table" then
      slot(c, "node0", "node", "edgeAdd#" .. i)
      slot(c, "node1", "node", "edgeAdd#" .. i)
      for j, o in ipairs(c.objects or {}) do slot(o, "entity", "eo", "edgeAdd#" .. i .. ".obj" .. j) end
    end
  end
  list(st.nodesToRemove, "node", "nodesRm")
  list(st.edgesToRemove, "edge", "edgesRm")
  list(st.edgeObjectsToRemove, "eo", "eoRm")
  list(st.nodeConfigsToRemove, "node", "ncRm")
  -- st.frozenNodes and the construction's frozenNodes are 0-based indices into the added nodes, not
  -- entity ids (seen in the 2026-12-09 station build: 2, 3, 4, ...), so they are not references
  for i, eo in ipairs(st.edgeObjectsToAdd or {}) do slot(eo, "edgeEntity", "edge", "eoAdd#" .. i) end
  for i, nc in ipairs(st.nodeConfigsToAdd or {}) do
    slot(nc, "entity", "node", "ncAdd#" .. i)
    -- lane connections name the two segments they connect (existing ones stay in the host's numbering
    -- otherwise: the second road of the 2026-12-09 run, `Nieprawidlowa konfiguracja pasma`)
    local c = type(nc.comp) == "table" and nc.comp or nil
    for j, lc in ipairs(c and c.laneConnections or {}) do
      slot(lc, "segment0", "edge", "ncAdd#" .. i .. ".lc" .. j)
      slot(lc, "segment1", "edge", "ncAdd#" .. i .. ".lc" .. j)
    end
  end
  pairs_list(st.new2oldSegments, nil, "edge", "n2oS")
  pairs_list(st.old2newSegments, "edge", nil, "o2nS")
  pairs_list(st.new2oldNodes, nil, "node", "n2oN")
  pairs_list(st.old2newNodes, "node", nil, "o2nN")
  return visited
end

-- ---------------------------------------------------------------------------- engine reads

local function comp_type(api, name)
  local ok, v = pcall(function() return api.type.ComponentType[name] end)
  return ok and v or nil
end

local function comp(api, e, name)
  if type(e) ~= "number" or e <= 0 then return nil end
  local okx, exists = pcall(api.engine.entityExists, e)
  if not okx or not exists then return nil end
  local ct = comp_type(api, name)
  if ct == nil then return nil end
  local okc, c = pcall(api.engine.getComponent, e, ct)
  if okc then return c end
  return nil
end

local function pos3(v)
  if v == nil then return nil end
  local ok, x, y, z = pcall(function() return v.x, v.y, v.z end)
  if ok and type(x) == "number" and type(y) == "number" then return { x = x, y = y, z = type(z) == "number" and z or 0 } end
  return nil
end

local function mat_pos(m)
  if m == nil then return nil end
  local ok, x, y, z = pcall(function() return m[13], m[14], m[15] end)
  if ok and type(x) == "number" and type(y) == "number" then return { x = x, y = y, z = type(z) == "number" and z or 0 } end
  return nil
end

local function dist(a, b)
  if not a or not b then return math_huge end
  local dx, dy, dz = a.x - b.x, a.y - b.y, (a.z or 0) - (b.z or 0)
  return math_sqrt(dx * dx + dy * dy + dz * dz)
end

local function node_pos(api, n)
  local c = comp(api, n, "BASE_NODE")
  return c and pos3(c.position) or nil
end

local function edge_ends(api, e)
  local c = comp(api, e, "BASE_EDGE")
  if not c then return nil end
  local ok, n0, n1 = pcall(function() return c.node0, c.node1 end)
  if not ok then return nil end
  return node_pos(api, n0), node_pos(api, n1), c
end

-- ---------------------------------------------------------------------------- sender: describe

local function describe(api, kind, id)
  if kind == "node" then
    local p = node_pos(api, id)
    if p then return { id = id, k = "node", p = p } end
  elseif kind == "edge" then
    local p0, p1 = edge_ends(api, id)
    if p0 and p1 then return { id = id, k = "edge", p0 = p0, p1 = p1 } end
  elseif kind == "con" then
    local c = comp(api, id, "CONSTRUCTION")
    if c then
      local okf, f = pcall(function() return c.fileName end)
      local p = mat_pos(c.transf)
      if okf and type(f) == "string" and p then return { id = id, k = "con", f = f, p = p } end
    end
  elseif kind == "eo" then
    local edge = nil
    pcall(function() edge = api.engine.system.streetSystem.getEdgeForEdgeObject(id) end)
    if type(edge) == "number" then
      local p0, p1, c = edge_ends(api, edge)
      if p0 and p1 and c then
        local idx = nil
        pcall(function()
          local objs = c.objects
          for i = 1, #objs do
            if objs[i][1] == id then idx = i end
          end
        end)
        if idx then return { id = id, k = "eo", p0 = p0, p1 = p1, i = idx } end
      end
    end
  end
  return nil
end

local function fmt_pos(p)
  if type(p) ~= "table" then return "?" end
  return string.format("%.1f,%.1f,%.1f", p.x or 0, p.y or 0, p.z or 0)
end

local function fmt_desc(d)
  if d.k == "node" then return string.format("%d node@%s", d.id, fmt_pos(d.p)) end
  if d.k == "edge" then return string.format("%d edge@%s>%s", d.id, fmt_pos(d.p0), fmt_pos(d.p1)) end
  if d.k == "eo" then return string.format("%d eo#%s@%s>%s", d.id, tostring(d.i), fmt_pos(d.p0), fmt_pos(d.p1)) end
  return string.format("%d con %s@%s", d.id, tostring(d.f), fmt_pos(d.p))
end

--- Descriptors of every existing entity referenced by the normalized command values.
--- Returns descs (array sorted by id), stats { refs, node, edge, eo, con, undescribed = {ids}, line }.
function M.collect(norm, api)
  local seen, order, kinds, paths = {}, {}, {}, {}
  M.walk(norm, function(kind, id, path)
    if not seen[id] then
      seen[id] = true
      kinds[id] = kind
      paths[id] = path
      order[#order + 1] = id
    end
  end)
  table.sort(order)
  local stats = { refs = #order, node = 0, edge = 0, eo = 0, con = 0, undescribed = {} }
  local descs = {}
  if type(api) ~= "table" or type(api.engine) ~= "table" then
    for _, id in ipairs(order) do stats.undescribed[#stats.undescribed + 1] = id end
    stats.line = "refs describe: n=" .. #order .. " no engine api"
    return descs, stats
  end
  for _, id in ipairs(order) do
    if #descs >= M.MAX_REFS then
      stats.undescribed[#stats.undescribed + 1] = id
    else
      local d = describe(api, kinds[id], id)
      if d then
        descs[#descs + 1] = d
        stats[d.k] = stats[d.k] + 1
      else
        stats.undescribed[#stats.undescribed + 1] = id
      end
    end
  end
  local shown = {}
  for i = 1, #descs do
    if i > 12 then shown[#shown + 1] = "..." break end
    -- the first slot in which the id was seen (e.g. edgesAdd[3].node0), to tell a street's
    -- reference from a construction's in the logs
    shown[#shown + 1] = fmt_desc(descs[i]) .. " via " .. tostring(paths[descs[i].id])
  end
  local und = {}
  for i = 1, #stats.undescribed do
    if i > 12 then und[#und + 1] = "..." break end
    local uid = stats.undescribed[i]
    und[#und + 1] = tostring(uid) .. ":" .. tostring(kinds[uid]) .. "@" .. tostring(paths[uid])
  end
  stats.line = string.format("refs describe: n=%d node=%d edge=%d eo=%d con=%d undescribed=%d [%s] undescribed_ids[%s]",
    #order, stats.node, stats.edge, stats.eo, stats.con, #stats.undescribed, table.concat(shown, "; "), table.concat(und, ","))
  return descs, stats
end

-- ---------------------------------------------------------------------------- receiver: resolve

local function valid_pos(p)
  return type(p) == "table" and type(p.x) == "number" and type(p.y) == "number" and
    (p.z == nil or type(p.z) == "number") and p.x == p.x and p.y == p.y
end

--- Checks the shape of descriptors that arrived from the other instance. Returns array or nil, error.
function M.validate(descs)
  if type(descs) ~= "table" then return nil, "mf3refs is not a list" end
  if #descs > M.MAX_REFS then return nil, "mf3refs exceeds " .. M.MAX_REFS end
  for i = 1, #descs do
    local d = descs[i]
    if type(d) ~= "table" or type(d.id) ~= "number" or d.id <= 0 or d.id ~= math_floor(d.id) or not KINDS[d.k] then
      return nil, "mf3refs[" .. i .. "]: bad id or kind"
    end
    if d.k == "node" or d.k == "con" then
      if not valid_pos(d.p) then return nil, "mf3refs[" .. i .. "]: bad position" end
      if d.k == "con" and type(d.f) ~= "string" then return nil, "mf3refs[" .. i .. "]: bad file" end
    else
      if not valid_pos(d.p0) or not valid_pos(d.p1) then return nil, "mf3refs[" .. i .. "]: bad end positions" end
      if d.k == "eo" and (type(d.i) ~= "number" or d.i < 1) then return nil, "mf3refs[" .. i .. "]: bad index" end
    end
  end
  return descs
end

local function new_pass(api)
  return { api = api, grid = nil, map = nil, cons = nil }
end

local function street_map(api)
  local ok, m = pcall(function() return api.engine.system.streetSystem.getNode2SegmentMap() end)
  if ok and m ~= nil then return m end
  return nil
end

local function node_grid(pass)
  if pass.grid == nil then
    local grid = {}
    local map = street_map(pass.api)
    pass.map = map
    if map ~= nil then
      pcall(function()
        for n, _ in pairs(map) do
          local p = node_pos(pass.api, n)
          if p then
            local key = math_floor(p.x) .. ":" .. math_floor(p.y)
            local cell = grid[key]
            if not cell then cell = {}; grid[key] = cell end
            cell[#cell + 1] = { n = n, p = p }
          end
        end
      end)
    end
    pass.grid = grid
  end
  return pass.grid
end

local function nodes_near(pass, p)
  local grid = node_grid(pass)
  local out = {}
  local cx, cy = math_floor(p.x), math_floor(p.y)
  for dx = -1, 1 do
    for dy = -1, 1 do
      for _, it in ipairs(grid[(cx + dx) .. ":" .. (cy + dy)] or {}) do
        local d = dist(it.p, p)
        if d < M.NEAR_TOL then out[#out + 1] = { n = it.n, d = d } end
      end
    end
  end
  return out
end

local function best_of(cands)
  local best, bd = nil, math_huge
  for _, c in ipairs(cands) do
    if c.d < bd or (c.d == bd and best ~= nil and c.n < best) then best, bd = c.n, c.d end
  end
  return best
end

local function resolve_node(pass, d)
  if dist(node_pos(pass.api, d.id), d.p) < M.POS_TOL then return d.id end
  return best_of(nodes_near(pass, d.p))
end

local function edge_score(api, e, d)
  local a, b = edge_ends(api, e)
  if not a or not b then return nil end
  return math.min(math.max(dist(a, d.p0), dist(b, d.p1)), math.max(dist(a, d.p1), dist(b, d.p0)))
end

local function resolve_edge(pass, d)
  local s = edge_score(pass.api, d.id, d)
  if s and s < M.POS_TOL then return d.id end
  local near = nodes_near(pass, d.p0)
  local map = pass.map
  local best, bd, seen = nil, math_huge, {}
  if map ~= nil then
    for _, it in ipairs(near) do
      local segs, n = nil, 0
      pcall(function() segs = map[it.n]; n = #segs end)
      for i = 1, n do
        local x = segs[i]
        if type(x) == "number" and not seen[x] then
          seen[x] = true
          local sc = edge_score(pass.api, x, d)
          if sc and sc < M.NEAR_TOL and (sc < bd or (sc == bd and best ~= nil and x < best)) then best, bd = x, sc end
        end
      end
    end
  end
  return best
end

local function constructions(pass)
  if pass.cons == nil then
    local r = {}
    local api = pass.api
    local ct = comp_type(api, "CONSTRUCTION")
    local ok = pcall(function() api.engine.forEachEntityWithComponent(function(e) r[#r + 1] = e end, ct) end)
    if not ok then
      r = {}
      local ok2, list = pcall(function() return api.engine.getEntitiesWithComponent(ct) end)
      if ok2 and list then pcall(function() for i = 1, #list do r[#r + 1] = list[i] end end) end
    end
    pass.cons = r
  end
  return pass.cons
end

local function resolve_con(pass, d, avoid)
  local c = comp(pass.api, d.id, "CONSTRUCTION")
  if c then
    local okf, f = pcall(function() return c.fileName end)
    if okf and f == d.f and dist(mat_pos(c.transf), d.p) < M.NEAR_TOL and not (avoid and avoid[d.id]) then return d.id end
  end
  local best, bd = nil, math_huge
  for _, e in ipairs(constructions(pass)) do
    if not (avoid and avoid[e]) then
      local cx = comp(pass.api, e, "CONSTRUCTION")
      if cx then
        local okf, f = pcall(function() return cx.fileName end)
        if okf and f == d.f then
          local dd = dist(mat_pos(cx.transf), d.p)
          if dd < bd then best, bd = e, dd end
        end
      end
    end
  end
  if best and bd < M.CON_TOL then return best end
  return nil
end

local function resolve_eo(pass, d)
  local edge = resolve_edge(pass, d)
  if not edge then return nil end
  local c = comp(pass.api, edge, "BASE_EDGE")
  if not c then return nil end
  local id = nil
  pcall(function() id = c.objects[d.i][1] end)
  if type(id) == "number" then return id end
  return nil
end

--- Resolves one descriptor in the local world. Returns the local id or nil.
function M.resolve(pass, d, avoid)
  if d.k == "node" then return resolve_node(pass, d) end
  if d.k == "edge" then return resolve_edge(pass, d) end
  if d.k == "con" then return resolve_con(pass, d, avoid) end
  if d.k == "eo" then return resolve_eo(pass, d) end
  return nil
end

--- Rewrites the ids of the normalized command values with the local ids the descriptors resolve to.
--- Ids without a descriptor, and descriptors that resolve to nothing, keep their id (reported).
--- Returns stats { refs, same, moved, missing, unlisted, map = {host id -> local id}, line }.
function M.apply(norm, descs, api, opts)
  -- missing_ids: sender id -> kind of every descriptor that resolved to nothing; collisions: one line per local
  -- id that two different sender ids of the same kind resolved to (both are read by M.guard, D-156)
  local stats = { refs = 0, same = 0, moved = 0, missing = 0, unlisted = 0, map = {}, missing_ids = {}, collisions = {} }
  local taken = {}
  local by_id = {}
  for _, d in ipairs(descs or {}) do by_id[d.id] = d end
  local pass = new_pass(api)
  local avoid = {}
  local resolved, moved_lines, missing_lines = {}, {}, {}
  M.walk(norm, function(kind, id)
    local r = resolved[id]
    if r == nil then
      local d = by_id[id]
      if d == nil then
        stats.unlisted = stats.unlisted + 1
        resolved[id] = false
        return nil
      end
      local okr, local_id = pcall(M.resolve, pass, d, kind == "con" and avoid or nil)
      if okr and type(local_id) == "number" then
        resolved[id] = local_id
        stats.refs = stats.refs + 1
        if local_id == id then
          stats.same = stats.same + 1
        else
          stats.moved = stats.moved + 1
          stats.map[id] = local_id
          if #moved_lines < 12 then moved_lines[#moved_lines + 1] = fmt_desc(d) .. " -> " .. local_id end
        end
        if kind == "con" then avoid[local_id] = true end
        local tk = d.k .. ":" .. local_id
        if taken[tk] ~= nil and taken[tk] ~= id then
          stats.collisions[#stats.collisions + 1] = string.format("%s %d+%d->%d", d.k, taken[tk], id, local_id)
        else
          taken[tk] = id
        end
      else
        resolved[id] = false
        stats.refs = stats.refs + 1
        stats.missing = stats.missing + 1
        stats.missing_ids[id] = d.k
        if #missing_lines < 12 then missing_lines[#missing_lines + 1] = fmt_desc(d) end
      end
      r = resolved[id]
    end
    if r == false then return nil end
    return r
  end)
  stats.line = string.format("refs resolve: n=%d same=%d moved=%d missing=%d unlisted=%d collisions=%d moved[%s] missing[%s] collide[%s]",
    stats.refs, stats.same, stats.moved, stats.missing, stats.unlisted, #stats.collisions,
    table.concat(moved_lines, "; "), table.concat(missing_lines, "; "), table.concat(stats.collisions, "; ", 1, math.min(#stats.collisions, 12)))
  return stats
end

-- ---------------------------------------------------------------------------- receiver: guard

-- true / false when the local engine can say whether entity `id` carries component `name`; nil when it cannot
-- (no `entityExists`, no `getComponent`, component type unknown: a mock or another engine build), so the check
-- is skipped instead of refusing a build on a guess.
local function has_comp(api, id, name)
  local engine = type(api) == "table" and api.engine or nil
  if type(engine) ~= "table" then return nil end
  local okt, ct = pcall(function() return api.type.ComponentType[name] end)
  if not okt or ct == nil then return nil end
  local okx, exists = pcall(function() return engine.entityExists(id) end)
  if not okx then return nil end
  if not exists then return false end
  local okc, c = pcall(function() return engine.getComponent(id, ct) end)
  if not okc then return nil end
  return c ~= nil
end

local function eo_exists(api, id)
  local edge = nil
  local ok = pcall(function() edge = api.engine.system.streetSystem.getEdgeForEdgeObject(id) end)
  if not ok then return nil end
  if edge == nil then return false end
  if type(edge) ~= "number" then return nil end
  return edge > 0
end

--- Checks the translated values against the local world before they reach the engine (D-156). This is the only
--- existence check of a replayed build (the former second one, `proposal.missing_removals` of PR 131, was dropped
--- when the two PRs were merged). The engine does not check a removal itself: a removal that does not match an
--- entity or a component of this world ends in the engine assertion `it != components.end()` of
--- `PostRemoveComponent` (`Engine.cpp:693`), which killed the host of the 2026-12-13 large-save run on the replay of a
--- track edit built on the join [GRA]. [STAT, `docs/re_notes/build_script_form_40444.md` §2.2] the lists that reach
--- that assertion are `nodeConfigsToRemove` (a node without `BASE_NODE_CONFIG`) and the removal lists; a refused build
--- costs a divergence that a resync repairs, a crash costs the session.
--- Refuses (hard problems) when:
---   * a removal list (nodes, edges, edge objects, constructions, node configurations) names an id twice, an id below
---     1, or (nodes, edges, edge objects, constructions) an id that does not carry the component the removal takes
---     away here;
---   * a descriptor that resolved to nothing here is used where it can reach the engine: in a removal list or as an
---     end of an added segment;
---   * an added segment ends at an existing node that is absent here or is removed by the same proposal.
--- Only reported (soft, `note[...]` in the line, never a refusal): an unresolved descriptor or a translation
--- collision at another position (`M.apply` keeps the id there), a node configuration to remove that this world does
--- not have (the replay drops it, `apply_node_config_guard`), one that belongs to a node the same proposal removes
--- (the replay drops it), a removed node that keeps a segment (the engine's `ValidateProposal` throws a recoverable
--- error for a script proposal). On the schema path (`rstats == nil`) the removal ids are the sender's raw ids, so a
--- component that exists proves only that some such entity exists here; the line says `identity=unverified`.
--- `rstats` is the result of M.apply (nil when the payload carried no descriptors). Checks the engine cannot
--- answer are skipped. Returns ok (boolean), line (one diagnostic line), info { checked, skipped, problems, notes }.
function M.guard(norm, api, rstats)
  local p = type(norm) == "table" and norm.proposal or nil
  if type(p) ~= "table" then
    return true, "refs guard: ok (no proposal)", { checked = 0, skipped = 0, problems = 0, notes = 0 }
  end
  local problems, notes, checked, skipped = {}, {}, 0, 0
  local function bad(s) if #problems < 12 then problems[#problems + 1] = s end end
  local function note(s) if #notes < 12 then notes[#notes + 1] = s end end

  local st = type(p.streetProposal) == "table" and p.streetProposal or {}
  -- ids that reach the engine as a removal or as an end of an added segment (the unresolved ones among them refuse)
  local engine_ids = {}
  local function removal(list, what, check, soft_absent)
    local seen = {}
    for _, id in ipairs(type(list) == "table" and list or {}) do
      if type(id) ~= "number" or id < 1 or id ~= math_floor(id) then
        bad(what .. " bad id " .. tostring(id))
      elseif seen[id] then
        bad(what .. " twice " .. id)
      else
        seen[id] = true
        engine_ids[id] = true
        local here = check(id)
        if here == nil then
          skipped = skipped + 1
        else
          checked = checked + 1
          if not here then
            if soft_absent then note(what .. " absent " .. id) else bad(what .. " absent " .. id) end
          end
        end
      end
    end
    return seen
  end
  local rm_nodes = removal(st.nodesToRemove, "rmNode", function(id) return has_comp(api, id, "BASE_NODE") end)
  local rm_edges = removal(st.edgesToRemove, "rmEdge", function(id) return has_comp(api, id, "BASE_EDGE") end)
  removal(st.edgeObjectsToRemove, "rmEo", function(id) return eo_exists(api, id) end)
  removal(p.constructionsToRemove, "rmCon", function(id) return has_comp(api, id, "CONSTRUCTION") end)
  -- a node configuration to remove must exist here (`PostRemoveComponent<BaseNodeConfig>` asserts otherwise); the
  -- replay drops the entries this world does not have, so an absent one is only reported
  local rm_cfgs = removal(st.nodeConfigsToRemove, "rmCfg", function(id) return has_comp(api, id, "BASE_NODE_CONFIG") end,
    true)
  for id in pairs(rm_cfgs) do
    if rm_nodes[id] then note("rmCfg " .. id .. " of a removed node") end
  end

  for i, e in ipairs(st.edgesToAdd or {}) do
    local c = type(e) == "table" and e.comp or nil
    if type(c) == "table" then
      for _, key in ipairs({ "node0", "node1" }) do
        local n = c[key]
        if type(n) == "number" and n > 0 then
          engine_ids[n] = true
          if rm_nodes[n] then
            bad("edgeAdd#" .. i .. "." .. key .. " " .. n .. " is removed")
          else
            local here = has_comp(api, n, "BASE_NODE")
            if here == false then bad("edgeAdd#" .. i .. "." .. key .. " absent " .. n) end
          end
        end
      end
    end
  end

  if type(rstats) == "table" then
    local ids = {}
    for id in pairs(rstats.missing_ids or {}) do ids[#ids + 1] = id end
    table.sort(ids)
    for _, id in ipairs(ids) do
      local what = "unresolved " .. tostring(rstats.missing_ids[id]) .. " " .. id
      if engine_ids[id] then bad(what) else note(what) end
    end
    for _, c in ipairs(rstats.collisions or {}) do note("collision " .. c) end
  end

  -- a removed node keeps no segment that stays (the tool of the building instance removed them together); a
  -- segment that the proposal replaces or that a removed construction owns is not in `edgesToRemove`, so this is only
  -- reported
  if next(rm_nodes) ~= nil then
    local map = street_map(api)
    if map ~= nil then
      for n in pairs(rm_nodes) do
        local segs = nil
        pcall(function() segs = map[n] end)
        local okn, cnt = pcall(function() return segs ~= nil and #segs or 0 end)
        if okn then
          for i = 1, cnt do
            local e = nil
            pcall(function() e = segs[i] end)
            if type(e) == "number" and not rm_edges[e] then note("rmNode " .. n .. " keeps edge " .. e) end
          end
        end
      end
    end
  end

  local unverified = rstats == nil and (next(rm_nodes) ~= nil or next(rm_edges) ~= nil or next(rm_cfgs) ~= nil)
  local info = { checked = checked, skipped = skipped, problems = #problems, notes = #notes }
  local tail = (#notes > 0 and (" note[" .. table.concat(notes, "; ") .. "]") or "")
    .. (unverified and " identity=unverified" or "")
  if #problems > 0 then
    return false, "refs guard: refused problems=" .. #problems .. " [" .. table.concat(problems, "; ") .. "]" .. tail, info
  end
  return true, string.format("refs guard: ok checked=%d skipped=%d", checked, skipped) .. tail, info
end

--- Splits a long diagnostic text into lines of at most `width` characters, each prefixed with
--- `prefix [k/n]: `. The bridge log cuts lines at about 256 characters and glues the next line to the cut.
function M.chunks(prefix, text, width)
  width = width or 160
  text = tostring(text)
  local out = {}
  local n = math.max(1, math.ceil(#text / width))
  for k = 1, n do
    out[k] = prefix .. " [" .. k .. "/" .. n .. "]: " .. text:sub((k - 1) * width + 1, k * width)
  end
  return out
end

-- Short, bounded rendering of a plain value for the diagnostic log.
local function brief(v, depth, budget)
  local tv = type(v)
  if tv == "number" then
    if v == math_floor(v) and v > -1e15 and v < 1e15 then return string.format("%d", v) end
    return string.format("%.2f", v)
  end
  if tv ~= "table" then return tostring(v) end
  if depth <= 0 or budget.n <= 0 then return "{..}" end
  local out, n = {}, 0
  local keys = {}
  for k in pairs(v) do keys[#keys + 1] = k end
  table.sort(keys, function(a, b)
    if type(a) == type(b) then return a < b end
    return type(a) == "number"
  end)
  for _, k in ipairs(keys) do
    n = n + 1
    if n > 6 then out[#out + 1] = ".." break end
    budget.n = budget.n - 1
    local key = type(k) == "number" and ("[" .. k .. "]") or tostring(k)
    out[#out + 1] = key .. "=" .. brief(v[k], depth - 1, budget)
  end
  return "{" .. table.concat(out, ",") .. "}"
end

local ROOT_HANDLED = { toAdd = true, toRemove = true, constructionsToAdd = true, constructionsToRemove = true,
  old2new = true, old2newByRank = true, proposal = true, streetProposal = true }
local ST_HANDLED = { addedNodes = true, nodesToAdd = true, addedSegments = true, edgesToAdd = true,
  removedNodes = true, nodesToRemove = true, removedSegments = true, edgesToRemove = true,
  edgeObjectsToAdd = true, edgeObjectsToRemove = true, nodeConfigsToAdd = true, nodeConfigsToRemove = true,
  new2oldSegments = true, old2newSegments = true, new2oldNodes = true, old2newNodes = true, frozenNodes = true }

local function extra_fields(t, handled)
  local out = {}
  if type(t) ~= "table" then return out end
  local names = {}
  for k in pairs(t) do if type(k) == "string" and not handled[k] then names[#names + 1] = k end end
  table.sort(names)
  for _, k in ipairs(names) do
    local v = t[k]
    local size = ""
    if type(v) == "table" then
      local n = 0
      for _ in pairs(v) do n = n + 1 end
      size = "#" .. n
    end
    out[#out + 1] = k .. size .. "=" .. brief(v, 2, { n = 24 })
  end
  return out
end

--- Fields of the dumped (plain) proposal that the normalization does not carry: what the engine's
--- proposal holds beyond the replayed parts (`segmentTags`, `terrain`, `terrainAlignSkipEdges`,
--- `parcelsToRemove`, ...). One string for the diagnostic log, with sizes and a short sample.
function M.extras(plain)
  local p = type(plain) == "table" and plain.proposal or nil
  if type(p) ~= "table" then return "no proposal" end
  local root = extra_fields(p, ROOT_HANDLED)
  local st = p.streetProposal or p.proposal
  local sx = extra_fields(st, ST_HANDLED)
  return "extras root[" .. table.concat(root, "; ") .. "] st[" .. table.concat(sx, "; ") .. "]"
end

--- Compact listing of every id the normalized values use, grouped by place. For the diagnostic log
--- of both instances (compare the host list at capture with the join list before the factory call).
function M.id_summary(norm)
  local p = type(norm) == "table" and norm.proposal or nil
  if type(p) ~= "table" then return "no proposal" end
  local st = p.streetProposal
  if type(st) ~= "table" then return "no street proposal" end
  local function cap(t, f)
    local out = {}
    for i, v in ipairs(t or {}) do
      if i > 16 then out[#out + 1] = "..." break end
      out[#out + 1] = f(v)
    end
    return table.concat(out, ",")
  end
  local function idv(v) return tostring(type(v) == "table" and v.entity or v) end
  local function pairs_s(entries)
    return cap(entries, function(e)
      local vs = {}
      for _, x in ipairs(e.values or {}) do vs[#vs + 1] = tostring(x) end
      return tostring(e.key) .. ":" .. (e.value ~= nil and tostring(e.value) or ("{" .. table.concat(vs, "+") .. "}"))
    end)
  end
  -- distinct street resources of the added segments: a lookup of one of them is a candidate for the
  -- `map_util.h` assertion seen on the join for roads
  local res_seen, res = {}, {}
  for _, e in ipairs(st.edgesToAdd or {}) do
    local c = e.comp or {}
    local key = tostring(c.roadType) .. "|" .. tostring(c.roadTemplate) .. "|" .. tostring(c.roadStyle) .. "|" ..
      tostring(c.type) .. "|" .. tostring(c.typeIndex) .. "|lc" .. tostring(c.laneConfigs and #c.laneConfigs or "-")
    if not res_seen[key] and #res < 6 then
      res_seen[key] = true
      res[#res + 1] = key
    end
  end
  return string.format(
    "res[%s] ids nodes[%s] edges[%s] ends[%s] nc[%s] eoAdd[%s] rmN[%s] rmE[%s] rmNC[%s] frozen[%s] n2oS[%s] o2nS[%s] n2oN[%s] o2nN[%s] con[add=%d rm=%s]",
    table.concat(res, " ; "), cap(st.nodesToAdd, idv), cap(st.edgesToAdd, idv),
    cap(st.edgesToAdd, function(e) return tostring(e.comp and e.comp.node0) .. ">" .. tostring(e.comp and e.comp.node1) end),
    cap(st.nodeConfigsToAdd, idv), cap(st.edgeObjectsToAdd, function(e) return tostring(e.edgeEntity) end),
    cap(st.nodesToRemove, idv), cap(st.edgesToRemove, idv), cap(st.nodeConfigsToRemove, idv), cap(st.frozenNodes, idv),
    pairs_s(st.new2oldSegments), pairs_s(st.old2newSegments), pairs_s(st.new2oldNodes), pairs_s(st.old2newNodes),
    #(p.constructionsToAdd or {}), cap(p.constructionsToRemove, idv))
    .. " stFrozen[" .. cap(st.frozenNodes, idv) .. "] conFrozen[" .. cap(p.constructionsToAdd, function(c)
      return "sb=" .. tostring(c.segmentsBefore) .. "/fz=" .. table.concat(c.frozenNodes or {}, "+")
    end) .. "]"
end

return M
