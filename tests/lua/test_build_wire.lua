-- Tree mode of type 52 (D-113): generic tree serialization with a session dictionary, reflective
-- dump with a per-class field cache, and the codec / capture integration. Mocks only (no game).
local tree = require("mf3_codec.tree")
local reflect = require("mf3_codec.reflect")
local build_wire = require("mf3_codec.build_wire")
local codec = require("mf3_codec.codec")
local capture = require("mf3_bridge.content.mf3_build_capture")
local mock = require("mock_api")

-- A native-like object: metatable with __members, strict __index (reading anything that is not a
-- member or that is listed in `bad` raises, like a LuaBridge class would), read counter per name.
local function native_obj(fields, opts)
  opts = opts or {}
  local names = {}
  for k in pairs(fields) do names[#names + 1] = k end
  for k in pairs(opts.methods or {}) do names[#names + 1] = k end
  for k in pairs(opts.bad or {}) do names[#names + 1] = k end
  table.sort(names)
  local reads = opts.reads or {}
  local mt = opts.mt or {}
  mt.__members = mt.__members or names
  mt.__index = function(_, k)
    reads[k] = (reads[k] or 0) + 1
    if opts.bad and opts.bad[k] then error("cannot read " .. tostring(k)) end
    if opts.methods and opts.methods[k] then return opts.methods[k] end
    if fields[k] == nil and not opts.lenient and not (opts.known_nil and opts.known_nil[k]) then
      error("no member " .. tostring(k))
    end
    return fields[k]
  end
  return setmetatable({}, mt)
end

local function native_list(items)
  return setmetatable({}, {
    __len = function() return #items end,
    __index = function(_, i)
      if type(i) ~= "number" or items[i] == nil then error("index " .. tostring(i)) end
      return items[i]
    end,
  })
end

-- Wraps plain tables into native-like objects (members, lists) recursively.
local function wrap(v)
  if type(v) ~= "table" then return v end
  local out = {}
  for k, x in pairs(v) do out[k] = wrap(x) end
  if #v > 0 then
    local l = {}
    for i = 1, #v do l[i] = out[i] end
    return native_list(l)
  end
  if next(out) == nil then return native_list({}) end
  return native_obj(out, { lenient = true })
end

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

return function(t)
  local test, eq = t.test, t.eq

  -- ---------------------------------------------------------------- tree

  test("tree: round trip of ints, negatives, doubles, -0, NaN, strings, arrays and maps", function()
    local v = {
      a = 1, b = -1, c = 2 ^ 40, d = -(2 ^ 40), e = 0.1, f = -0.0, g = 1e300, h = "text", i = "",
      j = true, k = false, l = { 1, 2.5, "x", { y = 1 } }, m = { [-5] = "neg", [7] = "pos", s = "str" },
      n = {}, o = 2 ^ 60, p = 1 / 0, q = -1 / 0,
    }
    local back, err = tree.roundtrip(v)
    t.truthy(back, err)
    local nan_tree, nerr = tree.roundtrip({ x = 0 / 0 })
    t.truthy(nan_tree, nerr)
    t.truthy(nan_tree.x ~= nan_tree.x, "NaN survives")
    t.deep_eq(back, v)
  end)

  test("tree: equal trees give equal bytes regardless of table construction order", function()
    local d1, d2 = tree.new_dict(), tree.new_dict()
    local a = { z = 1, a = 2, [3] = "x", [-1] = "y" }
    local b = {}
    b[-1], b[3], b.a, b.z = "y", "x", 2, 1
    local b1 = d1:encode(a)
    local b2 = d2:encode(b)
    eq(t.hex(b1), t.hex(b2))
  end)

  test("tree: strings are defined once, then sent as numbers (after commit)", function()
    local d, r = tree.new_dict(), tree.new_registry()
    local big = {}
    for i = 1, 50 do big[i] = { roadTemplate = "::/infrastructure/street/country/country_new_small.street_template", n = i } end
    local m1, i1 = d:encode(big)
    eq(r:decode(m1) ~= nil, true)
    eq(i1.defs, 3, "key roadTemplate, key n and the template string are defined")
    d:commit(i1.pending)
    local m2, i2 = d:encode(big)
    eq(i2.defs, 0)
    t.truthy(#m2 < #m1 - 70, "second message does not repeat the strings")
    local back = r:decode(m2)
    t.deep_eq(back, big)
  end)

  test("tree: a message that was never committed does not make the sender assume it was delivered", function()
    local d = tree.new_dict()
    local _, preview = d:encode({ name = "only_in_preview" })
    -- the preview is dropped (never committed); the receiver never saw it
    local real, info = d:encode({ name = "only_in_preview" })
    eq(info.defs, 2, "key and value defined again")
    local fresh = tree.new_registry()
    local back, err = fresh:decode(real)
    t.truthy(back, err)
    eq(back.name, "only_in_preview")
    t.truthy(preview ~= nil)
  end)

  test("tree: unknown id, non-canonical key order, bad counts, trailing bytes, truncation are errors", function()
    local d = tree.new_dict()
    local m, info = d:encode({ a = 1, b = 2 })
    d:commit(info.pending)
    local m2 = d:encode({ a = 1, b = 2 }) -- no definitions
    local r = tree.new_registry()
    local v, err = r:decode(m2)
    t.is_nil_err(v, err, "unknown dictionary id")
    t.is_nil_err(tree.new_registry():decode(m .. "\0"), "x", nil)
    local back, e3 = tree.new_registry():decode(m .. "\0")
    t.is_nil_err(back, e3, "trailing")
    for cut = 0, #m - 1 do
      local bad, e = tree.new_registry():decode(m:sub(1, cut))
      eq(bad, nil, "cut " .. cut)
      t.truthy(e ~= nil)
    end
    -- hand made: map with keys out of order: ndefs=0, map(2): int 5, int 3 (non-canonical)
    local bad_order = "\0" .. "\7\2" .. "\3\10" .. "\3\1" .. "\3\6" .. "\3\1"
    local x, e4 = tree.new_registry():decode(bad_order)
    t.is_nil_err(x, e4, "canonical")
    -- huge array count against a short buffer must not allocate
    local huge = "\0" .. "\6" .. string.char(255, 255, 255, 255, 15)
    local y, e5 = tree.new_registry():decode(huge)
    t.is_nil_err(y, e5, "exceeds")
  end)

  test("tree: decoder never raises on random garbage", function()
    local seed = 12345
    local function rnd(n)
      seed = (seed * 1103515245 + 12345) % 2147483648
      return seed % n
    end
    for _ = 1, 400 do
      local len = rnd(40)
      local parts = {}
      for i = 1, len do parts[i] = string.char(rnd(256)) end
      local ok = pcall(function() return tree.new_registry():decode(table.concat(parts)) end)
      t.truthy(ok, "decode raised")
    end
  end)

  test("tree: limits (depth, unsupported values) fail with an error, not an exception", function()
    local deep = {}
    local cur = deep
    for _ = 1, 40 do cur.x = {}; cur = cur.x end
    local bytes, err = tree.new_dict():encode(deep)
    t.is_nil_err(bytes, err, "nesting")
    local b2, e2 = tree.new_dict():encode({ f = function() end })
    t.is_nil_err(b2, e2, "unsupported")
    local b3, e3 = tree.new_dict():encode({ [1.5] = 1 })
    t.is_nil_err(b3, e3, "unsupported key")
  end)

  -- ------------------------------------------------------------- reflect

  test("reflect: reads every data member, skips methods, and learns a class once", function()
    local reads = {}
    local mt = {}
    local function make(i)
      return native_obj({ entity = -i, name = "n" .. i, extra_field = i * 2 },
        { methods = { clone = function() end }, reads = reads, mt = mt })
    end
    local rf = reflect.new()
    local d1 = rf.dump(make(1))
    t.deep_eq(d1, { entity = -1, name = "n1", extra_field = 2 })
    eq(reads.clone, 1, "method probed once")
    local before = reads.entity
    local d2 = rf.dump(make(2))
    t.deep_eq(d2, { entity = -2, name = "n2", extra_field = 4 })
    eq(reads.clone, 1, "method not read again")
    eq(reads.entity, before + 1)
    eq(rf.stats.classes_learned, 1)
    eq(rf.stats.cache_hits, 1)
  end)

  test("reflect: a member that fails to read is remembered and never read again for the class", function()
    local reads = {}
    local mt = {}
    local rf = reflect.new()
    for i = 1, 3 do
      local o = native_obj({ a = i }, { bad = { broken = true }, reads = reads, mt = mt })
      t.deep_eq(rf.dump(o), { a = i })
    end
    eq(reads.broken, 1, "only the first object paid for the failing read")
    eq(rf.stats.failed_reads, 1)
  end)

  test("reflect: lists, 16 element matrices, maps without key indexing, nested structs", function()
    local rf = reflect.new()
    local list = native_list({ 10, 20, 30 })
    t.deep_eq(rf.dump(list), { 10, 20, 30 })
    local matrix_items = {}
    for i = 1, 16 do matrix_items[i] = i end
    local matrix = setmetatable({}, { __index = function(_, i) if matrix_items[i] then return matrix_items[i] end error("idx") end })
    local dm = rf.dump(matrix)
    eq(#dm, 16)
    -- a native map: pairs works, indexing by key must never be used
    local backing = { [101] = 201, [102] = 202 }
    local map = setmetatable({}, {
      __pairs = function() return next, backing, nil end,
      __index = function() error("map indexed by key") end,
      __len = function() error("no length") end,
    })
    local ok_pairs = pcall(pairs, map)
    t.truthy(ok_pairs)
    local dmap = rf.dump(map)
    t.deep_eq(dmap, { [101] = 201, [102] = 202 })
    local nested = native_obj({ pos = native_obj({ x = 1.5, y = 2.5, z = 3.5 }), items = native_list({ native_obj({ id = 1 }), native_obj({ id = 2 }) }) })
    t.deep_eq(rf.dump(nested), { pos = { x = 1.5, y = 2.5, z = 3.5 }, items = { { id = 1 }, { id = 2 } } })
  end)

  test("reflect: members served by the object itself (obj.__members through __index), as in build 40444", function()
    local fields = { entity = -4, name = "x" }
    local obj = setmetatable({}, {
      __index = function(_, k)
        if k == "__members" then return { "entity", "name", "clone" } end
        if k == "clone" then return function() end end
        if fields[k] ~= nil then return fields[k] end
        error("no member " .. tostring(k))
      end,
    })
    local rf = reflect.new()
    t.deep_eq(rf.dump(obj), { entity = -4, name = "x" })
    local lines = rf.describe()
    t.truthy(lines[1]:find("via=obj.index", 1, true), lines[1])
  end)

  test("reflect: a class without any member list becomes opaque, is logged with its metatable keys and does not abort the dump", function()
    local events = {}
    local rf = reflect.new({ on_event = function(m) events[#events + 1] = m end })
    local bad = setmetatable({}, {
      __index = function() error("no") end, __newindex = function() end, __tostring = function() return "u" end,
      __len = function() error("no len") end, __pairs = function() error("table expected, got userdata") end,
    })
    local d, err = rf.dump({ a = bad, b = 1 })
    t.truthy(d, err)
    t.deep_eq(d, { b = 1 })
    eq(rf.stats.opaque, 1)
    local saw_keys = false
    for _, m in ipairs(events) do
      if m:find("reflect: class ", 1, true) and m:find("path=$.a", 1, true) and m:find("mt{", 1, true) and
         m:find("__index", 1, true) and m:find("probe[", 1, true) then saw_keys = true end
    end
    t.truthy(saw_keys, "metatable keys logged at first sight")
    -- the same class again: no second diagnostic, still opaque
    local d2 = rf.dump({ a = bad })
    t.deep_eq(d2, {})
  end)

  test("reflect: vectors are read by type name without touching their member list", function()
    local reads = {}
    local mt
    mt = {
      __tostring = function() return "Vec3f: 0x1" end,
      __index = function(_, k)
        reads[#reads + 1] = k
        if k == "x" then return 1 elseif k == "y" then return 2 elseif k == "z" then return 3 end
        error("no member " .. tostring(k))
      end,
    }
    local v = setmetatable({}, mt)
    local rf = reflect.new()
    local d, err = rf.dump({ p = v })
    t.truthy(d, err)
    t.deep_eq(d, { p = { x = 1, y = 2, z = 3 } })
    t.deep_eq(reads, { "x", "y", "z" })
    eq(rf.stats.failed_reads, 0)
  end)

  test("reflect: every class is reported at first sight, before the dump can fail later", function()
    local events = {}
    local rf = reflect.new({ on_event = function(m) events[#events + 1] = m end })
    local good = setmetatable({}, {
      __index = function(_, k)
        if k == "__members" then return { "a" } end
        if k == "a" then return 1 end
      end,
    })
    local toobig = {}
    local cur = toobig
    for _ = 1, 40 do cur.n = {}; cur = cur.n end -- deeper than the limit: the dump fails
    local d, err = rf.dump({ good, toobig })
    t.truthy(d == nil and err ~= nil)
    local first
    for _, m in ipairs(events) do
      if m:find("reflect: class 1 ", 1, true) then first = m end
    end
    t.truthy(first and first:find("via=obj.index", 1, true) and first:find("{a}", 1, true), tostring(first))
  end)

  test("reflect: opaque objects, deep nesting and oversized dumps are reported, never raised", function()
    local rf = reflect.new()
    local opaque = setmetatable({}, { __index = function() error("opaque") end, __len = function() error("opaque") end,
      __pairs = function() error("opaque") end })
    local d, err = rf.dump({ a = opaque, b = 1 })
    t.truthy(d ~= nil or err ~= nil)
    local cyc = {}
    cyc.self = cyc
    local d2, e2 = rf.dump(cyc)
    t.is_nil_err(d2, e2, "nesting")
    local small = reflect.new()
    local saved = reflect.LIMITS.max_nodes
    reflect.LIMITS.max_nodes = 5
    local d3, e3 = small.dump({ 1, 2, 3, 4, 5, 6, 7, 8 })
    reflect.LIMITS.max_nodes = saved
    t.is_nil_err(d3, e3, "too large")
  end)

  -- ----------------------------------------------------------- build_wire

  test("build_wire: values equal the schema path for the road sample (plain tables)", function()
    local data = road_data()
    local schema_bytes, serr = codec.encode(52, data)
    t.truthy(schema_bytes, serr)
    local expect = codec.decode(schema_bytes)
    local enc, dec = build_wire.new(), build_wire.new()
    local bytes, info = codec.encode(52, data, { build_wire = enc })
    t.truthy(bytes, info)
    eq(bytes:sub(4, 7), "MF3T")
    local d, derr = codec.decode(bytes, { build_wire = dec })
    t.truthy(d, derr)
    eq(d.id, 52)
    t.deep_eq(d.values, expect.values)
  end)

  test("build_wire: native-like proposal objects give the same payload as plain tables", function()
    local data = road_data()
    local plain_bytes = codec.encode(52, data, { build_wire = build_wire.new() })
    local native_data = { proposal = wrap(data.proposal), context = nil, ignoreErrors = false, playerInitiated = true }
    local nat_bytes, err = codec.encode(52, native_data, { build_wire = build_wire.new() })
    t.truthy(nat_bytes, err)
    eq(t.hex(nat_bytes), t.hex(plain_bytes))
  end)

  test("build_wire: dictionary makes the second payload smaller; commit is what the receiver relies on", function()
    local enc, dec = build_wire.new(), build_wire.new()
    local data = road_data()
    local m1, i1 = enc:encode(data)
    t.truthy(m1, i1)
    local d1, e1 = dec:decode(m1)
    t.truthy(d1, e1)
    enc:commit(i1)
    local m2, i2 = enc:encode(data)
    t.truthy(#m2 < #m1)
    eq(i2.defs, 0)
    local d2, e2 = dec:decode(m2)
    t.truthy(d2, e2)
    t.deep_eq(d2.values, d1.values)
    -- a receiver that restarted lost its registry: unknown id, an error and not a wrong build
    local fresh = build_wire.new()
    local d3, e3 = fresh:decode(m2)
    t.is_nil_err(d3, e3, "unknown dictionary id")
  end)

  test("build_wire: a second encode of the same class of objects needs no new member probing", function()
    local reads = {}
    local classes = { proposal = {}, street = {}, node = {}, comp = {}, pos = {} }
    local sess = build_wire.new()
    local function proposal_obj()
      local pos = native_obj({ x = 1, y = 2, z = 3 }, { reads = reads, mt = classes.pos })
      local comp = native_obj({ position = pos }, { reads = reads, mt = classes.comp })
      local node = native_obj({ entity = -1, comp = comp }, { reads = reads, mt = classes.node })
      local street = native_obj({ nodesToAdd = native_list({ node }), edgesToAdd = native_list({}),
        edgeObjectsToAdd = native_list({}), nodeConfigsToAdd = native_list({}) },
        { reads = reads, mt = classes.street })
      return native_obj({ constructionsToAdd = native_list({}), constructionsToRemove = native_list({}),
        old2new = native_list({}), streetProposal = street }, { reads = reads, mt = classes.proposal })
    end
    local d = function() return { proposal = proposal_obj(), context = nil, ignoreErrors = false, playerInitiated = true } end
    local b1, e1 = sess:encode(d())
    t.truthy(b1, e1)
    local probes = sess.reflector.stats.probe_reads
    t.truthy(probes > 0)
    local b2, e2 = sess:encode(d())
    t.truthy(b2, e2)
    eq(sess.reflector.stats.probe_reads, probes, "no probing on the second object of the same classes")
    t.truthy(sess.reflector.stats.cache_hits > 0)
  end)

  test("build_wire: validation errors on the sender side keep the encode failure contract", function()
    local sess = build_wire.new()
    local data = road_data()
    data.ignoreErrors = "no"
    local b, err = codec.encode(52, data, { build_wire = sess })
    t.is_nil_err(b, err, "ignoreErrors")
    eq(sess.stats.encode_failed, 1)
  end)

  test("build_wire: replay of a tree-mode payload on the mock api", function()
    local api = mock.new({ strict_tf3_userdata = true })
    local data = road_data()
    local bytes, info = codec.encode(52, data, { api = api, build_wire = build_wire.new() })
    t.truthy(bytes, info)
    local diags = {}
    local ok, why = codec.replay(api, bytes, { api = api, build_wire = build_wire.new(),
      diag = function(m) diags[#diags + 1] = m end })
    t.truthy(ok, why)
    local saw = false
    for _, m in ipairs(diags) do if m:find("build wire replay", 1, true) then saw = true end end
    t.truthy(saw, "replay logs the size and cost of a tree-mode build")
  end)

  test("build_wire: a replay whose removal is not in this world is refused before the factory (D-156)", function()
    -- regression of the 2026-12-13 large-save run: the host replayed a join's track edit whose removal named an entity
    -- that is not a segment there, and the engine asserted in PostRemoveComponent instead of failing the command
    local api = mock.new({ strict_tf3_userdata = true })
    local data = road_data()
    data.proposal.proposal.removedSegments = { { entity = 7777 } }
    local bytes, info = codec.encode(52, data, { api = api, build_wire = build_wire.new() })
    t.truthy(bytes, info)
    api.type.ComponentType.BASE_EDGE = 3
    api.engine.entityExists = function(e) return e == 7777 end
    local diags = {}
    local ok, why = codec.replay(api, bytes, { api = api, build_wire = build_wire.new(),
      diag = function(m) diags[#diags + 1] = m end })
    eq(ok, nil)
    t.truthy(tostring(why):find(codec.REFS_GUARD .. ": refs guard: refused", 1, true), tostring(why))
    t.truthy(tostring(why):find("rmEdge absent 7777", 1, true), tostring(why))
    eq(#api.made, 0, "the factory is not called")
    eq(#api.sent, 0, "nothing reaches the engine")
    local saw = false
    for _, m in ipairs(diags) do if m:find("MF3BRIDGE refs guard", 1, true) then saw = true end end
    t.truthy(saw, "the refusal is logged")
    -- the same payload where 7777 is a segment of this world is replayed
    local api2 = mock.new({ strict_tf3_userdata = true })
    api2.type.ComponentType.BASE_EDGE = 3
    api2.engine.entityExists = function(e) return e == 7777 end
    local get = api2.engine.getComponent
    api2.engine.getComponent = function(e, ct)
      if e == 7777 and ct == 3 then return { node0 = 1, node1 = 2 } end
      return get(e, ct)
    end
    local ok2, why2 = codec.replay(api2, bytes, { api = api2, build_wire = build_wire.new() })
    t.truthy(ok2, why2)
    eq(#api2.sent, 1)
  end)

  test("build_wire: schema payloads still decode with the tree mode available", function()
    local bytes = codec.encode(52, road_data())
    local d, err = codec.decode(bytes, { build_wire = build_wire.new() })
    t.truthy(d, err)
    eq(d.tree, nil)
  end)

  -- -------------------------------------------------------------- capture

  test("capture: tree mode follows the bridge switch; previews are not committed, Apply commits and logs", function()
    local staged_bytes, committed_before = {}, nil
    local diags = {}
    local enabled = true
    local session = build_wire.new()
    local cap = capture.new({
      codec = codec,
      native = {
        stage_preview = function(_, bytes) staged_bytes[#staged_bytes + 1] = bytes; return true end,
        stage_cmd = function(_, bytes) staged_bytes[#staged_bytes + 1] = bytes; return true end,
        clear_stage = function() return true end,
        build_wire_enabled = function() return enabled end,
      },
      build_wire_session = function() return session end,
      clock = function() return 1.0 end,
      diag = function(line) diags[#diags + 1] = line end,
      log = function() end,
    })
    local prop = wrap(road_data().proposal)
    for _ = 1, 3 do
      eq(cap.handle_event("streetBuilder", "builder.proposalCreate", { prop, {} }), true)
    end
    eq(#staged_bytes, 3)
    eq(staged_bytes[1]:sub(4, 7), "MF3T")
    eq(session.dict:commit({}), 0)
    committed_before = session.stats.committed
    eq(committed_before, 0, "previews commit nothing")
    -- the receiver gets the first message that was really executed: it carries all definitions
    local receiver = build_wire.new()
    local ok_apply, why = cap.handle_event("streetBuilder", "builder.proposalApply", { prop, {}, {} })
    eq(ok_apply, true)
    eq(why, "applied")
    t.truthy(session.stats.committed > 0, "Apply commits the strings of the executed build")
    local d1, e1 = receiver:decode(staged_bytes[3])
    t.truthy(d1, e1)
    local saw = false
    for _, m in ipairs(diags) do
      if m:find("build wire apply: via=create", 1, true) and m:find("bytes=", 1, true) and m:find("reflect_ms=", 1, true) then saw = true end
    end
    t.truthy(saw, "size and timing of every build are logged")
    local saw_class = false
    for _, m in ipairs(diags) do
      if m:find("build wire class ", 1, true) then saw_class = true end
    end
    t.truthy(saw_class, "learned classes are logged (probe of what the game reports)")
    -- next build: committed strings are not repeated
    eq(cap.handle_event("streetBuilder", "builder.proposalCreate", { prop, {} }), true)
    t.truthy(#staged_bytes[4] < #staged_bytes[3])
    local d2, e2 = receiver:decode(staged_bytes[4])
    t.truthy(d2, e2)
  end)

  test("capture: tree mode carries the builder's cost of the event and the apply line names it (D-123)", function()
    local staged, diags = {}, {}
    local session = build_wire.new()
    local cap = capture.new({
      codec = codec,
      native = {
        stage_preview = function(_, bytes) staged[#staged + 1] = bytes; return true end,
        stage_cmd = function(_, bytes) staged[#staged + 1] = bytes; return true end,
        clear_stage = function() return true end,
        build_wire_enabled = function() return true end,
      },
      build_wire_session = function() return session end,
      clock = function() return 1.0 end,
      diag = function(line) diags[#diags + 1] = line end,
      log = function() end,
    })
    local prop = wrap(road_data().proposal)
    eq(cap.handle_event("streetBuilder", "builder.proposalCreate", { prop, { costs = 23456 } }), true)
    eq(cap.handle_event("streetBuilder", "builder.proposalApply", { prop, { costs = 23456 }, {} }), true)
    local receiver = build_wire.new()
    local d, err = receiver:decode(staged[1])
    t.truthy(d, err)
    eq(d.money.costs, 23456)
    eq(d.money.src, "create")
    local line
    for _, m in ipairs(diags) do if m:find("MF3BRIDGE build apply id=", 1, true) then line = m end end
    t.truthy(line, "apply line")
    t.truthy(line:find("costs=23456", 1, true), line)
    t.truthy(line:find("sent_costs=23456", 1, true), line)
    -- no cost in the event data: nothing is carried and the apply line says so
    eq(cap.handle_event("streetBuilder", "builder.proposalCreate", { prop, {} }), true)
    eq(cap.handle_event("streetBuilder", "builder.proposalApply", { prop, {}, {} }), true)
    local d2, err2 = receiver:decode(staged[2])
    t.truthy(d2, err2)
    eq(d2.money, nil)
    for _, m in ipairs(diags) do if m:find("MF3BRIDGE build apply id=", 1, true) then line = m end end
    t.truthy(line:find("sent_costs=- ", 1, true), line)
  end)

  test("capture: the mode is logged at the first builder event and a failed dump still reports classes and summary", function()
    local diags = {}
    local session = build_wire.new({ on_event = function(m) diags[#diags + 1] = m end })
    local cap = capture.new({
      codec = codec,
      native = {
        stage_preview = function() return true end,
        clear_stage = function() return true end,
        build_wire_enabled = function() return true end,
      },
      build_wire_session = function() return session end,
      clock = function() return 1.0 end,
      diag = function(line) diags[#diags + 1] = line end,
      log = function() end,
    })
    cap.handle_event("streetBuilder", "builder.proposalCreate", { {}, {} }) -- empty proposal, never encoded
    local on = false
    for _, m in ipairs(diags) do if m:find("tree mode on", 1, true) then on = true end end
    t.truthy(on, "switch read at the first builder event")
    local data = road_data().proposal
    local toobig = {}
    local cur = toobig
    for _ = 1, 40 do cur.n = {}; cur = cur.n end
    data.deep = toobig
    cap.handle_event("streetBuilder", "builder.proposalCreate", { wrap(data), {} })
    local saw_summary, saw_class = false, false
    for _, m in ipairs(diags) do
      if m:find("build wire failure summary", 1, true) then saw_summary = true end
      if m:find("build wire class (after failure)", 1, true) then saw_class = true end
    end
    t.truthy(saw_summary and saw_class, "failure keeps the diagnostics")
  end)

  test("build_wire: a construction keeps its frozenNodes and segmentsBefore through the tree and the rebuild", function()
    local api = mock.new({ strict_tf3_proposals = true })
    local data = {
      proposal = {
        toAdd = { { fileName = "station/rail/small.con", params = { seed = 1 }, transf = {
          1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 50, 60, 0, 1 }, playerEntity = 16693, name = "Small",
          frozenNodes = { 2, 3 }, segmentsBefore = 4 } },
        toRemove = {},
        proposal = {
          addedNodes = { { entity = -1, comp = { position = { x = 50, y = 60, z = 0 } } } },
          addedSegments = {}, removedNodes = {}, removedSegments = {}, edgeObjectsToAdd = {}, edgeObjectsToRemove = {},
          nodeConfigsToAdd = {}, nodeConfigsToRemove = {}, frozenNodes = { 0, 1 },
        },
      },
      context = nil, ignoreErrors = false, playerInitiated = true,
    }
    local sender = build_wire.new()
    local bytes, info = sender:encode(data, {})
    t.truthy(bytes, info)
    local ok, err = codec.replay(api, bytes, { tick = 5, build_wire = build_wire.new() })
    t.truthy(ok, err)
    local ce = api.made[1].args[1].constructionsToAdd[1]
    t.deep_eq(ce.frozenNodes, { 2, 3 })
    eq(ce.segmentsBefore, 4)
  end)

  test("capture: without the bridge switch the schema format is used", function()
    local got
    local cap = capture.new({
      codec = codec,
      native = {
        stage_preview = function(_, bytes) got = bytes; return true end,
        clear_stage = function() return true end,
        build_wire_enabled = function() return false end,
      },
      build_wire_session = function() return build_wire.new() end,
      clock = function() return 1.0 end,
      log = function() end,
    })
    eq(cap.handle_event("streetBuilder", "builder.proposalCreate", { road_data().proposal, {} }), true)
    t.truthy(got ~= nil and got:sub(4, 7) ~= "MF3T")
  end)
end
