-- mf3_native: Lua 5.2 client for mf3_bridge.dll's C++ <-> Lua IPC over hooked os.getenv.
-- Clean-room, zero global variables (AGENTS.md §2.6). Every function returns `(res, err)`
-- and never throws (ENTRY.md §5 pkt 2).

local M = {}

local IPC_PREFIX = "__MF3_IPC_v1__:"

local byte = string.byte
local char = string.char
local concat = table.concat
local sub = string.sub
local tostring = tostring
local tonumber = tonumber
local type = type
local pcall = pcall

local BYTE_TO_HEX = {}
local HEX_TO_NIBBLE = {}
do
  local digits = "0123456789abcdef"
  for i = 0, 255 do
    local hi = math.floor(i / 16) + 1
    local lo = (i % 16) + 1
    BYTE_TO_HEX[i] = sub(digits, hi, hi) .. sub(digits, lo, lo)
  end
  for i = 0, 9 do
    HEX_TO_NIBBLE[48 + i] = i
  end
  for i = 0, 5 do
    HEX_TO_NIBBLE[97 + i] = 10 + i
    HEX_TO_NIBBLE[65 + i] = 10 + i
  end
end

local function hex_encode(bytes)
  if type(bytes) ~= "string" then
    return ""
  end
  local n = #bytes
  local out = {}
  for i = 1, n do
    out[i] = BYTE_TO_HEX[byte(bytes, i)]
  end
  return concat(out)
end

local function hex_decode(hex)
  if type(hex) ~= "string" then
    return nil, "hex_not_string"
  end
  local n = #hex
  if n % 2 ~= 0 then
    return nil, "hex_odd_length"
  end
  local out = {}
  local k = 0
  for i = 1, n, 2 do
    local hi = HEX_TO_NIBBLE[byte(hex, i)]
    local lo = HEX_TO_NIBBLE[byte(hex, i + 1)]
    if hi == nil or lo == nil then
      return nil, "hex_bad_char"
    end
    k = k + 1
    out[k] = char(hi * 16 + lo)
  end
  return concat(out)
end

local function sanitize(detail)
  if detail == nil then
    return ""
  end
  local s = tostring(detail)
  s = s:gsub("[%c:]", "_")
  if #s > 160 then
    s = sub(s, 1, 160)
  end
  return s
end

