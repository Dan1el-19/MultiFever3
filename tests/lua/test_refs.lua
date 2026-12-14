-- Entity references of a WorldBuildProposal (D-119): descriptors on the sender, resolution in a
-- world whose entity ids differ. Mock engine only (no game).
local refs = require("mf3_codec.refs")
local build_wire = require("mf3_codec.build_wire")
local codec = require("mf3_codec.codec")

-- world = { nodes = {[id]={x,y,z}}, edges = {[id]={n0,n1,objects={{id,side}}}}, cons = {[id]={file,x,y,z}} }
local function mock_world(world)
  local engine = {}
  engine.entityExists = function(e)
    return world.nodes[e] ~= nil or world.edges[e] ~= nil or world.cons[e] ~= nil
  end
  engine.getComponent = function(e, ct)
    if ct == "BASE_NODE" and world.nodes[e] then
      local p = world.nodes[e]
      return { position = { x = p[1], y = p[2], z = p[3] } }
    elseif ct == "BASE_EDGE" and world.edges[e] then
      local d = world.edges[e]
      return { node0 = d.n0, node1 = d.n1, objects = d.objects or {} }
    elseif ct == "BASE_NODE_CONFIG" and world.cfgs and world.cfgs[e] then
      return { laneConnections = {}, crosswalks = {} }
    elseif ct == "CONSTRUCTION" and world.cons[e] then
      local c = world.cons[e]
      local m = {}
      for i = 1, 16 do m[i] = 0 end
      m[13], m[14], m[15] = c.x, c.y, c.z
      return { fileName = c.file, transf = m }
    end
    return nil
  end
  engine.forEachEntityWithComponent = function(fn, ct)
    if ct == "CONSTRUCTION" then
      local ids = {}
      for id in pairs(world.cons) do ids[#ids + 1] = id end
      table.sort(ids)
      for _, id in ipairs(ids) do fn(id) end
    end
  end
  engine.system = { streetSystem = {
    getNode2SegmentMap = function()
      local m = {}
      for id in pairs(world.nodes) do m[id] = {} end
      for eid, d in pairs(world.edges) do
        table.insert(m[d.n0], eid)
        table.insert(m[d.n1], eid)
      end
      return m
    end,
    getEdgeForEdgeObject = function(o)
      for eid, d in pairs(world.edges) do
        for _, ob in ipairs(d.objects or {}) do if ob[1] == o then return eid end end
      end
      return nil
    end,
  } }
  return { engine = engine, type = { ComponentType = setmetatable({}, { __index = function(_, k) return k end }) } }
end

local function proposal_values(host_n1, host_n2, host_edge)
  return {
    proposal = {
      constructionsToAdd = {},
      constructionsToRemove = {},
      old2new = {},
      old2newByRank = {},
      streetProposal = {
        nodesToAdd = { { entity = -1, comp = { position = { x = 80, y = 0, z = 0 } } } },
        edgesToAdd = { { entity = -2, comp = { node0 = host_n2, node1 = -1, objects = {} } } },
        nodesToRemove = {}, edgesToRemove = { host_edge }, edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
        nodeConfigsToAdd = { { entity = host_n1, comp = {} } }, nodeConfigsToRemove = {},
        new2oldSegments = { { key = -2, values = { host_edge } } }, old2newSegments = { { key = host_edge, values = { -2 } } },
        new2oldNodes = {}, old2newNodes = {}, frozenNodes = { 0, 1, 2 },
      },
    },
    context = nil, ignoreErrors = false, playerInitiated = true,
  }
end

return function(t)
  local test, eq = t.test, t.eq

  local host = mock_world({
    nodes = { [27176] = { 0, 0, 0 }, [27177] = { 40, 0, 0 } },
    edges = { [27178] = { n0 = 27176, n1 = 27177 } },
    cons = { [27200] = { file = "station/rail/a.con", x = 10, y = 20, z = 0 } },
  })
  -- the same things in the other instance, under other ids
  local join = mock_world({
    nodes = { [5000] = { 0, 0, 0 }, [5001] = { 40, 0, 0 }, [5002] = { 500, 500, 0 } },
    edges = { [5003] = { n0 = 5000, n1 = 5001 } },
    cons = { [6000] = { file = "station/rail/a.con", x = 10.2, y = 20, z = 0 } },
  })

  test("refs: walk visits every slot that refers to an existing entity and rewrites it", function()
    local v = proposal_values(27176, 27177, 27178)
    v.proposal.constructionsToRemove = { 27200 }
    local seen = {}
    local n = refs.walk(v, function(kind, id) seen[#seen + 1] = kind .. ":" .. id; return id + 1 end)
    -- edge node0, nodeConfig entity, edgesToRemove, new2old values, old2new key, constructionsToRemove
    eq(n, 6, table.concat(seen, ","))
    eq(v.proposal.streetProposal.frozenNodes[3], 2, "frozenNodes are indices, not ids")
    eq(v.proposal.streetProposal.edgesToAdd[1].comp.node0, 27178)
    eq(v.proposal.streetProposal.edgesToAdd[1].comp.node1, -1, "negative ids are never touched")
    eq(v.proposal.constructionsToRemove[1], 27201)
  end)

  test("refs: collect describes nodes, edges and constructions by position", function()
    local v = proposal_values(27176, 27177, 27178)
    v.proposal.constructionsToRemove = { 27200 }
    local descs, st = refs.collect(v, host)
    eq(#descs, 4)
    eq(st.node, 2)
    eq(st.edge, 1)
    eq(st.con, 1)
    eq(#st.undescribed, 0)
    eq(descs[1].id, 27176)
    eq(descs[1].k, "node")
    eq(descs[1].p.x, 0)
    t.truthy(st.line:find("refs describe: n=4", 1, true), st.line)
  end)

  test("refs: ids that no longer exist are reported as undescribed and keep their id", function()
    local v = proposal_values(27176, 99999, 27178)
    local descs, st = refs.collect(v, host)
    eq(#st.undescribed, 1)
    eq(st.undescribed[1], 99999)
    local r = refs.apply(v, descs, join)
    eq(r.unlisted, 1)
    eq(v.proposal.streetProposal.edgesToAdd[1].comp.node0, 99999)
  end)

  test("refs: apply rewrites the host ids to the ids of the other instance", function()
    local v = proposal_values(27176, 27177, 27178)
    v.proposal.constructionsToRemove = { 27200 }
    local descs = refs.collect(v, host)
    local r = refs.apply(v, descs, join)
    eq(r.moved, 4)
    eq(r.missing, 0)
    local st = v.proposal.streetProposal
    eq(st.edgesToAdd[1].comp.node0, 5001)
    eq(st.edgesToAdd[1].comp.node1, -1)
    eq(st.nodeConfigsToAdd[1].entity, 5000)
    eq(st.frozenNodes[1], 0, "frozen node indices are left alone")
    eq(st.edgesToRemove[1], 5003)
    eq(st.new2oldSegments[1].values[1], 5003)
    eq(st.old2newSegments[1].key, 5003)
    eq(v.proposal.constructionsToRemove[1], 6000)
  end)

  test("refs: ids that still describe the same thing are kept (everything that came from the save)", function()
    local v = proposal_values(27176, 27177, 27178)
    local descs = refs.collect(v, host)
    local r = refs.apply(v, descs, host)
    eq(r.same, 3)
    eq(r.moved, 0)
    eq(v.proposal.streetProposal.edgesToAdd[1].comp.node0, 27177)
  end)

  test("refs: an entity missing in the other world is reported and keeps its id", function()
    local v = proposal_values(27176, 27177, 27178)
    local descs = refs.collect(v, host)
    local sparse = mock_world({ nodes = { [5000] = { 0, 0, 0 } }, edges = {}, cons = {} })
    local r = refs.apply(v, descs, sparse)
    eq(r.missing, 2)
    eq(v.proposal.streetProposal.edgesToAdd[1].comp.node0, 27177)
    eq(v.proposal.streetProposal.nodeConfigsToAdd[1].entity, 5000)
    t.truthy(r.line:find("missing[", 1, true))
  end)

  test("refs: edge objects are found by the edge that carries them and their index", function()
    local h = mock_world({ nodes = { [1] = { 0, 0, 0 }, [2] = { 40, 0, 0 } },
      edges = { [3] = { n0 = 1, n1 = 2, objects = { { 90, 0 }, { 91, 1 } } } }, cons = {} })
    local j = mock_world({ nodes = { [11] = { 0, 0, 0 }, [12] = { 40, 0, 0 } },
      edges = { [13] = { n0 = 11, n1 = 12, objects = { { 190, 0 }, { 191, 1 } } } }, cons = {} })
    local v = proposal_values(1, 2, 3)
    v.proposal.streetProposal.edgeObjectsToRemove = { 91 }
    local descs = refs.collect(v, h)
    local r = refs.apply(v, descs, j)
    eq(v.proposal.streetProposal.edgeObjectsToRemove[1], 191, r.line)
  end)

  test("refs: lane connections of node configs name segments that are translated too", function()
    local v = proposal_values(27176, 27177, 27178)
    v.proposal.streetProposal.nodeConfigsToAdd[1].comp = { laneConnections = {
      { segment0 = -2, lane0 = 1, segment1 = 27178, lane1 = 2 },
      { segment0 = 27178, lane0 = 1, segment1 = -2, lane1 = 2 },
    } }
    local descs = refs.collect(v, host)
    local r = refs.apply(v, descs, join)
    local lcs = v.proposal.streetProposal.nodeConfigsToAdd[1].comp.laneConnections
    eq(lcs[1].segment0, -2)
    eq(lcs[1].segment1, 5003, r.line)
    eq(lcs[2].segment0, 5003)
  end)

  test("refs: undescribed ids name the slot they came from; long diagnostics are split into short lines", function()
    local v = proposal_values(27176, 99999, 27178)
    local _, st = refs.collect(v, host)
    t.truthy(st.line:find("99999:node@edgeAdd#1", 1, true), st.line)
    local lines = refs.chunks("P", string.rep("x", 400), 160)
    eq(#lines, 3)
    t.truthy(#lines[1] < 200)
    t.truthy(lines[2]:find("P [2/3]: ", 1, true))
  end)

  test("refs: extras lists the proposal fields the normalization does not carry", function()
    local plain = { proposal = { toAdd = {}, toRemove = {}, old2new = {}, segmentTags = { [-3] = { 1, 2 } },
      terrainAlignSkipEdges = { 5, 6, 7 }, proposal = { addedNodes = {}, terrainFoo = { a = 1 } } } }
    local e = refs.extras(plain)
    t.truthy(e:find("segmentTags#1=", 1, true), e)
    t.truthy(e:find("terrainAlignSkipEdges#3=", 1, true), e)
    t.truthy(e:find("terrainFoo#1=", 1, true), e)
    t.truthy(not e:find("toAdd", 1, true), e)
  end)

  test("refs: validate rejects descriptors of the wrong shape", function()
    t.truthy(refs.validate({ { id = 5, k = "node", p = { x = 1, y = 2, z = 3 } } }))
    t.truthy(not refs.validate({ { id = -5, k = "node", p = { x = 1, y = 2 } } }))
    t.truthy(not refs.validate({ { id = 5, k = "wat", p = { x = 1, y = 2 } } }))
    t.truthy(not refs.validate({ { id = 5, k = "edge", p0 = { x = 1, y = 2 } } }))
    t.truthy(not refs.validate({ { id = 5, k = "con", p = { x = 1, y = 2 } } }))
    t.truthy(not refs.validate("x"))
  end)

  test("refs: id_summary lists every id group of the values", function()
    local s = refs.id_summary(proposal_values(27176, 27177, 27178))
    t.truthy(s:find("nodes[-1]", 1, true), s)
    t.truthy(s:find("ends[27177>-1]", 1, true), s)
    t.truthy(s:find("stFrozen[0,1,2]", 1, true), s)
  end)

  test("refs: the tree mode carries the descriptors and the receiver gets them back", function()
    local plain = {
      proposal = {
        toAdd = {}, toRemove = {}, old2new = {},
        proposal = {
          addedNodes = { { entity = -1, comp = { position = { x = 80, y = 0, z = 0 } } } },
          addedSegments = { {
            entity = -2, type = 0,
            comp = { node0 = 27177, node1 = -1, tangent0 = { x = 1, y = 0, z = 0 }, tangent1 = { x = 1, y = 0, z = 0 },
              type = 0, typeIndex = -1, roadType = 0, roadTemplate = "a", roadStyle = "b", roadDevelopmentLocked = false, objects = {} },
            streetEdge = { precedenceNode0 = 2, precedenceNode1 = 2 }, playerOwned = { player = 1 },
          } },
          removedNodes = {}, removedSegments = {}, edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
        },
      },
      ignoreErrors = false, playerInitiated = true,
    }
    local sender, receiver = build_wire.new(), build_wire.new()
    local bytes, info = sender:encode(plain, { api = host })
    t.truthy(bytes, info)
    t.truthy(info.refs_line and info.refs_line:find("node=1", 1, true), tostring(info.refs_line))
    local d, err = receiver:decode(bytes)
    t.truthy(d, err)
    eq(#d.refs, 1)
    eq(d.refs[1].id, 27177)
    local r = refs.apply(d.values, d.refs, join)
    eq(r.moved, 1)
    eq(d.values.proposal.streetProposal.edgesToAdd[1].comp.node0, 5001)
    -- without an engine api nothing is described and the payload still decodes
    local b2 = sender:encode(plain, {})
    local d2 = receiver:decode(b2)
    t.truthy(d2 and d2.refs == nil)
  end)

  -- ------------------------------------------------------------------ guard (D-156)
  -- Regression of the 2026-12-13 large-save run: a track edit built on the join (a junction that removes one node
  -- and three segments) killed the host in ecs::Engine::PostRemoveComponent when it was replayed, with five of its
  -- nine references at other ids on the host. The builder (`b`) has nodes 100..104 and segments 200..203; the
  -- replaying world has the same things under other ids. The edit removes node 102 and segments 200, 201, 202.
  local function junction_worlds(host_extra)
    local b = mock_world({
      nodes = { [100] = { 0, 0, 0 }, [101] = { 100, 0, 0 }, [102] = { 50, 0, 0 }, [103] = { 50, 60, 0 }, [104] = { 150, 0, 0 } },
      edges = { [200] = { n0 = 100, n1 = 102 }, [201] = { n0 = 102, n1 = 101 }, [202] = { n0 = 102, n1 = 103 },
        [203] = { n0 = 101, n1 = 104 } },
      cons = {},
    })
    local hw = {
      nodes = { [100] = { 0, 0, 0 }, [108] = { 100, 0, 0 }, [109] = { 50, 0, 0 }, [110] = { 50, 60, 0 }, [104] = { 150, 0, 0 } },
      edges = { [205] = { n0 = 100, n1 = 109 }, [206] = { n0 = 109, n1 = 108 }, [207] = { n0 = 109, n1 = 110 },
        [208] = { n0 = 108, n1 = 104 } },
      cons = {},
    }
    if host_extra then host_extra(hw) end
    return b, mock_world(hw)
  end

  local function junction_values()
    return {
      proposal = {
        constructionsToAdd = {}, constructionsToRemove = {}, old2new = {}, old2newByRank = {},
        streetProposal = {
          nodesToAdd = { { entity = -4, comp = { position = { x = 55, y = 0, z = 0 } } } },
          edgesToAdd = {
            { entity = -1, comp = { node0 = 100, node1 = -4, objects = {} } },
            { entity = -2, comp = { node0 = -4, node1 = 101, objects = {} } },
            { entity = -3, comp = { node0 = -4, node1 = 103, objects = {} } },
          },
          nodesToRemove = { 102 }, edgesToRemove = { 200, 201, 202 },
          edgeObjectsToAdd = {}, edgeObjectsToRemove = {}, nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
          new2oldSegments = {}, old2newSegments = {}, new2oldNodes = {}, old2newNodes = {}, frozenNodes = {},
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }
  end

  local function has(line, s) return line:find(s, 1, true) ~= nil end

  test("refs guard: a junction whose references moved is translated and passes", function()
    local b, h = junction_worlds()
    local v = junction_values()
    local descs = refs.collect(v, b)
    local r = refs.apply(v, descs, h)
    eq(r.missing, 0, r.line)
    eq(#r.collisions, 0, r.line)
    local st = v.proposal.streetProposal
    t.deep_eq(st.edgesToRemove, { 205, 206, 207 })
    eq(st.nodesToRemove[1], 109)
    eq(st.edgesToAdd[2].comp.node1, 108)
    eq(st.edgesToAdd[3].comp.node1, 110)
    local ok, line, info = refs.guard(v, h, r)
    t.truthy(ok, line)
    eq(info.checked, 4, line)
  end)

  test("refs guard: a removed segment that is not on this instance is refused, not handed to the engine", function()
    -- drift: the branch 102-103 is not on the host, and its sender id 202 is a node here (the raw id of an unresolved
    -- reference is kept, so before D-156 the engine was asked to remove a segment component of a node)
    local b, h = junction_worlds(function(hw)
      hw.edges[207] = nil
      hw.nodes[110] = nil
      hw.nodes[202] = { 900, 900, 0 }
    end)
    local v = junction_values()
    local r = refs.apply(v, refs.collect(v, b), h)
    t.truthy(r.missing_ids[202] == "edge", r.line)
    eq(v.proposal.streetProposal.edgesToRemove[3], 202)
    local ok, line = refs.guard(v, h, r)
    eq(ok, false)
    t.truthy(has(line, "unresolved edge 202"), line)
    t.truthy(has(line, "rmEdge absent 202"), line)
    t.truthy(has(line, "absent 103"), line)
  end)

  test("refs guard: two references that resolve to one entity here are refused (removal listed twice)", function()
    -- the builder has a second segment 204 between the same two nodes as 201; the host has only one of them
    local b, h = junction_worlds()
    b.engine.getComponent = (function(orig)
      return function(e, ct)
        if ct == "BASE_EDGE" and e == 204 then return { node0 = 102, node1 = 101, objects = {} } end
        return orig(e, ct)
      end
    end)(b.engine.getComponent)
    local exists = b.engine.entityExists
    b.engine.entityExists = function(e) return e == 204 or exists(e) end
    local v = junction_values()
    v.proposal.streetProposal.edgesToRemove = { 200, 201, 202, 204 }
    local r = refs.apply(v, refs.collect(v, b), h)
    eq(#r.collisions, 1, r.line)
    local ok, line = refs.guard(v, h, r)
    eq(ok, false)
    t.truthy(has(line, "collision edge 201+204->206"), line)
    t.truthy(has(line, "rmEdge twice 206"), line)
  end)

  test("refs guard: a removed node that keeps a segment here is only reported", function()
    -- the engine's own validation of a script proposal throws a recoverable error for this, and a segment that the
    -- proposal replaces is not in edgesToRemove, so the guard does not refuse on it
    local b, h = junction_worlds(function(hw)
      hw.nodes[111] = { 50, -60, 0 }
      hw.edges[209] = { n0 = 109, n1 = 111 }
    end)
    local v = junction_values()
    local r = refs.apply(v, refs.collect(v, b), h)
    local ok, line, info = refs.guard(v, h, r)
    t.truthy(ok, line)
    t.truthy(has(line, "rmNode 109 keeps edge 209"), line)
    eq(info.notes, 1)
  end)

  test("refs guard: a node configuration to remove is checked against this world (D-156)", function()
    -- PostRemoveComponent<BaseNodeConfig> asserts on a node that has none; the replay drops such an entry, so the
    -- guard reports it. The configurations are the junction's endpoints 100 and 101 and the removed node 102.
    local b, h = junction_worlds(function(hw) hw.cfgs = { [100] = true, [109] = true } end)
    b = (function(bw) bw.cfgs = nil return bw end)(b)
    local v = junction_values()
    v.proposal.streetProposal.nodeConfigsToRemove = { 100, 101, 102 }
    local r = refs.apply(v, refs.collect(v, b), h)
    t.deep_eq(v.proposal.streetProposal.nodeConfigsToRemove, { 100, 108, 109 })
    local ok, line, info = refs.guard(v, h, r)
    t.truthy(ok, line)
    t.truthy(has(line, "rmCfg absent 108"), line)
    t.truthy(not has(line, "rmCfg absent 100"), line)
    t.truthy(has(line, "rmCfg 109 of a removed node"), line)
    eq(info.checked, 4 + 3, line)
    -- an id twice or below 1 never reaches the engine
    v.proposal.streetProposal.nodeConfigsToRemove = { 100, 100, 0 }
    local ok2, line2 = refs.guard(v, h, r)
    eq(ok2, false)
    t.truthy(has(line2, "rmCfg twice 100") and has(line2, "rmCfg bad id 0"), line2)
  end)

  test("refs guard: an unresolved reference that only reads is reported, one that reaches the engine refuses", function()
    -- node 103's twin is not on the host: the added segment 3 ends at it (reaches the engine), the preview map does not
    local b, h = junction_worlds(function(hw)
      hw.nodes[110] = nil
      hw.edges[207] = nil
    end)
    local v = junction_values()
    local r = refs.apply(v, refs.collect(v, b), h)
    t.truthy(r.missing_ids[103] == "node", r.line)
    local ok, line = refs.guard(v, h, r)
    eq(ok, false)
    t.truthy(has(line, "unresolved node 103"), line)
    -- the same id outside any list that reaches the engine is only a note
    v.proposal.streetProposal.edgesToAdd[3].comp.node1 = -4
    v.proposal.streetProposal.edgesToRemove = { 205, 206 }
    r.missing_ids = { [103] = "node" }
    local ok2, line2 = refs.guard(v, h, r)
    t.truthy(ok2, line2)
    t.truthy(has(line2, "note[unresolved node 103]"), line2)
  end)

  test("refs guard: without descriptors the removal ids are marked unverified", function()
    local _, h = junction_worlds()
    local v = junction_values()
    v.proposal.streetProposal.nodesToRemove = { 109 }
    v.proposal.streetProposal.edgesToRemove = { 205, 206, 207 }
    v.proposal.streetProposal.edgesToAdd = {}
    local ok, line = refs.guard(v, h, nil)
    t.truthy(ok, line)
    t.truthy(has(line, "identity=unverified"), line)
    local ok2, line2 = refs.guard(v, h, { missing_ids = {}, collisions = {} })
    t.truthy(ok2 and not has(line2, "identity=unverified"), line2)
  end)

  test("refs guard: an added segment that ends at a removed node is refused", function()
    local b, h = junction_worlds()
    local v = junction_values()
    v.proposal.streetProposal.edgesToAdd[1].comp.node0 = 102
    local r = refs.apply(v, refs.collect(v, b), h)
    local ok, line = refs.guard(v, h, r)
    eq(ok, false)
    t.truthy(has(line, "edgeAdd#1.node0 109 is removed"), line)
  end)

  test("refs guard: without engine answers nothing is checked and nothing is refused", function()
    local v = junction_values()
    local ok, line, info = refs.guard(v, { type = {}, engine = {} }, nil)
    t.truthy(ok, line)
    eq(info.checked, 0)
    local ok2, line2 = refs.guard(v, nil, nil)
    t.truthy(ok2, line2)
    -- the shape of the lists is still checked
    v.proposal.streetProposal.edgesToRemove = { 200, 200, -5 }
    local ok3, line3 = refs.guard(v, nil, nil)
    eq(ok3, false)
    t.truthy(has(line3, "rmEdge twice 200") and has(line3, "rmEdge bad id -5"), line3)
  end)
end
