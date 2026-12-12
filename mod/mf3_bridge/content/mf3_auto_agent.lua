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
local TRACK_TEMPLATE = "::/infrastructure/track/standard.track_template"
local TOOL = "mf3_auto"
local CALLBACK_TIMEOUT_S = 30
local RAISE_LIMIT = 1 -- raised dry runs (engine assertions) per kind before the agent stops trying: each one stalls
                      -- the game for seconds and the join can lose the host (second run, 2026-12-10)
local PUMPS_PER_SECOND = 30 -- clock fallback when os.clock is frozen (reseed=1)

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
  }

  local pumps = 0
  local next_ask_pump = 0
  local job = nil
  local node_cache = nil -- per pump: node id -> position (cleared when a job starts a step)

  local function log(text) pcall(diag, "MF3AGENT " .. text) end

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
    return { data = data, critical = crit, costs = tonumber(safe_get(data, "costs")), messages = n,
      text = table.concat(texts, ";") }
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
  local function submit(api, args)
    if capture == nil then return nil, "no_capture" end
    local sp, ctx = args[1], args[2]
    local before_bal = player_balance(api)
    local chk = engine_check(api, sp, ctx)
    local pd = chk and chk.data or nil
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
      -- a guessed lane layout is only tried for roads; a track without lanes asserts in the engine
      if kind == "road" then
        list[#list + 1] = { name = "profile_lanes", template = pf.template, style = pf.style, lanes = "default" }
      end
    end
    if kind == "road" then list[#list + 1] = { name = "const", lanes = "default" } end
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
    if kind == "track" and profile(api, "track") == nil then
      -- no existing track edge to copy the template and the lanes from: a guessed track asserts in the engine
      self.skipped[name] = "no_track_profile"
      return "unsupported", { why = "no_track_profile" }
    end
    local blds, bwhy = buildings(api)
    local want_through = j.args.through == "buildings"
    local tries, max_tries = 0, num(j.args.max_tries, 300)
    local found
    local blind = false
    local reasons, logged = {}, 0

    local function reject(reason)
      local key = tostring(reason):gsub("%d+%.?%d*", "#"):sub(1, 110)
      reasons[key] = (reasons[key] or 0) + 1
      if logged < 10 then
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
    local function consider(a, b)
      tries = tries + 1
      if not inside(a) or not inside(b) then return reject("outside_network_area") end
      if overlaps(a, b) then return reject("overlaps_site") end
      local start_node
      if start_existing and j.args.plan ~= "1" then
        start_node = node_near(api, a, 4)
        if start_node == nil then return reject("no_node_at_start") end
      end
      local ok, why, chk, variant = try_candidate(api, kind, a, b, start_node)
      if not ok then return reject(why) end
      if why ~= nil then blind = true end
      if blds ~= nil and #blds > 0 then
        local n = buildings_near(blds, a, b, 14)
        if want_through and n == 0 then return reject("no_building_on_the_way") end
        if not want_through and n > 0 then return reject("buildings_on_the_way") end
      end
      found = { a = a, b = b, kind = kind, start_node = start_node, costs = chk and chk.costs or nil,
        variant = variant }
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
        for h = 0, 1 do
          local dx, dy = cos(h * pi / 2), sin(h * pi / 2)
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
      local rings = { 0, 80, 160, 260, 380, 520, 700, 900, 1200 }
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
      return "fail", { why = "no_site", tries = tries, buildings = blds and #blds or "-",
        reasons = table.concat(parts, "|") }
    end
    found.id = name
    self.sites[name] = found
    return "ok", { site = name, a = vec_str(found.a), b = vec_str(found.b),
      kind = kind, tries = tries, blind = blind and "1" or "0", variant = found.variant and found.variant.name or "-",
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
      local args, err = rebuild(api, candidate_data(site.kind, site.a, site.b, start_node, site.variant))
      if not args then return "fail", { why = err } end
      local sub, serr = submit(api, args)
      if not sub then
        if serr == "no_capture" or serr == "no_makeWorldBuildProposalCmd" then return "unsupported", { why = serr } end
        return "fail", { why = serr }
      end
      st.sent = sub
      return "wait"
    end
    local sub = st.sent
    if not sub.done and not sub.no_callback and elapsed(sub.t) < CALLBACK_TIMEOUT_S then return "wait" end
    if sub.no_callback and elapsed(sub.t) < 3 then return "wait" end
    local f = { site = j.args.site, check_critical = sub.check and (sub.check.critical and "1" or "0") or "-",
      costs = sub.check and sub.check.costs and fmt("%d", floor(sub.check.costs)) or "-",
      balance = (sub.before and fmt("%d", floor(sub.before)) or "-") .. ">" ..
        (sub.after and fmt("%d", floor(sub.after)) or "-"),
      verdict = short(sub.verdict or (sub.no_callback and "no_callback" or "timeout")) }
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

  -- station site=S: a station attached to the end of a track. Not scripted (see the reason below).
  function H.station(j, api)
    local site = self.sites[j.args.site or ""]
    if site == nil then return missing_site(j) end
    local rep = resolve(api, "res.constructionRep")
    if rep == nil then return "unsupported", { why = "no_constructionRep" } end
    return "unsupported", { why = "station_not_scripted",
      note = "a snapped station needs the tool's street part and the engine conversion (D-121)" }
  end

  -- ------------------------------------------------------------------ pump

  local function finish(status, fields)
    local parts = { "id=" .. job.id, "op=" .. job.op, "status=" .. status }
    if type(fields) == "table" then
      local keys = {}
      for k in pairs(fields) do keys[#keys + 1] = k end
      table.sort(keys)
      for _, k in ipairs(keys) do parts[#parts + 1] = k .. "=" .. short(fields[k]) end
    end
    local line = table.concat(parts, " ")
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
    if job ~= nil then return step() end
    local ok, text = pcall(native.auto_take_job)
    if not ok or type(text) ~= "string" or text == "" then return end
    local parsed, perr = M.parse_job(text)
    if parsed == nil then
      pcall(native.auto_put_result, "id=? op=? status=fail why=" .. short(perr))
      return
    end
    job = parsed
    log("job " .. text)
    return step()
  end

  self._handlers = H
  return self
end

return M
