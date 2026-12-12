-- Tests for mod/mf3_bridge/content/mf3_world_sums.lua (D-112, Lua 5.2): the digests of the
-- balances, edges and nodes, and the driver that answers the bridge's `state_want`.

local sums = require("mf3_bridge.content.mf3_world_sums")

-- A fake game in the shape of build 40444 as far as it is known: the engine enumeration refuses
-- BASE_EDGE and BASE_NODE ("Cannot loop over this component type"), the street graph comes from
-- `system.streetSystem.getNode2SegmentMap()`, the account from the player entity.
-- `world.player` is the player entity, `world.accounts[id] = {balance, loan}`,
-- `world.edges[id] = {...}`, `world.nodes[id] = {...}`. `reverse` reverses the iteration order,
-- which the digests must not depend on.
local COMP = { ACCOUNT = 1, BASE_EDGE = 5, BASE_NODE = 8 }

local function make_api(world, opts)
  opts = opts or {}
  local function ids(tbl)
    local out = {}
    for id in pairs(tbl) do out[#out + 1] = id end
    table.sort(out, function(a, b)
      if opts.reverse then return a > b end
      return a < b
    end)
    return out
  end
  local store = { [COMP.ACCOUNT] = world.accounts, [COMP.BASE_EDGE] = world.edges,
                  [COMP.BASE_NODE] = world.nodes }
  -- On build 40444 the engine functions are callable tables, not functions (`type()` says
  -- "table"): the fake does the same unless `opts.plain` asks for plain functions.
  local function callable(fn)
    if opts.plain then return fn end
    return setmetatable({}, { __call = function(_, ...) return fn(...) end })
  end
  local api = { calls = { enum = {} } }
  api.type = { ComponentType = { ACCOUNT = COMP.ACCOUNT, BASE_EDGE = COMP.BASE_EDGE,
                                 BASE_NODE = COMP.BASE_NODE, GAME_TIME = 3 } }
  api.engine = {
    forEachEntityWithComponent = callable(function(fn, ctype)
      api.calls.enum[#api.calls.enum + 1] = ctype
      if ctype == COMP.BASE_EDGE or ctype == COMP.BASE_NODE then
        error("Cannot loop over this component type")
      end
      for _, id in ipairs(ids(store[ctype] or {})) do fn(id) end
    end),
    getComponent = callable(function(id, ctype)
      local t = store[ctype]
      return t and t[id] or nil
    end),
    util = { getPlayer = callable(function() return world.player end) },
    system = { streetSystem = { getNode2SegmentMap = callable(function()
      local map = {}
      for _, id in ipairs(ids(world.nodes)) do map[id] = {} end
      for _, id in ipairs(ids(world.edges)) do
        local e = world.edges[id]
        for _, n in ipairs({ e.node0, e.node1 }) do
          map[n] = map[n] or {}
          map[n][#map[n] + 1] = id
        end
      end
      return map
    end) } },
  }
  if opts.drop then api.engine[opts.drop] = nil end
  if opts.drop_util then api.engine.util[opts.drop_util] = nil end
  if opts.no_street then api.engine.system = nil end
  if opts.no_edge_type then api.type.ComponentType.BASE_EDGE = nil end
  return api
end

local function vec(x, y, z) return { x = x, y = y, z = z } end

local function make_world()
  return {
    player = 10,
    accounts = { [10] = { balance = 1500000, loan = 200000 }, [11] = { balance = -250, loan = 0 } },
    edges = {
      [100] = { node0 = 50, node1 = 51, type = 1, typeIndex = 2,
                tangent0 = vec(10.5, 0, 0), tangent1 = vec(10.5, 0, 0) },
      [101] = { node0 = 51, node1 = 52, type = 1, typeIndex = 2,
                tangent0 = vec(0, 8.25, 0), tangent1 = vec(0, 8.25, 0.5) },
    },
    nodes = {
      [50] = { position = vec(0, 0, 0) },
      [51] = { position = vec(10.5, 0, 0.1) },
      [52] = { position = vec(10.5, 8.25, 0.1) },
    },
  }
end

local function copy_world(w)
  local function deep(v)
    if type(v) ~= "table" then return v end
    local o = {}
    for k, x in pairs(v) do o[k] = deep(x) end
    return o
  end
  return deep(w)
end

return function(t)
  local test, eq = t.test, t.eq

  test("world sums: the lanes are 16 hex digits and the counts are right", function()
    local r = sums.collect(make_api(make_world()))
    eq(#r.notes, 0, "no notes")
    eq(r.accounts, 1); eq(r.edge_count, 2); eq(r.node_count, 3)
    for _, lane in ipairs({ r.money, r.edges, r.nodes }) do
      eq(#lane, 16, "digest length")
      eq(lane:match("^%x+$") ~= nil, true, "hex")
      eq(lane ~= "0000000000000000", true, "a lane that was read is never 0")
    end
  end)

  test("world sums: two equal worlds give equal digests whatever the iteration order", function()
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(copy_world(make_world()), { reverse = true }))
    eq(a.money, b.money); eq(a.edges, b.edges); eq(a.nodes, b.nodes)
  end)

  test("world sums: a road built on one side only changes edges and nodes, not money", function()
    local w2 = make_world()
    w2.nodes[53] = { position = vec(20, 8.25, 0.1) }
    w2.edges[102] = { node0 = 52, node1 = 53, type = 1, typeIndex = 2,
                      tangent0 = vec(9.5, 0, 0), tangent1 = vec(9.5, 0, 0) }
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(w2))
    eq(a.money, b.money)
    eq(a.edges ~= b.edges, true, "edges differ")
    eq(a.nodes ~= b.nodes, true, "nodes differ")
    eq(b.edge_count, 3); eq(b.node_count, 4)
  end)

  test("world sums: the same road under other entity ids is the same road (D-135), unless ids are hashed", function()
    local function renumbered()
      local w2 = make_world()
      w2.edges[200] = w2.edges[101]; w2.edges[101] = nil -- same segment, other id
      return w2
    end
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(renumbered()))
    eq(a.edges, b.edges)
    eq(a.nodes, b.nodes)
    eq(a.edge_tail ~= b.edge_tail, true, "the ids are still logged")
    sums.HASH_ROAD_IDS = true
    local a2 = sums.collect(make_api(make_world()))
    local b2 = sums.collect(make_api(renumbered()))
    sums.HASH_ROAD_IDS = false
    eq(a2.edges ~= b2.edges, true, "with ids hashed a renumbered edge is a difference")
    eq(a2.nodes, b2.nodes)
  end)

  test("world sums: an edge joined to another node is a difference whatever the ids", function()
    local w2 = make_world()
    w2.nodes[54] = { position = vec(30, 8.25, 0.1) }
    w2.edges[101].node1 = 54
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(w2))
    eq(a.edges ~= b.edges, true)
  end)

  test("world sums: a balance that differs by 48 081 changes only the money lane", function()
    local w2 = make_world()
    w2.accounts[10].balance = w2.accounts[10].balance - 48081
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(w2))
    eq(a.money ~= b.money, true)
    eq(a.edges, b.edges); eq(a.nodes, b.nodes)
  end)

  test("world sums: balances beyond 32 bits and negative ones are told apart", function()
    local w1, w2, w3 = make_world(), make_world(), make_world()
    w1.accounts[10].balance = 5000000000
    w2.accounts[10].balance = 5000000000 + 4294967296 -- same low word
    w3.accounts[10].balance = -5000000000
    local m1 = sums.collect(make_api(w1)).money
    local m2 = sums.collect(make_api(w2)).money
    local m3 = sums.collect(make_api(w3)).money
    eq(m1 ~= m2, true); eq(m1 ~= m3, true); eq(m2 ~= m3, true)
  end)

  test("world sums: tangents are compared to a millimetre, not to the last float bit", function()
    local w2 = make_world()
    w2.edges[100].tangent0 = vec(10.5 + 1e-7, 0, 0)
    eq(sums.collect(make_api(make_world())).edges, sums.collect(make_api(w2)).edges)
    w2.edges[100].tangent0 = vec(10.502, 0, 0)
    eq(sums.collect(make_api(make_world())).edges ~= sums.collect(make_api(w2)).edges, true)
  end)

  test("world sums: swapping two values between fields is a difference", function()
    local w2 = make_world()
    w2.edges[100].node0, w2.edges[100].node1 = w2.edges[100].node1, w2.edges[100].node0
    eq(sums.collect(make_api(make_world())).edges ~= sums.collect(make_api(w2)).edges, true)
  end)

  test("world sums: a lane that cannot be read is 0 with a note, the others still work", function()
    local r = sums.collect(make_api(make_world(), { no_edge_type = true }))
    eq(r.edges, "0000000000000000")
    eq(r.edge_count, 0)
    eq(r.money ~= "0000000000000000", true)
    eq(r.nodes ~= "0000000000000000", true)
    eq(r.notes[1], "edges:no_BASE_EDGE")
  end)

  test("world sums: no engine API at all gives three unread lanes and never throws", function()
    local r = sums.collect({})
    eq(r.money .. r.edges .. r.nodes, string.rep("0", 48))
    eq(#r.notes, 3)
    local r2 = sums.collect(nil)
    eq(r2.edges, "0000000000000000")
  end)

  test("world sums: an error inside the street system is caught, money is still read", function()
    local api = make_api(make_world())
    api.engine.system.streetSystem.getNode2SegmentMap = function() error("boom") end
    local r = sums.collect(api)
    eq(r.edges, "0000000000000000"); eq(r.nodes, "0000000000000000")
    eq(r.money ~= "0000000000000000", true)
    eq(r.notes[1]:match("^edges:error:") ~= nil, true)
  end)

  test("world sums: the street lanes never use the engine enumeration of BASE_EDGE/BASE_NODE", function()
    local api = make_api(make_world())
    local r = sums.collect(api)
    eq(#r.notes, 0)
    eq(#api.calls.enum, 0, "the player's account needs no enumeration")
    local api2 = make_api(make_world(), { drop_util = "getPlayer" })
    local r2 = sums.collect(api2)
    eq(r2.money ~= "0000000000000000", true, "falls back to the enumeration of ACCOUNT")
    eq(r2.accounts, 2)
    for _, ct in ipairs(api2.calls.enum) do eq(ct, COMP.ACCOUNT) end
  end)

  test("world sums: a missing street system leaves the street lanes unread with notes", function()
    local r = sums.collect(make_api(make_world(), { no_street = true }))
    eq(r.edges, "0000000000000000"); eq(r.nodes, "0000000000000000")
    eq(r.notes[1], "edges:no_getNode2SegmentMap"); eq(r.notes[2], "nodes:no_getNode2SegmentMap")
    eq(r.money ~= "0000000000000000", true)
  end)

  test("world sums: engine functions that are callable tables work, plain functions too", function()
    local game = make_api(make_world())
    eq(type(game.engine.getComponent), "table", "the fake behaves like the game")
    local a = sums.collect(game)
    local b = sums.collect(make_api(make_world(), { plain = true }))
    eq(#a.notes, 0, "no notes with callable tables")
    eq(a.money, b.money); eq(a.edges, b.edges); eq(a.nodes, b.nodes)
    eq(a.accounts, 1); eq(a.edge_count, 2); eq(a.node_count, 3)
    local lines = sums.inventory(game)
    local text = table.concat(lines, "\n")
    eq(text:match("probe street_graph nodes=3 edges=2") ~= nil, true)
    eq(text:match("probe enumeration ACCOUNT ok=true entities=2") ~= nil, true)
  end)

  test("world sums: loan is part of the money lane", function()
    local w2 = make_world()
    w2.accounts[10].loan = 300000
    eq(sums.collect(make_api(make_world())).money ~= sums.collect(make_api(w2)).money, true)
  end)

  test("world sums: a field that is never there is dropped after a few misses and reported", function()
    local w = make_world()
    for i = 1, 8 do
      w.nodes[300 + i] = { position = vec(i, 0, 0) }
      w.edges[400 + i] = { node0 = 300 + i, node1 = 50, tangent0 = vec(1, 0, 0),
                           tangent1 = vec(1, 0, 0) } -- no `type`, no `typeIndex`
    end
    for _, e in pairs(w.edges) do e.type, e.typeIndex = nil, nil end
    local reads = {}
    for _, e in pairs(w.edges) do
      setmetatable(e, { __index = function(_, k) reads[k] = (reads[k] or 0) + 1 end })
    end
    local r = sums.collect(make_api(w))
    eq(reads.type <= 3 and reads.typeIndex <= 3, true, "stops reading a missing field")
    eq(r.notes[#r.notes]:match("^unreadable_fields:") ~= nil, true)
    eq(r.edges ~= "0000000000000000", true)
  end)

  test("world sums: an entity without a component is a difference, not a crash", function()
    local w2 = make_world()
    w2.nodes[52] = nil -- node 52 is still the end of edge 101: in the graph, without component
    local api2 = make_api(w2)
    local r2 = sums.collect(api2)
    eq(r2.node_count, 3)
    eq(r2.nodes ~= sums.collect(make_api(make_world())).nodes, true)
  end)

  -- inventory ----------------------------------------------------------------------------------
  test("world sums inventory: lists component types, engine names and the probes", function()
    local lines = sums.inventory(make_api(make_world()))
    local text = table.concat(lines, "\n")
    eq(text:match("ComponentType%(4,pairs%)") ~= nil, true, "key count and method")
    eq(text:match("ACCOUNT,BASE_EDGE,BASE_NODE,GAME_TIME") ~= nil, true, "sorted names")
    eq(text:match("component types ACCOUNT=yes BASE_EDGE=yes BASE_NODE=yes") ~= nil, true)
    eq(text:match("getNode2SegmentMap=table") ~= nil, true, "a callable table, as in the game")
    eq(text:match("probe street_graph nodes=3 edges=2") ~= nil, true)
    eq(text:match("probe enumeration BASE_EDGE ok=false") ~= nil, true)
    eq(text:match("Cannot loop over this component type") ~= nil, true)
    eq(text:match("probe enumeration ACCOUNT ok=true entities=2") ~= nil, true)
    for _, l in ipairs(lines) do eq(#l <= 200, true, "fits one log line") end
  end)

  test("world sums inventory: long key lists are split into log-sized lines", function()
    local api = make_api(make_world())
    for i = 1, 120 do api.type.ComponentType["SOME_LONG_COMPONENT_NAME_" .. i] = i end
    local lines = sums.inventory(api)
    local n = 0
    for _, l in ipairs(lines) do
      eq(#l <= 200, true)
      if l:match("^ComponentType") then n = n + 1 end
    end
    eq(n >= 2, true)
  end)

  test("world sums inventory: members of a native-like object are found through __members", function()
    local obj = setmetatable({}, { __index = function(_, k)
      if k == "__members" then return { "ACCOUNT", "BASE_EDGE" } end
    end, __pairs = nil })
    local api = make_api(make_world())
    api.type.ComponentType = obj
    local text = table.concat(sums.inventory(api), "\n")
    eq(text:match("ComponentType%(2,__members%)") ~= nil, true)
  end)

  test("world sums inventory: nothing to inspect never throws", function()
    eq(type(sums.inventory(nil)), "table")
    eq(type(sums.inventory({})), "table")
    local api = make_api(make_world())
    api.engine = setmetatable({}, { __index = function() error("native read failed") end })
    eq(type(sums.inventory(api)), "table")
  end)

  -- the driver ----------------------------------------------------------------------------
  local function make_native(script)
    local n = { reports = {}, wants = 0 }
    function n.state_want()
      n.wants = n.wants + 1
      local step = script[math.min(n.wants, #script)]
      return step[1], step[2]
    end
    function n.state_report(epoch, report)
      n.reports[#n.reports + 1] = { epoch = epoch, report = report }
      return n.accept ~= false, n.accept == false and "ERR:stale" or nil
    end
    return n
  end

  test("world sums driver: reads once per epoch and reports it", function()
    local native = make_native({ { "none" }, { "want", 7 }, { "want", 7 }, { "want", 8 } })
    local d = sums.new({ native = native })
    local api = make_api(make_world())
    eq(d.pump(api), false)
    eq(d.pump(api), true)
    eq(d.pump(api), false, "same epoch is not read twice")
    eq(d.pump(api), true)
    eq(#native.reports, 2)
    eq(native.reports[1].epoch, 7); eq(native.reports[2].epoch, 8)
    eq(native.reports[1].report.edge_count, 2)
  end)

  test("world sums driver: the inventory is logged once, on the first read, even without notes", function()
    local native = make_native({ { "want", 1 }, { "want", 2 } })
    local lines = {}
    local d = sums.new({ native = native, diag = function(l) lines[#lines + 1] = l end })
    local api = make_api(make_world())
    eq(d.pump(api), true)
    local first = #lines
    eq(first > 3, true)
    eq(lines[1]:match("^MF3BRIDGE world_sums_inventory ") ~= nil, true)
    eq(d.pump(api), true)
    eq(#lines, first, "not repeated")
  end)

  test("world sums driver: 'off' switches it off for good", function()
    local native = make_native({ { "off" }, { "want", 1 } })
    local d = sums.new({ native = native })
    local api = make_api(make_world())
    eq(d.pump(api), false)
    eq(d.pump(api), false)
    eq(native.wants, 1, "the bridge is not asked again")
    eq(#native.reports, 0)
  end)

  test("world sums driver: a refused report is counted and logged", function()
    local native = make_native({ { "want", 3 } })
    native.accept = false
    local lines = {}
    local d = sums.new({ native = native, diag = function(l) lines[#lines + 1] = l end })
    eq(d.pump(make_api(make_world())), false)
    eq(d.rejected, 1)
    eq(lines[#lines]:match("reported=false") ~= nil, true)
  end)

  test("world sums driver: a bridge without the route is tolerated", function()
    local d = sums.new({ native = {} })
    eq(d.pump(make_api(make_world())), false)
    eq(d.off, true)
  end)

  -- the native client ---------------------------------------------------------------------
  local here = (arg and arg[0] or "tests/lua/run.lua"):match("^(.*)[/\\]run%.lua$") or "tests/lua"
  local native_mod = assert(loadfile(here .. "/../../mod/mf3_bridge/content/mf3_native.lua"))()

  local function client_with(reply_for)
    local sent = {}
    local c = native_mod.with_transport(function(raw)
      local body = raw:match("^__MF3_IPC_v1__:%d+:(.*)$")
      sent[#sent + 1] = body
      return reply_for(body)
    end)
    return c, sent
  end

  test("world sums native: state_want understands OFF, NONE and WANT", function()
    local replies = { "OFF", "NONE", "WANT:42", "junk" }
    local i = 0
    local c = client_with(function() i = i + 1 return replies[i] end)
    eq(c.state_want(), "off")
    eq(c.state_want(), "none")
    local state, epoch = c.state_want()
    eq(state, "want"); eq(epoch, 42)
    local bad, err = c.state_want()
    eq(bad, nil); eq(err, "junk")
  end)

  test("world sums native: state_report frames the epoch, three digests and three counts", function()
    local c, sent = client_with(function() return "OK" end)
    local ok = c.state_report(9, { money = "00000000000000AB", edges = "0123456789ABCDEF",
                                   nodes = "not hex", accounts = 2, edge_count = 17,
                                   node_count = 18 })
    eq(ok, true)
    eq(sent[1], "cmd.state_report:9:00000000000000ab:0123456789abcdef:0000000000000000:2:17:18")
    local ok2, err2 = client_with(function() return "ERR:stale" end).state_report(1, {})
    eq(ok2, false); eq(err2, "ERR:stale")
  end)
end
