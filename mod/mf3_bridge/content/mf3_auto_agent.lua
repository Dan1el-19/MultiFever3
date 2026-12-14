-- mf3_auto_agent: executes the build jobs of the in-game test automation (D-122) in the GUI script
-- state of mod/mf3_bridge. Clean-room, zero globals (AGENTS.md section 2.6). Off unless config.txt has
-- `auto_jobs=1` (the bridge answers `cmd.auto_enabled`); with it off the module asks once and stays idle.
--
-- Why here: the test driver (tools/auto/driver, `--script` state) can load a save and quit the game, but
-- it is not known to see the build API. The GUI state is where the player's builds run and where the
-- replays of the other player are executed, so everything a build needs is known to work here.
-- The driver queues one text line per job through the bridge mailbox (`cmd.auto_put_job`), the agent
-- takes it (`native.auto_take_job`), runs it and answers with one result line (`native.auto_put_result`).
--
-- Job line:    <id> <op> key=value key=value ...        (values without spaces; lists as a,b,c)
-- Result line: id=<id> op=<op> status=<ok|fail|unsupported> key=value ...
--
-- A build is made like the game's own tool makes it, so that the whole capture path is exercised:
--   proposal (native, rebuilt from a plain table by mf3_codec.proposal, or the engine's own removal
--   proposal) -> mf3_build_capture `builder.proposalPrepareForApply` (reflection / schema, stage) ->
--   api.cmd.sendCommand (CommandList::Add takes the stage and ships it to the other player) ->
--   `builder.proposalApply`. The engine's verdict comes back in the command's callback.
--   A station (D-125) is the engine's own conversion of the construction (a dry run), placed in line beyond
--   the end of a track site and joined to it by a stretch of track, in the form the game's station tool sends.
--
-- Everything the agent asks of the game is unverified on build 40444 except what the rest of the mod
-- already uses (getComponent, getNode2SegmentMap, the build command factory); each such call is under
-- pcall and a missing piece makes the job `unsupported` with the reason, never an exception.

local M = {}

local pcall = pcall
local tostring = tostring
local tonumber = tonumber
local type = type
local pairs = pairs
local ipairs = ipairs
local select = select
local floor = math.floor
local sqrt = math.sqrt
local cos = math.cos
local sin = math.sin
local pi = math.pi
local fmt = string.format

local ROAD_TEMPLATE = "::/infrastructure/street/country/country_new_small.street_template"
local TRACK_TEMPLATE = "::/infrastructure/track/standard/standard.street_template" -- [GRA] 2026-12-11: the game's own name
local TOOL = "mf3_auto"
local CALLBACK_TIMEOUT_S = 30
local RAISE_LIMIT = 1 -- raised dry runs (engine assertions) per kind before the agent stops trying: each one stalls
                      -- the game for seconds and the join can lose the host (second run, 2026-12-10)
-- jobs that only read the world: asked again after the agent was reloaded (D-133); the others are not repeated
local RESUMABLE = { caps = true, scan = true, probe = true, wait_edge = true }
local PUMPS_PER_SECOND = 30 -- clock fallback when os.clock is frozen (reseed=1)
-- Least distance in metres between a planned build and the centre line of any existing street or track. A
-- scripted proposal adds a free-standing edge: it does not split a street it crosses into a junction as the
-- game's tool does, and a new node on an existing one collides ([GRA] 2026-12-11, fourth run: no planned
-- candidate near the town centre was free of a message).
local STREET_CLEARANCE = 18
local LAND_MIN_HEIGHT = 0.5 -- [HYPOTHESIS] terrain below this is water: the engine refuses a road there ("place on land")
local STREET_CLEARANCE_THROUGH = 12 -- a road through town buildings: those stand next to streets

local function safe_get(obj, key)
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

-- The engine functions of build 40444 are callable tables: only test for presence, call under pcall.
local function call(fn, ...)
  if fn == nil then return false, "absent" end
  return pcall(fn, ...)
end

local function resolve(root, path)
  local node = root
  for key in tostring(path):gmatch("[^.]+") do
    if node == nil then return nil end
    node = safe_get(node, key)
  end
  return node
end

local function num(v, default)
  local n = tonumber(v)
  if n == nil then return default end
  return n
end

local function short(v)
  local s = tostring(v):gsub("%s+", "_")
  if #s > 120 then s = s:sub(1, 117) .. "..." end
  return s
end

local function vec_str(p)
  if p == nil then return "-" end
  return fmt("%.0f,%.0f,%.0f", p.x or 0, p.y or 0, p.z or 0)
end

local function parse_vec(text)
  if type(text) ~= "string" then return nil end
  local x, y, z = text:match("^(-?[%d%.]+),(-?[%d%.]+),?(-?[%d%.]*)$")
  if x == nil then return nil end
  return { x = tonumber(x), y = tonumber(y), z = tonumber(z) or 0 }
end

local function dist2d(a, b)
  local dx, dy = a.x - b.x, a.y - b.y
  return sqrt(dx * dx + dy * dy)
end

-- Distance of point p from the segment a-b in the ground plane.
local function dist_to_segment(p, a, b)
  local abx, aby = b.x - a.x, b.y - a.y
  local len2 = abx * abx + aby * aby
  if len2 < 1e-9 then return dist2d(p, a) end
  local t = ((p.x - a.x) * abx + (p.y - a.y) * aby) / len2
  if t < 0 then t = 0 elseif t > 1 then t = 1 end
  return dist2d(p, { x = a.x + t * abx, y = a.y + t * aby })
end

local function cross(o, a, b)
  return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x)
end

--- Distance between the segments a-b and c-d in the ground plane (0 when they cross).
function M.segment_distance(a, b, c, d)
  local d1, d2 = cross(c, d, a), cross(c, d, b)
  local d3, d4 = cross(a, b, c), cross(a, b, d)
  if ((d1 > 0 and d2 < 0) or (d1 < 0 and d2 > 0)) and ((d3 > 0 and d4 < 0) or (d3 < 0 and d4 > 0)) then
    return 0
  end
  return math.min(dist_to_segment(a, c, d), dist_to_segment(b, c, d), dist_to_segment(c, a, b),
    dist_to_segment(d, a, b))
end

function M.parse_job(text)
  if type(text) ~= "string" or text == "" then return nil, "empty" end
  local id, op, rest = text:match("^(%S+)%s+(%S+)%s*(.*)$")
  if id == nil then return nil, "bad_job" end
  local args = {}
  for k, v in rest:gmatch("([%w_]+)=(%S*)") do args[k] = v end
  return { id = id, op = op, args = args, text = text }
end

