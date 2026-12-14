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
local string_format = string.format
local table_remove = table.remove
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
  local max_pending_acks = deps.max_pending_acks or 64
  local max_ack_retries = deps.max_ack_retries or 3

  local pending_acks = {}

  local self = {
    selftest_ok = nil,
    connected = false,
    disabled_reason = nil,
    replayed_ok = 0,
    replayed_fail = 0,
    acks_retried = 0,
    acks_dropped = 0,
    pending_ack_count = 0,
  }

  local function send_ack(job_id, ok_replay, detail)
    local call_ok, ack_ok, ack_err = pcall(native.ack_replay, job_id, ok_replay, detail)
    if call_ok and ack_ok then
      return true, nil, false
    end
    local err = not call_ok and ("exception:" .. tostring(ack_ok)) or tostring(ack_err or "ack_failed")
    if err == "ERR:not_found" or err == "ERR:timed_out" then
      self.acks_dropped = self.acks_dropped + 1
      log_fn("MF3BRIDGE ack terminal job=" .. tostring(job_id) .. " err=" .. err)
      return false, err, true
    end
    return false, err, false
  end

  local function queue_ack_retry(job_id, ok_replay, detail, err)
    if max_ack_retries <= 1 or max_pending_acks <= 0 then
      self.acks_dropped = self.acks_dropped + 1
      log_fn("MF3BRIDGE ack dropped job=" .. tostring(job_id) .. " err=" .. tostring(err))
      return
    end
    if #pending_acks >= max_pending_acks then
      local dropped = table_remove(pending_acks, 1)
      self.acks_dropped = self.acks_dropped + 1
      log_fn("MF3BRIDGE ack retry queue overflow, dropped job=" .. tostring(dropped.job_id))
    end
    pending_acks[#pending_acks + 1] = {
      job_id = job_id,
      ok = ok_replay,
      detail = detail,
      attempts = 1,
    }
    self.pending_ack_count = #pending_acks
    log_fn("MF3BRIDGE ack retry queued job=" .. tostring(job_id) .. " err=" .. tostring(err))
  end

  local function flush_pending_acks()
    if #pending_acks == 0 then
      return
    end
    local remaining = {}
    for i = 1, #pending_acks do
      local entry = pending_acks[i]
      local ok, err, terminal = send_ack(entry.job_id, entry.ok, entry.detail)
      if ok then
        self.acks_retried = self.acks_retried + 1
      elseif not terminal then
        entry.attempts = entry.attempts + 1
        if entry.attempts >= max_ack_retries then
          self.acks_dropped = self.acks_dropped + 1
          log_fn("MF3BRIDGE ack dropped after retries job=" .. tostring(entry.job_id) ..
            " err=" .. tostring(err))
        else
          remaining[#remaining + 1] = entry
        end
      end
    end
    pending_acks = remaining
    self.pending_ack_count = #pending_acks
  end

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
      local fp_str = type(fp) == "number" and string_format("%08x", fp) or tostring(fp)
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

  -- `build_costs=1` (D-123): whether a replayed build books the difference between the builder's cost and its own.
  -- Asked once; a bridge that does not know the route (older build) or does not answer leaves booking off.
  local build_costs_cached = nil
  local function build_costs_on()
    if build_costs_cached == nil then
      local en = false
      if type(native.build_costs_enabled) == "function" then
        local ok, v = pcall(native.build_costs_enabled)
        en = ok and v == true
      end
      build_costs_cached = en
      log_fn("MF3BRIDGE build costs booking=" .. (en and "on" or "off"))
    end
    return build_costs_cached
  end

  -- `build_native_forms=1` (D-166): whether demolition replay uses exact native removal forms.
  -- Asked once; a bridge that does not know the route (older build) or does not answer leaves it off.
  local build_native_forms_cached = nil
  local function build_native_forms_on()
    if build_native_forms_cached == nil then
      local en = false
      if type(native.build_native_forms_enabled) == "function" then
        local ok, v = pcall(native.build_native_forms_enabled)
        en = ok and v == true
      end
      build_native_forms_cached = en
      log_fn("MF3BRIDGE build native forms=" .. (en and "on" or "off"))
    end
    return build_native_forms_cached
  end

  -- Connects to the bridge without pumping (the build capture of the GUI game script can see a
  -- builder event before, or in another script instance than, the pump that connects).
  self.ensure_ready = ensure_ready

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

    flush_pending_acks()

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

      local want_resync = false
      if detail == nil then
        local replay_ctx = {
          api = api,
          tick = job.tick,
          acting_company_id = job.company_id,
          job_id = job.job_id,
          diag = deps.diag,
        }
        if job.type_id == 52 then
          replay_ctx.build_costs = build_costs_on()
          replay_ctx.build_native_forms = build_native_forms_on()
        end
        if role == "gui" then
          -- A construction attached to the network is built in two steps (D-121): the engine converts it in a dry
          -- run and the build is sent from that command's callback, which arrives after this scope has ended.
          -- The build must not look like the player's own command, so the callback re-enters a scope.
          replay_ctx.with_scope = function(fn)
            local call_b, ok_b, err_b = pcall(native.begin_replay_scope)
            if not call_b or not ok_b then
              log_fn("MF3BRIDGE replay deferred scope refused job=" .. tostring(job.job_id)
                .. " err=" .. tostring(not call_b and ok_b or err_b))
              return false
            end
            local call_f, err_f = pcall(fn)
            if not call_f then
              log_fn("MF3BRIDGE replay deferred step failed job=" .. tostring(job.job_id) .. " err=" .. tostring(err_f))
            end
            local call_e, ok_e, err_e = pcall(native.end_replay_scope)
            if not call_e or not ok_e then
              if type(native.reset_replay_scope) == "function" then pcall(native.reset_replay_scope) end
              self.disabled_reason = "end_replay_scope:deferred:" .. tostring(not call_e and ok_e or err_e)
              log_fn("MF3BRIDGE FAIL-CLOSED " .. self.disabled_reason .. " job=" .. tostring(job.job_id))
              return false
            end
            return call_f
          end
        end
        local call_ok, res_or_err, replay_err = pcall(codec.replay, api, job.data, replay_ctx)
        if job.type_id == 52 and role == "gui" and type(deps.diag) == "function" then
          local ok_tag = (call_ok and res_or_err == true) and "1" or "0"
          pcall(deps.diag, "MF3BRIDGE replay_gui job=" .. tostring(job.job_id)
            .. " tick=" .. tostring(job.tick) .. " ok=" .. ok_tag)
        end
        if not call_ok then
          detail = "exception:" .. tostring(res_or_err)
        elseif not res_or_err then
          detail = tostring(replay_err or "replay_failed")
          -- the reference guard refused the build because this world no longer matches the builder's (D-156): the
          -- build is skipped and the worlds differ from now on; the resync is requested after the scope has ended
          if detail:sub(1, #"refs_guard") == "refs_guard" then want_resync = true end
        else
          ok_replay = true
        end
      end

      local scope_fault = nil
      if scope_entered then
        local call_end_ok, end_ok, end_err = pcall(native.end_replay_scope)
        if not call_end_ok or not end_ok then
          local fail_detail = not call_end_ok and ("exception:" .. tostring(end_ok))
            or tostring(end_err or "end_replay_scope_failed")
          local reset_status = "no_reset_fn"
          if type(native.reset_replay_scope) == "function" then
            local call_rst_ok, rst_ok, rst_err = pcall(native.reset_replay_scope)
            if call_rst_ok and rst_ok then
              reset_status = "reset_ok"
            else
              reset_status = "reset_failed:" .. tostring(not call_rst_ok and rst_ok or rst_err)
            end
          end
          scope_fault = "end_replay_scope:" .. fail_detail .. ":" .. reset_status
          self.disabled_reason = scope_fault
          log_fn("MF3BRIDGE FAIL-CLOSED " .. scope_fault .. " job=" .. tostring(job.job_id))
        end
      end

      local ack_ok_flag = ok_replay and scope_fault == nil
      local ack_detail = detail
      if scope_fault ~= nil then
        ack_detail = detail ~= nil and (tostring(detail) .. ";" .. scope_fault) or scope_fault
      end

      if ack_ok_flag then
        self.replayed_ok = self.replayed_ok + 1
      else
        self.replayed_fail = self.replayed_fail + 1
        log_fn("MF3BRIDGE replay failed job=" .. tostring(job.job_id) ..
          " type=" .. tostring(job.type_id) .. " err=" .. tostring(ack_detail))
      end

      local ack_sent, ack_err, terminal = send_ack(job.job_id, ack_ok_flag, ack_detail)
      if not ack_sent and not terminal then
        queue_ack_retry(job.job_id, ack_ok_flag, ack_detail, ack_err)
      end

      -- D-156: a refused build leaves this world different from the builder's. The scope is closed and the ack is
      -- sent, so the resync request is no part of the replay. Only the host can start a resync (the bridge answers a
      -- join's request with `not_host`); a join keeps the difference until the host's desync check or the world sums
      -- find it, which the warning line names.
      if want_resync and scope_fault == nil and type(native.trigger_resync) == "function" then
        local call_t, ok_t, info_t = pcall(native.trigger_resync, "refs_guard")
        local requested = call_t and ok_t == true
        log_fn("MF3BRIDGE replay refs_guard resync job=" .. tostring(job.job_id) .. " requested=" .. tostring(requested)
          .. " reply=" .. tostring(call_t and info_t or ok_t))
        if not requested then
          log_fn("MF3BRIDGE WARN replay refs_guard: a refused build is NOT repaired here job=" .. tostring(job.job_id)
            .. " (only the host starts a resync); this world differs from the builder's until a resync")
        end
      end

      processed = processed + 1
      if scope_fault ~= nil then
        return processed, self.disabled_reason
      end
    end
    return processed, nil
  end

  return self, nil
end

return M
