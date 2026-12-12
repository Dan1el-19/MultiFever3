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
end
