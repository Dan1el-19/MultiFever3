-- Tests for mod/mf3_bridge/content/mf3_world_sums.lua (D-112, Lua 5.2): the digests of the
-- balances, edges and nodes, and the driver that answers the bridge's `state_want`.

local sums = require("mf3_bridge.content.mf3_world_sums")

-- A fake game: `world.accounts[id] = {balance}`, `world.edges[id] = {...}`, `world.nodes[id] = {...}`.
-- `order` reverses the iteration order, which the digest must not depend on.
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
  local api = {
    type = { ComponentType = { ACCOUNT = COMP.ACCOUNT, BASE_EDGE = COMP.BASE_EDGE,
                               BASE_NODE = COMP.BASE_NODE } },
    engine = {
      forEachEntityWithComponent = function(fn, ctype)
        for _, id in ipairs(ids(store[ctype] or {})) do fn(id) end
      end,
      getComponent = function(id, ctype)
        local t = store[ctype]
        return t and t[id] or nil
      end,
    },
  }
  if opts.drop then api.engine[opts.drop] = nil end
  if opts.no_edge_type then api.type.ComponentType.BASE_EDGE = nil end
  return api
end

local function vec(x, y, z) return { x = x, y = y, z = z } end

local function make_world()
  return {
    accounts = { [10] = { balance = 1500000 }, [11] = { balance = -250 } },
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
    eq(r.accounts, 2); eq(r.edge_count, 2); eq(r.node_count, 3)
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

  test("world sums: the same road under different entity ids is a difference", function()
    local w2 = make_world()
    w2.edges[200] = w2.edges[101]; w2.edges[101] = nil -- same segment, other id
    local a = sums.collect(make_api(make_world()))
    local b = sums.collect(make_api(w2))
    eq(a.edges ~= b.edges, true)
    eq(a.nodes, b.nodes)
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

  test("world sums: an error inside the engine iteration is caught", function()
    local api = make_api(make_world())
    api.engine.forEachEntityWithComponent = function() error("boom") end
    local r = sums.collect(api)
    eq(r.money, "0000000000000000")
    eq(r.notes[1]:match("^money:error:") ~= nil, true)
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
    eq(lines[1]:match("reported=false") ~= nil, true)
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
