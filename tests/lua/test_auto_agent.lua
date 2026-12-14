-- Tests of mod/mf3_bridge/content/mf3_auto_agent.lua (D-122) on a fake game: job grammar, the idle /
-- enabled states, site planning, build / demolish through the capture path, waiting for edges and the
-- degradation to "unsupported" / "fail" without exceptions. Nothing here claims how the real game behaves.
local agent_mod = require("mf3_bridge.content.mf3_auto_agent")

local function make_world()
  local w = { nodes = {}, edges = {}, results = {}, events = {}, sent = {}, jobs = {}, enabled = true,
    balance = 1000000, clock = 0, critical = false, removal = {}, builds = 0, state = {} }
  w.add_node = function(id, x, y) w.nodes[id] = { x = x, y = y, z = 0 } end
  w.add_edge = function(id, n0, n1) w.edges[id] = { node0 = n0, node1 = n1 } end
  local function sorted_keys(t)
    local out = {}
    for k in pairs(t) do out[#out + 1] = k end
    table.sort(out)
    return out
  end
  w.sums = { street_graph = function() return sorted_keys(w.nodes), sorted_keys(w.edges) end }
  w.api = {
    type = { ComponentType = { BASE_NODE = "BN", BASE_EDGE = "BE", ACCOUNT = "AC", GAME_TIME = "GT" } },
    engine = {
      getComponent = function(id, ct)
        if ct == "BN" then
          local n = w.nodes[id]
          return n and { position = n } or nil
        elseif ct == "BE" then
          return w.edges[id]
        elseif ct == "AC" then
          return { balance = w.balance, loan = 0 }
        elseif ct == "GT" then
          return { updateCount = 4242 }
        end
      end,
      util = {
        getPlayer = function() return 99 end,
        getWorld = function() return 7 end,
        proposal = {
          makeProposalData = function()
            return { errorState = { critical = w.critical, messages = {} }, costs = 1500 }
          end,
          makeSegmentsRemoveProposal = function(ids)
            w.removal[#w.removal + 1] = ids
            return { removal = ids }
          end,
        },
      },
    },
    cmd = {
      makeWorldBuildProposalCmd = function(sp, ctx, ignore, init) return { sp = sp, ctx = ctx, ignore = ignore, init = init } end,
      sendCommand = function(cmd, cb)
        w.sent[#w.sent + 1] = cmd
        w.callback = cb
      end,
    },
  }
  w.native = {
    auto_enabled = function() return w.enabled end,
    auto_take_job = function()
      return table.remove(w.jobs, 1) or ""
    end,
    auto_put_result = function(line) w.results[#w.results + 1] = line; return true end,
    -- the bridge's named slots: they outlive an agent (a reload of the GUI state, D-133)
    auto_set_state = function(slot, text) w.state[slot] = text ~= "" and text or nil; return true end,
    auto_get_state = function(slot) return w.state[slot] or "" end,
  }
  w.codec = {
    encode = function(_, data) return "BYTES", nil, data end,
    decode = function() return { values = { decoded = true } } end,
    describe_result = function(_, success) return "success=" .. tostring(success) end,
  }
  w.proposal = {
    rebuild_args_staged = function() return { n = 4, "SP", "CTX", false, true } end,
    rebuild_context = function() return {} end,
  }
  w.capture = {
    handle_event = function(_, name, param)
      w.events[#w.events + 1] = name
      w.event_params = w.event_params or {}
      w.event_params[name] = param
      return true
    end,
  }
  w.diag_lines = {}
  w.new_agent = function()
    return agent_mod.new({
      native = w.native, codec = w.codec, proposal = w.proposal, capture = w.capture,
      world_sums_mod = w.sums, get_api = function() return w.api end,
      diag = function(line) w.diag_lines[#w.diag_lines + 1] = line end,
      clock = function() return w.clock end,
    })
  end
  w.agent = w.new_agent()
  return w
end

-- Pumps until a result line shows up (or n pumps). Returns the last result line.
local function run_job(w, text, n)
  w.jobs[#w.jobs + 1] = text
  local before = #w.results
  for _ = 1, n or 200 do
    w.agent.pump()
    if #w.results > before then break end
  end
  return w.results[#w.results]
end

local function field(line, key)
  return line and line:match("%f[%w_]" .. key .. "=(%S*)")
end

return function(t)
  local test, eq, truthy = t.test, t.eq, t.truthy

  test("auto_agent: parse_job reads id, op and key=value arguments", function()
    local j = agent_mod.parse_job("j1_3 site name=R1 kind=road len=70 near=site:R0.b")
    eq(j.id, "j1_3")
    eq(j.op, "site")
    eq(j.args.name, "R1")
    eq(j.args.near, "site:R0.b")
    eq(j.args.len, "70")
    local bad, err = agent_mod.parse_job("")
    eq(bad, nil)
    eq(err, "empty")
    local only_id, err2 = agent_mod.parse_job("lonely")
    eq(only_id, nil)
    eq(err2, "bad_job")
  end)

  test("auto_agent: straight_data builds a road with lanes and a track without", function()
    local a, b = { x = 0, y = 0, z = 1 }, { x = 70, y = 0, z = 2 }
    local road = agent_mod.straight_data("road", a, b)
    local e = road.proposal.streetProposal.edgesToAdd[1]
    eq(#road.proposal.streetProposal.nodesToAdd, 2)
    eq(e.type, 0)
    eq(e.comp.roadType, 1)
    eq(#e.comp.laneConfigs, 4)
    eq(e.comp.node0, -1)
    eq(e.comp.tangent0.x, 70)
    local track = agent_mod.straight_data("track", a, b)
    local te = track.proposal.streetProposal.edgesToAdd[1]
    eq(te.type, 1)
    eq(te.comp.roadType, 0)
    eq(#te.comp.laneConfigs, 0)
    local from_node = agent_mod.straight_data("road", a, b, 555)
    eq(#from_node.proposal.streetProposal.nodesToAdd, 1, "only the end node is added")
    eq(from_node.proposal.streetProposal.edgesToAdd[1].comp.node0, 555)
  end)

  test("auto_agent: stays idle when the bridge says auto_jobs is off", function()
    local w = make_world()
    w.enabled = false
    w.jobs[1] = "j1 caps"
    for _ = 1, 20 do w.agent.pump() end
    eq(#w.results, 0)
    eq(#w.jobs, 1, "the job is not taken")
    eq(w.agent.enabled, false)
  end)

  test("auto_agent: asks again later when the bridge does not answer", function()
    local w = make_world()
    local answers = 0
    w.native.auto_enabled = function() answers = answers + 1; return nil end
    for _ = 1, 20 do w.agent.pump() end
    eq(answers, 1, "one question, then a pause before the next")
    eq(w.agent.enabled, nil)
  end)

  test("auto_agent: caps reports the available game functions and the balance", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local line = run_job(w, "j1 caps")
    eq(field(line, "status"), "ok")
    eq(field(line, "proposal_data"), "1")
    eq(field(line, "terrain"), "0")
    eq(field(line, "town_buildings"), "0")
    eq(field(line, "balance"), "1000000")
    eq(field(line, "capture"), "1")
    eq(field(line, "sums"), "1")
    truthy(w.agent.enabled)
  end)

  test("auto_agent: scan picks the lowest node as the anchor, independent of the order", function()
    local w = make_world()
    w.add_node(5, 300, 40)
    w.add_node(2, 100, 90)
    w.add_node(9, 100, 20)
    local line = run_job(w, "j1 scan")
    eq(field(line, "status"), "ok")
    eq(field(line, "nodes"), "3")
    eq(field(line, "anchor"), "100,20,0")
    eq(field(line, "balance"), "1000000")
  end)

  test("auto_agent: probe reports counts, balance and the game's update counter", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.add_node(2, 50, 0)
    w.add_edge(10, 1, 2)
    local line = run_job(w, "j1 probe label=P1")
    eq(field(line, "status"), "ok")
    eq(field(line, "label"), "P1")
    eq(field(line, "nodes"), "2")
    eq(field(line, "edges"), "1")
    eq(field(line, "uc"), "4242")
    eq(field(line, "balance"), "1000000")
  end)

  test("auto_agent: site plans a road at the anchor and registers it", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "site"), "R1")
    eq(field(line, "a"), "0,0,0")
    eq(field(line, "b"), "70,0,0")
    eq(field(line, "tries"), "1")
    truthy(w.agent.sites.R1)
    -- the same planning on a second instance gives the same coordinates
    local w2 = make_world()
    w2.add_node(1, 0, 0)
    eq(field(run_job(w2, "j1 site name=R1 kind=road len=70"), "b"), "70,0,0")
  end)

  test("auto_agent: site skips candidates the engine refuses and ones that overlap another site", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local n = 0
    w.api.engine.util.proposal.makeProposalData = function()
      n = n + 1
      return { errorState = { critical = n <= 2, messages = {} }, costs = 10 }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "tries"), "3", "two critical dry runs, then a free candidate")
    -- a second site must keep 40 m from the first one
    local second = run_job(w, "j2 site name=R2 kind=road len=70")
    eq(field(second, "status"), "ok")
    local s1, s2 = w.agent.sites.R1, w.agent.sites.R2
    local function d(p, a, b)
      local abx, aby = b.x - a.x, b.y - a.y
      local tt = ((p.x - a.x) * abx + (p.y - a.y) * aby) / (abx * abx + aby * aby)
      tt = math.max(0, math.min(1, tt))
      return math.sqrt((p.x - a.x - tt * abx) ^ 2 + (p.y - a.y - tt * aby) ^ 2)
    end
    truthy(d(s2.a, s1.a, s1.b) >= 40 and d(s2.b, s1.a, s1.b) >= 40, "R2 does not touch R1")
  end)

  test("auto_agent: a planned continuation starts at the end of a registered site and follows its direction", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    run_job(w, "j1 site name=R1 kind=road len=70")
    local line = run_job(w, "j2 site name=R2 kind=road len=70 near=site:R1.b dir=site:R1 start=existing plan=1")
    eq(field(line, "status"), "ok")
    eq(field(line, "a"), "70,0,0")
    eq(field(line, "b"), "140,0,0", "first candidate continues straight on")
    eq(field(line, "start_node"), "-", "planning does not need the node to exist yet")
  end)

  test("auto_agent: a real start=existing site needs a node at the start", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.add_node(2, 70, 0)
    w.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    local line = run_job(w, "j2 site name=R2 kind=road len=70 near=site:R1.b dir=site:R1 start=existing")
    eq(field(line, "status"), "ok")
    eq(field(line, "start_node"), "2")
    local none = run_job(w, "j3 site name=R3 kind=road len=70 near=200,0 start=existing")
    eq(field(none, "status"), "fail")
    eq(field(none, "why"), "no_site")
  end)

  test("auto_agent: site through=buildings is unsupported when the game cannot list buildings", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local line = run_job(w, "j1 site name=R3 kind=road len=90 through=buildings")
    eq(field(line, "status"), "unsupported")
    truthy(field(line, "why"):find("no_buildings_", 1, true))
  end)

  test("auto_agent: buildings come from the construction enumeration when the town map has none", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.api.type.ComponentType.CONSTRUCTION = "CO"
    local prev = w.api.engine.getComponent
    local sites = { [901] = 120, [902] = 400 }
    w.api.engine.getComponent = function(id, ct)
      if ct == "CO" then
        local x = sites[id]
        if not x then return nil end
        local t = {}
        t[13], t[14], t[15] = x, 0, 0
        return { transf = t }
      end
      return prev(id, ct)
    end
    w.api.engine.forEachEntityWithComponent = function(cb, ct)
      if ct ~= "CO" then error("only constructions") end
      cb(901); cb(902)
    end
    local scan = run_job(w, "j1 scan")
    eq(field(scan, "buildings"), "2")
    local line = run_job(w, "j2 site name=R3 kind=road len=90 through=buildings")
    eq(field(line, "status"), "ok")
    eq(field(line, "buildings_hit"), "1")
  end)

  test("auto_agent: a site is never planned over water (terrain below the land threshold)", function()
    local w = make_world()
    w.add_node(1, 0, 0); w.add_node(2, 20, 0)
    w.api.type = w.api.type or {}
    w.api.type.Vec2f = { new = function(x, y) return { x = x, y = y } end }
    w.api.engine.terrain = { getHeightAt = function(v) return v.x > 30 and -5 or 10 end }
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "low"), "10.0")
    local a, b = field(line, "a"), field(line, "b")
    for _, p in ipairs({ a, b }) do
      local x = tonumber(p:match("^(-?[%d%.]+)"))
      truthy(x <= 30, line)
    end
  end)

  test("auto_agent: the anchor is the node nearest to the centre of the network and sites stay inside its area", function()
    local w = make_world()
    w.add_node(1, -3000, 0)   -- a node at the border of the map
    w.add_node(2, 0, 0)
    w.add_node(3, 100, 0)
    w.add_node(4, 3000, 0)
    local scan = run_job(w, "j1 scan")
    -- mean x = 25, rounded to 50: nodes 2 and 3 are equally near, the first in (x, y) order wins
    eq(field(scan, "anchor"), "0,0,0")
    eq(field(scan, "bbox"), "-3000,0,3000,0")
  end)

  test("auto_agent: a site is searched with the template of an existing edge, tracks without own lanes", function()
    local w = make_world()
    w.add_node(1, 0, 0); w.add_node(2, 20, 0)
    w.edges[10] = { node0 = 1, node1 = 2, roadType = 0, type = 0, roadTemplate = "real/track.template", roadStyle = "real_style" }
    w.edges[11] = { node0 = 1, node1 = 2, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    local seen = {}
    w.codec.encode = function(_, data)
      local e = data.proposal.streetProposal.edgesToAdd[1]
      seen[#seen + 1] = { tmpl = e.comp.roadTemplate, style = e.comp.roadStyle, lanes = #e.comp.laneConfigs }
      return "BYTES"
    end
    local line = run_job(w, "j1 site name=T1 kind=track len=120")
    eq(field(line, "status"), "ok")
    eq(field(line, "variant"), "profile")
    eq(seen[1].tmpl, "real/track.template")
    eq(seen[1].style, "real_style")
    eq(seen[1].lanes, 0)
    seen = {}
    local road = run_job(w, "j2 site name=R1 kind=road len=70 rot=3")
    eq(field(road, "status"), "ok")
    eq(seen[1].tmpl, "real/street.template")
    eq(seen[1].lanes, 0, "the template's own lanes first")
  end)

  test("auto_agent: a variant the engine refuses is followed by the next one, and refusals are explained", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "",
      laneConfigs = { { speed = 12 } } }
    w.proposal.extract_lane_configs = function(raw) return { { speed = raw[1].speed } } end
    local calls = 0
    w.api.engine.util.proposal.makeProposalData = function()
      calls = calls + 1
      if calls == 1 then return { errorState = { critical = true, messages = { "bad.slope" } }, costs = 1 } end
      return { errorState = { critical = false, messages = {} }, costs = 7 }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "variant"), "profile")
    local logged = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("profile", 1, true) then logged = true end
    end
    truthy(logged, "profile is logged")

    local w2 = make_world()
    w2.add_node(1, 0, 0)
    w2.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = true, messages = { "bad.terrain" } }, costs = 1 }
    end
    local failed = run_job(w2, "j1 site name=R1 kind=road len=70 max_tries=5")
    eq(field(failed, "status"), "fail")
    eq(field(failed, "why"), "no_site")
    truthy(failed:find("reasons=", 1, true) and failed:find("bad.terrain", 1, true), failed)
    local rejected = false
    for _, l in ipairs(w2.diag_lines) do
      if l:find("MF3AGENT reject", 1, true) and l:find("bad.terrain", 1, true) then rejected = true end
    end
    truthy(rejected, "the first rejections are logged with the engine's message")
  end)

  test("auto_agent: straight_data carries the positions, the distance, the owner and given lanes", function()
    local a, b = { x = 0, y = 0, z = 1 }, { x = 30, y = 40, z = 1 }
    local lane = { speed = 9, width = 3, height = 0.3, forward = true, offset = 1, transportModes = { CAR = true } }
    local d = agent_mod.straight_data("road", a, b, nil, "tmpl", { player = 16693, lane_list = { lane } })
    local e = d.proposal.streetProposal.edgesToAdd[1]
    eq(e.comp.position0, a)
    eq(e.comp.position1, b)
    eq(e.comp.distance, 50)
    eq(e.playerOwned, 16693)
    eq(#e.comp.laneConfigs, 1)
    eq(e.comp.laneConfigs[1].speed, 9)
    eq(agent_mod.straight_data("road", a, b).proposal.streetProposal.edgesToAdd[1].playerOwned, -1)
  end)

  test("auto_agent: the lanes of the existing edge are tried first and every variant's outcome is logged", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "",
      laneConfigs = { { speed = 12 } } }
    w.proposal.extract_lane_configs = function(raw) return { { speed = raw[1].speed } } end
    local seen = {}
    w.codec.encode = function(_, data)
      local e = data.proposal.streetProposal.edgesToAdd[1]
      seen[#seen + 1] = { lanes = #e.comp.laneConfigs, speed = e.comp.laneConfigs[1] and e.comp.laneConfigs[1].speed,
        owner = e.playerOwned }
      return "BYTES"
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "variant"), "profile_edge")
    eq(seen[1].speed, 12)
    eq(seen[1].owner, 99, "the player's entity")

    local w2 = make_world()
    w2.add_node(1, 0, 0)
    w2.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    w2.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = true, messages = { "bad.terrain" } }, costs = 1 }
    end
    run_job(w2, "j1 site name=R1 kind=road len=70 max_tries=2")
    local trail = false
    for _, l in ipairs(w2.diag_lines) do
      if l:find("MF3AGENT reject", 1, true) and l:find("profile:critical", 1, true) then trail = true end
      eq(l:find("profile_lanes", 1, true), nil, "no guessed lane layout beside a profile (D-134)")
      eq(l:find("const:", 1, true), nil, "no guessed layout beside a profile (D-134)")
    end
    truthy(trail, "the reject line names the outcome of the variant")
  end)

  test("auto_agent: a track without an existing track edge is unsupported and never dry-run", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    local dry = 0
    w.api.engine.util.proposal.makeProposalData = function() dry = dry + 1; return { errorState = { critical = false } } end
    local line = run_job(w, "j1 site name=T1 kind=track len=120")
    eq(field(line, "status"), "unsupported")
    eq(field(line, "why"), "no_track_profile")
    eq(dry, 0)
  end)

  test("auto_agent: a track in a save without one uses the game's own track list (D-138)", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    w.api.res = {
      -- a crossing and a station resource are no templates; plain file names are no resource paths
      railroadCrossingRep = { getAll = function() return { [0] = "::/infrastructure/railroad_crossing/era_a_eu/era_a_eu.rcr" } end },
      trackTypeRep = { getAll = function() return { [0] = "standard.lua" } end },
      streetTemplateRep = { getAll = function() return {
        [0] = "::/infrastructure/street/a.street_template",
        [1] = "::/infrastructure/track/high_speed/high_speed.street_template",
        [2] = "::/infrastructure/track/standard/standard_catenary.street_template",
        [3] = "::/infrastructure/track/standard/standard.street_template",
        [4] = "::/infrastructure/track/standard/standard.street",
        [5] = "::/infrastructure/track/standard/16m_standard.mdl",
        [6] = "::/infrastructure/track/standard/standard.track_template" } end },
    }
    local seen = {}
    local prev = w.codec.encode
    w.codec.encode = function(a, data)
      local e = data.proposal.streetProposal.edgesToAdd[1]
      seen[#seen + 1] = { tmpl = e.comp.roadTemplate, style = e.comp.roadStyle, lanes = #e.comp.laneConfigs }
      return prev and prev(a, data) or "BYTES"
    end
    local line = run_job(w, "j1 site name=T1 kind=track len=120 catalog=1")
    eq(field(line, "status"), "ok")
    eq(field(line, "variant"), "catalog1_lane")
    truthy(#seen >= 1, "dry run built a proposal")
    -- the plain standard track first, track templates only
    eq(seen[1].tmpl, "::/infrastructure/track/standard/standard.street_template")
    -- the template's own style: the same name without `_template` (an empty style asserted in the engine)
    eq(seen[1].style, "::/infrastructure/track/standard/standard.street")
    for _, one in ipairs(seen) do truthy(one.style ~= "", "every catalog variant carries a style") end
    eq(seen[1].lanes, 1)
    local inventory, first = false, false
    for _, l in ipairs(w.diag_lines) do
      if l:find("catalog repos=3", 1, true) and l:find("streetTemplateRep:3", 1, true) and l:find("tracks=3", 1, true) and not l:find("crossing", 1, true) then inventory = true end
      if l:find("catalog track1=::/infrastructure/track/standard/standard.street_template", 1, true) then first = true end
      if l:find("MF3AGENT catalog", 1, true) then truthy(#l < 140, "catalog line short: " .. l) end
    end
    truthy(inventory, "inventory line logged")
    truthy(first, "first track template logged")
  end)

  test("auto_agent: the game's track list is not used unless the job asks for it (catalog=1)", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    w.api.res = { streetTemplateRep = { getAll = function() return { [0] = "::/infrastructure/track/standard/standard.street_template" } end } }
    local dry = 0
    w.api.engine.util.proposal.makeProposalData = function() dry = dry + 1; return { errorState = { critical = false } } end
    local line = run_job(w, "j1 site name=T1 kind=track len=120")
    eq(field(line, "status"), "unsupported")
    eq(field(line, "why"), "no_track_profile")
    eq(dry, 0)
  end)

  test("auto_agent: a game with only a crossing resource has no track list and the track is unsupported", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    w.api.res = { railroadCrossingRep = { getAll = function() return { [0] = "::/infrastructure/railroad_crossing/a.rcr" } end } }
    local dry = 0
    w.api.engine.util.proposal.makeProposalData = function() dry = dry + 1; return { errorState = { critical = false } } end
    local line = run_job(w, "j1 site name=T1 kind=track len=120 catalog=1")
    eq(field(line, "status"), "unsupported")
    eq(dry, 0)
  end)

  test("auto_agent: after the first engine assertion the agent stops trying that kind", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "" }
    local dry = 0
    w.api.engine.util.proposal.makeProposalData = function() dry = dry + 1; error("assertion") end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "fail")
    eq(dry, 1, "no dry run after the first assertion")
    truthy(line:find("raised=1", 1, true), line)
    local opened = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("circuit_open", 1, true) then opened = true end
    end
    truthy(opened)
    -- a later site of the same kind is not dry-run at all
    local line2 = run_job(w, "j2 site name=R2 kind=road len=70")
    eq(field(line2, "status"), "fail")
    eq(dry, 1, "the circuit stays open for the kind")
  end)

  test("auto_agent: site with an unknown reference fails with the reason", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    eq(field(run_job(w, "j1 site name=X near=site:NOPE.b"), "why"), "unknown_site_NOPE")
    eq(field(run_job(w, "j2 site name=Y near=garbage"), "why"), "bad_near_garbage")
  end)

  -- In-game (2026-12-11, PR 99, D_build_suite): the dry run of R1 was not critical, but the executed build was
  -- refused on both instances with critical=false messages=1 msg=Kolizja. The build is sent with ignoreErrors=false
  -- (as a replay is), so a candidate with any message cannot be built: planning keeps looking.
  test("auto_agent: site rejects a candidate whose dry run carries a non-critical message", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local n = 0
    w.api.engine.util.proposal.makeProposalData = function()
      n = n + 1
      return { errorState = { critical = false, messages = n <= 2 and { "Kolizja" } or {} }, costs = 10 }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "tries"), "3", "two candidates with a message, then a clean one")
    local named = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("reject site=R1", 1, true) and l:find("message_Kolizja", 1, true) then named = true end
    end
    truthy(named, "the reject line names the message")
  end)

  test("auto_agent: site that only finds candidates with messages fails and names the message", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = { "Kolizja" } }, costs = 10 }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70 max_tries=5")
    eq(field(line, "status"), "fail")
    eq(field(line, "why"), "no_site")
    truthy(line:find("message", 1, true) and line:find("Kolizja", 1, true), line)
  end)

  test("auto_agent: build does not send a proposal whose fresh dry run carries a message", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    run_job(w, "j1 site name=R1 kind=road len=70")
    w.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = { "Kolizja" } }, costs = 10 }
    end
    local line = run_job(w, "j2 build site=R1")
    eq(field(line, "status"), "fail")
    eq(field(line, "why"), "dry_run_message")
    eq(field(line, "check_messages"), "1")
    truthy(line:find("Kolizja", 1, true), line)
    eq(#w.sent, 0, "nothing sent: the engine would refuse it on both instances")
    eq(#w.events, 0, "nothing staged for the capture")
  end)

  test("auto_agent: segment_distance is zero for crossing segments and the gap otherwise", function()
    local d = agent_mod.segment_distance
    eq(d({ x = 0, y = -10 }, { x = 0, y = 10 }, { x = -10, y = 0 }, { x = 10, y = 0 }), 0)
    eq(d({ x = 0, y = 10 }, { x = 70, y = 10 }, { x = 0, y = 0 }, { x = 100, y = 0 }), 10)
    eq(d({ x = 120, y = 0 }, { x = 190, y = 0 }, { x = 0, y = 0 }, { x = 100, y = 0 }), 20)
  end)

  test("auto_agent: site keeps clear of existing streets without spending dry runs on them", function()
    local w = make_world()
    -- a street along x through the anchor: every candidate that starts on it or crosses it collides
    w.add_node(1, -200, 0)
    w.add_node(2, 0, 0)
    w.add_node(3, 200, 0)
    w.add_edge(11, 1, 2)
    w.add_edge(12, 2, 3)
    local dry = 0
    w.api.engine.util.proposal.makeProposalData = function()
      dry = dry + 1
      return { errorState = { critical = false, messages = {} }, costs = 10 }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok", line)
    eq(field(line, "tries"), "1", "only the free candidate is dry-run")
    eq(dry, 1)
    truthy(tonumber(field(line, "checked")) > 1, line)
    local s = w.agent.sites.R1
    truthy(agent_mod.segment_distance(s.a, s.b, { x = -200, y = 0 }, { x = 200, y = 0 }) >= 18,
      "the planned road keeps 18 m from the street")
  end)

  test("auto_agent: a rejected dry run names what the proposal collides with", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = { "Kolizja" } }, costs = 10,
        collisionInfo = { collisionEntities = { 5, 6 }, autoRemovalCollisionEntities = {} } }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70 max_tries=2")
    eq(field(line, "status"), "fail")
    local named = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("MF3AGENT reject", 1, true) and l:find("coll=2/auto=0", 1, true) then named = true end
    end
    truthy(named, "the reject line counts the colliding entities")
  end)

  test("auto_agent: build goes through prepare, command, apply and completes on the engine's verdict", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    run_job(w, "j1 site name=R1 kind=road len=70")
    w.jobs[1] = "j2 build site=R1"
    for _ = 1, 5 do w.agent.pump() end
    eq(#w.results, 1, "still waiting for the callback")
    eq(w.events[1], "builder.proposalPrepareForApply")
    eq(w.events[2], "builder.proposalApply")
    eq(#w.sent, 1)
    truthy(w.callback)
    w.balance = 990000
    w.callback({}, true)
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "verdict"), "success=true")
    eq(field(line, "balance"), "1000000>990000")
    eq(field(line, "costs"), "1500")
  end)

  test("auto_agent: build fails with the engine's refusal and on a callback timeout", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    run_job(w, "j1 site name=R1 kind=road len=70")
    w.jobs[1] = "j2 build site=R1"
    for _ = 1, 3 do w.agent.pump() end
    w.callback({}, false)
    w.agent.pump()
    eq(field(w.results[#w.results], "status"), "fail")
    eq(field(w.results[#w.results], "verdict"), "success=false")

    local w2 = make_world()
    w2.add_node(1, 0, 0)
    run_job(w2, "j1 site name=R1 kind=road len=70")
    w2.jobs[1] = "j2 build site=R1"
    for _ = 1, 3 do w2.agent.pump() end
    w2.clock = 31 -- the engine never answered
    w2.agent.pump()
    local line = w2.results[#w2.results]
    eq(field(line, "status"), "fail")
    eq(field(line, "verdict"), "timeout")
  end)

  test("auto_agent: build without a site, capture or command factory degrades without an exception", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    eq(field(run_job(w, "j1 build site=NOPE"), "why"), "unknown_site")
    run_job(w, "j2 site name=R1 kind=road len=70")
    w.api.cmd.makeWorldBuildProposalCmd = nil
    local line = run_job(w, "j3 build site=R1")
    eq(field(line, "status"), "unsupported")
    eq(field(line, "why"), "no_makeWorldBuildProposalCmd")
    eq(w.events[#w.events], "builder.proposalApply", "the stage is released")
  end)

  test("auto_agent: demolish removes the middle edge of a site through the engine's removal proposal", function()
    local w = make_world()
    w.add_node(1, 0, 0); w.add_node(2, 20, 0); w.add_node(3, 40, 0); w.add_node(4, 70, 0)
    w.add_edge(11, 1, 2); w.add_edge(12, 2, 3); w.add_edge(13, 3, 4)
    w.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    w.jobs[1] = "j1 demolish site=R1 pick=mid"
    for _ = 1, 3 do w.agent.pump() end
    eq(#w.removal, 1)
    eq(w.removal[1][1], 12)
    w.callback({}, true)
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "edges_at_site"), "3")
    eq(field(line, "removed"), "1")

    local w2 = make_world()
    w2.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    w2.add_node(1, 0, 0)
    eq(field(run_job(w2, "j1 demolish site=R1"), "why"), "no_edges_at_site")
  end)

  test("auto_agent: wait_edge waits until the road exists and times out otherwise", function()
    local w = make_world()
    w.add_node(1, 0, 0); w.add_node(2, 70, 0)
    w.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    w.jobs[1] = "j1 wait_edge site=R1 timeout=100"
    for _ = 1, 60 do w.agent.pump() end
    eq(#w.results, 0, "no edge yet")
    w.add_edge(10, 1, 2)
    for _ = 1, 40 do w.agent.pump() end
    eq(field(w.results[1], "status"), "ok")
    eq(field(w.results[1], "edges"), "1")

    local w2 = make_world()
    w2.add_node(1, 0, 0)
    w2.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    w2.jobs[1] = "j1 wait_edge site=R1 timeout=5"
    for _ = 1, 400 do w2.agent.pump() end -- no os.clock progress: the pump counter measures the time
    eq(field(w2.results[1], "status"), "fail")
    eq(field(w2.results[1], "why"), "timeout")
  end)

  -- A fake engine conversion of a rail station: its track runs along the local x axis (or y with
  -- `axis = "y"`) from -40 to +40 through three nodes, two segments.
  local function station_world(opts)
    opts = opts or {}
    local w = make_world()
    w.add_node(1, 0, 0); w.add_node(2, 120, 0)
    w.edges[10] = { node0 = 1, node1 = 2, roadType = 0, type = 0, roadTemplate = "real/track.template", roadStyle = "" }
    w.agent.sites.T1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 120, y = 0, z = 0 }, kind = "track" }
    local files = opts.files or { "station/rail/modular_station.con", "station/road/bus.con", "station/rail/small.con" }
    w.template_calls = {}
    w.api.res = { constructionRep = {
      getAll = function() return files end,
      get = function(i)
        if opts.no_description then return nil end
        return { createTemplateScript = opts.no_script and {} or { fileName = "construction/station/modular@createTemplateFn" } }
      end } }
    if not opts.no_usefn then
      w.api.util = { useFn = function(spec)
        w.template_calls[#w.template_calls + 1] = spec
        if opts.usefn_error then error("no such function") end
        return function(capture, params)
          w.template_params = params
          return opts.modules or { [7401000] = "platform_passenger_era_c.module", [8402000] = "::/trainstation___/track.street_template" }
        end
      end }
    end
    local last
    w.codec.encode = function(_, data) last = data; return "BYTES" end
    w.codec.decode = function() return { values = last } end
    w.proposal.rebuild_args_staged = function(_, values)
      local m = values.proposal
      return { n = 4, { constructionsToAdd = m.constructionsToAdd,
        streetProposal = { edgesToAdd = m.streetProposal and m.streetProposal.edgesToAdd or {} } }, { ctx = true },
        false, true }
    end
    w.conversions = {}
    w.scopes = { begun = 0, ended = 0 }
    if not opts.no_scope then
      w.native.begin_replay_scope = function() w.scopes.begun = w.scopes.begun + 1; return true end
      w.native.end_replay_scope = function() w.scopes.ended = w.scopes.ended + 1; return true end
    end
    -- the engine's conversion comes back in the callback of a command with the construction twice (D-140)
    local function convert(con)
      local t = con.transf
      local c, sn, px, py = t[1], t[2], t[13], t[14]
      local function at(lx)
        if opts.axis == "y" then return { x = px - sn * lx, y = py + c * lx, z = 0 } end
        return { x = px + c * lx, y = py + sn * lx, z = 0 }
      end
      w.sent_params = con.params
      local conv = {
        toAdd = { { fileName = con.fileName, frozenNodes = opts.frozen or {}, segmentsBefore = opts.sb or 0 },
          { fileName = con.fileName, frozenNodes = {}, segmentsBefore = 0 } },
        proposal = {
          addedNodes = { { entity = -1, comp = { position = at(-40) } }, { entity = -2, comp = { position = at(0) } },
            { entity = -3, comp = { position = at(40) } } },
          addedSegments = { { entity = -4, comp = { node0 = -1, node1 = -2 } },
            { entity = -5, comp = { node0 = -2, node1 = -3 } } },
        },
      }
      if opts.dup_street and opts.tags then
        -- entries keyed by segment and by node that follow the street part (tags, node configurations)
        conv.segmentTags = {}
        -- one tag per segment in segment order (the first copy's two segments, then the second's)
        conv.segmentTags = { "__module_a", "__module_b", "__module_c", "__module_d" }
        conv.proposal.frozenNodes = { 0, 2, 3, 5 }
        conv.proposal.nodeConfigsToAdd = {}
        for _, id in ipairs({ -1, -2, -3, -6, -7, -8 }) do
          conv.proposal.nodeConfigsToAdd[#conv.proposal.nodeConfigsToAdd + 1] = { entity = id, comp = {} }
        end
        conv.proposal.new2oldSegments = { [-4] = 1, [-9] = 1 }
        conv.__members = { "toAdd", "proposal", "segmentTags" }
        conv.proposal.__members = { "addedNodes", "addedSegments", "nodeConfigsToAdd", "new2oldSegments", "frozenNodes" }
      end
      if opts.dup_street then
        -- the dry run's second copy of the construction: the same street part at the same places, ids offset
        local nodes, segs = conv.proposal.addedNodes, conv.proposal.addedSegments
        for i = 1, 3 do nodes[#nodes + 1] = { entity = -5 - i, comp = { position = nodes[i].comp.position } } end
        segs[#segs + 1] = { entity = -9, comp = { node0 = -6, node1 = -7 } }
        segs[#segs + 1] = { entity = -10, comp = { node0 = -7, node1 = -8 } }
      end
      if opts.low_id then
        local segs = conv.proposal.addedSegments
        segs[#segs + 1] = { entity = opts.low_id, comp = { node0 = -2, node1 = -3 } }
      end
      w.conversions[#w.conversions + 1] = { file = con.fileName, x = px, y = py }
      return conv
    end
    local plain_send = w.api.cmd.sendCommand
    w.api.cmd.sendCommand = function(cmd, cb)
      local cons = cmd.sp and cmd.sp.constructionsToAdd
      if cons ~= nil and #cons == 2 then
        w.dry_scope = w.scopes.begun - w.scopes.ended
        if opts.raise then error("Assertion failed") end
        if opts.no_callback_dry then return end
        if opts.no_conversion then
          cb({}, false)
        else
          local conv = convert(cons[1])
          cb({ proposal = conv, resultProposalData = { costs = 2894948 } }, false)
          if opts.collected then
            -- the native conversion's parts die with their parent after the callback (a collected userdata
            -- reads as nil): only what the callback kept stays readable (PR 112, `4473cc8`)
            conv.proposal, conv.toAdd = nil, nil
          end
        end
        return
      end
      return plain_send(cmd, cb)
    end
    return w
  end

  test("auto_agent: station_fit measures the free end nearest to the track end", function()
    local rd = agent_mod.read_conversion({ toAdd = { {} }, proposal = {
      addedNodes = { { entity = -1, comp = { position = { x = 150, y = 3 } } },
        { entity = -2, comp = { position = { x = 190, y = 3 } } } },
      addedSegments = { { entity = -3, comp = { node0 = -1, node1 = -2 } } } } })
    eq(#rd.nodes, 2)
    eq(rd.cons, 1)
    local fit = agent_mod.station_fit(rd, { x = 120, y = 0 }, { x = 1, y = 0 })
    eq(fit.node.id, -1)
    eq(fit.node.idx0, 0)
    eq(fit.lon, 30)
    eq(fit.lat, 3)
    eq(fit.par, 1)
    local nr, why = agent_mod.read_conversion({ proposal = { addedNodes = {} } })
    eq(nr, nil)
    eq(why, "no_station_nodes")
    eq(select(2, agent_mod.read_conversion({})), "no_street_part")
  end)

  test("auto_agent: a modular station gets modules from the construction's own createTemplateFn", function()
    local w = station_world()
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    eq(w.template_calls[1], "construction/station/modular@createTemplateFn")
    eq(w.template_params.tracks, 1)
    eq(w.sent_params.modules[7401000].name, "platform_passenger_era_c.module")
    truthy(w.sent_params.modules[7401000].metadata.platform, "a passenger platform is marked")
    truthy(w.sent_params.modules[8402000].metadata.track, "a track module is marked")
    eq(w.sent_params.modules[7401000].variant, 0)
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station params file=station/rail/small.con ok", 1, true), logs)
    truthy(logs:find("station params module1 slot=7401000", 1, true), logs)
  end)

  test("auto_agent: without useFn on the api the function is found through loaderHelper and game", function()
    local saved_lh, saved_game = _G.loaderHelper, _G.game
    local loaded
    _G.loaderHelper = { useFn = function(self, file) loaded = file end }
    _G.game = { ["construction/station/modular"] = { createTemplateFn = function(capture, params)
      return { [7401000] = "platform_passenger_era_c.module" }
    end } }
    local w = station_world({ no_usefn = true })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    _G.loaderHelper, _G.game = saved_lh, saved_game
    eq(loaded, "construction/station/modular")
    eq(w.sent_params.modules[7401000].name, "platform_passenger_era_c.module")
  end)

  test("auto_agent: a missing useFn logs which globals exist", function()
    local w = station_world({ no_usefn = true })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station params ref=construction/station/modular@createTemplateFn globals loaderHelper=", 1, true), logs)
  end)

  test("auto_agent: a station whose parameters cannot be built is unsupported with the reason", function()
    for _, c in ipairs({
      { opts = { no_description = true }, why = "no_description" },
      { opts = { no_script = true }, why = "no_createTemplateScript" },
      { opts = { no_usefn = true }, why = "no_useFn" },
      { opts = { usefn_error = true }, why = "no_useFn" },
      { opts = { modules = {} }, why = "createTemplateFn_empty" },
    }) do
      local w = station_world(c.opts)
      w.jobs[1] = "j1 station site=T1"
      for _ = 1, 5 do w.agent.pump() end
      local line = w.results[#w.results]
      eq(field(line, "status"), "unsupported", c.why)
      truthy((field(line, "why") or ""):find("station_params_" .. c.why, 1, true), line)
      eq(#w.conversions, 0, "no conversion is sent with guessed parameters")
    end
  end)

  test("auto_agent: the game's rail stations under stations/rail/ are found", function()
    local w = station_world({ files = { "::/stations/road/bus/bus.con", "::/stations/rail/modular_station/modular_station.con",
      "::/stations/rail/modular_station/modular_station.mdl" } })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    eq(w.conversions[1].file, "::/stations/rail/modular_station/modular_station.con")
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station inventory total=3 rail=1 pick=::/stations/rail/modular_station/modular_station.con", 1, true), logs)
    truthy(logs:find("station inventory rail1=::/stations/rail/modular_station/modular_station.con", 1, true), logs)
  end)

  test("auto_agent: station_price sums the construction and the stretch and refuses an unsure part (D-153)", function()
    eq(agent_mod.station_price({ costs = 1400000 }, { costs = 47474 }), 1447474)
    eq(agent_mod.station_price({ costs = 0 }, { costs = 0 }), 0, "a free build is priced 0, not refused")
    local cases = {
      { nil, { costs = 1 }, "con_missing" },
      { "raised_boom", { costs = 1 }, "con_raised_boom" },
      { { costs = 1, critical = true }, { costs = 1 }, "con_critical" },
      { { costs = 1 }, { costs = nil }, "str_no_costs" },
      { { costs = 1 }, { costs = 0 / 0 }, "str_no_costs" },
      { { costs = 1 }, { costs = math.huge }, "str_no_costs" },
      { { costs = 1 }, "rebuild_x", "str_rebuild_x" },
    }
    for i, c in ipairs(cases) do
      local price, why = agent_mod.station_price(c[1], c[2])
      eq(price, nil, "case " .. i)
      eq(why, c[3], "case " .. i)
    end
  end)

  test("auto_agent: the station's price travels with the build from the dry runs of its script parts (D-153)", function()
    local w = station_world()
    local native_priced, priced = 0, {}
    w.api.engine.util.proposal.makeProposalData = function(sp, ctx)
      -- the engine's own message of [GRA] 2026-12-12: "bad argument #2 ... (SimpleProposal expected, got Proposal)"
      if type(sp) == "table" and sp.toAdd ~= nil then native_priced = native_priced + 1 end
      local cons = sp.constructionsToAdd or {}
      local edges = sp.streetProposal and sp.streetProposal.edgesToAdd or {}
      priced[#priced + 1] = { cons = #cons, edges = #edges, flags = ctx and ctx.checkTerrainAlignment }
      return { errorState = { critical = false, messages = {} }, costs = #cons > 0 and 1400000 or 47474 }
    end
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    eq(#w.sent, 1, "the build is sent")
    eq(native_priced, 0, "a native Proposal never goes to makeProposalData")
    eq(#priced, 2, "two dry runs: the construction and the stretch")
    eq(priced[1].cons, 1, "the construction once, not the conversion's two copies")
    eq(priced[1].edges, 0)
    eq(priced[2].cons, 0)
    eq(priced[2].edges, 1, "the stretch alone")
    eq(priced[1].flags, false, "the build's context flags")
    eq(priced[2].flags, false)
    local data = w.event_params["builder.proposalPrepareForApply"][2]
    truthy(data ~= nil, "the capture gets proposal data")
    eq(data.costs, 1447474, "the sum travels as the builder's cost")
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station cost priced=1447474 con=1400000 str=47474", 1, true), logs)
    w.callback({ resultProposalData = { costs = 1447500 } }, true)
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "priced"), "1447474")
    eq(field(line, "actual"), "1447500")
    logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station cost check priced=1447474 actual=1447500 diff=26", 1, true), logs)
  end)

  test("auto_agent: a critical part leaves the station's cost uncarried, the build still goes (D-153)", function()
    local w = station_world()
    w.api.engine.util.proposal.makeProposalData = function(sp)
      local cons = sp.constructionsToAdd or {}
      return { errorState = { critical = #cons > 0, messages = {} }, costs = 5 }
    end
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    eq(#w.sent, 1, "the build is sent")
    eq(w.event_params["builder.proposalPrepareForApply"][2], nil, "no data, so no cost is carried")
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station cost not carried why=con_critical con=5 str=5", 1, true), logs)
    w.callback({ resultProposalData = { costs = 9 } }, true)
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "priced"), "-")
    eq(field(line, "actual"), "9")
    truthy(not table.concat(w.diag_lines, "\n"):find("station cost check", 1, true), "nothing to compare")
  end)

  test("auto_agent: the price of the engine's refused conversion is logged next to the placement (D-143)", function()
    local w = station_world()
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station conv try=1 ", 1, true), logs)
    truthy(logs:find("rcosts=2894948", 1, true), logs)
  end)

  test("auto_agent: station is placed in line beyond the track end and built in the tool's form", function()
    local w = station_world()
    local line
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    eq(#w.results, 0, "waiting for the callback")
    eq(w.conversions[1].file, "station/rail/small.con", "a small rail station first")
    eq(#w.conversions, 2, "one conversion, then the shifted one")
    eq(w.events[1], "builder.proposalPrepareForApply")
    eq(w.events[2], "builder.proposalApply")
    local conv = w.sent[1].sp
    local segs = conv.proposal.addedSegments
    eq(#segs, 3)
    eq(segs[1].entity, -6, "the stretch takes a fresh id")
    eq(segs[1].comp.node0, 2, "from the existing end node of the track")
    eq(segs[1].comp.node1, -1, "to the station's free end")
    eq(segs[1].comp.roadTemplate, "real/track.template")
    eq(conv.toAdd[1].segmentsBefore, 1)
    eq(conv.toAdd[1].frozenNodes[1], 0)
    eq(#conv.toAdd, 1)
    w.callback({}, true)
    w.agent.pump()
    line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "file"), "station/rail/small.con")
    eq(field(line, "free_end"), "140,0,0", "the free end 20 m beyond the track end")
    eq(field(line, "lat"), "0.0")
    local st = w.agent.sites.T1_st
    truthy(st and st.kind == "track")
    eq(st.a.x, 120)
    eq(st.b.x, 140)
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("station inventory total=3 rail=2 pick=station/rail/small.con", 1, true), logs)
    truthy(logs:find("station build stretch=-6 node0=2 node1=-1 sb=0>1", 1, true), logs)
  end)

  test("auto_agent: the station's street part is sent once when the conversion carries the construction twice", function()
    local w = station_world({ dup_street = true })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    local sp = w.sent[1].sp
    local nodes, segs = sp.proposal.addedNodes, sp.proposal.addedSegments
    eq(#nodes, 3, "no second copy of the station's nodes")
    eq(#segs, 3, "the stretch and the two segments of the first copy")
    local pos = {}
    for _, n in ipairs(nodes) do
      local k = n.comp.position.x .. "," .. n.comp.position.y
      truthy(pos[k] == nil, "no two base nodes at one position")
      pos[k] = true
    end
    for _, sg in ipairs(segs) do
      truthy(sg.comp.node1 > -4 and sg.comp.node0 > -4, "no segment ends at a dropped node")
    end
    truthy(table.concat(w.diag_lines, "\n"):find("dup=3/2", 1, true), table.concat(w.diag_lines, "\n"))
  end)

  test("auto_agent: lists keyed by the dropped nodes and segments are pruned with them", function()
    local w = station_world({ dup_street = true, tags = true })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    local conv = w.sent[1].sp
    eq(#conv.segmentTags, 3, "the stretch's empty tag, then the first copy's tags")
    eq(conv.segmentTags[1], "")
    eq(conv.segmentTags[2], "__module_a")
    eq(conv.segmentTags[3], "__module_b")
    eq(#conv.proposal.frozenNodes, 2, "no frozen index beyond the three kept nodes")
    eq(#conv.proposal.nodeConfigsToAdd, 3)
    local n = 0
    for k in pairs(conv.proposal.new2oldSegments) do n = n + 1; truthy(k > -9) end
    eq(n, 1)
    local logs = table.concat(w.diag_lines, "\n")
    truthy(logs:find("conv.segmentTags 4>3", 1, true), logs)
    truthy(logs:find("sp.nodeConfigsToAdd 6>3", 1, true), logs)
    truthy(logs:find("station members conv[", 1, true), logs)
    truthy(logs:find("station members pruned[", 1, true), logs)
  end)

  test("auto_agent: the station goes to the end of the track whose ground is level and dry", function()
    -- beyond the end b (x > 120) the ground drops into water, beyond the start a it stays level
    local w = station_world()
    w.api.type = w.api.type or {}
    w.api.type.Vec2f = { new = function(x, y) return { x = x, y = y } end }
    w.api.engine.terrain = { getHeightAt = function(v) return v.x > 125 and -8 or 1 end }
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    truthy(w.sent[1] ~= nil, "built: " .. table.concat(w.diag_lines, "\n"))
    w.callback({}, true)
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "free_end"), "-20,0,0", "20 m beyond the start of the track")
    local segs = w.sent[1].sp.proposal.addedSegments
    eq(segs[1].comp.node0, 1, "the stretch starts at the node at the start of the track")
    truthy(table.concat(w.diag_lines, "\n"):find("station ends", 1, true))
    -- level and dry on both sides: the end b stays the choice
    local w2 = station_world()
    w2.api.type = w2.api.type or {}
    w2.api.type.Vec2f = { new = function(x, y) return { x = x, y = y } end }
    w2.api.engine.terrain = { getHeightAt = function() return 1 end }
    w2.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w2.agent.pump() end
    w2.callback({}, true)
    w2.agent.pump()
    eq(field(w2.results[#w2.results], "free_end"), "140,0,0")
  end)

  test("auto_agent: the station's conversion is kept from the callback, not read again later", function()
    local w = station_world({ collected = true })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    truthy(w.sent[1] ~= nil, "the build was sent: " .. table.concat(w.diag_lines, "\n"))
    local conv = w.sent[1].sp
    eq(#conv.proposal.addedSegments, 3, "the stretch and the station's two segments")
    eq(#conv.toAdd, 1)
  end)

  test("auto_agent: the station's tool form keeps frozen nodes and counts the stretch once", function()
    -- a conversion that already has segments before the station and the free end frozen
    local w = station_world({ frozen = { 0, 2 }, sb = 2, low_id = -9 })
    w.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w.agent.pump() end
    local conv = w.sent[1].sp
    local segs = conv.proposal.addedSegments
    eq(#segs, 4, "the stretch and the three segments of the conversion")
    eq(segs[1].entity, -10, "the stretch id is below every id of the conversion")
    local ids = {}
    for _, sg in ipairs(segs) do
      truthy(ids[sg.entity] == nil, "segment ids are unique")
      ids[sg.entity] = true
    end
    eq(conv.toAdd[1].segmentsBefore, 3, "one more segment before the station")
    local fz = conv.toAdd[1].frozenNodes
    eq(#fz, 2, "the free end is frozen once")
    eq(fz[1], 0)
    eq(fz[2], 2)
    truthy(table.concat(w.diag_lines, "\n"):find("sb=2>3 fz=0+2>0", 1, true), table.concat(w.diag_lines, "\n"))
    -- without the free end among the frozen nodes it is added after the existing ones
    local w2 = station_world({ frozen = { 2 }, sb = 1 })
    w2.jobs[1] = "j1 station site=T1"
    for _ = 1, 5 do w2.agent.pump() end
    local fz2 = w2.sent[1].sp.toAdd[1].frozenNodes
    eq(#fz2, 2)
    eq(fz2[1], 2)
    eq(fz2[2], 0)
    eq(w2.sent[1].sp.toAdd[1].segmentsBefore, 2)
  end)

  test("auto_agent: a station whose track runs along the other axis is turned", function()
    local w = station_world({ axis = "y" })
    run_job(w, "j1 station site=T1 plan=1 name=TS")
    local line = w.results[#w.results]
    eq(field(line, "status"), "ok")
    eq(field(line, "ori"), "2")
    eq(#w.sent, 0, "plan=1 builds nothing")
    truthy(w.agent.sites.TS)
    eq(math.floor(w.agent.sites.TS.b.x + 0.5), 140)
    truthy(math.abs(w.agent.sites.TS.b.y) < 1e-6)
    truthy(table.concat(w.diag_lines, "\n"):find("not_parallel", 1, true) == nil)
  end)

  test("auto_agent: station without rail stations or a track site degrades, and so does its stretch", function()
    local w = station_world({ files = { "station/road/bus.con" } })
    local line = run_job(w, "j1 station site=T1")
    eq(field(line, "status"), "unsupported")
    eq(field(line, "why"), "no_rail_station")
    eq(field(run_job(w, "j2 wait_edge site=T1_st timeout=1"), "status"), "unsupported")
    local w2 = make_world()
    w2.agent.skipped.T1 = "no_track_profile"
    eq(field(run_job(w2, "j1 station site=T1"), "why"), "no_track_profile")
    eq(field(run_job(w2, "j2 wait_edge site=T1_st timeout=1"), "why"), "no_track_profile")
    local w3 = make_world()
    w3.agent.sites.R1 = { a = { x = 0, y = 0, z = 0 }, b = { x = 70, y = 0, z = 0 }, kind = "road" }
    eq(field(run_job(w3, "j1 station site=R1"), "why"), "site_not_track")
  end)

  test("auto_agent: an engine assertion in the station conversion stops station attempts", function()
    local w = station_world({ raise = true })
    local line = run_job(w, "j1 station site=T1")
    eq(field(line, "status"), "fail")
    eq(field(line, "why"), "not_placed")
    truthy(line:find("Assertion", 1, true), line)
    eq(w.agent.raised.station, 1)
    eq(field(run_job(w, "j2 station site=T1"), "why"), "circuit_open")
  end)

  test("auto_agent: the conversion is a build command with the construction twice, sent inside a replay scope", function()
    local w = station_world()
    run_job(w, "j1 station site=T1 plan=1")
    truthy(#w.conversions >= 2, "a conversion, then the shifted one")
    eq(w.scopes.begun, w.scopes.ended, "every scope is closed")
    truthy(w.scopes.begun >= 2, "each dry command is sent inside a scope")
    eq(w.dry_scope, 1, "the scope is open while the command is sent")
    eq(#w.sent, 0, "a dry command is not counted as a build")
  end)

  test("auto_agent: a conversion without a proposal in the result is reported", function()
    local w = station_world({ no_conversion = true })
    local line = run_job(w, "j1 station site=T1 plan=1")
    eq(field(line, "status"), "fail")
    truthy(line:find("o1:no_conversion", 1, true) and line:find("o2:no_conversion", 1, true), line)
  end)

  test("auto_agent: a conversion whose callback never comes times out and is reported", function()
    local w = station_world({ no_callback_dry = true })
    w.jobs[1] = "j1 station site=T1 plan=1"
    for _ = 1, 3000 do
      w.agent.pump()
      if #w.results > 0 then break end
    end
    local line = w.results[#w.results]
    truthy(line ~= nil, "a result after the timeout")
    truthy(line:find("conversion_timeout", 1, true), line)
  end)

  test("auto_agent: a station needs the end node of the built track", function()
    local w = station_world()
    w.nodes[2] = nil
    w.edges[10] = nil
    w.add_node(3, 0, 50); w.add_node(4, 20, 50)
    w.edges[11] = { node0 = 3, node1 = 4, roadType = 0, type = 0, roadTemplate = "real/track.template", roadStyle = "" }
    eq(field(run_job(w, "j1 station site=T1"), "why"), "no_node_at_track_end")
  end)

  test("auto_agent: unknown ops, bad lines and a throwing handler never raise", function()
    local w = make_world()
    eq(field(run_job(w, "j1 frobnicate"), "status"), "unsupported")
    eq(field(run_job(w, "j1 frobnicate"), "why"), "unknown_op")
    w.jobs[1] = "   "
    w.agent.pump()
    truthy(w.results[#w.results]:find("status=fail", 1, true))
    w.api.engine.util.getPlayer = function() error("boom") end
    w.add_node(1, 0, 0)
    local line = run_job(w, "j3 caps")
    truthy(line ~= nil)
    eq(field(line, "balance"), "-", "a failing getter is reported as unknown, not as an exception")
    w.sums.street_graph = function() error("graph boom") end
    local bad = run_job(w, "j4 scan")
    eq(field(bad, "status"), "fail")
    truthy(field(bad, "why") ~= nil)
  end)

  test("auto_agent: result lines carry the MF3AGENT log and counters", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    run_job(w, "j1 caps")
    eq(w.agent.jobs_done, 1)
    local seen = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("MF3AGENT agent on", 1, true) then seen = true end
    end
    truthy(seen, "agent on is logged for the scenario check S.agent")
  end)
  test("auto_agent: a road across buildings that the engine flags is unsupported, with the engine's words", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.add_node(2, 400, 0)
    w.api.type.ComponentType.CONSTRUCTION = "CO"
    local prev = w.api.engine.getComponent
    local sites = { [901] = 120 }
    w.api.engine.getComponent = function(id, ct)
      if ct == "CO" then
        local x = sites[id]
        if not x then return nil end
        local t = {}
        t[13], t[14], t[15] = x, 0, 0
        return { transf = t }
      end
      return prev(id, ct)
    end
    w.api.engine.forEachEntityWithComponent = function(cb) cb(901) end
    w.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = { "Kolizja" } }, costs = 10 }
    end
    local line = run_job(w, "j1 site name=R3 kind=road len=90 through=buildings")
    eq(field(line, "status"), "unsupported")
    eq(field(line, "why"), "through_buildings_message")
    truthy(line:find("Kolizja", 1, true), line)
    -- the build of that site reports the same reason instead of an unknown site
    local b = run_job(w, "j2 build site=R3")
    eq(field(b, "status"), "unsupported")
    eq(field(b, "why"), "through_buildings_message")
  end)

  -- ------------------------------------------------------------ the plan survives a reload (D-133)

  test("auto_agent: the plan is kept in the bridge's slot and a new agent resumes with it", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.add_node(2, 300, 0)
    run_job(w, "j1 scan")
    run_job(w, "j2 site name=R1 kind=road len=70")
    run_job(w, "j3 site name=RJ kind=road len=70 rot=5")
    truthy(w.state.plan, "the plan slot is written when a site is planned")
    truthy(w.state.plan:find("S|R1|road|", 1, true), w.state.plan)
    eq(w.state.job, nil, "no job in flight after the result")
    local r1 = w.agent.sites.R1

    -- the GUI state is reloaded: a new agent over the same bridge, the same world
    local fresh = w.new_agent()
    w.agent = fresh
    eq(next(fresh.sites), nil, "a new agent knows nothing yet")
    local probe = run_job(w, "j4 probe label=after site=R1")
    eq(field(probe, "status"), "ok")
    local s1 = fresh.sites.R1
    truthy(s1 and fresh.sites.RJ, "the sites are back")
    eq(s1.a.x, r1.a.x); eq(s1.b.y, r1.b.y); eq(s1.kind, "road")
    -- a wait on a site that exists works again instead of failing with unknown_site
    local wait = run_job(w, "j5 wait_edge site=R1 timeout=1")
    truthy(field(wait, "why") ~= "unknown_site", wait)
    local seen = false
    for _, l in ipairs(w.diag_lines) do
      if l:find("MF3AGENT restored sites=2", 1, true) then seen = true end
    end
    truthy(seen, "the restore is logged")
  end)

  test("auto_agent: a restored site is built with the variant read from the game", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.edges[11] = { node0 = 1, node1 = 1, roadType = 1, type = 0, roadTemplate = "real/street.template", roadStyle = "s",
      laneConfigs = { { speed = 12 } } }
    w.proposal.extract_lane_configs = function(raw) return { { speed = raw[1].speed } } end
    local seen = {}
    w.codec.encode = function(_, data)
      local e = data.proposal.streetProposal.edgesToAdd[1]
      seen[#seen + 1] = { template = e.comp.roadTemplate, speed = e.comp.laneConfigs[1] and e.comp.laneConfigs[1].speed }
      return "BYTES"
    end
    run_job(w, "j1 site name=R1 kind=road len=70")
    w.agent = w.new_agent()
    seen = {}
    w.jobs[1] = "j2 build site=R1"
    for _ = 1, 3 do w.agent.pump() end
    truthy(w.state.plan:find("|profile_edge", 1, true), w.state.plan)
    eq(seen[#seen].template, "real/street.template", "the template of the existing edge, not the constant")
    eq(seen[#seen].speed, 12, "its lanes")
  end)

  test("auto_agent: a job in flight at the reload is asked again when it only reads, and reported when it builds", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.state.job = "j7 probe label=x"
    w.agent = w.new_agent()
    w.agent.pump()
    w.agent.pump()
    local line = w.results[#w.results]
    eq(field(line, "id"), "j7")
    eq(field(line, "status"), "ok", "a probe is repeated")
    eq(w.state.job, nil)

    w.state.job = "j8 build site=R1"
    w.agent = w.new_agent()
    w.agent.pump()
    local b = w.results[#w.results]
    eq(field(b, "id"), "j8")
    eq(field(b, "status"), "fail")
    eq(field(b, "why"), "agent_restarted", "a build is never repeated: whether it ran is unknown")
    eq(#w.sent, 0)
    eq(w.state.job, nil)
  end)

  test("auto_agent: a bridge without state slots leaves the agent working as before", function()
    local w = make_world()
    w.native.auto_set_state, w.native.auto_get_state = nil, nil
    w.agent = w.new_agent()
    w.add_node(1, 0, 0)
    eq(field(run_job(w, "j1 site name=R1 kind=road len=70"), "status"), "ok")
    eq(field(run_job(w, "j2 probe label=x site=R1"), "status"), "ok")
  end)

  test("auto_agent: plan_text and restore_plan round-trip sites, unsupported sites, the anchor and the area", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.add_node(2, 300, 40)
    run_job(w, "j1 scan")
    run_job(w, "j2 site name=T1 kind=track len=120")
    local text = w.agent.plan_text()
    truthy(text:find("K|T1|no_track_profile", 1, true), text)
    truthy(text:find("A|", 1, true) and text:find("B|", 1, true), text)
    local other = w.new_agent()
    eq(other.restore_plan(text), 0, "no site was planned, only the track was skipped")
    eq(other.skipped.T1, "no_track_profile")
    truthy(other.anchor and other.bbox)
    eq(other.bbox.x1, 300)
    eq(other.restore_plan("S|R1|road|1.000,2.000,3.000|4.000,5.000,6.000|const;garbage;S|bad|road|x|y"), 1)
    eq(other.sites.R1.b.y, 5)
    eq(other.sites.R1.variant.name, "const")
  end)

  test("auto_agent: errorState.infos is ignored when build_native_forms_enabled is false or absent", function()
    for _, mode in ipairs({ "absent", "false" }) do
      local w = make_world()
      w.add_node(1, 0, 0)
      if mode == "false" then
        w.native.build_native_forms_enabled = function() return false end
      end
      w.api.engine.util.proposal.makeProposalData = function()
        return { errorState = { critical = false, messages = {}, infos = { "Place on Land" } }, costs = 10 }
      end
      local site_line = run_job(w, "j1 site name=R1 kind=road len=70")
      eq(field(site_line, "status"), "ok", mode)
      eq(field(site_line, "tries"), "1", mode)

      w.jobs[1] = "j2 build site=R1"
      for _ = 1, 5 do w.agent.pump() end
      eq(#w.results, 1, mode)
      eq(#w.sent, 1, mode)
      w.callback({}, true)
      for _ = 1, 5 do w.agent.pump() end
      local res = w.results[#w.results]
      eq(field(res, "status"), "ok", mode)
      eq(field(res, "check_infos"), nil, mode)
    end
  end)

  test("auto_agent: site rejects errorState.infos and picks next clean site when build_native_forms_enabled is true", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    local queries = 0
    w.native.build_native_forms_enabled = function()
      queries = queries + 1
      return true
    end
    local n = 0
    w.api.engine.util.proposal.makeProposalData = function()
      n = n + 1
      return {
        errorState = {
          critical = false,
          messages = {},
          infos = n <= 2 and { "Place on Land" } or {},
        },
        costs = 10,
      }
    end
    local line = run_job(w, "j1 site name=R1 kind=road len=70")
    eq(field(line, "status"), "ok")
    eq(field(line, "tries"), "3")
    eq(queries, 1, "build_native_forms_enabled is cached on the agent")
    local saw_on, saw_reject = 0, false
    for _, l in ipairs(w.diag_lines) do
      if l == "MF3AGENT build_native_forms=on" then saw_on = saw_on + 1 end
      if l:find("reject site=R1", 1, true) and l:find("info_info:Place_on_Land", 1, true) then saw_reject = true end
    end
    eq(saw_on, 1)
    truthy(saw_reject, "reject log mentions info:Place_on_Land")

    -- through=buildings also treats :info as an engine refusal -> unsupported
    local w2 = make_world()
    w2.add_node(1, 0, 0)
    w2.add_node(2, 400, 0)
    w2.native.build_native_forms_enabled = function() return true end
    w2.api.type.ComponentType.CONSTRUCTION = "CO"
    local orig_gc = w2.api.engine.getComponent
    w2.api.engine.getComponent = function(id, ct)
      if ct == "CO" and id == 101 then
        local t = {}
        t[13], t[14], t[15] = 120, 0, 0
        return { transf = t }
      end
      return orig_gc(id, ct)
    end
    w2.api.engine.forEachEntityWithComponent = function(cb) cb(101) end
    w2.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = {}, infos = { "Place on Land" } }, costs = 10 }
    end
    local line2 = run_job(w2, "j1 site name=RT kind=road len=70 through=buildings max_tries=4")
    eq(field(line2, "status"), "unsupported")
    eq(field(line2, "why"), "through_buildings_message")
    eq(field(line2, "engine_messages"), "4")
  end)

  test("auto_agent: build rejects errorState.infos with dry_run_message and check_infos when build_native_forms_enabled is true", function()
    local w = make_world()
    w.add_node(1, 0, 0)
    w.native.build_native_forms_enabled = function() return true end
    local infos = {}
    w.api.engine.util.proposal.makeProposalData = function()
      return { errorState = { critical = false, messages = {}, infos = infos }, costs = 10 }
    end
    eq(field(run_job(w, "j1 site name=R1 kind=road len=70"), "status"), "ok")

    infos = { "Place on Land" }
    local line = run_job(w, "j2 build site=R1")
    eq(field(line, "status"), "fail")
    eq(field(line, "why"), "dry_run_message")
    eq(field(line, "check_messages"), "0")
    eq(field(line, "check_infos"), "1")
    truthy(line:find("info:Place_on_Land", 1, true), line)
    eq(#w.sent, 0)

    -- Clean build emits check_infos=0 when build_native_forms_enabled is true
    infos = {}
    w.jobs[1] = "j3 build site=R1"
    for _ = 1, 5 do w.agent.pump() end
    eq(#w.sent, 1)
    w.callback({}, true)
    for _ = 1, 5 do w.agent.pump() end
    local ok_line = w.results[#w.results]
    eq(field(ok_line, "status"), "ok")
    eq(field(ok_line, "check_infos"), "0")
  end)
end
