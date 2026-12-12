-- The build cost carried with type 52 and the booking of the difference on a replaying game (D-123).
-- Mock engine only (no game): the booking API is unverified on build 40444.
local money = require("mf3_codec.money")
local build_wire = require("mf3_codec.build_wire")
local codec = require("mf3_codec.codec")
local mock = require("mock_api")

local function road_data()
  return {
    proposal = {
      toAdd = {}, toRemove = {}, old2new = {},
      proposal = {
        addedNodes = {
          { entity = -1, comp = { position = { x = 0.0, y = 0.0, z = 30.5 } } },
          { entity = -2, comp = { position = { x = 40.0, y = 0.0, z = 25.75 } } },
        },
        addedSegments = {
          {
            entity = -3, type = 0,
            comp = {
              node0 = -1, node1 = -2,
              tangent0 = { x = 40.0, y = 0.0, z = -4.75 }, tangent1 = { x = 40.0, y = 0.0, z = -4.75 },
              type = 0, typeIndex = -1, roadType = 1,
              roadTemplate = "::/infrastructure/street/country/country_new_small.street_template",
              roadStyle = "::/infrastructure/street/country/country_new_small.street",
              roadDevelopmentLocked = false, objects = {},
            },
            streetEdge = { precedenceNode0 = 2, precedenceNode1 = 2 },
            playerOwned = { player = 16693 },
          },
        },
        removedNodes = {}, removedSegments = {}, edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
        nodeConfigsToAdd = {}, nodeConfigsToRemove = {},
      },
    },
    context = nil, ignoreErrors = false, playerInitiated = true,
  }
end

