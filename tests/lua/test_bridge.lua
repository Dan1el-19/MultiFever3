-- End-to-end Lua 5.2 tests for mod/mf3_bridge (mf3_native + mf3_ui_wrap + mf3_replay + mf3_codec).
local wire = require("mf3_codec.wire")
local schema = require("mf3_codec.schema")
local codec = require("mf3_codec.codec")
local samples = require("samples")
local mock = require("mock_api")

-- Load mod/mf3_bridge/content/*.lua cleanly without modifying global package.path.
local here = (arg and arg[0] or "tests/lua/run.lua"):match("^(.*)[/\\]run%.lua$") or "tests/lua"
local bridge_dir = here .. "/../../mod/mf3_bridge/content/"
local mf3_native = assert(loadfile(bridge_dir .. "mf3_native.lua"))()
local mf3_ui_wrap = assert(loadfile(bridge_dir .. "mf3_ui_wrap.lua"))()
local mf3_replay = assert(loadfile(bridge_dir .. "mf3_replay.lua"))()

-- Turns api.cmd, sendCommand and every make*Cmd into callable tables (like TF3 build 40444 [GRA]).
local function make_callable_table(fn)
  return setmetatable({}, {
    __call = function(_, ...) return fn(...) end,
    __metatable = false,
  })
end

local function make_tf3_like_api(opts)
  local api = mock.new(opts)
  local orig_cmd = api.cmd
  local storage = {}
  for k, v in pairs(orig_cmd) do
    if type(v) == "function" then
      storage[k] = make_callable_table(v)
    else
      storage[k] = v
    end
  end
  -- Reject new keys on api.cmd, allow overwriting existing keys (docs/spike_40444.md §4 [GRA]).
  api.cmd = setmetatable({}, {
    __index = storage,
    __newindex = function(_, k, v)
      if storage[k] == nil then
        error("api.cmd rejects new field: " .. tostring(k))
      end
      storage[k] = v
    end,
    __metatable = false,
  })
  return api
end

-- In-memory C++ LuaBridge + LuaIpcDispatcher simulator for Lua-to-Lua round-trip tests.
local function make_fake_bridge()
  local state = {
    paused = false,
    staged = nil,
    staged_history = {},
    queue = {},
    in_flight = {},
    acks = {},
    next_job_id = 1,
    replay_scope_depth = 0,
    max_replay_scope_seen = 0,
    schema_fp = nil,
    codec_err = nil,
  }

  local function transport(raw)
    if type(raw) ~= "string" then return nil end
    local len_s, rest = raw:match("^__MF3_IPC_v1__:(%d+):(.*)$")
    if not len_s or tonumber(len_s) ~= #rest then
      return "ERR:frame:bad"
    end
    local body = rest

    local ver, fp = body:match("^cmd%.ping:(%d+):([0-9a-fA-F]+)$")
    if ver then
      if state.codec_err then return state.codec_err end
      if tonumber(ver) ~= schema.CODEC_VERSION then return "ERR:codec_version" end
      if state.schema_fp and state.schema_fp ~= fp then return "ERR:schema_mismatch" end
      state.schema_fp = fp
      return "OK:bridge_v1:" .. (state.paused and "1" or "0")
    end

    local tid, hex = body:match("^cmd%.stage:(%d+):([0-9a-fA-F]+)$")
    if tid then
      local bytes, err = mf3_native.hex_decode(hex)
      if not bytes then return "ERR:hex:" .. tostring(err) end
      state.staged = { type_id = tonumber(tid), bytes = bytes }
      state.staged_history[#state.staged_history + 1] = state.staged
      return "OK"
    end

    if body == "cmd.clear" then
      state.staged = nil
      return "OK"
    end

    if body == "cmd.world_exit" then
      state.world_exit_count = (state.world_exit_count or 0) + 1
      return "OK"
    end

    local role = body:match("^cmd%.poll:([a-z]+)$")
    if role then
      if role == "gui" and not state.paused then
        return "NONE"
      end
      if #state.queue == 0 then
        return "NONE"
      end
      local job = table.remove(state.queue, 1)
      state.in_flight[job.job_id] = job
      return "JOB:" .. job.job_id .. ":" .. job.tick .. ":" .. job.client_id .. ":" ..
        job.client_seq .. ":" .. job.company_id .. ":" .. job.type_id .. ":" ..
        mf3_native.hex_encode(job.bytes)
    end

    local jid, st = body:match("^cmd%.ack:(%d+):(.+)$")
    if jid then
      local id = tonumber(jid)
      if not state.in_flight[id] then return "ERR:not_found" end
      state.in_flight[id] = nil
      state.acks[#state.acks + 1] = { job_id = id, status = st }
      return "OK"
    end

    if body == "cmd.replay_scope:begin" then
      state.replay_scope_depth = state.replay_scope_depth + 1
      if state.replay_scope_depth > state.max_replay_scope_seen then
        state.max_replay_scope_seen = state.replay_scope_depth
      end
      return "OK"
    end

    if body == "cmd.replay_scope:end" then
      if state.replay_scope_depth == 0 then return "ERR:unbalanced" end
      state.replay_scope_depth = state.replay_scope_depth - 1
      return "OK"
    end

    if body == "cmd.replay_scope:reset" then
      local cleared = state.replay_scope_depth
      state.replay_scope_depth = 0
      return "OK:" .. tostring(cleared)
    end

    if body == "cmd.status" then
      return "OK:pending=" .. #state.queue .. ":paused=" .. (state.paused and "1" or "0")
    end

    return "ERR:unknown_cmd"
  end

  local function enqueue(type_id, bytes)
    local id = state.next_job_id
    state.next_job_id = id + 1
    state.queue[#state.queue + 1] = {
      job_id = id,
      tick = 10 + id,
      client_id = 0,
      client_seq = id,
      company_id = 1,
      type_id = type_id,
      bytes = bytes,
    }
    return id
  end

  return state, transport, enqueue
end

return function(t)
  local test, eq = t.test, t.eq

  test("mf3_native hex round-trip and malformed hex rejection", function()
    local raw = "\0\1\10\255ab"
    local h = mf3_native.hex_encode(raw)
    eq(h, "00010aff6162")
    local back, err = mf3_native.hex_decode(h)
    eq(err, nil)
    eq(back, raw)
    local bad1, e1 = mf3_native.hex_decode("abc")
    eq(bad1, nil)
    t.truthy(e1)
    local bad2, e2 = mf3_native.hex_decode("zzzz")
    eq(bad2, nil)
    t.truthy(e2)
  end)

  test("mf3_native.refuse_state parses cmd.refuse and rejects malformed replies", function()
    local function client_for(reply)
      local seen = {}
      local c = mf3_native.with_transport(function(raw)
        seen[#seen + 1] = raw
        return reply
      end)
      return c, seen
    end
    local c1, seen = client_for("OK:1:intercept")
    local st, err = c1.refuse_state()
    eq(err, nil)
    eq(st.enabled, true)
    eq(st.session, "intercept")
    eq(seen[1], "__MF3_IPC_v1__:10:cmd.refuse")
    local st0 = client_for("OK:0:inactive").refuse_state()
    eq(st0.enabled, false)
    eq(st0.session, "inactive")
    eq(client_for("OK:1:resync").refuse_state().session, "resync")
    for _, bad in ipairs({ "ERR:unknown_cmd", "OK:2:resync", "OK:1:", "OK:1:re sync", "garbage" }) do
      local r, e = client_for(bad).refuse_state()
      eq(r, nil, bad)
      t.truthy(e, bad)
    end
    local r, e = mf3_native.with_transport(function() return nil end).refuse_state()
    eq(r, nil)
    eq(e, "bridge_absent")
  end)

  test("mf3_native auto_* client talks to the automation mailbox and rejects malformed replies", function()
    local function client_for(reply)
      local seen = {}
      local c = mf3_native.with_transport(function(raw)
        seen[#seen + 1] = raw
        return reply
      end)
      return c, seen
    end
    local c1, seen = client_for("OK:1")
    eq(c1.auto_enabled(), true)
    eq(seen[1], "__MF3_IPC_v1__:16:cmd.auto_enabled")
    eq(client_for("OK:0").auto_enabled(), false)
    local bad, berr = client_for("ERR:unknown_cmd").auto_enabled()
    eq(bad, nil)
    eq(berr, "ERR:unknown_cmd")
    eq(client_for("EMPTY").auto_take_job(), "")
    eq(client_for("JOB:j1_1 caps").auto_take_job(), "j1_1 caps")
    local nj, nerr = client_for("garbage").auto_take_job()
    eq(nj, nil)
    eq(nerr, "garbage")
    local c2, seen2 = client_for("OK")
    eq(c2.auto_put_result("id=j1 op=caps status=ok\nnote=x"), true)
    eq(seen2[1]:match("cmd%.auto_put_res:(.*)$"), "id=j1 op=caps status=ok note=x", "control characters are blanked")
    local ok, err = client_for("ERR:off_or_full").auto_put_result("x")
    eq(ok, false)
    eq(err, "ERR:off_or_full")
    local absent, aerr = mf3_native.with_transport(function() return nil end).auto_take_job()
    eq(absent, nil)
    eq(aerr, "bridge_absent")
  end)

  test("mf3_native auto state slots: set, get, empty and malformed replies (D-133)", function()
    local function client_for(reply)
      local seen = {}
      local c = mf3_native.with_transport(function(raw)
        seen[#seen + 1] = raw
        return reply
      end)
      return c, seen
    end
    local c1, seen = client_for("OK")
    eq(c1.auto_set_state("plan", "R1|road\nx"), true)
    eq(seen[1]:match("cmd%.auto_set:(.*)$"), "plan:R1|road x", "control characters are blanked")
    local ok, err = client_for("ERR:off_or_full").auto_set_state("plan", "x")
    eq(ok, false)
    eq(err, "ERR:off_or_full")
    local c2, seen2 = client_for("STATE:R1|road|1,2,3")
    eq(c2.auto_get_state("plan"), "R1|road|1,2,3")
    eq(seen2[1]:match("cmd%.auto_get:(.*)$"), "plan")
    eq(client_for("EMPTY").auto_get_state("plan"), "")
    local bad, berr = client_for("garbage").auto_get_state("plan")
    eq(bad, nil)
    eq(berr, "garbage")
    local absent, aerr = mf3_native.with_transport(function() return nil end).auto_get_state("plan")
    eq(absent, nil)
    eq(aerr, "bridge_absent")
  end)

  test("mf3_ui_wrap encodes EntitySetName called with two arguments (forceSameEntity optional)", function()
    local sender_api = make_tf3_like_api()
    local bridge_state, transport = make_fake_bridge()
    local native = mf3_native.with_transport(transport)
    local stats, werr = mf3_ui_wrap.install(sender_api, {
      codec = codec,
      schema = schema,
      native = native,
    })
    eq(werr, nil)
    t.truthy(stats ~= nil)
    local before = #bridge_state.staged_history
    sender_api.cmd.sendCommand(sender_api.cmd.makeEntitySetNameCmd(5, "ab"))
    eq(#bridge_state.staged_history, before + 1)
    eq(bridge_state.staged_history[#bridge_state.staged_history].type_id, 10)
  end)

  test("mf3_ui_wrap wraps TF3 callable-table api.cmd and stages golden commands", function()
    local sender_api = make_tf3_like_api()
    local receiver_api = make_tf3_like_api()
    local bridge_state, transport, enqueue = make_fake_bridge()
    local native = mf3_native.with_transport(transport)

    -- Verify callable tables really have type == "table" (not "function").
    eq(type(sender_api.cmd.sendCommand), "table")
    eq(type(sender_api.cmd.makeEntitySetNameCmd), "table")

    local stats, werr = mf3_ui_wrap.install(sender_api, {
      codec = codec,
      schema = schema,
      native = native,
    })
    eq(werr, nil)
    t.truthy(stats.wrapped_makers >= 40)
    -- Installing a second time is idempotent.
    local stats2, werr2 = mf3_ui_wrap.install(sender_api, {
      codec = codec,
      schema = schema,
      native = native,
    })
    eq(werr2, nil)
    eq(stats2, stats)

    -- Capture staged payload during sendCommand (simulating synchronous CommandList::Add).
    local captured = {}
    local orig_sent = sender_api.sent
    local function send_and_transfer(cmd_obj)
      -- Hook into stage_history: sendCommand stages before orig_send and clears after.
      local before = #bridge_state.staged_history
      sender_api.cmd.sendCommand(cmd_obj)
      eq(bridge_state.staged, nil) -- always cleared after sendCommand!
      if #bridge_state.staged_history > before then
        local last = bridge_state.staged_history[#bridge_state.staged_history]
        captured[#captured + 1] = last
        enqueue(last.type_id, last.bytes)
      end
    end

    -- 1. EntitySetName (10)
    send_and_transfer(sender_api.cmd.makeEntitySetNameCmd(5, "ab", true))
    -- 2. LineCreate (24) — exercises f.sub (name, color, playerOwned.player) + structs/flags!
    local color = sender_api.type.Vec3f.new(0.25, 0.5, 0.75)
    local line = sender_api.type.Line.new()
    line.stops = {}
    line.vehicleInfo = sender_api.type.LineVehicleInfo.new()
    line.vehicleInfo.transportModes = { [sender_api.type.enum.TransportMode.BUS] = true }
    line.customFilters = false
    line.reservationPriority = 1.0
    send_and_transfer(sender_api.cmd.makeLineCreateCmd("Line 1", color, 1, line))
    -- 3. VehicleSetLine (47)
    send_and_transfer(sender_api.cmd.makeVehicleSetLineCmd(101, 202, 1))
    -- 4. VehicleSell (45)
    send_and_transfer(sender_api.cmd.makeVehicleSellCmd({ 301, 302 }))
    -- 5. VehicleReplace (43) — factory takes (vehicleEntity, config), schema adds applyPurchaseCost
    local cfg = sender_api.type.TransportVehicleConfig.new()
    cfg.vehicles = {}
    cfg.vehicleGroups = {}
    cfg.muFileNames = {}
    send_and_transfer(sender_api.cmd.makeVehicleReplaceCmd(401, cfg))
    -- 6. ScriptingSendEvent (27) non-UI event IS staged; "mf3_ui" IS skipped (D-44), and so are
    -- the game's notification events, which run locally on each instance (D-167).
    send_and_transfer(sender_api.cmd.makeScriptingSendEventCmd("mod.script", "other", "ev", { x = 1 }))
    send_and_transfer(sender_api.cmd.makeScriptingSendEventCmd("mod.script", "mf3_ui", "click", {}))
    send_and_transfer(sender_api.cmd.makeScriptingSendEventCmd("", "Notifications", "add", {}))
    -- 7. GameSetSpeed (17) is NOT staged (stays on SIM_CONTROL_REQ).
    send_and_transfer(sender_api.cmd.makeGameSetSpeedCmd(2))

    eq(#orig_sent, 9)
    eq(#captured, 6)
    eq(t.hex(captured[1].bytes), "040A000500000002000000616201")
    eq(stats.staged, 6)
    eq(stats.skipped, 2) -- mf3_ui, Notifications

    -- Replay all 6 captured commands on receiver_api in "sim" role!
    local replayer, rerr = mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = native,
    })
    eq(rerr, nil)
    local n, perr = replayer.pump(receiver_api, "sim")
    eq(perr, nil)
    eq(n, 6)
    eq(replayer.replayed_ok, 6)
    eq(replayer.replayed_fail, 0)
    eq(#receiver_api.sent, 6)
    eq(receiver_api.sent[1].__cmd, "EntitySetName")
    eq(receiver_api.sent[1].args[1], 5)
    eq(receiver_api.sent[1].args[2], "ab")
    eq(receiver_api.sent[1].args[3], true)
    eq(receiver_api.sent[2].__cmd, "LineCreate")
    eq(receiver_api.sent[2].args[1], "Line 1")
    eq(receiver_api.sent[2].args[3], 1)
    eq(receiver_api.sent[3].__cmd, "VehicleSetLine")
    eq(receiver_api.sent[4].__cmd, "VehicleSell")
    eq(receiver_api.sent[5].__cmd, "VehicleReplace")
    eq(receiver_api.sent[6].__cmd, "ScriptingSendEvent")
    eq(receiver_api.sent[6].args[1], "mod.script")
    eq(receiver_api.sent[6].args[2], "other")
    eq(#bridge_state.acks, 6)
    for i = 1, 6 do
      eq(bridge_state.acks[i].status, "ok")
    end
  end)

  test("mf3_replay uses ReplayScope in gui role while paused and does not re-stage wrapped cmd", function()
    local api = make_tf3_like_api()
    local bridge_state, transport, enqueue = make_fake_bridge()
    local native = mf3_native.with_transport(transport)

    local stats = assert(mf3_ui_wrap.install(api, { codec = codec, schema = schema, native = native }))
    local replayer = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec, native = native,
    }))

    local payload = assert(codec.encode(10, { entity = 9, name = "PausedRename", forceSameEntity = false }))
    enqueue(10, payload)

    -- Unpaused: gui pump gets 0 jobs.
    eq(replayer.pump(api, "gui"), 0)
    eq(#api.sent, 0)

    -- Paused: gui pump enters ReplayScope, replays command, exits ReplayScope, and ui_wrap does NOT re-stage!
    bridge_state.paused = true
    local n, perr = replayer.pump(api, "gui")
    eq(perr, nil)
    eq(n, 1)
    eq(bridge_state.max_replay_scope_seen, 1)
    eq(bridge_state.replay_scope_depth, 0)
    eq(native.in_replay_scope(), false)
    eq(stats.staged, 0)
    eq(#api.sent, 1)
    eq(api.sent[1].args[2], "PausedRename")
  end)

  test("mf3_replay stays dormant when bridge absent and fails closed on wire.selftest / ping error", function()
    local api = make_tf3_like_api()
    local dormant_native = mf3_native.with_transport(function() return nil end)
    local r1 = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec, native = dormant_native,
    }))
    local n1, e1 = r1.pump(api, "sim")
    eq(n1, 0)
    eq(e1, nil) -- dormant, not disabled

    -- wire.selftest failure => permanent fail-closed.
    local bad_wire = { selftest = function() return false, "bad_endian" end }
    local r2 = assert(mf3_replay.new({
      wire = bad_wire, schema = schema, codec = codec, native = dormant_native,
    }))
    local n2, e2 = r2.pump(api, "sim")
    eq(n2, 0)
    t.truthy(e2 and e2:find("wire_selftest", 1, true))

    -- schema mismatch from bridge => permanent fail-closed.
    local bridge_state, transport = make_fake_bridge()
    bridge_state.codec_err = "ERR:schema_mismatch"
    local r3 = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec, native = mf3_native.with_transport(transport),
    }))
    local n3, e3 = r3.pump(api, "sim")
    eq(n3, 0)
    t.truthy(e3 and e3:find("schema_mismatch", 1, true))
  end)

  test("round-trip through mf3_ui_wrap -> IPC -> mf3_replay for every supported api.cmd", function()
    local sender_api = make_tf3_like_api()
    local receiver_api = make_tf3_like_api()
    local bridge_state, transport, enqueue = make_fake_bridge()
    local native = mf3_native.with_transport(transport)
    local unpack = table.unpack or unpack

    assert(mf3_ui_wrap.install(sender_api, { codec = codec, schema = schema, native = native }))
    local replayer = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec, native = native,
    }))

    local rng = t.rng(20261202)
    local tested = 0
    for _, c in ipairs(schema.commands) do
      if not c.unsupported and not c.debug and c.id ~= 17 then
        local data = samples.make(t, rng, c)
        -- Avoid hitting the reserved "mf3_ui" skip filter for ScriptingSendEvent (27).
        if c.id == 27 and data.id == "mf3_ui" then data.id = "other" end
        local raw = assert(codec.encode(c.id, data))
        local decoded = assert(codec.decode(raw))
        local args = assert(codec.build_args(sender_api, decoded, { api = sender_api }))

        local before = #bridge_state.staged_history
        local cmd_obj = sender_api.cmd[c.maker](unpack(args, 1, args.n))
        sender_api.cmd.sendCommand(cmd_obj)
        eq(#bridge_state.staged_history, before + 1, c.name .. " was not staged")
        local staged = bridge_state.staged_history[#bridge_state.staged_history]
        eq(staged.type_id, c.id, c.name .. " type_id")
        -- VehicleReplace (43) defaults applyPurchaseCost=true from factory args.
        if c.id ~= 43 then
          eq(t.hex(staged.bytes), t.hex(raw), c.name .. " canonical bytes")
        end

        enqueue(staged.type_id, staged.bytes)
        local n, perr = replayer.pump(receiver_api, "sim")
        eq(perr, nil, c.name .. " replay err")
        eq(n, 1, c.name .. " replayed count")
        eq(receiver_api.sent[#receiver_api.sent].__cmd, c.name, c.name .. " receiver cmd")
        tested = tested + 1
      end
    end
    eq(tested, 45)
    eq(replayer.replayed_fail, 0)
  end)

  test("mf3_ui_wrap leaves a build that the capture prepared staged in its own form (D-134)", function()
    local unpack = table.unpack or unpack
    local spec
    for _, c in ipairs(schema.commands) do if c.id == 52 then spec = c end end
    assert(spec, "type 52 in the schema")
    local rng = t.rng(52052)
    for _, prepared in ipairs({ true, false }) do
      local sender_api = make_tf3_like_api()
      local bridge_state, transport = make_fake_bridge()
      local native = mf3_native.with_transport(transport)
      local capture = { has_prepared_stage = function() return prepared end }
      local stats = assert(mf3_ui_wrap.install(sender_api,
        { codec = codec, schema = schema, native = native, capture = capture }))
      local raw = assert(codec.encode(52, samples.make(t, rng, spec)))
      local args = assert(codec.build_args(sender_api, assert(codec.decode(raw)), { api = sender_api }))
      local before = #bridge_state.staged_history
      local cmd_obj = sender_api.cmd[spec.maker](unpack(args, 1, args.n))
      sender_api.cmd.sendCommand(cmd_obj)
      eq(#bridge_state.staged_history, before + (prepared and 0 or 1), "staged when prepared=" .. tostring(prepared))
      eq(stats.kept_prepared or 0, prepared and 1 or 0)
    end
  end)

  test("mf3_native exposes trigger_resync, resync_status, and force_desync over framed IPC", function()
    local replies = { "OK:queued", "OK:queued", "OK:state=running", "OK:armed" }
    local sent = {}
    local idx = 0
    local client = mf3_native.with_transport(function(raw)
      local len_s, body = raw:match("^__MF3_IPC_v1__:(%d+):(.*)$")
      assert(len_s and tonumber(len_s) == #body)
      sent[#sent + 1] = body
      idx = idx + 1
      return replies[idx]
    end)
    local ok1, r1 = client.trigger_resync()
    eq(ok1, true)
    eq(r1, "queued")
    local ok2, r2 = client.trigger_resync("console")
    eq(ok2, true)
    eq(r2, "queued")
    local st, serr = client.resync_status()
    eq(st, "state=running")
    eq(serr, nil)
    local fd, ferr = client.force_desync()
    eq(fd, true)
    eq(ferr, "armed")
    t.deep_eq(sent, { "resync.trigger", "resync.trigger:console", "resync.status", "resync.force_desync" })
  end)

  test("mf3_replay retries transient ack failures and drops terminal ERR:timed_out cleanly", function()
    local api = make_tf3_like_api()
    local bridge_state, base_transport, enqueue = make_fake_bridge()
    local fail_ack_once = true
    local force_timed_out = false
    local logs = {}

    local function transport(raw)
      if raw:find("cmd%.ack:", 1, false) then
        if fail_ack_once then
          fail_ack_once = false
          return nil -- transient bridge_absent / dropped ack
        end
        if force_timed_out then
          return "ERR:timed_out"
        end
      end
      return base_transport(raw)
    end

    local native = mf3_native.with_transport(transport)
    local replayer = assert(mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = native,
      log = function(msg) logs[#logs + 1] = msg end,
    }))

    local payload = assert(codec.encode(10, { entity = 7, name = "AckTest", forceSameEntity = true }))
    enqueue(10, payload)

    -- First pump replays job #1, ack fails transiently -> queued in pending_acks.
    local n1, e1 = replayer.pump(api, "sim")
    eq(e1, nil)
    eq(n1, 1)
    eq(replayer.pending_ack_count, 1)
    eq(#bridge_state.acks, 0)

    -- Second pump flushes pending_acks before polling -> job #1 ack delivered!
    local n2, e2 = replayer.pump(api, "sim")
    eq(e2, nil)
    eq(n2, 0)
    eq(replayer.pending_ack_count, 0)
    eq(replayer.acks_retried, 1)
    eq(#bridge_state.acks, 1)
    eq(bridge_state.acks[1].job_id, 1)
    eq(bridge_state.acks[1].status, "ok")

    -- Terminal ERR:timed_out is NOT retried forever and does not stall later jobs.
    force_timed_out = true
    enqueue(10, payload)
    local n3, e3 = replayer.pump(api, "sim")
    eq(e3, nil)
    eq(n3, 1)
    eq(replayer.pending_ack_count, 0)
    eq(replayer.acks_dropped, 1)
    t.truthy(#logs >= 2)
  end)

  test("mf3_replay closes ReplayScope fail-closed and logs when end_replay_scope returns error", function()
    local api = make_tf3_like_api()
    local bridge_state, base_transport, enqueue = make_fake_bridge()
    bridge_state.paused = true
    local logs = {}

    local function transport(raw)
      if raw:find("cmd.replay_scope:end", 1, true) then
        return "ERR:unbalanced"
      end
      return base_transport(raw)
    end

    local native = mf3_native.with_transport(transport)
    local ui_stats = assert(mf3_ui_wrap.install(api, { codec = codec, schema = schema, native = native }))
    local replayer = assert(mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = native,
      log = function(msg) logs[#logs + 1] = msg end,
    }))

    local payload = assert(codec.encode(10, { entity = 11, name = "ScopeErr", forceSameEntity = true }))
    enqueue(10, payload)
    enqueue(10, payload) -- second job must NOT run after fail-closed!

    local n, err = replayer.pump(api, "gui")
    eq(n, 1)
    t.truthy(err and err:find("end_replay_scope:", 1, true) and err:find("reset_ok", 1, true))
    eq(bridge_state.replay_scope_depth, 0)
    eq(native.in_replay_scope(), false)
    eq(replayer.replayed_fail, 1)
    eq(#bridge_state.queue, 1) -- second job untouched
    eq(#bridge_state.acks, 1)
    t.truthy(bridge_state.acks[1].status:find("err:", 1, true))

    local saw_fail_closed_log = false
    for _, line in ipairs(logs) do
      if line:find("FAIL-CLOSED", 1, true) and line:find("end_replay_scope", 1, true) then
        saw_fail_closed_log = true
      end
    end
    t.truthy(saw_fail_closed_log)

    -- Subsequent pump stays permanently disabled fail-closed.
    local n2, err2 = replayer.pump(api, "gui")
    eq(n2, 0)
    eq(err2, err)

    -- Local player command is still staged normally (NOT bypassed as replayed!).
    local cmd_obj = api.cmd.makeEntitySetNameCmd(12, "LocalPlayer", true)
    api.cmd.sendCommand(cmd_obj)
    eq(ui_stats.staged, 1)
  end)

  test("mf3_replay closes ReplayScope fail-closed when end_replay_scope throws an exception", function()
    local api = make_tf3_like_api()
    local bridge_state, base_transport, enqueue = make_fake_bridge()
    bridge_state.paused = true
    local logs = {}

    local native = mf3_native.with_transport(base_transport)
    native.end_replay_scope = function()
      error("simulated_end_scope_crash")
    end

    local replayer = assert(mf3_replay.new({
      wire = wire,
      schema = schema,
      codec = codec,
      native = native,
      log = function(msg) logs[#logs + 1] = msg end,
    }))

    local payload = assert(codec.encode(10, { entity = 15, name = "ScopeThrow", forceSameEntity = true }))
    enqueue(10, payload)

    local n, err = replayer.pump(api, "gui")
    eq(n, 1)
    t.truthy(err and err:find("simulated_end_scope_crash", 1, true) and err:find("reset_ok", 1, true))
    eq(bridge_state.replay_scope_depth, 0)
    eq(native.in_replay_scope(), false)
    eq(replayer.replayed_fail, 1)
  end)

  test("mf3_replay executes C++-encoded GameSetSpeed(4) payload on gui role under ReplayScope", function()
    local api = make_tf3_like_api()
    local bridge_state, transport, enqueue = make_fake_bridge()
    bridge_state.paused = true
    local native = mf3_native.with_transport(transport)
    local replayer = assert(mf3_replay.new({
      wire = wire, schema = schema, codec = codec, native = native,
    }))

    -- Exact payload from C++ mf3::core::encode_game_set_speed_cmd(4).
    local cpp_bytes = assert(mf3_native.hex_decode("0411000400000000000000"))
    enqueue(17, cpp_bytes)
    local n, err = replayer.pump(api, "gui")
    eq(err, nil)
    eq(n, 1)
    eq(#api.sent, 1)
    eq(api.sent[1].__cmd, "GameSetSpeed")
    eq(api.sent[1].args[1], 4)
    eq(bridge_state.acks[1].status, "ok")
    eq(bridge_state.replay_scope_depth, 0)
  end)

  test("mf3_native.notify_world_exit sends cmd.world_exit and handles absent IPC", function()
    local bridge_state, transport = make_fake_bridge()
    local native = mf3_native.with_transport(transport)
    local ok, err = native.notify_world_exit()
    eq(ok, true)
    eq(err, nil)
    eq(bridge_state.world_exit_count, 1)

    local offline = mf3_native.with_transport(function() return nil end)
    local ok2, err2 = offline.notify_world_exit()
    eq(ok2, false)
    eq(err2, "bridge_absent")
  end)

  test("mf3_ui_wrap reports refused and uncaptured sends in the bridge log (D-167)", function()
    local api = make_tf3_like_api()
    local bridge_state, transport = make_fake_bridge()
    local native = mf3_native.with_transport(transport)
    -- A factory taken before the wrapper is installed: its commands are not tagged.
    local early_maker = api.cmd.makeScriptingSendEventCmd
    local diag, stdout = {}, {}
    local stats, werr = mf3_ui_wrap.install(api, {
      codec = codec, schema = schema, native = native,
      log = function(line) stdout[#stdout + 1] = line end,
      diag = function(line) diag[#diag + 1] = line end,
    })
    eq(werr, nil)
    local function staged_count() return #bridge_state.staged_history end

    -- 1. A param the codec cannot carry (a function): encode error with the event's names, not staged.
    local before = staged_count()
    api.cmd.sendCommand(api.cmd.makeScriptingSendEventCmd("mod.script", "other", "ev", { f = function() end }))
    eq(staged_count(), before)
    eq(stats.encode_errors, 1)
    eq(#diag, 1)
    t.truthy(diag[1]:find("MF3BRIDGE encode error id=27", 1, true) ~= nil)
    t.truthy(diag[1]:find("event file=mod.script id=other name=ev param=table", 1, true) ~= nil)
    eq(#stdout, 0) -- refusals go to the bridge log, not only to stdout

    -- 2. Staged once; the same object sent again is not staged again and is counted.
    local ok_cmd = api.cmd.makeScriptingSendEventCmd("mod.script", "other", "ok", 1)
    api.cmd.sendCommand(ok_cmd)
    eq(staged_count(), before + 1)
    api.cmd.sendCommand(ok_cmd)
    eq(staged_count(), before + 1)
    eq(stats.resent, 1)
    t.truthy(diag[#diag]:find("already sent once id=27", 1, true) ~= nil)

    -- 3. Speed, mf3_ui events and replays are not reported.
    local n = #diag
    api.cmd.sendCommand(api.cmd.makeGameSetSpeedCmd(2))
    api.cmd.sendCommand(api.cmd.makeScriptingSendEventCmd("mod.script", "mf3_ui", "click", {}))
    eq(#diag, n)
    eq(stats.uncaptured, 0)

    -- 4. A command made by a factory the wrapper does not know: reported, rate limited.
    api.cmd.sendCommand(early_maker("mod.script", "other", "early", 1))
    eq(stats.uncaptured, 1)
    t.truthy(diag[#diag]:find("MF3BRIDGE send without capture obj=", 1, true) ~= nil)
    for _ = 1, 30 do api.cmd.sendCommand(early_maker("mod.script", "other", "early", 1)) end
    eq(stats.uncaptured, 31)
    eq(#diag, n + 20) -- the first 20 lines only, the next one at the 100th
    eq(staged_count(), before + 1)
    eq(#api.sent, 36) -- every command still reaches the game's sendCommand

    -- 5. Without diag the lines go to log (older callers).
    local api2 = make_tf3_like_api()
    local lines = {}
    local stats2 = mf3_ui_wrap.install(api2, {
      codec = codec, schema = schema, native = native,
      log = function(line) lines[#lines + 1] = line end,
    })
    api2.cmd.sendCommand(api2.cmd.makeScriptingSendEventCmd("f", "i", "n", { f = function() end }))
    eq(stats2.encode_errors, 1)
    eq(#lines, 1)
  end)

end

