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
    api.type.JournalEntry = { new = function() return { amount = 0, time = 0, category = { type = 0 } } end }
    if opts.mpfever_form then
      api.type.JournalEntry.Type = { CONSTRUCTION = 3, OTHER = 9 }
      api.type.JournalEntry.Construction = { STREET = 11, TRACK = 12 }
    end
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
      if opts.engine_costs ~= nil then costs = opts.engine_costs end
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
    local seen = find(diags, "MF3BRIDGE build wire money: ")
    truthy(seen and seen:find("host_costs=1000 src=create", 1, true) and seen:find("mf3money", 1, true), seen)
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

  test("money: a builder refunded for a demolition (negative cost) gets the replay's full charge credited", function()
    -- the builder's engine refunded 800 (costs = -800); this game charged the full 200: book +1000
    local world = new_world(200)
    local api = money_api(world)
    local diags = {}
    codec.replay(api, encode_with(-800), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    eq(#world.booked, 1)
    eq(world.booked[1].entry.amount, 1000, "a credit: the amount is positive")
    eq(world.balance, 1000000 + 800, "the balance ends where the builder's did")
    local line = find(diags, "MF3BRIDGE prop result")
    truthy(line:find("host_costs=-800", 1, true), line)
    truthy(line:find("correction=1000", 1, true), line)
  end)

  test("money: a replay that charged less than the builder debits the difference", function()
    local world = new_world(1000)
    local api = money_api(world)
    codec.replay(api, encode_with(4000), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function() end })
    eq(#world.booked, 1)
    eq(world.booked[1].entry.amount, -3000, "a debit: the amount is negative")
    eq(world.balance, 1000000 - 4000)
  end)

  test("money: the difference is rounded to a whole unit; a rounded difference below MIN_CORRECTION is rounding", function()
    eq(money.correction(1000, 1000 + money.MIN_CORRECTION), money.MIN_CORRECTION)
    eq(money.correction(1000, 1000 - money.MIN_CORRECTION), -money.MIN_CORRECTION)
    eq(money.correction(1000, 1000.4), nil)
    eq(money.correction(1000, 1000.6), 1)
    eq(money.correction(100, 250.7), 151)
    eq(money.correction(250.7, 100), -151)
    eq(money.correction(-0.5, -0.25), nil)
    local world = new_world(1001)
    local api = money_api(world)
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function() end })
    eq(#world.booked, 1)
    eq(world.booked[1].entry.amount, 1)
  end)

  test("money: costs keep their exact value through encode and decode, bounds included", function()
    for _, c in ipairs({ 0, 1234567.25, -0.5, -98765.125, money.MAX_ABS, -money.MAX_ABS }) do
      local bytes, info = encode_with(c)
      truthy(bytes, info)
      local d, err = codec.decode(bytes, { build_wire = build_wire.new() })
      truthy(d, err)
      eq(d.money.costs, c, "costs " .. tostring(c))
    end
    local _, info = encode_with(money.MAX_ABS * 10)
    eq(info.money, "-", "a cost out of range is not carried")
  end)

  test("money: builds of one session carry their own cost each", function()
    local sender, receiver = build_wire.new(), build_wire.new()
    local api = mock.new({ strict_tf3_userdata = true })
    local costs = { 5000, -1200, 5000, 0.75 }
    for _, c in ipairs(costs) do
      local bytes, info = codec.encode(52, road_data(), { api = api, build_wire = sender,
        money = money.describe(c, "create") })
      truthy(bytes, info)
      local d, err = codec.decode(bytes, { build_wire = receiver })
      truthy(d, err)
      eq(d.money.costs, c)
      eq(d.money.src, "create")
    end
  end)

  test("money: the booking carries its amount and the position of the build's first node", function()
    local world = new_world(4000)
    local api = money_api(world)
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function() end })
    local b = world.booked[1]
    truthy(b, "booked")
    eq(b.player, api.engine.util.getPlayer())
    truthy(b.pos, "a position")
    eq(b.pos.x, 0.0)
    eq(b.pos.z, 30.5)
  end)

  test("money: book refuses bad amounts and a missing player, and retries without a callback", function()
    local world = new_world(0)
    local api = money_api(world)
    eq(select(2, money.book(api, 0 / 0)), "bad_amount")
    eq(select(2, money.book(api, 1 / 0)), "bad_amount")
    eq(select(2, money.book(api, money.MAX_ABS * 2)), "bad_amount")
    local saved = api.engine.util.getPlayer
    api.engine.util.getPlayer = nil
    eq(select(2, money.book(api, 10)), "no_player")
    api.engine.util.getPlayer = saved
    local sent = {}
    api.cmd.sendCommand = function(cmd, cb)
      if cb ~= nil then error("callbacks are not allowed in this state") end
      sent[#sent + 1] = cmd
    end
    local ok, via = money.book(api, -250, { position = { x = 1, y = 2, z = 3 } })
    eq(ok, true)
    eq(via, "journal_book_asset")
    eq(#sent, 1)
    eq(sent[1].entry.amount, -250)
    eq(sent[1].pos.y, 2)
    api.cmd.sendCommand = function() error("engine said no") end
    local ok2, why2 = money.book(api, 5)
    eq(ok2, nil)
    truthy(tostring(why2):find("journal_book_asset:send_", 1, true), why2)
  end)

  test("money: a replay on a game where building is free books nothing (D-126)", function()
    -- the engine prices the build at 4000, the balance does not move (a no-costs mod)
    local world = new_world(0)
    local api = money_api(world, { engine_costs = 4000 })
    local diags = {}
    codec.replay(api, encode_with(-800), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    eq(#world.booked, 0)
    eq(world.balance, 1000000)
    truthy(find(diags, "book=free_build"))
    eq(money.free_build(4000, "engine", 10, 10), true)
    eq(money.free_build(4000, "engine", 10, 6), false)
    eq(money.free_build(0, "engine", 10, 10), false, "a build that costs nothing is not a sign")
    eq(money.free_build(4000, "balance", 10, 10), false)
    eq(money.free_build(4000, "engine", nil, 10), false, "without a reading before, nothing is assumed")
  end)

  test("money: kind_of names the journal construction category of a build", function()
    local function v(p) return { proposal = p } end
    eq(money.kind_of(v({ streetProposal = { edgesToAdd = { { type = 0 } } } })), "STREET")
    eq(money.kind_of(v({ streetProposal = { edgesToAdd = { { type = 0 }, { type = 1 } } } })), "TRACK")
    eq(money.kind_of(v({ constructionsToAdd = { { fileName = "station/rail/small.con" } },
      streetProposal = { edgesToAdd = { { type = 1 } } } })), "STATION")
    eq(money.kind_of(v({ constructionsToAdd = { { fileName = "depot/train_depot.con" } } })), "DEPOT")
    eq(money.kind_of(v({ constructionsToAdd = { { fileName = "asset/warehouse_small.con" } } })), "WAREHOUSE")
    eq(money.kind_of(v({ constructionsToAdd = { { fileName = "asset/tree_group.con" } } })), "OTHER")
    eq(money.kind_of(v({ constructionsToAdd = { { fileName = "building/era_a/res_1.con" } },
      streetProposal = { edgesToAdd = { { type = 0 } } } })), "STREET", "a town building is not the build's own")
    eq(money.kind_of(v({ streetProposal = { edgeObjectsToAdd = { { model = "station/street/small_stops/bus.con" } } } })),
      "STATION")
    eq(money.kind_of(v({ streetProposal = { edgeObjectsToAdd = { { model = "railroad/signal.mdl" } } } })), "SIGNAL")
    eq(money.kind_of(v({ streetProposal = { edgesToRemove = { 7 } } })), "BULLDOZER")
    eq(money.kind_of(v({ constructionsToRemove = { 9 } })), "BULLDOZER")
    eq(money.kind_of(v({})), nil)
    eq(money.kind_of(nil), nil)
  end)

  test("money: the booking uses MPFever's journal form: construction category of the build's kind, time -1", function()
    local world = new_world(4000)
    local api = money_api(world, { mpfever_form = true })
    local diags = {}
    codec.replay(api, encode_with(1000), { api = api, build_wire = build_wire.new(), build_costs = true,
      with_scope = scope_of(world), diag = function(m) diags[#diags + 1] = m end })
    local e = world.booked[1].entry
    eq(e.amount, 3000)
    eq(e.time, -1)
    eq(e.category.type, 3, "JournalEntry.Type.CONSTRUCTION")
    eq(e.category.construction, 11, "JournalEntry.Construction.STREET")
    local line = find(diags, "MF3BRIDGE money book sent=true")
    truthy(line:find("kind=STREET", 1, true), line)
    truthy(line:find("cat=construction:STREET", 1, true), line)
    -- a kind the game does not name falls back to OTHER
    local api2 = money_api(new_world(0), { mpfever_form = true })
    api2.type.JournalEntry.Construction = {}
    local ok, via, cat = money.book(api2, 5, { kind = "STREET" })
    eq(ok, true); eq(via, "journal_book_asset"); eq(cat, "other")
  end)

  test("money: inventory lists what the game offers for booking", function()
    local api = money_api(new_world(0))
    local line = money.inventory(api)
    truthy(line:find("makeJournalBookAssetCmd", 1, true), line)
    truthy(line:find("JournalEntry", 1, true), line)
    truthy(#line <= 190)
  end)
end