-- A mock api with an account and the journal booking command. `world.balance` is the local balance;
-- the build sent by the replay charges `world.charge` and the booking adds its amount.
local function money_api(world, opts)
  opts = opts or {}
  local api = mock.new({ strict_tf3_userdata = true })
  api.type.ComponentType.ACCOUNT = 99
  local get = api.engine.getComponent
  api.engine.getComponent = function(e, ct)
    if ct == 99 then return { balance = world.balance } end
    return get(e, ct)
  end
  api.type.Vec3f = { new = function(x, y, z) return { x = x, y = y, z = z } end }
  if not opts.no_journal then
    api.type.JournalEntry = { new = function() return { amount = 0, category = { type = 0 } } end }
    api.type.enum = api.type.enum or {}
    api.type.enum.JournalEntryType = { CONSTRUCTION = 7 }
    api.cmd.makeJournalBookAssetCmd = function(player, entry, pos)
      return { __cmd = "JournalBookAsset", player = player, entry = entry, pos = pos }
    end
  end
  local send = api.cmd.sendCommand
  api.cmd.sendCommand = function(cmd, cb)
    send(cmd, cb)
    if type(cmd) == "table" and cmd.__cmd == "JournalBookAsset" then
      world.booked[#world.booked + 1] = cmd
      world.balance = world.balance + cmd.entry.amount
      if world.scope_depth == 0 then world.outside_scope = world.outside_scope + 1 end
      if cb then cb({}, true) end
    elseif cb then
      world.balance = world.balance - world.charge
      local costs = world.charge
      if opts.no_engine_cost then costs = nil end
      cb({ resultProposalData = { costs = costs } }, world.success ~= false)
    end
  end
  return api
end

local function new_world(charge)
  return { balance = 1000000, charge = charge, booked = {}, scope_depth = 0, outside_scope = 0 }
end

local function scope_of(world)
  return function(fn)
    world.scope_depth = world.scope_depth + 1
    local ok = pcall(fn)
    world.scope_depth = world.scope_depth - 1
    return ok
  end
end

local function encode_with(costs)
  local sender = mock.new({ strict_tf3_userdata = true })
  return codec.encode(52, road_data(), { api = sender, build_wire = build_wire.new(),
    money = money.describe(costs, "create") })
end

local function find(lines, needle)
  for _, l in ipairs(lines) do if l:find(needle, 1, true) then return l end end
  return nil
end

return function(t)
  local test, eq, truthy = t.test, t.eq, t.truthy

  test("money: costs_of, describe and validate keep only finite, bounded costs", function()
    eq(money.costs_of({ costs = 1234.5 }), 1234.5)
    eq(money.costs_of({ costs = 0 / 0 }), nil)
    eq(money.costs_of({ costs = 1e20 }), nil)
    eq(money.costs_of(nil), nil)
    local bad = setmetatable({}, { __index = function() error("no member costs") end })
    eq(money.costs_of(bad), nil, "a failing read is no cost, not an exception")
    eq(money.describe(nil, "x"), nil)
    eq(money.describe(5, "a_very_long_source_tag").src, "a_very_long_sour")
    truthy(money.validate({ costs = 10, src = "create" }))
    eq((money.validate({ costs = "10" })), nil)
    eq((money.validate({ costs = 1 / 0 })), nil)
    eq((money.validate({ costs = 1, src = 5 })), nil)
    eq((money.validate(7)), nil)
  end)

  test("money: local cost prefers the engine's figure; correction is local minus host, ignoring rounding", function()
    local c, src = money.local_costs(300, 1000, 500)
    eq(c, 300); eq(src, "engine")
    c, src = money.local_costs(nil, 1000, 600)
    eq(c, 400); eq(src, "balance")
    eq((money.local_costs(nil, nil, 600)), nil)
    eq(money.correction(100, 250), 150)
    eq(money.correction(250, 100), -150)
    eq(money.correction(100, 100.4), nil)
    eq(money.correction(nil, 100), nil)
  end)

  test("money: tree mode carries mf3money and decode returns it; a payload without it decodes as before", function()
    local bytes, info = encode_with(-12500)
    truthy(bytes, info)
    eq(info.money, "-12500")
    local d, err = codec.decode(bytes, { build_wire = build_wire.new() })
    truthy(d, err)
    eq(d.money.costs, -12500)
    eq(d.money.src, "create")
    local plain = codec.encode(52, road_data(), { build_wire = build_wire.new() })
    local d2 = codec.decode(plain, { build_wire = build_wire.new() })
    eq(d2.money, nil)
  end)

  test("money: an invalid mf3money is not carried on the sender and fails the decode on the receiver", function()
    local sender = mock.new({ strict_tf3_userdata = true })
    local bytes, info = codec.encode(52, road_data(), { api = sender, build_wire = build_wire.new(),
      money = { costs = "lots" } })
    truthy(bytes, info)
    truthy(tostring(info.money):find("invalid", 1, true))
    local d = codec.decode(bytes, { build_wire = build_wire.new() })
    eq(d.money, nil)
    local m, merr = money.validate({ costs = 0 / 0 })
    eq(m, nil); truthy(merr)
  end)

  test("money: a replay that charged more than the builder books the difference inside the replay scope", function()
    -- builder's game was refunded (cost 1000), this game charged 4000: 3000 is booked back
    local world = new_world(4000)
    local api = money_api(world)
    local diags = {}
    local bytes = encode_with(1000)
    local ok, why = codec.replay(api, bytes, { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    truthy(ok, why)
    eq(#world.booked, 1)
    eq(world.booked[1].entry.amount, 3000)
    eq(world.booked[1].entry.category.type, 7, "booked as a construction entry")
    eq(world.outside_scope, 0, "the booking is sent inside a replay scope")
    eq(world.balance, 1000000 - 1000, "the balance ends where the builder's did")
    local line = find(diags, "MF3BRIDGE prop result")
    truthy(line, "result line")
    truthy(line:find("balance=1000000>996000", 1, true), line)
    truthy(line:find("costs=4000", 1, true), line)
    truthy(line:find("host_costs=1000", 1, true), line)
    truthy(line:find("correction=3000", 1, true), line)
    truthy(line:find("book=sent", 1, true), line)
    truthy(find(diags, "MF3BRIDGE money book done ok=true amount=3000"))
    truthy(find(diags, "MF3BRIDGE money book sent=true"))
  end)

  test("money: booking is off unless build_costs is on; equal costs book nothing", function()
    local world = new_world(4000)
    local api = money_api(world)
    local diags = {}
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(),
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    eq(#world.booked, 0)
    truthy(find(diags, "book=off"))
    local w2 = new_world(1000)
    local api2 = money_api(w2)
    local d2 = {}
    codec.replay(api2, encode_with(1000), { api = api2, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(w2), diag = function(m) d2[#d2 + 1] = m end })
    eq(#w2.booked, 0)
    truthy(find(d2, "book=equal"))
  end)

  test("money: the balance difference is the local cost when the engine reports none", function()
    local world = new_world(2500)
    local api = money_api(world, { no_engine_cost = true })
    local diags = {}
    codec.replay(api, encode_with(500), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    eq(world.booked[1].entry.amount, 2000)
    truthy(find(diags, "local_costs=2500:balance"))
  end)

  test("money: no carried cost, no scope or no booking command is reported, never raised", function()
    local world = new_world(4000)
    local api = money_api(world)
    local diags = {}
    local plain = codec.encode(52, road_data(), { build_wire = build_wire.new() })
    codec.replay(api, plain, { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    truthy(find(diags, "book=no_cost_carried"))
    diags = {}
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(), build_costs = true,
      diag = function(m) diags[#diags + 1] = m end })
    truthy(find(diags, "book=no_scope"))
    eq(#world.booked, 0)
    local w3 = new_world(4000)
    local api3 = money_api(w3, { no_journal = true })
    diags = {}
    codec.replay(api3, encode_with(1000), { api = api3, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(w3), diag = function(m) diags[#diags + 1] = m end })
    truthy(find(diags, "book=failed"))
    truthy(find(diags, "why=journal_book_asset:no_makeJournalBookAssetCmd"))
  end)

  test("money: a refused replay books nothing", function()
    local world = new_world(4000)
    world.success = false
    local api = money_api(world)
    local diags = {}
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    eq(#world.booked, 0)
    truthy(find(diags, "book=no_build"))
  end)

  test("money: inventory lists what the game offers for booking", function()
    local api = money_api(new_world(0))
    local line = money.inventory(api)
    truthy(line:find("makeJournalBookAssetCmd", 1, true), line)
    truthy(line:find("JournalEntry", 1, true), line)
    truthy(#line <= 190)
  end)
end