local function frame_request(body)
  return IPC_PREFIX .. tostring(#body) .. ":" .. body
end

local function default_transport(raw)
  if type(os) == "table" and type(os.getenv) == "function" then
    return os.getenv(raw)
  end
  return nil
end

local function make_client(transport)
  local client = {}
  local replay_depth = 0

  client.hex_encode = hex_encode
  client.hex_decode = hex_decode

  local function send(body)
    local ok, reply = pcall(transport, frame_request(body))
    if not ok then
      return nil, "transport_error"
    end
    if type(reply) ~= "string" then
      return nil, "bridge_absent"
    end
    return reply, nil
  end

  function client.ping(codec_version, schema_fingerprint)
    if type(codec_version) ~= "number" or type(schema_fingerprint) ~= "string" then
      return nil, "bad_args"
    end
    local reply, err = send("cmd.ping:" .. tostring(codec_version) .. ":" .. schema_fingerprint)
    if not reply then
      return nil, err
    end
    local proto, paused_str = reply:match("^OK:([^:]+):([01])$")
    if not proto then
      return nil, reply
    end
    return { protocol = proto, paused = paused_str == "1" }, nil
  end

  function client.stage_cmd(type_id, payload)
    if type(type_id) ~= "number" or type(payload) ~= "string" then
      return false, "bad_args"
    end
    local reply, err = send("cmd.stage:" .. tostring(type_id) .. ":" .. hex_encode(payload))
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.stage_preview(type_id, payload)
    if type(type_id) ~= "number" or type(payload) ~= "string" then
      return false, "bad_args"
    end
    local reply, err = send("cmd.stage_preview:" .. tostring(type_id) .. ":" .. hex_encode(payload))
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.clear_stage()
    local reply, err = send("cmd.clear")
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.poll_replay(role)
    if role ~= "sim" and role ~= "gui" then
      return nil, "bad_role"
    end
    local reply, err = send("cmd.poll:" .. role)
    if not reply then
      return nil, err
    end
    if reply == "NONE" then
      return nil, nil
    end
    local jid, tick, cid, seq, comp, tid, hex_data =
      reply:match("^JOB:(%d+):(%d+):(%d+):(%d+):(%d+):(%d+):([0-9a-fA-F]*)$")
    if not jid then
      return nil, reply
    end
    local raw, derr = hex_decode(hex_data)
    if not raw then
      return nil, derr
    end
    return {
      job_id = tonumber(jid),
      tick = tonumber(tick),
      client_id = tonumber(cid),
      client_seq = tonumber(seq),
      acting_company_id = tonumber(comp),
      type_id = tonumber(tid),
      data = raw,
    }, nil
  end

  function client.ack_replay(job_id, ok, detail)
    if type(job_id) ~= "number" then
      return false, "bad_args"
    end
    local body
    if ok then
      body = "cmd.ack:" .. tostring(job_id) .. ":ok"
    else
      local clean = sanitize(detail)
      if #clean > 0 then
        body = "cmd.ack:" .. tostring(job_id) .. ":err:" .. clean
      else
        body = "cmd.ack:" .. tostring(job_id) .. ":err"
      end
    end
    local reply, err = send(body)
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.begin_replay_scope()
    local reply, err = send("cmd.replay_scope:begin")
    if not reply then
      return false, err
    end
    if reply == "OK" then
      replay_depth = replay_depth + 1
      return true, nil
    end
    return false, reply
  end

  function client.end_replay_scope()
    local reply, err = send("cmd.replay_scope:end")
    if not reply then
      return false, err
    end
    if reply == "OK" then
      if replay_depth > 0 then
        replay_depth = replay_depth - 1
      end
      return true, nil
    end
    return false, reply
  end

  function client.reset_replay_scope()
    -- Clear local Lua replay_depth fail-closed even if IPC fails, so mf3_ui_wrap never
    -- treats subsequent local player commands as replayed.
    replay_depth = 0
    local reply, err = send("cmd.replay_scope:reset")
    if not reply then
      return false, err
    end
    if reply:match("^OK:(%d+)$") then
      return true, nil
    end
    return false, reply
  end

  function client.in_replay_scope()
    return replay_depth > 0
  end

  function client.status()
    local reply, err = send("cmd.status")
    if not reply then
      return nil, err
    end
    local body = reply:match("^OK:(.+)$")
    if not body then
      return nil, reply
    end
    return body, nil
  end

  -- cmd.refuse -> OK:<0|1>:<inactive|intercept|resync>. Returns { enabled, session } or (nil, err).
  -- enabled = config `build_preview_refuse=1`; session = state of the sync gate in the bridge.
  function client.refuse_state()
    local reply, err = send("cmd.refuse")
    if not reply then
      return nil, err
    end
    local en, session = reply:match("^OK:([01]):(%a+)$")
    if not en then
      return nil, reply
    end
    return { enabled = en == "1", session = session }, nil
  end

  -- cmd.build_wire -> OK:<0|1>. Returns true/false (config `build_wire=1`, tree mode of type 52,
  -- D-113) or (nil, err) when the bridge does not answer or does not know the route.
  function client.build_wire_enabled()
    local reply, err = send("cmd.build_wire")
    if not reply then
      return nil, err
    end
    local en = reply:match("^OK:([01])$")
    if not en then
      return nil, reply
    end
    return en == "1", nil
  end

  -- cmd.build_costs -> OK:<0|1>. Returns true/false (config `build_costs=1`: a replaying game books the
  -- difference between the builder's cost and its own, D-123) or (nil, err) when the bridge does not answer
  -- or does not know the route (an older bridge: booking stays off).
  function client.build_costs_enabled()
    local reply, err = send("cmd.build_costs")
    if not reply then
      return nil, err
    end
    local en = reply:match("^OK:([01])$")
    if not en then
      return nil, reply
    end
    return en == "1", nil
  end

  -- cmd.build_native_forms -> OK:<0|1>. Returns true/false (config `build_native_forms=1`, D-166)
  -- or (nil, err) when the bridge does not answer or does not know the route.
  function client.build_native_forms_enabled()
    local reply, err = send("cmd.build_native_forms")
    if not reply then
      return nil, err
    end
    local en = reply:match("^OK:([01])$")
    if not en then
      return nil, reply
    end
    return en == "1", nil
  end

  -- Test automation mailbox (config `auto_jobs=1`, D-122). cmd.auto_enabled -> OK:<0|1>: true/false,
  -- or (nil, err) when the bridge does not answer or does not know the route.
  function client.auto_enabled()
    local reply, err = send("cmd.auto_enabled")
    if not reply then
      return nil, err
    end
    local en = reply:match("^OK:([01])$")
    if not en then
      return nil, reply
    end
    return en == "1", nil
  end

  -- cmd.auto_take_job -> the oldest job line the test driver queued, "" when there is none, or
  -- (nil, err).
  function client.auto_take_job()
    local reply, err = send("cmd.auto_take_job")
    if not reply then
      return nil, err
    end
    if reply == "EMPTY" then
      return "", nil
    end
    local text = reply:match("^JOB:(.*)$")
    if not text then
      return nil, reply
    end
    return text, nil
  end

  -- cmd.auto_put_res: one result line for the test driver (printable ASCII, cut by the bridge).
  function client.auto_put_result(text)
    local line = tostring(text == nil and "" or text):gsub("[%c]", " ")
    local reply, err = send("cmd.auto_put_res:" .. line)
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  -- cmd.auto_set:<slot>:<text>: a named text slot of the bridge that survives a reload of this Lua state
  -- (the agent's plan, D-133). An empty text clears the slot. Returns true or false, err.
  function client.auto_set_state(slot, text)
    local line = tostring(text == nil and "" or text):gsub("[%c]", " ")
    local reply, err = send("cmd.auto_set:" .. tostring(slot) .. ":" .. line)
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  -- cmd.auto_get:<slot> -> the text of the slot, "" when it is empty, or (nil, err).
  function client.auto_get_state(slot)
    local reply, err = send("cmd.auto_get:" .. tostring(slot))
    if not reply then
      return nil, err
    end
    if reply == "EMPTY" then
      return "", nil
    end
    local text = reply:match("^STATE:(.*)$")
    if not text then
      return nil, reply
    end
    return text, nil
  end

  -- Diagnostic line into the bridge log of this process (route "auto.log:", shared with the test
  -- driver). Fire and forget: returns true when the bridge accepted it, never throws.
  function client.log_line(text)
    local line = tostring(text == nil and "" or text):gsub("[%c]", " ")
    if #line > 400 then
      line = sub(line, 1, 400)
    end
    local reply, err = send("auto.log:" .. line)
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.trigger_resync(reason)
    local req = "resync.trigger"
    if type(reason) == "string" and reason ~= "" then
      req = "resync.trigger:" .. reason
    end
    local reply, err = send(req)
    if not reply then
      return false, err
    end
    if reply:sub(1, 3) == "OK:" then
      return true, reply:sub(4)
    end
    return false, reply
  end

  function client.resync_status()
    local reply, err = send("resync.status")
    if not reply then
      return nil, err
    end
    local body = reply:match("^OK:(.+)$")
    if not body then
      return nil, reply
    end
    return body, nil
  end

  function client.force_desync()
    local reply, err = send("resync.force_desync")
    if not reply then
      return false, err
    end
    if reply:sub(1, 3) == "OK:" then
      return true, reply:sub(4)
    end
    return false, reply
  end

  -- cmd.state_want -> "off" (world sums are not enabled), "none" or "want", epoch.
  -- The epoch must be echoed by state_report; a report for an older state is refused.
  function client.state_want()
    local reply, err = send("cmd.state_want")
    if not reply then
      return nil, err
    end
    if reply == "OFF" then
      return "off", nil
    end
    if reply == "NONE" then
      return "none", nil
    end
    local epoch = reply:match("^WANT:(%d+)$")
    if not epoch then
      return nil, reply
    end
    return "want", tonumber(epoch)
  end

  -- cmd.state_report: the digests of mf3_world_sums.collect (16 hex digits each, 0 = unread).
  function client.state_report(epoch, report)
    if type(epoch) ~= "number" or type(report) ~= "table" then
      return false, "bad_args"
    end
    local function lane(v)
      if type(v) == "string" and v:match("^%x%x%x%x%x%x%x%x%x%x%x%x%x%x%x%x$") then
        return v:lower()
      end
      return "0000000000000000"
    end
    local function count(v)
      if type(v) == "number" and v >= 0 and v < 4294967296 then
        return string.format("%d", v)
      end
      return "0"
    end
    local reply, err = send(string.format("cmd.state_report:%d:%s:%s:%s:%s:%s:%s", epoch,
      lane(report.money), lane(report.edges), lane(report.nodes),
      count(report.accounts), count(report.edge_count), count(report.node_count)))
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  function client.notify_world_exit()
    local reply, err = send("cmd.world_exit")
    if not reply then
      return false, err
    end
    if reply == "OK" then
      return true, nil
    end
    return false, reply
  end

  return client
end

M.with_transport = make_client
M.hex_encode = hex_encode
M.hex_decode = hex_decode

-- Default singleton bound to os.getenv for production `require("mf3_native")`.
local default_client = make_client(default_transport)
for k, v in pairs(default_client) do
  M[k] = v
end

return M
