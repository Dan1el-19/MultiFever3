-- mf3_replay: polls queued remote ApiCmd jobs from mf3_bridge and replays them
-- via mod/mf3_codec.replay (Lua 5.2). Clean-room, zero global variables (AGENTS.md §2.6).
--
-- Engine updateScript ("sim") runs while unpaused and executes api.cmd.sendCommand
-- synchronously bypassing CommandList::Add.
-- GUI guiUpdateScript ("gui") only receives jobs while the session is paused (enforced
-- by LuaBridge::poll_replay) and wraps codec.replay in begin_replay_scope()/end_replay_scope()
-- so CommandGate lets replayed commands pass through CommandList::Add.

local M = {}

local pcall = pcall
local tostring = tostring
local type = type

function M.new(deps)
  if type(deps) ~= "table" or not deps.wire or not deps.schema or not deps.codec or not deps.native then
    return nil, "missing_deps"
  end

  local wire = deps.wire
  local schema = deps.schema
  local codec = deps.codec
  local native = deps.native
  local log_fn = deps.log or function() end
  local max_per_pump = deps.max_per_pump or 64

  local self = {
    selftest_ok = nil,
    connected = false,
    disabled_reason = nil,
    replayed_ok = 0,
    replayed_fail = 0,
  }

  local function ensure_ready()
    if self.disabled_reason ~= nil then
      return false
    end
    if self.selftest_ok == nil then
      local ok, err = wire.selftest()
      if not ok then
        self.selftest_ok = false
        self.disabled_reason = "wire_selftest:" .. tostring(err)
        log_fn("MF3BRIDGE FAIL-CLOSED " .. self.disabled_reason)
        return false
      end
      self.selftest_ok = true
    end
    if not self.connected then
      local fp = schema.fingerprint()
      local fp_str = type(fp) == "number" and string.format("%08x", fp) or tostring(fp)
      local info, err = native.ping(schema.CODEC_VERSION, fp_str)
      if not info then
        if err ~= "bridge_absent" then
          self.disabled_reason = "ping:" .. tostring(err)
          log_fn("MF3BRIDGE FAIL-CLOSED " .. self.disabled_reason)
        end
        return false
      end
      self.connected = true
      log_fn("MF3BRIDGE connected proto=" .. tostring(info.protocol))
    end
    return true
  end

  function self.pump(api, role)
    if api == nil then
      return 0, "missing_api"
    end
    if role ~= "sim" and role ~= "gui" then
      return 0, "bad_role"
    end
    if not ensure_ready() then
      return 0, self.disabled_reason
    end

    local processed = 0
    for _ = 1, max_per_pump do
      local job, perr = native.poll_replay(role)
      if perr ~= nil then
        return processed, perr
      end
      if job == nil then
        break
      end

      local scope_entered = false
      local ok_replay = false
      local detail = nil

      if role == "gui" then
        local ok_scope, serr = native.begin_replay_scope()
        if not ok_scope then
          detail = "replay_scope:" .. tostring(serr)
        else
          scope_entered = true
        end
      end

      if detail == nil then
        local call_ok, res_or_err, replay_err = pcall(codec.replay, api, job.data, { api = api })
        if not call_ok then
          detail = "exception:" .. tostring(res_or_err)
        elseif not res_or_err then
          detail = tostring(replay_err or "replay_failed")
        else
          ok_replay = true
        end
      end

      if scope_entered then
        pcall(native.end_replay_scope)
      end

      if ok_replay then
        self.replayed_ok = self.replayed_ok + 1
      else
        self.replayed_fail = self.replayed_fail + 1
        log_fn("MF3BRIDGE replay failed job=" .. tostring(job.job_id) ..
          " type=" .. tostring(job.type_id) .. " err=" .. tostring(detail))
      end

      pcall(native.ack_replay, job.job_id, ok_replay, detail)
      processed = processed + 1
    end
    return processed, nil
  end

  return self, nil
end

return M