--- Pure geometry of a straight build (testable without a game): the normalized proposal that
--- mf3_codec.proposal rebuilds into a native SimpleProposal. `existing` = entity id of an existing
--- node at `a` (the segment then starts there and only the end node is added).
function M.straight_data(kind, a, b, existing, template, opts)
  opts = opts or {}
  local track = kind == "track"
  local tangent = { x = b.x - a.x, y = b.y - a.y, z = b.z - a.z }
  local nodes = {}
  if existing == nil then
    nodes[#nodes + 1] = { entity = -1, comp = { position = a, doubleSlipSwitch = false, trafficLightPreference = 0 } }
  end
  nodes[#nodes + 1] = { entity = -2, comp = { position = b, doubleSlipSwitch = false, trafficLightPreference = 0 } }
  local lanes = {}
  if type(opts.lane_list) == "table" and #opts.lane_list > 0 then
    -- the lanes of an existing edge of that kind (read from the game, not guessed)
    for i, l in ipairs(opts.lane_list) do lanes[i] = l end
  elseif track and opts.lanes == "track" then
    -- last resort, a guess (not read from the game): one lane for trains
    lanes = { { speed = 100, width = 5, height = 0.3, forward = true, offset = 0,
      transportModes = { TRAIN = true, ELECTRIC_TRAIN = true } } }
  elseif not track and opts.lanes ~= "none" then
    lanes = {
      { speed = 50, width = 4, height = 0.3, forward = false, transportModes = { PERSON = true }, offset = -6 },
      { speed = 50, width = 4, height = 0.3, forward = false,
        transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = -2 },
      { speed = 50, width = 4, height = 0.3, forward = true,
        transportModes = { CARGO = true, CAR = true, BUS = true, TRUCK = true }, offset = 2 },
      { speed = 50, width = 4, height = 0.3, forward = true, transportModes = { PERSON = true }, offset = 6 },
    }
  end
  return {
    proposal = {
      streetProposal = {
        nodesToAdd = nodes,
        edgesToAdd = {
          {
            entity = -3,
            type = track and 1 or 0,
            comp = {
              node0 = existing or -1, node1 = -2,
              tangent0 = tangent, tangent1 = tangent,
              type = 0, typeIndex = -1,
              roadType = track and 0 or 1,
              roadTemplate = template or (track and TRACK_TEMPLATE or ROAD_TEMPLATE),
              roadStyle = opts.style or "",
              roadDevelopmentLocked = false,
              objects = {},
              position0 = a, position1 = b,
              distance = math.sqrt(tangent.x * tangent.x + tangent.y * tangent.y + tangent.z * tangent.z),
              laneConfigs = lanes,
            },
            precedenceNode0 = -1,
            precedenceNode1 = -1,
            -- the player's entity, as in a captured segment (-1 = none)
            playerOwned = tonumber(opts.player) or -1,
          },
        },
      },
    },
    context = nil,
    ignoreErrors = false,
    playerInitiated = true,
  }
end

-- ------------------------------------------------------------------ station geometry (pure, D-125)

-- Row-major 4x4 of a rotation about z by `theta` and a translation to `p`, in the order the game's
-- construction scripts write a `transf` (the translation in elements 13..15).
function M.station_transf(theta, p)
  local c, s = cos(theta), sin(theta)
  return { c, s, 0, 0, -s, c, 0, 0, 0, 0, 1, 0, p.x, p.y, p.z or 0, 1 }
end

--- The scripted station's price from two dry runs of `makeProposalData` on `SimpleProposal`s (D-153): the
--- construction alone at its placement (`con`) and the stretch of track from the track's end node to the
--- station's free end (`str`); each is the table of `engine_check` or nil. The build itself is a native
--- `Proposal`, which `makeProposalData` refuses ([GRA] 2026-12-12, D-143), so its price is the sum of its two
--- script parts [HYPOTHESIS: the engine prices the tool form as the sum; the in-game log compares the sum with
--- the engine's figure after the build]. A part that is missing, critical or unpriced gives no price (nil, why):
--- a wrong figure would book a wrong correction on the replaying game.
function M.station_price(con, str)
  for _, part in ipairs({ { "con", con }, { "str", str } }) do
    local name, chk = part[1], part[2]
    if type(chk) ~= "table" then return nil, name .. "_" .. tostring(chk == nil and "missing" or chk) end
    if chk.critical then return nil, name .. "_critical" end
    local c = chk.costs
    if type(c) ~= "number" or c ~= c or c == math.huge or c == -math.huge then return nil, name .. "_no_costs" end
  end
  return con.costs + str.costs
end

local function list_len(v)
  if v == nil then return 0 end
  local ok, n = pcall(function() return #v end)
  if ok and type(n) == "number" then return n end
  return 0
end

local function list_at(v, i)
  local ok, x = pcall(function() return v[i] end)
  if ok then return x end
  return nil
end

local function vec_of(p)
  if p == nil then return nil end
  local x = tonumber(safe_get(p, "x")) or tonumber(list_at(p, 1))
  local y = tonumber(safe_get(p, "y")) or tonumber(list_at(p, 2))
  local z = tonumber(safe_get(p, "z")) or tonumber(list_at(p, 3))
  if x == nil or y == nil then return nil end
  return { x = x, y = y, z = z or 0 }
end

--- The street part of an engine conversion of a construction (`ProposalData.proposal`, a native
--- `Proposal`): its added nodes (id, position, 0-based index) and segments (id, end nodes). Field names
--- are those of the native proposals the codec already builds (`proposal.addedNodes/addedSegments`,
--- `toAdd`); unverified as a result of `makeProposalData` on build 40444. Returns the table or nil, why.
function M.read_conversion(conv, kept_sp, kept_ta)
  if conv == nil then return nil, "no_conversion" end
  local sp = kept_sp or safe_get(conv, "proposal")
  if sp == nil then return nil, "no_street_part" end
  local raw_nodes = safe_get(sp, "addedNodes") or safe_get(sp, "nodesToAdd")
  local raw_segs = safe_get(sp, "addedSegments") or safe_get(sp, "edgesToAdd")
  -- `dropped` holds the ids of nodes that repeat the position of an earlier node: the conversion of a command
  -- with the construction twice (D-140) carries its street part twice, and the engine refuses a proposal with
  -- two base nodes at one position ([GRA] 2026-12-12, `03c2da2`). Those nodes and the segments at them are left
  -- out, so the first copy stays; `idx0` counts the kept nodes, which is the first copy's own order.
  local out = { nodes = {}, segs = {}, by_id = {}, cons = list_len(kept_ta or safe_get(conv, "toAdd")), dropped = {},
    dup_nodes = 0, dup_segs = 0, dropped_segs = {}, seg_kept = {} }
  local seen_pos = {}
  for i = 1, list_len(raw_nodes) do
    local n = list_at(raw_nodes, i)
    local id = tonumber(safe_get(n, "entity"))
    local pos = vec_of(safe_get(safe_get(n, "comp") or n, "position"))
    if id ~= nil and pos ~= nil then
      local key = string.format("%.2f,%.2f,%.2f", pos.x, pos.y, pos.z or 0)
      if seen_pos[key] then
        out.dropped[id] = true
        out.dup_nodes = out.dup_nodes + 1
      else
        seen_pos[key] = true
        local rec = { id = id, pos = pos, idx0 = #out.nodes, degree = 0 }
        out.nodes[#out.nodes + 1] = rec
        out.by_id[id] = rec
      end
    end
  end
  for i = 1, list_len(raw_segs) do
    local sg = list_at(raw_segs, i)
    local comp = safe_get(sg, "comp") or sg
    local id = tonumber(safe_get(sg, "entity"))
    local n0, n1 = tonumber(safe_get(comp, "node0")), tonumber(safe_get(comp, "node1"))
    -- position i of the raw list, kept or not: per-segment lists of the conversion (the tags) follow that order
    out.seg_kept[i] = not (n0 ~= nil and n1 ~= nil and (out.dropped[n0] or out.dropped[n1])) and true or false
    if id ~= nil and n0 ~= nil and n1 ~= nil and (out.dropped[n0] or out.dropped[n1]) then
      out.dup_segs = out.dup_segs + 1
      out.dropped_segs[id] = true
    elseif id ~= nil and n0 ~= nil and n1 ~= nil then
      out.segs[#out.segs + 1] = { id = id, n0 = n0, n1 = n1 }
      if out.by_id[n0] then out.by_id[n0].degree = out.by_id[n0].degree + 1 end
      if out.by_id[n1] then out.by_id[n1].degree = out.by_id[n1].degree + 1 end
    end
  end
  if #out.nodes == 0 then return nil, "no_station_nodes" end
  return out
end

--- Where the station's track ends relative to the track end `b`, heading `d` (unit, ground plane):
--- the free end (a node of one segment of the station) nearest to `b`, its distance along `d` (`lon`)
--- and across it (`lat`), and how parallel the station's track at that end is to `d` (`par`, |cos|).
function M.station_fit(rd, b, d)
  local best, best_dist
  for _, n in ipairs(rd.nodes) do
    if n.degree == 1 or #rd.segs == 0 then
      local dd = dist2d(n.pos, b)
      if best_dist == nil or dd < best_dist then best, best_dist = n, dd end
    end
  end
  if best == nil then return nil, "no_free_end" end
  local vx, vy = best.pos.x - b.x, best.pos.y - b.y
  local fit = { node = best, lon = vx * d.x + vy * d.y, lat = d.x * vy - d.y * vx, par = 0 }
  for _, sg in ipairs(rd.segs) do
    if sg.n0 == best.id or sg.n1 == best.id then
      local other = rd.by_id[sg.n0 == best.id and sg.n1 or sg.n0]
      if other then
        local ux, uy = other.pos.x - best.pos.x, other.pos.y - best.pos.y
        local l = sqrt(ux * ux + uy * uy)
        if l > 1e-6 then fit.par = math.abs((ux * d.x + uy * d.y) / l) end
      end
      break
    end
  end
  return fit
end

function M.new(deps)
  assert(type(deps) == "table", "mf3_auto_agent.new needs deps")
  local native = assert(deps.native, "no deps.native")
  local codec = deps.codec
  local proposal = deps.proposal
  local capture = deps.capture
  local sums = deps.world_sums_mod
  local get_api = deps.get_api or function() return nil end
  local diag = deps.diag or function() end
  local clock = deps.clock or os.clock

  local self = {
    enabled = nil,       -- nil = not asked yet / unavailable, true / false = the bridge's answer
    jobs_done = 0,
    jobs_failed = 0,
    sites = {},
    anchor = nil,
    bbox = nil,
    profiles = {},
    raised = {},
    skipped = {},
    player = nil,
    build_native_forms = nil,
  }

  local pumps = 0
  local next_ask_pump = 0
  local job = nil
  local node_cache = nil -- per pump: node id -> position (cleared when a job starts a step)
  local persist_plan, site_variant -- defined with the plan slot below, used by the handlers

  local function log(text) pcall(diag, "MF3AGENT " .. text) end

  local function build_native_forms_on()
    if self.build_native_forms == nil then
      local en = false
      if type(native.build_native_forms_enabled) == "function" then
        local ok, v = pcall(native.build_native_forms_enabled)
        en = ok and v == true
      end
      self.build_native_forms = en
      if en then log("build_native_forms=on") end
    end
    return self.build_native_forms
  end

  -- Elapsed seconds that survive a frozen os.clock (reseed=1): the larger of the clock and the pumps.
  local function mark() return { c = clock(), p = pumps } end
  local function elapsed(m)
    local dc = clock() - m.c
    local dp = (pumps - m.p) / PUMPS_PER_SECOND
    if dc > dp then return dc end
    return dp
  end

  -- ------------------------------------------------------------------ world access

  local function api_of()
    local api = get_api()
    return api
  end

  local function ctype(api, name)
    return resolve(api, "type.ComponentType." .. name)
  end

  local function component(api, id, name)
    local ct = ctype(api, name)
    local get = resolve(api, "engine.getComponent")
    if ct == nil or get == nil then return nil end
    local ok, comp = call(get, id, ct)
    if ok then return comp end
    return nil
  end

  local function player_entity(api)
    local util = resolve(api, "engine.util")
    local pfn = util and safe_get(util, "getPlayer")
    local ok, player = call(pfn)
    if ok and tonumber(player) ~= nil then return tonumber(player) end
    return nil
  end

  local function player_balance(api)
    local util = resolve(api, "engine.util")
    local pfn = util and safe_get(util, "getPlayer")
    local ok, player = call(pfn)
    if not ok or player == nil then return nil end
    local acc = component(api, player, "ACCOUNT")
    if acc == nil then return nil end
    local bal = tonumber(safe_get(acc, "balance"))
    local loan = tonumber(safe_get(acc, "loan"))
    return bal, loan
  end

  local function node_position(api, id)
    if node_cache ~= nil and node_cache[id] ~= nil then return node_cache[id] or nil end
    local comp = component(api, id, "BASE_NODE")
    local p = comp and safe_get(comp, "position")
    local out = false
    if p ~= nil then
      local x, y, z = tonumber(safe_get(p, "x")), tonumber(safe_get(p, "y")), tonumber(safe_get(p, "z"))
      if x and y then out = { x = x, y = y, z = z or 0 } end
    end
    if node_cache ~= nil then node_cache[id] = out end
    return out or nil
  end

  local function graph(api)
    if sums == nil or type(sums.street_graph) ~= "function" then return nil, "no_street_graph" end
    local nodes, edges = sums.street_graph(api)
    if nodes == nil then return nil, tostring(edges) end
    return nodes, edges
  end

  -- Edges whose both ends lie within `tol` metres of the segment a-b (the segments of a build).
  local function edges_near(api, a, b, tol)
    local nodes, edges = graph(api)
    if nodes == nil then return nil, edges end
    node_cache = {}
    local out = {}
    for i = 1, #edges do
      local comp = component(api, edges[i], "BASE_EDGE")
      if comp ~= nil then
        local p0 = node_position(api, safe_get(comp, "node0"))
        local p1 = node_position(api, safe_get(comp, "node1"))
        if p0 and p1 and dist_to_segment(p0, a, b) <= tol and dist_to_segment(p1, a, b) <= tol then
          out[#out + 1] = { id = edges[i], mid = { x = (p0.x + p1.x) / 2, y = (p0.y + p1.y) / 2, z = 0 },
            n0 = comp.node0, n1 = comp.node1 }
        end
      end
    end
    node_cache = nil
    return out
  end

  -- Chords (node0 to node1) of the existing streets and tracks, for the clearance of planned builds.
  local function street_segments(api)
    local nodes, edges = graph(api)
    if nodes == nil then return {} end
    node_cache = {}
    local out = {}
    for i = 1, #edges do
      local comp = component(api, edges[i], "BASE_EDGE")
      if comp ~= nil then
        local p0 = node_position(api, safe_get(comp, "node0"))
        local p1 = node_position(api, safe_get(comp, "node1"))
        if p0 and p1 then out[#out + 1] = { a = p0, b = p1 } end
      end
    end
    node_cache = nil
    return out
  end

  local function node_near(api, p, tol)
    local nodes, err = graph(api)
    if nodes == nil then return nil, err end
    node_cache = {}
    local best, best_d
    for i = 1, #nodes do
      local np = node_position(api, nodes[i])
      if np then
        local d = dist2d(np, p)
        if d <= tol and (best_d == nil or d < best_d) then best, best_d = nodes[i], d end
      end
    end
    node_cache = nil
    return best, best_d
  end

  local function terrain_z(api, x, y, fallback)
    local fn = resolve(api, "engine.terrain.getHeightAt")
    local vec2 = resolve(api, "type.Vec2f.new")
    if fn ~= nil and vec2 ~= nil then
      local okv, v = call(vec2, x, y)
      if okv then
        local ok, h = call(fn, v)
        if ok and tonumber(h) then return tonumber(h) end
      end
    end
    return fallback or 0
  end

  -- Lowest terrain height at five points of the segment a-b; nil when the game offers no height lookup.
  local function lowest_terrain(api, a, b)
    local fn = resolve(api, "engine.terrain.getHeightAt")
    if fn == nil or resolve(api, "type.Vec2f.new") == nil then return nil end
    local lowest
    for k = 0, 4 do
      local t = k / 4
      local h = terrain_z(api, a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, nil)
      if h ~= nil and h ~= 0 and (lowest == nil or h < lowest) then lowest = h end
    end
    return lowest
  end

  -- Town buildings (centre positions) when the game offers a way to list them; nil, reason otherwise.
  -- Fallback when the town map yields nothing: every CONSTRUCTION entity (the enumeration that the
  -- reference lookup of mf3_codec already uses on build 40444).
  local function buildings_by_enumeration(api)
    local feec = resolve(api, "engine.forEachEntityWithComponent")
    local ct = ctype(api, "CONSTRUCTION")
    if feec == nil or ct == nil then return nil, "no_enumeration" end
    local out = {}
    local ok, err = call(feec, function(id)
      if #out >= 4000 then return end
      local comp = component(api, id, "CONSTRUCTION")
      local t = comp and safe_get(comp, "transf")
      local x, y = t and tonumber(safe_get(t, 13)), t and tonumber(safe_get(t, 14))
      if x and y then out[#out + 1] = { id = id, x = x, y = y, z = tonumber(safe_get(t, 15)) or 0 } end
    end, ct)
    if not ok then return nil, "enumeration_" .. short(err) end
    return out
  end

  local function buildings_by_map(api)
    local map_fn = resolve(api, "engine.system.townBuildingSystem.getTown2BuildingMap")
    if map_fn == nil then return nil, "no_getTown2BuildingMap" end
    local ok, map = call(map_fn)
    if not ok or map == nil then return nil, "map_" .. short(map) end
    local out = {}
    local iok = pcall(function()
      for _, list in pairs(map) do
        local n = 0
        local lok, len = pcall(function() return #list end)
        if lok and type(len) == "number" then n = len end
        for i = 1, n do
          local id = list[i]
          local comp = component(api, id, "CONSTRUCTION")
          local t = comp and safe_get(comp, "transf")
          local x, y = t and tonumber(safe_get(t, 13)), t and tonumber(safe_get(t, 14))
          if x and y then out[#out + 1] = { id = id, x = x, y = y, z = tonumber(safe_get(t, 15)) or 0 } end
          if #out >= 4000 then return end
        end
      end
    end)
    if not iok then return nil, "iterate_failed" end
    return out
  end

  local function buildings(api)
    local out, why = buildings_by_map(api)
    if out ~= nil and #out > 0 then return out end
    local out2, why2 = buildings_by_enumeration(api)
    if out2 ~= nil and #out2 > 0 then return out2 end
    if out ~= nil or out2 ~= nil then return out2 or out, "none_found" end
    return nil, tostring(why) .. "+" .. tostring(why2)
  end

  local function buildings_near(list, a, b, tol)
    local n = 0
    for i = 1, #list do
      if dist_to_segment(list[i], a, b) <= tol then n = n + 1 end
    end
    return n
  end

  -- ------------------------------------------------------------------ building a proposal

  local function engine_check(api, sp, ctx)
    local fn = resolve(api, "engine.util.proposal.makeProposalData")
    if fn == nil then return nil, "no_makeProposalData" end
    local ok, data = call(fn, sp, ctx)
    if not ok then return nil, "raised_" .. short(data) end
    if data == nil then return nil, "nil_data" end
    local es = safe_get(data, "errorState")
    local crit = es ~= nil and safe_get(es, "critical") == true
    local msgs = es ~= nil and safe_get(es, "messages") or nil
    local n = 0
    local texts = {}
    if msgs ~= nil then
      local okn, len = pcall(function() return #msgs end)
      if okn and type(len) == "number" then n = len end
      pcall(function()
        for i = 1, math.min(n, 3) do
          local m = msgs[i]
          local t = type(m) == "string" and m or (safe_get(m, "message") or safe_get(m, "text") or m)
          texts[#texts + 1] = short(t)
        end
      end)
    end
    local n_infos = nil
    if build_native_forms_on() then
      local infos = es ~= nil and safe_get(es, "infos") or nil
      n_infos = 0
      if infos ~= nil then
        local okn, len = pcall(function() return #infos end)
        if okn and type(len) == "number" then n_infos = len end
        pcall(function()
          for i = 1, math.min(n_infos, 3) do
            local m = infos[i]
            local t = type(m) == "string" and m or (safe_get(m, "message") or safe_get(m, "text") or m)
            texts[#texts + 1] = "info:" .. short(t)
          end
        end)
      end
    end
    -- what the proposal collides with ([HYPOTHESIS] field names of the ProposalData of the earlier game,
    -- not verified on build 40444; absent fields read as nothing)
    local ci = safe_get(data, "collisionInfo")
    if ci ~= nil then
      local coll = list_len(safe_get(ci, "collisionEntities"))
      local auto = list_len(safe_get(ci, "autoRemovalCollisionEntities"))
      if coll + auto > 0 then texts[#texts + 1] = fmt("coll=%d/auto=%d", coll, auto) end
    end
    return { data = data, critical = crit, costs = tonumber(safe_get(data, "costs")), messages = n,
      infos = n_infos, text = table.concat(texts, ";") }
  end

  -- Native proposal + context + flags from a plain table through the codec (schema encode and decode
  -- validate it, the rebuild is the join's own code path). Returns the args or nil, reason.
  local function rebuild(api, data)
    if codec == nil or proposal == nil then return nil, "no_codec" end
    local oke, bytes, err = pcall(codec.encode, 52, data, { api = api })
    if not oke or type(bytes) ~= "string" then return nil, "encode_" .. short(oke and err or bytes) end
    local okd, dec, derr = pcall(codec.decode, bytes, { api = api })
    if not okd or type(dec) ~= "table" then return nil, "decode_" .. short(okd and derr or dec) end
    local okr, args, rerr = pcall(proposal.rebuild_args_staged, api, dec.values, { tick = 0 })
    if not okr then return nil, "rebuild_" .. short(args) end
    if not args then return nil, "rebuild_" .. short(rerr) end
    return args
  end

  -- The engine's own removal of segments (what the bulldozer sends): args for the build command.
  local function removal_args(api, ids)
    local mk = resolve(api, "engine.util.proposal.makeSegmentsRemoveProposal")
    if mk == nil then return nil, "no_makeSegmentsRemoveProposal" end
    local ok, rm = call(mk, ids)
    if not ok or rm == nil then return nil, "removal_" .. short(rm) end
    if proposal == nil then return nil, "no_proposal_module" end
    local okc, ctx = pcall(proposal.rebuild_context, api, nil, {})
    if not okc or ctx == nil then return nil, "context_" .. short(ctx) end
    -- the bulldozer's defaults (as the join replays a removal, proposal.lua build_removal_args)
    pcall(function()
      ctx.checkTerrainAlignment = false
      ctx.cleanupStreetGraph = true
      ctx.gatherBuildings = false
    end)
    return { n = 4, rm, ctx, false, true }
  end

  -- Sends the build like the game's tool does. Returns a state table that `poll_submit` completes.
  -- opts.skip_check: no dry run (a native `Proposal`, which `makeProposalData` is not known to take).
  -- opts.require_clean: a dry run with any message stops the build before anything is staged or sent
  -- (returns nil, "dry_run_message", check): the engine refuses it when it executes (ignoreErrors=false).
  local function submit(api, args, opts)
    if capture == nil then return nil, "no_capture" end
    local sp, ctx = args[1], args[2]
    local before_bal = player_balance(api)
    local chk = nil
    if not (opts and opts.skip_check) then
      chk = engine_check(api, sp, ctx)
    end
    if opts and opts.require_clean and chk ~= nil
       and ((chk.messages or 0) > 0 or chk.critical or (build_native_forms_on() and (chk.infos or 0) > 0)) then
      return nil, "dry_run_message", chk
    end
    -- opts.data: proposal data priced elsewhere (the station's script parts, D-153); the capture reads its `costs`
    local pd = chk and chk.data or (opts and opts.data) or nil
    local st = { before = before_bal, check = chk, done = false, t = mark() }
    local prep_ok, prep_why = capture.handle_event(TOOL, "builder.proposalPrepareForApply", { sp, pd })
    if not prep_ok then return nil, "stage_" .. short(prep_why) end
    local maker = resolve(api, "cmd.makeWorldBuildProposalCmd")
    if maker == nil then
      capture.handle_event(TOOL, "builder.proposalApply", { sp, pd })
      return nil, "no_makeWorldBuildProposalCmd"
    end
    local okm, cmd = call(maker, args[1], args[2], args[3] == true, args[4] ~= false)
    if not okm then
      capture.handle_event(TOOL, "builder.proposalApply", { sp, pd })
      return nil, "factory_" .. short(cmd)
    end
    local function on_result(res, success)
      st.done = true
      st.success = success
      st.after = player_balance(api)
      -- what the engine priced the executed build at (the receiver's `local_costs`, D-123)
      st.result_costs = tonumber(safe_get(safe_get(res, "resultProposalData"), "costs"))
      if codec ~= nil and type(codec.describe_result) == "function" then
        local okd, line = pcall(codec.describe_result, res, success)
        st.verdict = okd and line or ("unreadable_" .. short(line))
      else
        st.verdict = "success=" .. tostring(success)
      end
    end
    local sendf = resolve(api, "cmd.sendCommand")
    local oks, serr = call(sendf, cmd, on_result)
    if not oks and tostring(serr):lower():find("callback", 1, true) then
      oks, serr = call(sendf, cmd)
      st.no_callback = true
    end
    capture.handle_event(TOOL, "builder.proposalApply", { sp, pd })
    if not oks then return nil, "send_" .. short(serr) end
    return st
  end

  -- ------------------------------------------------------------------ jobs

  local H = {}

  function H.caps(_, api)
    local f = {}
    local function has(name, path) f[name] = resolve(api, path) ~= nil and "1" or "0" end
    has("proposal_data", "engine.util.proposal.makeProposalData")
    has("remove_proposal", "engine.util.proposal.makeSegmentsRemoveProposal")
    has("get_component", "engine.getComponent")
    has("node2seg", "engine.system.streetSystem.getNode2SegmentMap")
    has("terrain", "engine.terrain.getHeightAt")
    has("town_buildings", "engine.system.townBuildingSystem.getTown2BuildingMap")
    has("construction_rep", "res.constructionRep")
    has("build_cmd", "cmd.makeWorldBuildProposalCmd")
    has("send", "cmd.sendCommand")
    f.capture = capture ~= nil and "1" or "0"
    f.codec = codec ~= nil and "1" or "0"
    f.sums = (sums ~= nil and type(sums.street_graph) == "function") and "1" or "0"
    local bal = player_balance(api)
    f.balance = bal ~= nil and fmt("%d", floor(bal)) or "-"
    return "ok", f
  end

  function H.scan(_, api)
    local nodes, edges = graph(api)
    if nodes == nil then return "fail", { why = short(edges) } end
    node_cache = {}
    local pts = {}
    for i = 1, #nodes do
      local p = node_position(api, nodes[i])
      if p then pts[#pts + 1] = p end
    end
    node_cache = nil
    -- Deterministic and inside the map: the node nearest to the centre of the street network (the mean,
    -- rounded to 50 m, of the nodes in (x, y) order), not the first node of an unordered map.
    table.sort(pts, function(p, q)
      if p.x ~= q.x then return p.x < q.x end
      return p.y < q.y
    end)
    local anchor, bbox
    if #pts > 0 then
      local sx, sy = 0, 0
      bbox = { x0 = pts[1].x, y0 = pts[1].y, x1 = pts[1].x, y1 = pts[1].y }
      for _, p in ipairs(pts) do
        sx, sy = sx + p.x, sy + p.y
        if p.x < bbox.x0 then bbox.x0 = p.x end
        if p.x > bbox.x1 then bbox.x1 = p.x end
        if p.y < bbox.y0 then bbox.y0 = p.y end
        if p.y > bbox.y1 then bbox.y1 = p.y end
      end
      local cx, cy = floor(sx / #pts / 50 + 0.5) * 50, floor(sy / #pts / 50 + 0.5) * 50
      local best
      for _, p in ipairs(pts) do
        local d = (p.x - cx) ^ 2 + (p.y - cy) ^ 2
        if best == nil or d < best then anchor, best = p, d end
      end
    end
    self.anchor = anchor
    self.bbox = bbox
    local bal, loan = player_balance(api)
    local bl, berr = buildings(api)
    return "ok", { nodes = #nodes, edges = #edges, anchor = vec_str(anchor),
      balance = bal and fmt("%d", floor(bal)) or "-", loan = loan and fmt("%d", floor(loan)) or "-",
      buildings = bl and #bl or "-", buildings_why = berr or "-",
      bbox = bbox and fmt("%.0f,%.0f,%.0f,%.0f", bbox.x0, bbox.y0, bbox.x1, bbox.y1) or "-" }
  end

  -- probe label=X : the numbers the two instances are compared on
  function H.probe(j, api)
    local nodes, edges = graph(api)
    local bal, loan = player_balance(api)
    local uc = "-"
    local util = resolve(api, "engine.util")
    local okw, world = call(util and safe_get(util, "getWorld"))
    if okw and world ~= nil then
      local gt = component(api, world, "GAME_TIME")
      local n = gt and tonumber(safe_get(gt, "updateCount"))
      if n then uc = fmt("%d", n) end
    end
    local f = { label = j.args.label or "-", uc = uc, nodes = nodes and #nodes or "-", edges = edges and #edges or "-",
      balance = bal and fmt("%d", floor(bal)) or "-", loan = loan and fmt("%d", floor(loan)) or "-" }
    local site = self.sites[j.args.site or ""]
    if site then
      local es = edges_near(api, site.a, site.b, 8)
      f.site_edges = es and #es or "-"
    end
    return "ok", f
  end

  local function resolve_near(j, api)
    local near = j.args.near or "anchor"
    if near == "anchor" then
      if self.anchor == nil then
        local ok = H.scan(j, api)
        if ok ~= "ok" or self.anchor == nil then return nil, "no_anchor" end
      end
      return self.anchor
    end
    local sid, which = near:match("^site:([%w_]+)%.([ab])$")
    if sid then
      local s = self.sites[sid]
      if s == nil then return nil, "unknown_site_" .. sid end
      return s[which]
    end
    local v = parse_vec(near)
    if v then return v end
    return nil, "bad_near_" .. near
  end

  -- The road or track template and style of an existing edge of that kind in this save: the names the
  -- game itself uses, which the constants below only approximate. Edges are taken in id order so that
  -- both instances (same save) pick the same one.
  local function profile(api, kind)
    if self.profiles[kind] ~= nil then return self.profiles[kind] or nil end
    local found = false
    local nodes, edges = graph(api)
    if nodes ~= nil then
      local ids = {}
      for i = 1, #edges do ids[i] = edges[i] end
      pcall(table.sort, ids)
      local want = kind == "track" and 0 or 1
      for i = 1, math.min(#ids, 4000) do
        local comp = component(api, ids[i], "BASE_EDGE")
        if comp ~= nil then
          local rt = tonumber(safe_get(comp, "roadType"))
          local et = tonumber(safe_get(comp, "type"))
          local tmpl = safe_get(comp, "roadTemplate")
          if rt == want and (et == nil or et == 0) and type(tmpl) == "string" and tmpl ~= "" then
            local style = safe_get(comp, "roadStyle")
            local lanes
            if proposal ~= nil and type(proposal.extract_lane_configs) == "function" then
              local okl, ll = pcall(proposal.extract_lane_configs, safe_get(comp, "laneConfigs"), { api = api })
              if okl and type(ll) == "table" and #ll > 0 then lanes = ll end
            end
            found = { template = tmpl, style = type(style) == "string" and style or "", edge = ids[i],
              lanes = lanes }
            break
          end
        end
      end
    end
    self.profiles[kind] = found
    log("profile kind=" .. kind .. " " .. (found and ("template=" .. short(found.template) .. " style=" .. short(found.style) ..
      " edge=" .. tostring(found.edge) ..
      " lanes=" .. tostring(found.lanes and #found.lanes or 0)) or "none"))
    return found or nil
  end

  -- Track templates that the game itself lists, for a save without a single track edge to copy from (D-138):
  -- every resource repository under `api.res` that answers `getAll` (index -> name) is read, and the names that
  -- are track templates are kept: a `.street_template` resource of a `track` folder, never a
  -- crossing (a railroad crossing resource is not a template and makes the engine assert in FindExisting,
  -- [GRA] 2026-12-11 rail run). Unverified on build 40444: the two `catalog` lines are how the next run tells which
  -- repositories and names exist. Names are sorted so that both instances take the same ones.
  local function is_track_template(name)
    local n = name:lower()
    -- only the street templates of the track folder: styles (`standard.street`), models, textures and the like live
    -- in the same folder and are no templates ([GRA] 2026-12-11: `FindExisting` asserted on `standard.street`)
    if n:sub(-16) ~= ".street_template" then return false end
    if n:find("crossing", 1, true) or n:find("signal", 1, true) or n:find("station", 1, true) then return false end
    return n:find("/track/", 1, true) ~= nil
  end

  -- The style of a track template is the resource of the same name without `_template`
  -- (`standard.street_template` names `standard.street` as its `streetStyle`, confirmed in the game's files
  -- 2026-12-11). A template sent with an empty style made the engine assert in `StreetStyleRep::GetIndexExact`
  -- ([GRA] 2026-12-11, rail run on `98bfead`).
  local function style_of(template)
    return template:sub(1, -10)
  end

  local function track_catalog(api)
    if self.catalog ~= nil then return self.catalog end
    local names, repos, seen = {}, {}, {}
    local res = resolve(api, "res")
    local keys = { "trackTypeRep", "streetTypeRep" }
    if res ~= nil then
      pcall(function() for k in pairs(res) do keys[#keys + 1] = tostring(k) end end)
    end
    table.sort(keys)
    local nrepos = 0
    for _, key in ipairs(keys) do
      if not seen[key] then
        seen[key] = true
        local repo = safe_get(res, key)
        local getall = safe_get(repo, "getAll")
        if getall ~= nil then
          nrepos = nrepos + 1
          local ok, all = call(getall)
          if not ok or type(all) ~= "table" then ok, all = call(getall, repo) end
          local hits = 0
          if ok and type(all) == "table" then
            pcall(function()
              for _, v in pairs(all) do
                if type(v) == "string" and is_track_template(v) then
                  names[#names + 1] = v
                  hits = hits + 1
                end
              end
            end)
          end
          if hits > 0 then repos[#repos + 1] = key .. ":" .. hits end
        end
      end
    end
    -- the plain standard track first, the electrified and the fast ones last (the track folder of the base game
    -- holds standard, simple and high_speed templates, each with a catenary variant)
    local function rank(n)
      local l = n:lower()
      local r = l:find("catenary", 1, true) and 10 or 0
      if l:find("/standard/standard.", 1, true) then return r end
      if l:find("/standard", 1, true) then return r + 1 end
      if l:find("/simple", 1, true) then return r + 2 end
      return r + 3
    end
    table.sort(names, function(p, q)
      local rp, rq = rank(p), rank(q)
      if rp ~= rq then return rp < rq end
      return p < q
    end)
    local list, once = {}, {}
    for _, n in ipairs(names) do
      if not once[n] then
        once[n] = true
        list[#list + 1] = { template = n, style = style_of(n) }
      end
    end
    -- two short lines: a long line is cut by the log
    log("catalog repos=" .. nrepos .. " with_tracks=" .. (#repos > 0 and table.concat(repos, ",") or "none") ..
      " tracks=" .. #list)
    for i = 1, math.min(#list, 4) do
      log("catalog track" .. i .. "=" .. list[i].template)
      log("catalog style" .. i .. "=" .. list[i].style)
    end
    self.catalog = list
    return list
  end

  -- Ways to describe the street part, most faithful first: the template of an existing edge with the
  -- template's own lanes, the same template with explicit lanes (roads), the constants.
  local function variants(api, kind)
    local list = {}
    local pf = profile(api, kind)
    if pf then
      -- the lanes of that very edge first: the closest thing to what the game's tool sends
      if pf.lanes then
        list[#list + 1] = { name = "profile_edge", template = pf.template, style = pf.style, lane_list = pf.lanes }
      end
      list[#list + 1] = { name = "profile", template = pf.template, style = pf.style, lanes = "none" }
    end
    -- A guessed lane layout is only a last resort for a road in a save without an edge to copy from: with a
    -- profile it asserted in the engine's MakeArcEdge (edge_geometry_util.cpp:103) for a candidate that the copied
    -- layouts had only refused with a message ([GRA] 2026-12-11, PR 112 run: 2 minidumps and a stalled planning),
    -- and a track without lanes asserts in the engine as well (D-134)
    if kind == "road" and #list == 0 then
      list[#list + 1] = { name = "const", lanes = "default" }
    end
    -- A track in a save without one: the game's own track list. A lane layout of one train lane is tried before
    -- the lane-less form, which asserts in the engine (D-134). At most three entries, the first one that the
    -- engine's dry run accepts is taken; the circuit breaker stops after the first engine assertion.
    if kind == "track" and #list == 0 and self.allow_catalog then
      local cat = track_catalog(api)
      for i = 1, math.min(#cat, 3) do
        list[#list + 1] = { name = "catalog" .. i .. "_lane", template = cat[i].template, style = cat[i].style,
          lanes = "track" }
        list[#list + 1] = { name = "catalog" .. i, template = cat[i].template, style = cat[i].style, lanes = "none" }
      end
    end
    return list
  end

  local function candidate_data(kind, a, b, start_node, variant)
    variant = variant or {}
    return M.straight_data(kind, a, b, start_node, variant.template, { style = variant.style, lanes = variant.lanes,
      lane_list = variant.lane_list, player = self.player })
  end

  -- Dry-runs one straight candidate with each variant. Returns ok, why, check, variant. `why` lists the
  -- outcome of EVERY variant tried (name:reason|name:reason), not only the last. A game without a dry run
  -- (function absent) cannot tell: the first variant is taken ("blind"). A dry run that raises is an engine
  -- assertion (each one writes a minidump and stalls the game for seconds): after RAISE_LIMIT of them for
  -- a kind nothing more is tried for that kind (self.raised[kind]).
  local function try_candidate(api, kind, a, b, start_node)
    local trail = {}
    self.player = self.player or player_entity(api)
    local list = variants(api, kind)
    if #list == 0 then return false, "no_variant_for_" .. kind end
    for _, variant in ipairs(list) do
      if (self.raised[kind] or 0) >= RAISE_LIMIT then
        trail[#trail + 1] = "circuit_open"
        break
      end
      local args, err = rebuild(api, candidate_data(kind, a, b, start_node, variant))
      if not args then
        trail[#trail + 1] = variant.name .. ":" .. tostring(err)
      else
        local chk, cerr = engine_check(api, args[1], args[2])
        if chk == nil then
          if cerr == "no_makeProposalData" then return true, cerr, nil, variant end
          if tostring(cerr):sub(1, 6) == "raised" then self.raised[kind] = (self.raised[kind] or 0) + 1 end
          trail[#trail + 1] = variant.name .. ":" .. tostring(cerr)
        elseif chk.critical then
          trail[#trail + 1] = variant.name .. ":critical " .. tostring(chk.text)
        elseif (chk.messages or 0) > 0 then
          -- not critical, but the build goes out with ignoreErrors=false (as every replay does) and the engine
          -- refuses it when it executes ([GRA] 2026-12-11: critical=false messages=1 msg=Kolizja on both games)
          trail[#trail + 1] = variant.name .. ":message " .. tostring(chk.text)
        elseif build_native_forms_on() and (chk.infos or 0) > 0 then
          trail[#trail + 1] = variant.name .. ":info " .. tostring(chk.text)
        else
          return true, nil, chk, variant
        end
      end
    end
    return false, table.concat(trail, "|")
  end

  -- site name=S kind=road|track len=70 near=anchor|x,y|site:NAME.a|b [through=buildings] [start=existing]
  --      [plan=1] [dir=site:NAME] [rot=N] [max_tries=N]
  function H.site(j, api)
    local kind = j.args.kind == "track" and "track" or "road"
    local len = num(j.args.len, 70)
    local base, berr = resolve_near(j, api)
    if base == nil then return "fail", { why = berr } end
    local name = j.args.name or j.args.site_id or j.id
    local start_existing = j.args.start == "existing"
    -- the game's own track list is used only when the job asks for it (catalog=1, scenario D_build_suite_rail): an
    -- unverified track attempt can assert in the engine and must not disturb the other scenarios (D-138)
    if kind == "track" and j.args.catalog == "1" then self.allow_catalog = true end
    if kind == "track" and #variants(api, "track") == 0 then
      -- no existing track edge to copy the template and the lanes from: a guessed track asserts in the engine
      self.skipped[name] = "no_track_profile"
      return "unsupported", { why = "no_track_profile" }
    end
    local blds, bwhy = buildings(api)
    local want_through = j.args.through == "buildings"
    -- tries = dry runs (bounded by max_tries); checked = every candidate, also the ones dropped by geometry
    local tries, max_tries, checked = 0, num(j.args.max_tries, 300), 0
    local clearance = want_through and STREET_CLEARANCE_THROUGH or STREET_CLEARANCE
    local streets = street_segments(api)
    local engine_messages = 0 -- candidates the engine's dry run refused with a message
    local found
    local blind = false
    local reasons, logged = {}, 0

    -- quiet: a candidate dropped by geometry alone (no dry run), counted but not logged one by one
    local function reject(reason, quiet)
      local key = tostring(reason):gsub("%d+%.?%d*", "#"):sub(1, 110)
      reasons[key] = (reasons[key] or 0) + 1
      if not quiet and logged < 10 then
        logged = logged + 1
        local full = tostring(reason):gsub("%s+", "_")
        log("reject site=" .. name .. " try=" .. tries .. " why=" .. full:sub(1, 200))
      end
      if (self.raised[kind] or 0) >= RAISE_LIMIT then
        log("circuit_open kind=" .. kind .. " raised=" .. tostring(self.raised[kind]))
        tries = max_tries
      end
      return false
    end

    local from_site = (j.args.near or ""):match("^site:([%w_]+)%.")
    local function overlaps(a, b)
      for other_name, other in pairs(self.sites) do
        if other_name ~= from_site and other_name ~= name then
          local d = math.min(dist_to_segment(a, other.a, other.b), dist_to_segment(b, other.a, other.b),
            dist_to_segment(other.a, a, b), dist_to_segment(other.b, a, b))
          if d < 40 then return true end
        end
      end
      return false
    end
    -- the area of the street network plus a margin: nothing is planned at the border of the map
    local function inside(p)
      local bb = self.bbox
      if bb == nil then return true end
      return p.x >= bb.x0 - 150 and p.x <= bb.x1 + 150 and p.y >= bb.y0 - 150 and p.y <= bb.y1 + 150
    end
    -- distance to the nearest existing street; a build that starts at an existing node may touch the
    -- streets of that node (they meet at the node)
    local function street_gap(a, b)
      local best = math.huge
      for i = 1, #streets do
        local sg = streets[i]
        if not (start_existing and (dist2d(sg.a, a) < 1 or dist2d(sg.b, a) < 1)) then
          local d = M.segment_distance(a, b, sg.a, sg.b)
          if d < best then best = d end
        end
      end
      return best
    end
    local function consider(a, b)
      checked = checked + 1
      if not inside(a) or not inside(b) then return reject("outside_network_area", true) end
      if overlaps(a, b) then return reject("overlaps_site", true) end
      if street_gap(a, b) < clearance then return reject("near_street", true) end
      if blds ~= nil and #blds > 0 then
        local n = buildings_near(blds, a, b, 14)
        if want_through and n == 0 then return reject("no_building_on_the_way", true) end
        if not want_through and n > 0 then return reject("buildings_on_the_way", true) end
      end
      local low = lowest_terrain(api, a, b)
      if low ~= nil and low < LAND_MIN_HEIGHT then return reject("water_on_the_way", true) end
      local start_node
      if start_existing and j.args.plan ~= "1" then
        start_node = node_near(api, a, 4)
        if start_node == nil then return reject("no_node_at_start") end
      end
      tries = tries + 1
      local ok, why, chk, variant = try_candidate(api, kind, a, b, start_node)
      if not ok then
        local w = tostring(why)
        if w:find(":message ", 1, true) or (build_native_forms_on() and w:find(":info ", 1, true)) then
          engine_messages = engine_messages + 1
        end
        return reject(why)
      end
      if why ~= nil then blind = true end
      found = { a = a, b = b, kind = kind, start_node = start_node, costs = chk and chk.costs or nil,
        variant = variant, low = low }
      return true
    end

    if want_through then
      if blds == nil or #blds == 0 then return "unsupported", { why = "no_buildings_" .. tostring(bwhy) } end
      local list = {}
      for i = 1, #blds do list[#list + 1] = blds[i] end
      table.sort(list, function(p, q) return dist2d(p, base) < dist2d(q, base) end)
      for i = 1, #list do
        if found or tries >= max_tries then break end
        local c = list[i]
        for h = 0, 3 do
          local dx, dy = cos(h * pi / 4), sin(h * pi / 4)
          local a = { x = c.x - dx * len / 2, y = c.y - dy * len / 2, z = c.z }
          local b = { x = c.x + dx * len / 2, y = c.y + dy * len / 2, z = c.z }
          a.z = terrain_z(api, a.x, a.y, c.z)
          b.z = terrain_z(api, b.x, b.y, c.z)
          if consider(a, b) then break end
        end
      end
    elseif start_existing then
      local base_heading = 0
      local dir_site = self.sites[(j.args.dir or ""):match("^site:([%w_]+)$") or ""]
      if dir_site then
        local dy, dx = dir_site.b.y - dir_site.a.y, dir_site.b.x - dir_site.a.x
        base_heading = math.atan2 and math.atan2(dy, dx) or math.atan(dy, dx)
      end
      for _, off in ipairs({ 0, 30, -30, 60, -60, 90, -90 }) do
        if found or tries >= max_tries then break end
        local h = base_heading + off * pi / 180
        local b = { x = base.x + cos(h) * len, y = base.y + sin(h) * len, z = base.z }
        b.z = terrain_z(api, b.x, b.y, base.z)
        consider(base, b)
      end
    else
      local rings = { 0, 80, 160, 260, 380, 520, 700, 900, 1200, 1500, 1800, 2200 }
      local shift = (tonumber(j.args.rot) or 0) * pi / 8
      for _, r in ipairs(rings) do
        local positions = r == 0 and 1 or 8
        for k = 0, positions - 1 do
          if found or tries >= max_tries then break end
          local phi = k * pi / 4 + shift
          local a = { x = base.x + cos(phi) * r, y = base.y + sin(phi) * r, z = base.z }
          a.z = terrain_z(api, a.x, a.y, base.z)
          for h = 0, 3 do
            if found or tries >= max_tries then break end
            local hd = h * pi / 2 + shift
            local b = { x = a.x + cos(hd) * len, y = a.y + sin(hd) * len, z = a.z }
            b.z = terrain_z(api, b.x, b.y, a.z)
            consider(a, b)
          end
        end
        if found or tries >= max_tries then break end
      end
    end
    if not found then
      local list = {}
      for key, n in pairs(reasons) do list[#list + 1] = { key = key, n = n } end
      table.sort(list, function(p, q)
        if p.n ~= q.n then return p.n > q.n end
        return p.key < q.key
      end)
      local parts = {}
      for i = 1, math.min(#list, 3) do parts[i] = list[i].n .. "x" .. list[i].key end
      if (self.raised.road or 0) + (self.raised.track or 0) > 0 then
        table.insert(parts, 1, "raised=" .. tostring((self.raised.road or 0) + (self.raised.track or 0)))
      end
      if want_through and engine_messages > 0 then
        -- the engine's dry run puts a message on every road across buildings that it priced: whether the build
        -- command (which gathers the buildings itself) would still be accepted is not known, and a build that
        -- is sent anyway is refused on both games. The job is reported as unsupported with the engine's words.
        self.skipped[name] = "through_buildings_message"
        return "unsupported", { why = "through_buildings_message", tries = tries, checked = checked,
          buildings = blds and #blds or "-", engine_messages = engine_messages, reasons = table.concat(parts, "|") }
      end
      return "fail", { why = "no_site", tries = tries, checked = checked, buildings = blds and #blds or "-",
        reasons = table.concat(parts, "|") }
    end
    found.id = name
    self.sites[name] = found
    return "ok", { site = name, a = vec_str(found.a), b = vec_str(found.b),
      kind = kind, tries = tries, checked = checked, blind = blind and "1" or "0",
      low = found.low and fmt("%.1f", found.low) or "-", variant = found.variant and found.variant.name or "-",
      start_node = found.start_node or "-", costs = found.costs and fmt("%d", floor(found.costs)) or "-",
      buildings_hit = (blds and #blds > 0) and buildings_near(blds, found.a, found.b, 14) or "-" }
  end

  -- A site that was reported unsupported at planning (a track in a save without one) stays unsupported
  -- for the steps that use it; any other missing site is a failure of the scenario.
  local function missing_site(j)
    local why = self.skipped[j.args.site or ""]
    if why then return "unsupported", { why = why } end
    return "fail", { why = "unknown_site" }
  end

  -- build site=S : builds the site as road or track; completes with the engine's verdict.
  function H.build(j, api, st)
    local site = self.sites[j.args.site or ""]
    if site == nil then return missing_site(j) end
    if not st.sent then
      st.bal0 = player_balance(api)
      st.bld0 = nil
      local blds = buildings(api)
      if blds ~= nil then st.bld0 = buildings_near(blds, site.a, site.b, 14) end
      local start_node = nil
      if j.args.start == "existing" then
        start_node = node_near(api, site.a, 4)
        if start_node == nil then return "fail", { why = "no_node_at_start" } end
      end
      self.player = self.player or player_entity(api)
      local args, err = rebuild(api, candidate_data(site.kind, site.a, site.b, start_node, site_variant(api, site)))
      if not args then return "fail", { why = err } end
      local sub, serr, schk = submit(api, args, { require_clean = true })
      if not sub then
        if serr == "no_capture" or serr == "no_makeWorldBuildProposalCmd" then return "unsupported", { why = serr } end
        if serr == "dry_run_message" and schk ~= nil then
          local fields = { why = serr, site = j.args.site, check_critical = schk.critical and "1" or "0",
            check_messages = tostring(schk.messages or 0), check_text = short(schk.text) }
          if build_native_forms_on() then
            fields.check_infos = tostring(schk.infos or 0)
          end
          return "fail", fields
        end
        return "fail", { why = serr }
      end
      st.sent = sub
      return "wait"
    end
    local sub = st.sent
    if not sub.done and not sub.no_callback and elapsed(sub.t) < CALLBACK_TIMEOUT_S then return "wait" end
    if sub.no_callback and elapsed(sub.t) < 3 then return "wait" end
    local f = { site = j.args.site, low = site.low and fmt("%.1f", site.low) or "-", check_critical = sub.check and (sub.check.critical and "1" or "0") or "-",
      check_messages = sub.check and tostring(sub.check.messages or 0) or "-",
      costs = sub.check and sub.check.costs and fmt("%d", floor(sub.check.costs)) or "-",
      balance = (sub.before and fmt("%d", floor(sub.before)) or "-") .. ">" ..
        (sub.after and fmt("%d", floor(sub.after)) or "-"),
      verdict = short(sub.verdict or (sub.no_callback and "no_callback" or "timeout")) }
    if build_native_forms_on() then
      f.check_infos = sub.check and tostring(sub.check.infos or 0) or "-"
    end
    if st.bld0 ~= nil then
      local blds = buildings(api)
      f.buildings = tostring(st.bld0) .. ">" .. (blds and tostring(buildings_near(blds, site.a, site.b, 14)) or "-")
    end
    if sub.done and sub.success == true then return "ok", f end
    if sub.no_callback then return "ok", f end
    return "fail", f
  end

  -- demolish site=S pick=first|mid|last|all : the engine's removal proposal for segments of the site.
  function H.demolish(j, api, st)
    if not st.sent then
      local site = self.sites[j.args.site or ""]
      if site == nil then return missing_site(j) end
      local es, err = edges_near(api, site.a, site.b, 8)
      if es == nil then return "fail", { why = err } end
      if #es == 0 then return "fail", { why = "no_edges_at_site" } end
      table.sort(es, function(p, q) return p.id < q.id end)
      local pick = j.args.pick or "mid"
      local ids = {}
      if pick == "all" then
        for i = 1, #es do ids[i] = es[i].id end
      elseif pick == "first" then
        ids[1] = es[1].id
      elseif pick == "last" then
        ids[1] = es[#es].id
      else
        ids[1] = es[floor((#es + 1) / 2)].id
      end
      st.n_edges, st.ids = #es, ids
      local args, rerr = removal_args(api, ids)
      if not args then
        if rerr == "no_makeSegmentsRemoveProposal" then return "unsupported", { why = rerr } end
        return "fail", { why = rerr }
      end
      local sub, serr = submit(api, args)
      if not sub then return "fail", { why = serr } end
      st.sent = sub
      return "wait"
    end
    local sub = st.sent
    if not sub.done and not sub.no_callback and elapsed(sub.t) < CALLBACK_TIMEOUT_S then return "wait" end
    if sub.no_callback and elapsed(sub.t) < 3 then return "wait" end
    local f = { site = j.args.site, edges_at_site = st.n_edges, removed = #st.ids,
      balance = (sub.before and fmt("%d", floor(sub.before)) or "-") .. ">" ..
        (sub.after and fmt("%d", floor(sub.after)) or "-"),
      verdict = short(sub.verdict or (sub.no_callback and "no_callback" or "timeout")) }
    if sub.done and sub.success == true then return "ok", f end
    if sub.no_callback then return "ok", f end
    return "fail", f
  end

  -- wait_edge site=S [gone=1] [timeout=120] [min=1]: the road of the site exists (or is gone) in this world.
  function H.wait_edge(j, api, st)
    local site = self.sites[j.args.site or ""]
    if site == nil then return missing_site(j) end
    st.t = st.t or mark()
    st.last = st.last or -1000
    if pumps - st.last < 20 then return "wait" end
    st.last = pumps
    local es, err = edges_near(api, site.a, site.b, 8)
    if es == nil then return "fail", { why = err } end
    local want_gone = j.args.gone == "1"
    local need = num(j.args.min, 1)
    if (want_gone and #es == 0) or (not want_gone and #es >= need) then
      return "ok", { site = j.args.site, edges = #es, waited = fmt("%.0f", elapsed(st.t)) }
    end
    if elapsed(st.t) > num(j.args.timeout, 120) then
      return "fail", { why = "timeout", site = j.args.site, edges = #es }
    end
    return "wait"
  end

  -- A rail station file of this game: `file=` when given, otherwise the construction resources of the
  -- game (`res.constructionRep`, unverified on 40444), rail stations only, a small one first, in name
  -- order (both instances pick the same). Logged once with the counts.
  local function station_file(api, wanted)
    if type(wanted) == "string" and wanted ~= "" then return wanted, "arg" end
    if self.station_pick ~= nil then return self.station_pick or nil, self.station_pick_why end
    local rep = resolve(api, "res.constructionRep")
    local names, total = {}, 0
    local why = "no_constructionRep"
    if rep ~= nil then
      why = "no_rail_station"
      for _, getter in ipairs({ "getAll", "getFileNames" }) do
        local fn = safe_get(rep, getter)
        local ok, all = call(fn)
        if ok and all ~= nil and (type(all) == "table" or type(all) == "userdata") then
          pcall(function()
            for _, v in pairs(all) do
              total = total + 1
              local name = type(v) == "string" and v or tostring(safe_get(v, "fileName") or "")
              -- the game's rail stations live under `stations/rail/` ([GRA] 2026-12-11: no name contained
              -- `station/rail/`, 584 constructions, 0 matches)
              local low = name:lower()
              if (low:find("stations/rail/", 1, true) or low:find("station/rail/", 1, true)) and low:sub(-4) == ".con" then
                names[#names + 1] = name
              end
            end
          end)
          if total > 0 then break end
        end
      end
      if total == 0 then why = "constructionRep_unreadable" end
    end
    table.sort(names, function(p, q)
      local ps, qs = p:find("small", 1, true) ~= nil, q:find("small", 1, true) ~= nil
      if ps ~= qs then return ps end
      return p < q
    end)
    local pick = names[1]
    self.station_pick = pick or false
    self.station_pick_why = pick and "constructionRep" or why
    log("station inventory total=" .. total .. " rail=" .. #names .. " pick=" .. tostring(pick or "-") ..
      " why=" .. self.station_pick_why)
    for i = 1, math.min(#names, 3) do log("station inventory rail" .. i .. "=" .. names[i]) end
    return pick, self.station_pick_why
  end

  -- The parameters of a modular station (D-139). The game's only rail construction, `modular_station`, builds
  -- itself from `params.modules` (slot id -> module), which the game's tool fills by running the construction's
  -- own `createTemplateFn`; a conversion with empty params raised a Lua error in the construction script
  -- (`pairs(params.modules)`, nil; [GRA] 2026-12-11, rail run on `f18cdce`). The function is resolved the way the
  -- game does (`createTemplateScript` of the construction's description, `util.useFn("file@function")`),
  -- called with the parameters of the smallest passenger through station (one track) and its result is wrapped
  -- into module tables. All of it is unverified on build 40444 (the description's field names, `useFn`, the
  -- parameter indices): every step reports why it failed, and a station whose parameters cannot be built is
  -- `unsupported` (`station_params_<why>`) instead of sending a guess.
  local STATION_PARAMS = { templateIndex = 0, year = 2000, tracks = 1, length = 2, trackType = 2, catenary = 1 }

  local function module_entry(name)
    local low = tostring(name):lower()
    local meta = {}
    if low:find("platform_cargo", 1, true) then
      meta.platform = true; meta.cargo_platform = true
    elseif low:find("platform_passenger", 1, true) and not low:find("roof", 1, true) then
      meta.platform = true; meta.passenger_platform = true
    elseif low:find(".street_template", 1, true) then
      meta.track = true
    end
    return { name = name, variant = 0, metadata = meta }
  end

  -- `util.useFn("file@name.sub")` of the game's script module `util` (`scripts/util.tl`): it asks the global
  -- `loaderHelper` to load the file and walks the global `game` along `file`, then the dotted parts of the name
  -- (the coordinator's reading of the game's scripts, 2026-12-11; [GRA]: `util` and `useFn` are not on `api`).
  -- Tried in order: a `useFn` on `api`, the module through `ug_require`, `loaderHelper` and `game` by hand.
  -- Returns the function, or nil and a line saying which globals exist and what failed.
  local function use_fn(api, spec)
    local g = type(_G) == "table" and _G or {}
    local api_fail
    for _, where in ipairs({ "util.useFn", "useFn", "engine.util.useFn" }) do
      local f = resolve(api, where)
      if f ~= nil then
        local ok, fn = call(f, spec)
        if ok and fn ~= nil then return fn end
        api_fail = "api." .. where .. "_" .. short(fn)
      end
    end
    local notes = { api_fail }
    local function have(name) return safe_get(g, name) ~= nil and "1" or "0" end
    notes[#notes + 1] = "globals loaderHelper=" .. have("loaderHelper") .. " ug_require=" .. have("ug_require") ..
      " require=" .. have("require") .. " game=" .. have("game") .. " util=" .. have("util")
    local ugr = safe_get(g, "ug_require") or safe_get(g, "require")
    if ugr ~= nil then
      local ok, util = call(ugr, "::/scripts/util.tl")
      if not ok or util == nil then ok, util = call(ugr, "scripts/util") end
      local f = ok and safe_get(util, "useFn") or nil
      if f ~= nil then
        local ok2, fn = call(f, spec)
        if ok2 and fn ~= nil then return fn end
        notes[#notes + 1] = "util.useFn_" .. short(fn)
      else
        notes[#notes + 1] = "util_" .. (ok and "no_useFn" or short(util))
      end
    end
    local lh = safe_get(g, "loaderHelper")
    local file, name = tostring(spec):match("^(.-)@(.+)$")
    if lh ~= nil and file ~= nil then
      local f = safe_get(lh, "useFn")
      local ok = call(f, lh, file)
      local node = safe_get(safe_get(g, "game"), file)
      for part in name:gmatch("[^.]+") do node = safe_get(node, part) end
      if node ~= nil then return node end
      notes[#notes + 1] = "loaderHelper_" .. (ok and "walk_empty" or "failed")
    end
    return nil, table.concat(notes, " ")
  end

  local function station_params(api, file)
    self.station_params_cache = self.station_params_cache or {}
    local cached = self.station_params_cache[file]
    if cached ~= nil then return cached[1], cached[2] end
    local function remember(params, why)
      self.station_params_cache[file] = { params, why }
      log("station params file=" .. file .. " " .. (params and "ok" or ("why=" .. tostring(why))))
      return params, why
    end
    local rep = resolve(api, "res.constructionRep")
    if rep == nil then return remember(nil, "no_constructionRep") end
    local okall, all = call(safe_get(rep, "getAll"))
    if not okall or all == nil then return remember(nil, "no_getAll") end
    local index
    pcall(function()
      for k, v in pairs(all) do
        if v == file then index = k; break end
      end
    end)
    if index == nil then return remember(nil, "file_not_listed") end
    local okget, desc = call(safe_get(rep, "get"), index)
    if not okget or desc == nil then okget, desc = call(safe_get(rep, "get"), rep, index) end
    if not okget or desc == nil then return remember(nil, "no_description") end
    local ref = safe_get(desc, "createTemplateScript")
    local fname = safe_get(ref, "fileName")
    if type(fname) ~= "string" or fname == "" then return remember(nil, "no_createTemplateScript") end
    local spec = fname:find("@", 1, true) and fname or (fname .. "@createTemplateFn")
    local fn, ufail = use_fn(api, spec)
    if fn == nil then
      log("station params ref=" .. short(fname) .. " " .. ufail)
      return remember(nil, "no_useFn")
    end
    local params = {}
    for k, v in pairs(STATION_PARAMS) do params[k] = v end
    local okrun, mods = call(fn, {}, params)
    if not okrun then return remember(nil, "createTemplateFn_" .. short(mods)) end
    if type(mods) ~= "table" then return remember(nil, "createTemplateFn_returned_" .. type(mods)) end
    local modules, n, keys = {}, 0, {}
    for slot, m in pairs(mods) do
      modules[slot] = type(m) == "table" and m or module_entry(m)
      n = n + 1
      keys[#keys + 1] = slot
    end
    if n == 0 then return remember(nil, "createTemplateFn_empty") end
    table.sort(keys, function(p, q) return tostring(p) < tostring(q) end)
    for i = 1, math.min(#keys, 3) do
      local m = modules[keys[i]]
      log("station params module" .. i .. " slot=" .. tostring(keys[i]) .. " name=" .. short(m.name))
    end
    params.modules = modules
    return remember(params, nil)
  end

  -- The engine's conversion of one construction at a placement, without building it (D-125, D-140). The conversion
  -- is the `proposal` of a build command's result, not a field of `makeProposalData`'s answer ([GRA] 2026-12-11,
  -- rail run on `fbc9f0c`: `no_conversion` for both orientations): the way the replay obtains it (MPFever
  -- `replayNativeConstruction`, D-121) is a command with the construction twice, a guaranteed collision, so that
  -- nothing is built, and the callback carries the converted proposal. The command is sent inside a replay scope
  -- (the sync layer lets it pass untouched). Returns the pending conversion (`done` is set by the callback) or nil,
  -- why.
  -- the flags of the replay's dry run (proposal.lua build_station_dry); the conversion's context is also the
  -- context of the station's build
  local function station_flags(ctx)
    pcall(function()
      ctx.checkTerrainAlignment = false
      ctx.cleanupStreetGraph = false
      ctx.gatherBuildings = true
      ctx.gatherFields = true
    end)
  end

  local function convert_station(api, file, theta, p)
    local station_params_for, pwhy = station_params(api, file)
    if station_params_for == nil then return nil, "params_" .. tostring(pwhy) end
    local function one()
      return { fileName = file, params = station_params_for, transf = M.station_transf(theta, p),
        playerEntity = self.player or -1, name = "" }
    end
    local data = {
      proposal = { constructionsToAdd = { one(), one() }, constructionsToRemove = {} },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }
    local args, err = rebuild(api, data)
    if not args then return nil, err end
    station_flags(args[2])
    local maker = resolve(api, "cmd.makeWorldBuildProposalCmd")
    local sendf = resolve(api, "cmd.sendCommand")
    if maker == nil or sendf == nil then return nil, "no_makeWorldBuildProposalCmd" end
    local okm, cmd = call(maker, args[1], args[2], false, true)
    if not okm then return nil, "factory_" .. short(cmd) end
    local pd = { done = false, t = mark(), ctx = args[2] }
    local scoped = false
    if type(native.begin_replay_scope) == "function" then
      local okc, oks, serr = pcall(native.begin_replay_scope)
      if not okc or not oks then return nil, "replay_scope_" .. short(not okc and oks or serr) end
      scoped = true
    end
    local oks, serr = call(sendf, cmd, function(res, success)
      pd.done = true
      pd.success = success
      -- The conversion is a native object: its parts are taken here, with the result that owns them kept, because
      -- reading `proposal` and `toAdd` again many pumps later came back nil on `4473cc8` (the parent had been
      -- collected, [HYPOTHESIS]) although the same read worked at the placement.
      pd.res = res
      pd.conv = safe_get(res, "proposal")
      pd.sp = safe_get(pd.conv, "proposal")
      pd.ta = safe_get(pd.conv, "toAdd")
      -- what the engine priced the refused two-construction command at (logged only: the figure is not the
      -- station's price, D-143)
      pd.rcosts = tonumber(safe_get(safe_get(res, "resultProposalData"), "costs"))
    end)
    if scoped then
      local okc, oke = pcall(native.end_replay_scope)
      if not okc or not oke then
        if type(native.reset_replay_scope) == "function" then pcall(native.reset_replay_scope) end
        log("station replay scope not closed cleanly")
      end
    end
    if not oks then
      self.raised.station = (self.raised.station or 0) + 1
      return nil, "send_" .. short(serr)
    end
    return pd
  end

  local function read_converted(pd)
    if pd.conv == nil then return nil, "no_conversion" end
    local rd, rerr = M.read_conversion(pd.conv, pd.sp, pd.ta)
    if rd == nil then return nil, rerr end
    return { conv = pd.conv, sp = pd.sp, ta = pd.ta, res = pd.res, rd = rd, ctx = pd.ctx, success = pd.success,
      rcosts = pd.rcosts }
  end

  -- Placement of the station beyond the end `b` of the track site, its track in line with the site's
  -- and its nearest free end `gap` metres from `b`: one conversion per orientation (the station's
  -- track may run along either axis of its model), the parallel one is shifted and converted again.
  -- The conversions are asynchronous: this is called again until it stops answering "wait"; `ps` is its
  -- state. Returns "wait", the placement, or nil, why.
  local function place_station(api, site, file, gap, ps)
    local ori = { 0, pi / 2 }
    if not ps.init then
      local dx, dy = site.b.x - site.a.x, site.b.y - site.a.y
      local l = sqrt(dx * dx + dy * dy)
      if l < 1 then return nil, "degenerate_site" end
      ps.d = { x = dx / l, y = dy / l }
      ps.heading = math.atan2 and math.atan2(dy, dx) or math.atan(dy, dx)
      ps.p0 = { x = site.b.x + ps.d.x * 150, y = site.b.y + ps.d.y * 150 }
      ps.p0.z = terrain_z(api, ps.p0.x, ps.p0.y, site.b.z)
      ps.trail, ps.k, ps.stage, ps.init = {}, 1, "first", true
    end
    local d, trail = ps.d, ps.trail
    while true do
      if ps.pending ~= nil then
        local pd = ps.pending
        if not pd.done and elapsed(pd.t) < CALLBACK_TIMEOUT_S then return "wait" end
        ps.pending = nil
        local chk, cerr
        if pd.done then
          chk, cerr = read_converted(pd)
        else
          cerr = "conversion_timeout"
        end
        local theta = ps.heading + ori[ps.k]
        if ps.stage == "first" then
          if chk == nil then
            trail[#trail + 1] = "o" .. ps.k .. ":" .. tostring(cerr)
            ps.k = ps.k + 1
          else
            local fit, ferr = M.station_fit(chk.rd, site.b, d)
            log(fmt("station conv try=%d nodes=%d segs=%d cons=%d success=%s rcosts=%s %s", ps.k, #chk.rd.nodes,
              #chk.rd.segs, chk.rd.cons, tostring(chk.success), tostring(chk.rcosts), fit and
              fmt("lon=%.1f lat=%.1f par=%.2f", fit.lon, fit.lat, fit.par) or ("why=" .. tostring(ferr))))
            if fit == nil then
              trail[#trail + 1] = "o" .. ps.k .. ":" .. tostring(ferr)
              ps.k = ps.k + 1
            elseif fit.par < 0.95 then
              trail[#trail + 1] = fmt("o%d:not_parallel_%.2f", ps.k, fit.par)
              ps.k = ps.k + 1
            else
              ps.p1 = { x = ps.p0.x - fit.lat * -d.y + (gap - fit.lon) * d.x,
                y = ps.p0.y - fit.lat * d.x + (gap - fit.lon) * d.y }
              ps.p1.z = terrain_z(api, ps.p1.x, ps.p1.y, ps.p0.z)
              ps.stage = "shifted"
            end
          end
        else
          if chk == nil then return nil, table.concat(trail, "|") .. "|o" .. ps.k .. "_shifted:" .. tostring(cerr) end
          local fit2, ferr2 = M.station_fit(chk.rd, site.b, d)
          if fit2 == nil then return nil, "shifted_" .. tostring(ferr2) end
          log(fmt("station shifted lon=%.1f lat=%.1f par=%.2f success=%s", fit2.lon, fit2.lat, fit2.par,
            tostring(chk.success)))
          if math.abs(fit2.lat) > 1 or math.abs(fit2.lon - gap) > 2 then
            return nil, fmt("misplaced_lon%.1f_lat%.1f", fit2.lon, fit2.lat)
          end
          return { chk = chk, fit = fit2, theta = theta, pos = ps.p1, ori = ps.k }
        end
      end
      if ps.k > #ori then return nil, table.concat(trail, "|") end
      if (self.raised.station or 0) >= RAISE_LIMIT then
        trail[#trail + 1] = "circuit_open"
        return nil, table.concat(trail, "|")
      end
      local theta = ps.heading + ori[ps.k]
      local pd, perr = convert_station(api, file, theta, ps.stage == "first" and ps.p0 or ps.p1)
      if pd == nil then
        if ps.stage == "shifted" then return nil, table.concat(trail, "|") .. "|o" .. ps.k .. "_shifted:" .. short(perr) end
        trail[#trail + 1] = "o" .. ps.k .. ":" .. short(perr)
        ps.k = ps.k + 1
      else
        ps.pending = pd
        return "wait"
      end
    end
  end

  -- Names of the data members of a native object (`obj.__members`, as the reflection of tree mode reads it), or {}.
  local function member_names(obj)
    local names, seen = {}, {}
    local ok, mem = pcall(function() return obj.__members end)
    if not ok or type(mem) ~= "table" then return names end
    for k, v in pairs(mem) do
      local name = type(k) == "string" and k or (type(v) == "string" and v or nil)
      if name ~= nil and not seen[name] and type(v) ~= "function" then
        seen[name] = true
        names[#names + 1] = name
      end
    end
    table.sort(names)
    return names
  end

  -- `name#size` of every member that is a list or a map (the diagnostic of the station's conversion).
  local function members_brief(obj)
    local out = {}
    for _, name in ipairs(member_names(obj)) do
      local v = safe_get(obj, name)
      if type(v) == "table" or type(v) == "userdata" then
        local n = list_len(v)
        out[#out + 1] = name .. (n > 0 and ("#" .. n) or "")
      end
      if #out >= 40 then break end
    end
    return table.concat(out, ",")
  end

  -- Removes from the member `name` of `obj` every entry that belongs to a dropped node or segment (the second
  -- copy of the construction in the conversion, D-140): the entries of a list that carry an `entity`, `segment`,
  -- `edge` or `node` field naming a dropped id, and the entries of a map keyed by a dropped id. Returns the
  -- size before and after, or nil when nothing was removed.
  local function prune_member(obj, name, rd)
    local v = safe_get(obj, name)
    if v == nil or type(v) == "number" or type(v) == "string" or type(v) == "boolean" then return nil end
    local n0 = list_len(v)
    if name == "segmentTags" and n0 > 0 and n0 == #rd.seg_kept then
      -- one tag per segment in the order of the segments (36 tags for the 36 segments of the two copies on
      -- `4473cc8`): keep the first copy's, with an empty tag first for the stretch that is put in front
      local first = list_at(v, 1)
      local blank = type(first) == "string" and "" or {}
      local kept = { blank }
      for i = 1, n0 do
        if rd.seg_kept[i] then kept[#kept + 1] = list_at(v, i) end
      end
      local ok = pcall(function() obj[name] = kept end)
      if not ok then return nil, "assign" end
      return n0, #kept
    end
    if name == "frozenNodes" and n0 > 0 and type(list_at(v, 1)) == "number" then
      -- 0-based indices into the added nodes: the second copy's lie beyond the kept nodes
      local kept, removed = {}, 0
      for i = 1, n0 do
        local x = list_at(v, i)
        if type(x) == "number" and x >= #rd.nodes then removed = removed + 1 else kept[#kept + 1] = x end
      end
      if removed == 0 then return nil end
      local ok = pcall(function() obj[name] = kept end)
      if not ok then return nil, "assign" end
      return n0, #kept
    end
    local function gone(id)
      id = tonumber(id)
      return id ~= nil and (rd.dropped[id] == true or rd.dropped_segs[id] == true)
    end
    local n = list_len(v)
    local first = n > 0 and list_at(v, 1) or nil
    local kept, removed = {}, 0
    if first ~= nil and (type(first) == "table" or type(first) == "userdata") then
      for i = 1, n do
        local e = list_at(v, i)
        local drop = false
        for _, f in ipairs({ "entity", "segment", "edge", "node", "edgeEntity" }) do
          if gone(safe_get(e, f)) then drop = true end
        end
        if drop then removed = removed + 1 else kept[#kept + 1] = e end
      end
      if removed == 0 then return nil end
      local ok = pcall(function() obj[name] = kept end)
      if not ok then return nil, "assign" end
      return n, #kept
    end
    -- a map keyed by entity ids (iterated, never read by key)
    local entries, total = {}, 0
    local okp = pcall(function()
      for k, val in pairs(v) do
        total = total + 1
        if gone(k) then removed = removed + 1 else entries[k] = val end
      end
    end)
    if not okp or removed == 0 then return nil end
    local ok = pcall(function() obj[name] = entries end)
    if not ok then return nil, "assign" end
    return total, total - removed
  end

  -- The tool's form of a station snapped onto a track end (the shape captured from the game's tool,
  -- tests/lua/test_proposal.lua): the engine's conversion of the construction, with the stretch from the
  -- existing end node of the track to the station's free end first in the street part, and that free end
  -- frozen in the construction. The stretch is a segment rebuilt like a scripted track (the template and
  -- lanes of an existing track edge). Returns the build args and a summary, or nil, why.
  -- The station's price before the send (D-153): `makeProposalData` takes only a `SimpleProposal` (D-143), so the
  -- two script parts of the build are priced separately, each with the context flags of the build: the
  -- construction alone at the placement (the script form whose dry run ran without an error on `fbc9f0c`, D-140)
  -- and the stretch from the track's end node to the station's free end (the stretch's own track site form).
  -- Returns the price or nil, why, and both checks for the log.
  local function price_station(api, site, place, end_node, file)
    local sparams, pwhy = station_params(api, file)
    if sparams == nil then return nil, "params_" .. tostring(pwhy) end
    local con, cerr
    local con_args, rerr = rebuild(api, {
      proposal = { constructionsToAdd = { { fileName = file, params = sparams, transf = M.station_transf(place.theta,
        place.pos), playerEntity = self.player or -1, name = "" } }, constructionsToRemove = {} },
      context = nil, ignoreErrors = false, playerInitiated = true,
    })
    if con_args then
      station_flags(con_args[2])
      con, cerr = engine_check(api, con_args[1], con_args[2])
    else
      cerr = "rebuild_" .. tostring(rerr)
    end
    local str, serr
    local variant = site_variant(api, site) or variants(api, "track")[1]
    local str_args, srerr = rebuild(api, candidate_data("track", site.b, place.fit.node.pos, end_node, variant))
    if str_args then
      station_flags(str_args[2])
      str, serr = engine_check(api, str_args[1], str_args[2])
    else
      serr = "rebuild_" .. tostring(srerr)
    end
    local price, why = M.station_price(con or cerr, str or serr)
    return price, why, con, str
  end

  local function station_args(api, site, place, end_node)
    local conv, rd, fit = place.chk.conv, place.chk.rd, place.fit
    local variant = site_variant(api, site) or variants(api, "track")[1]
    local stretch_args, serr = rebuild(api, candidate_data("track", site.b, fit.node.pos, end_node, variant))
    if not stretch_args then return nil, "stretch_" .. tostring(serr) end
    local edge = list_at(safe_get(safe_get(stretch_args[1], "streetProposal"), "edgesToAdd"), 1)
    if edge == nil then return nil, "stretch_no_edge" end
    local min_id = 0
    for _, n in ipairs(rd.nodes) do if n.id < min_id then min_id = n.id end end
    for _, sg in ipairs(rd.segs) do if sg.id < min_id then min_id = sg.id end end
    local sid = min_id - 1
    local sp = place.chk.sp or safe_get(conv, "proposal")
    local con = list_at(place.chk.ta or safe_get(conv, "toAdd"), 1)
    if sp == nil or con == nil then
      return nil, fmt("conversion_without_construction_%s%s", sp == nil and "sp" or "", con == nil and "con" or "")
    end
    local sb0 = tonumber(safe_get(con, "segmentsBefore")) or 0
    local fz0 = {}
    local raw_fz = safe_get(con, "frozenNodes")
    for i = 1, list_len(raw_fz) do fz0[#fz0 + 1] = tonumber(list_at(raw_fz, i)) end
    local trim_note = ""
    local ok, err = pcall(function()
      edge.entity = sid
      local comp = edge.comp
      comp.node1 = fit.node.id
      edge.comp = comp -- a struct field may come back as a copy
      local segs = { edge }
      local raw = sp.addedSegments
      for i = 1, list_len(raw) do
        local sg = list_at(raw, i)
        local sc = safe_get(sg, "comp") or sg
        if not (rd.dropped[tonumber(safe_get(sc, "node0"))] or rd.dropped[tonumber(safe_get(sc, "node1"))]) then
          segs[#segs + 1] = sg
        end
      end
      if rd.dup_nodes > 0 then
        local kept, rawn = {}, sp.addedNodes
        for i = 1, list_len(rawn) do
          local n = list_at(rawn, i)
          if not rd.dropped[tonumber(safe_get(n, "entity"))] then kept[#kept + 1] = n end
        end
        sp.addedNodes = kept
      end
      sp.addedSegments = segs
      conv.proposal = sp
      if rd.dup_nodes > 0 then
        -- the rest of the conversion that is keyed by node or segment (tags, node configurations, edge objects ...)
        local notes = {}
        for _, holder in ipairs({ { "conv", conv }, { "sp", sp } }) do
          for _, name in ipairs(member_names(holder[2])) do
            if name ~= "addedNodes" and name ~= "addedSegments" and name ~= "toAdd" and name ~= "proposal" then
              local before, after = prune_member(holder[2], name, rd)
              if before ~= nil then notes[#notes + 1] = fmt("%s.%s %d>%s", holder[1], name, before, tostring(after)) end
            end
          end
        end
        trim_note = table.concat(notes, ",")
      end
      local fz = {}
      for i, v in ipairs(fz0) do fz[i] = v end
      local seen = false
      for _, v in ipairs(fz) do if v == fit.node.idx0 then seen = true end end
      if not seen then fz[#fz + 1] = fit.node.idx0 end
      con.frozenNodes = fz
      con.segmentsBefore = sb0 + 1
      conv.toAdd = { con }
    end)
    if not ok then return nil, "assemble_" .. short(err) end
    -- one short line each: the bridge's log cuts a line at about 256 characters (the first run lost `pruned`)
    log("station members conv[" .. members_brief(conv) .. "]")
    log("station members sp[" .. members_brief(sp) .. "]")
    log("station members pruned[" .. trim_note .. "]")
    local summary = fmt("stretch=%d node0=%s node1=%d sb=%d>%d fz=%s>%s dup=%d/%d", sid, tostring(end_node), fit.node.id, sb0,
      sb0 + 1, table.concat(fz0, "+"), fit.node.idx0, rd.dup_nodes, rd.dup_segs)
    return { n = 4, conv, place.chk.ctx, false, true }, summary
  end

  -- How unfit the ground beyond the end `e` of a track is for a station running on (unit direction `dir`): the
  -- largest height difference to the end over the next 200 m, plus 1000 when any of it is water. Rail run on
  -- `8425041`: the end of the track looked into water and a drop of 8.6 m over 20 m (the engine's words: "Za duza
  -- pochylosc", "Umiesc na ladzie"). nil when the game offers no height lookup.
  local function end_unfitness(api, e, dir)
    if resolve(api, "engine.terrain.getHeightAt") == nil or resolve(api, "type.Vec2f.new") == nil then return nil end
    local z0 = terrain_z(api, e.x, e.y, nil)
    local worst, wet = 0, false
    for k = 1, 10 do
      local h = terrain_z(api, e.x + dir.x * 20 * k, e.y + dir.y * 20 * k, nil)
      if math.abs(h - z0) > worst then worst = math.abs(h - z0) end
      if h < LAND_MIN_HEIGHT then wet = true end
    end
    return worst + (wet and 1000 or 0)
  end

  -- The track site as seen from the end the station is attached to: the end `b` unless the ground beyond it is
  -- worse than beyond the start `a`, then the site turned round (a and b swapped), which the placement, the
  -- stretch and the registered site follow. Both instances reach the same choice from the same terrain.
  local function station_end(api, site)
    local dx, dy = site.b.x - site.a.x, site.b.y - site.a.y
    local l = sqrt(dx * dx + dy * dy)
    if l < 1 then return site end
    local d = { x = dx / l, y = dy / l }
    local ub = end_unfitness(api, site.b, d)
    local ua = end_unfitness(api, site.a, { x = -d.x, y = -d.y })
    if ub ~= nil and ua ~= nil then
      log(fmt("station ends b=%.1f a=%.1f", ub, ua))
      if ua + 1 < ub then
        return { id = site.id, kind = site.kind, a = site.b, b = site.a, variant = site.variant, turned = true, orig = site }
      end
    end
    return site
  end

  -- station site=S [name=N] [file=F] [gap=20] [plan=1]: a rail station attached to the end `b` of the
  -- track site S (built earlier) through a stretch of track (D-125). Registers the stretch as site N
  -- (default S_st) for `wait_edge`. plan=1 only computes the placement and registers N (the other
  -- instance, which replays the station instead of building it).
  function H.station(j, api, st)
    local site = self.sites[j.args.site or ""]
    local name = j.args.name or ((j.args.site or "") .. "_st")
    if site == nil then
      -- the stretch site shares the fate of the track site (a save without a track: unsupported)
      self.skipped[name] = self.skipped[j.args.site or ""] or "unknown_site"
      return missing_site(j)
    end
    if not st.sent then
      if site.kind ~= "track" then return "fail", { why = "site_not_track" } end
      if (self.raised.station or 0) >= RAISE_LIMIT then return "unsupported", { why = "circuit_open" } end
      if codec == nil or proposal == nil then return "unsupported", { why = "no_codec" } end
      self.player = self.player or player_entity(api)
      local file, fwhy = station_file(api, j.args.file)
      if file == nil then
        self.skipped[name] = fwhy
        return "unsupported", { why = fwhy }
      end
      local sparams, spwhy = station_params(api, file)
      if sparams == nil then
        self.skipped[name] = "station_params_" .. tostring(spwhy)
        return "unsupported", { why = "station_params_" .. tostring(spwhy), file = file }
      end
      local gap = num(j.args.gap, 20)
      st.ps = st.ps or {}
      st.end_site = st.end_site or station_end(api, site)
      site = st.end_site
      local place, perr = place_station(api, site, file, gap, st.ps)
      if place == "wait" then return "wait" end
      if place == nil then
        self.skipped[name] = "station_not_placed"
        return "fail", { why = "not_placed", file = file, trail = perr }
      end
      self.sites[name] = { a = site.b, b = place.fit.node.pos, kind = "track", variant = site_variant(api, site), id = name }
      local f = { site = j.args.site, name = name, file = file, ori = place.ori, pos = vec_str(place.pos),
        free_end = vec_str(place.fit.node.pos), lat = fmt("%.1f", place.fit.lat), lon = fmt("%.1f", place.fit.lon) }
      if j.args.plan == "1" then return "ok", f end
      local end_node = node_near(api, site.b, 4)
      if end_node == nil then return "fail", { why = "no_node_at_track_end", file = file } end
      local args, aerr = station_args(api, site, place, end_node)
      if not args then return "fail", { why = aerr, file = file } end
      log("station build " .. aerr .. " file=" .. file)
      -- `makeProposalData` takes only a SimpleProposal ([GRA] 2026-12-12, D-143): the price is the sum of the
      -- construction's and the stretch's dry runs and travels with the build as its proposal data (D-153)
      local price, pwhy, pcon, pstr = price_station(api, site, place, end_node, file)
      local function part(chk) return chk and chk.costs and fmt("%d", floor(chk.costs)) or "-" end
      if price ~= nil then
        log(fmt("station cost priced=%d con=%s str=%s", floor(price), part(pcon), part(pstr)))
        f.priced = fmt("%d", floor(price))
      else
        log(fmt("station cost not carried why=%s con=%s str=%s", short(pwhy), part(pcon), part(pstr)))
        f.priced = "-"
      end
      st.bal0 = player_balance(api)
      local sub, serr = submit(api, args, { skip_check = true, data = price ~= nil and { costs = price } or nil })
      if not sub then
        if serr == "no_capture" or serr == "no_makeWorldBuildProposalCmd" then return "unsupported", { why = serr } end
        if tostring(serr):sub(1, 8) == "factory_" then self.raised.station = (self.raised.station or 0) + 1 end
        return "fail", { why = serr, file = file }
      end
      st.sent, st.f = sub, f
      return "wait"
    end
    local sub = st.sent
    if not sub.done and not sub.no_callback and elapsed(sub.t) < CALLBACK_TIMEOUT_S then return "wait" end
    if sub.no_callback and elapsed(sub.t) < 3 then return "wait" end
    local f = st.f
    f.balance = (sub.before and fmt("%d", floor(sub.before)) or "-") .. ">" ..
      (sub.after and fmt("%d", floor(sub.after)) or "-")
    f.verdict = short(sub.verdict or (sub.no_callback and "no_callback" or "timeout"))
    -- the engine's own figure for the executed build next to the carried one: the residue a replaying game keeps
    -- after its booking when the sum of the script parts is not the engine's price (D-153)
    f.actual = sub.result_costs and fmt("%d", floor(sub.result_costs)) or "-"
    if sub.done and f.priced ~= "-" and sub.result_costs ~= nil then
      log(fmt("station cost check priced=%s actual=%s diff=%d", f.priced, f.actual,
        floor(sub.result_costs) - tonumber(f.priced)))
    end
    if sub.done and sub.success == true then return "ok", f end
    if sub.no_callback then return "ok", f end
    return "fail", f
  end

  -- ------------------------------------------------------------------ plan that survives a reload (D-133)

  -- A resync or a change of the world reloads the GUI Lua state, and with it this agent: its planned sites
  -- and the job in flight would be gone (round 3 of the suite: the join, after the host's resync, answered
  -- every job with `unknown_site`). The bridge process lives on, so the plan is kept there in two text slots
  -- (`plan`, `job`) and read back when the agent starts again.
  local function save_slot(slot, text)
    if type(native.auto_set_state) ~= "function" then return end
    pcall(native.auto_set_state, slot, text)
  end

  local function load_slot(slot)
    if type(native.auto_get_state) ~= "function" then return nil end
    local ok, text = pcall(native.auto_get_state, slot)
    if ok and type(text) == "string" and text ~= "" then return text end
    return nil
  end

  local function num_str(v) return fmt("%.3f", v) end
  local function vec_text(p) return num_str(p.x) .. "," .. num_str(p.y) .. "," .. num_str(p.z or 0) end

  --- The plan as one line: sites (`S|name|kind|a|b|variant`), reasons of unsupported sites (`K|name|why`),
  --- the anchor (`A|x,y,z`) and the area of the network (`B|x0,y0,x1,y1`), separated by `;`.
  function self.plan_text()
    local rec = {}
    local names = {}
    for name in pairs(self.sites) do names[#names + 1] = name end
    table.sort(names)
    for _, name in ipairs(names) do
      local st = self.sites[name]
      rec[#rec + 1] = table.concat({ "S", name, st.kind or "road", vec_text(st.a), vec_text(st.b),
        (st.variant and st.variant.name) or "-" }, "|")
    end
    names = {}
    for name in pairs(self.skipped) do names[#names + 1] = name end
    table.sort(names)
    for _, name in ipairs(names) do rec[#rec + 1] = "K|" .. name .. "|" .. short(self.skipped[name]) end
    if self.anchor then rec[#rec + 1] = "A|" .. vec_text(self.anchor) end
    if self.bbox then
      rec[#rec + 1] = fmt("B|%.3f,%.3f,%.3f,%.3f", self.bbox.x0, self.bbox.y0, self.bbox.x1, self.bbox.y1)
    end
    return table.concat(rec, ";")
  end

  persist_plan = function() save_slot("plan", self.plan_text()) end

  --- Reads a plan text back. Returns the number of sites restored.
  function self.restore_plan(text)
    local n = 0
    if type(text) ~= "string" then return 0 end
    for rec in text:gmatch("[^;]+") do
      local f = {}
      for part in (rec .. "|"):gmatch("([^|]*)|") do f[#f + 1] = part end
      if f[1] == "S" and f[2] and f[3] and f[4] and f[5] then
        local a, b = parse_vec(f[4]), parse_vec(f[5])
        if a and b then
          local vname = f[6]
          if vname and vname:find("^catalog") then self.allow_catalog = true end
          -- the variant (template, style, lanes) is read from the game when a build needs it (site_variant)
          self.sites[f[2]] = { id = f[2], kind = f[3] == "track" and "track" or "road", a = a, b = b,
            variant = (vname and vname ~= "-") and { name = vname, pending = true } or nil }
          n = n + 1
        end
      elseif f[1] == "K" and f[2] then
        self.skipped[f[2]] = f[3] or "unsupported"
      elseif f[1] == "A" and f[2] then
        self.anchor = parse_vec(f[2])
      elseif f[1] == "B" and f[2] then
        local x0, y0, x1, y1 = f[2]:match("^(-?[%d%.]+),(-?[%d%.]+),(-?[%d%.]+),(-?[%d%.]+)$")
        if x0 then self.bbox = { x0 = tonumber(x0), y0 = tonumber(y0), x1 = tonumber(x1), y1 = tonumber(y1) } end
      end
    end
    return n
  end

  -- The variant of a site, read from the game once for a site that came back from the bridge's slot.
  site_variant = function(api, site)
    local v = site.variant
    if v == nil or not v.pending then return v end
    local list = variants(api, site.kind)
    for _, cand in ipairs(list) do
      if cand.name == v.name then site.variant = cand; return cand end
    end
    site.variant = list[1]
    return site.variant
  end

  -- ------------------------------------------------------------------ pump

  local function finish(status, fields)
    local parts = { "id=" .. job.id, "op=" .. job.op, "status=" .. status }
    if type(fields) == "table" then
      local keys = {}
      for k in pairs(fields) do if k ~= "why" then keys[#keys + 1] = k end end
      table.sort(keys)
      -- the reason comes first: the runner's report keeps only the start of the line of a failed job
      if fields.why ~= nil then parts[#parts + 1] = "why=" .. short(fields.why) end
      for _, k in ipairs(keys) do parts[#parts + 1] = k .. "=" .. short(fields[k]) end
    end
    local line = table.concat(parts, " ")
    -- the plan and the end of the job are kept before the result goes out: a reload of the state between the
    -- two loses the answer (the driver's timeout reports it), never the other way round (a second answer)
    if job.op == "site" or job.op == "station" or job.op == "scan" then persist_plan() end
    save_slot("job", "")
    pcall(native.auto_put_result, line)
    log("result " .. line)
    if status == "ok" then self.jobs_done = self.jobs_done + 1 else self.jobs_failed = self.jobs_failed + 1 end
    job = nil
  end

  local function step()
    local api = api_of()
    if api == nil then return finish("fail", { why = "no_api" }) end
    local handler = H[job.op]
    if handler == nil then return finish("unsupported", { why = "unknown_op" }) end
    job.st = job.st or {}
    local ok, status, fields = pcall(handler, job, api, job.st)
    if not ok then return finish("fail", { why = "exception_" .. short(status) }) end
    if status == "wait" then return end
    finish(status, fields)
  end

  function self.pump()
    pumps = pumps + 1
    if self.enabled == false then return end
    if self.enabled == nil then
      if pumps < next_ask_pump then return end
      local ok, en = pcall(native.auto_enabled)
      if ok and type(en) == "boolean" then
        self.enabled = en
        if en then log("agent on (auto_jobs=1)") end
      else
        next_ask_pump = pumps + 150
      end
      if self.enabled ~= true then return end
    end
    if not self.restored then
      self.restored = true
      local n = self.restore_plan(load_slot("plan"))
      local pending = load_slot("job")
      if n > 0 or pending then
        log("restored sites=" .. n .. " job=" .. short(pending or "-"))
      end
      if pending then
        local parsed = M.parse_job(pending)
        if parsed and RESUMABLE[parsed.op] then
          job = parsed -- read-only: asked again from the start, the timeout restarts
        else
          -- a build or a plan interrupted by the reload: whether it ran is unknown, so it is not repeated
          save_slot("job", "")
          pcall(native.auto_put_result, "id=" .. (parsed and parsed.id or "?") .. " op=" ..
            (parsed and parsed.op or "?") .. " status=fail why=agent_restarted")
          return
        end
      end
    end
    if job ~= nil then return step() end
    local ok, text = pcall(native.auto_take_job)
    if not ok or type(text) ~= "string" or text == "" then return end
    local parsed, perr = M.parse_job(text)
    if parsed == nil then
      pcall(native.auto_put_result, "id=? op=? status=fail why=" .. short(perr))
      return
    end
    job = parsed
    save_slot("job", text)
    log("job " .. text)
    return step()
  end

  self._handlers = H
  return self
end

return M
