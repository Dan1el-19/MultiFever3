-- mf3_build_capture: przechwytuje zdarzenia GUI narzędzi budowy (builder.proposal*),
-- koduje WorldBuildProposal (typ 52) binarnie przez mf3_codec i buforuje je w mf3_native
-- przed wywołaniem CommandList::Add. Zero zmiennych globalnych (AGENTS.md §2.6).
--
-- Reguły przejęte z MPFever (z atrybucją w THIRD_PARTY_LICENSES.txt):
--   - narzędzia konstrukcyjne przygotowują budowę przez builder.proposalPrepareForApply,
--   - narzędzia uliczne nie wysyłają Prepare, więc buforują podgląd z builder.proposalCreate,
--   - pomijanie podglądów z errorState.critical == true oraz 1s cooldown gdy kodowanie > 8 ms.

local M = {}

local pcall = pcall
local tostring = tostring
local type = type
local os_clock = os.clock

local CMD_WORLD_BUILD_PROPOSAL = 52

local function safe_get(obj, key)
  if type(obj) == "table" then return obj[key] end
  if obj == nil then return nil end
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function list_nonempty(v)
  if v == nil then return false end
  local ok, n = pcall(function() return #v end)
  return ok and type(n) == "number" and n > 0
end

local function has_proposal_content(p)
  if type(p) ~= "table" and type(p) ~= "userdata" then return false end
  if list_nonempty(safe_get(p, "constructionsToAdd")) or
     list_nonempty(safe_get(p, "toAdd")) or
     list_nonempty(safe_get(p, "constructionsToRemove")) or
     list_nonempty(safe_get(p, "toRemove")) then
    return true
  end
  local st = safe_get(p, "streetProposal") or safe_get(p, "proposal")
  if st ~= nil then
    local keys = {
      "nodesToAdd", "addedNodes", "edgesToAdd", "addedSegments",
      "nodesToRemove", "removedNodes", "edgesToRemove", "removedSegments",
      "edgeObjectsToAdd", "edgeObjectsToRemove", "nodeConfigsToAdd", "nodeConfigsToRemove",
    }
    for i = 1, #keys do
      if list_nonempty(safe_get(st, keys[i])) then return true end
    end
  end
  return false
end

local function is_critical_preview(param)
  local data = type(param) == "table" and (param[2] or param.data) or nil
  if data == nil then return false end
  local ok, crit = pcall(function()
    local es = data.errorState
    return es ~= nil and es.critical == true
  end)
  return ok and crit == true
end

function M.new(deps)
  assert(type(deps) == "table", "mf3_build_capture.new wymaga tabeli deps")
  local codec = assert(deps.codec, "brak deps.codec")
  local native = assert(deps.native, "brak deps.native")
  local log_fn = deps.log or function(_) end
  local clock = deps.clock or os_clock
  local slow_threshold_s = deps.slow_threshold_s or 0.008
  local slow_cooldown_s = deps.slow_cooldown_s or 1.0

  local prepares_by_tool = {}
  local slow_until_by_tool = {}

  local self = {
    stats = {
      staged_prepare = 0,
      staged_create = 0,
      cleared_apply = 0,
      skipped_replay = 0,
      skipped_critical = 0,
      skipped_cooldown = 0,
      skipped_slow_budget = 0,
      skipped_empty = 0,
      encode_errors = 0,
    },
    last_staged = nil,
  }

  local function clear_pending_stage()
    if self.last_staged ~= nil then
      self.last_staged = nil
      if type(native.clear_stage) == "function" then
        pcall(native.clear_stage)
      end
      return true
    end
    return false
  end

  local function encode_and_stage(prop, source_tag, tool_id)
    if type(native.in_replay_scope) == "function" and native.in_replay_scope() then
      self.stats.skipped_replay = self.stats.skipped_replay + 1
      return false, "in_replay_scope"
    end
    if not has_proposal_content(prop) then
      self.stats.skipped_empty = self.stats.skipped_empty + 1
      return false, "empty_proposal"
    end
    local payload_in = {
      proposal = prop,
      context = nil,
      withCostRep = false,
      ignoreErrors = false,
    }
    local ok_enc, bytes, enc_err = pcall(codec.encode, CMD_WORLD_BUILD_PROPOSAL, payload_in)
    if not ok_enc or not bytes then
      self.stats.encode_errors = self.stats.encode_errors + 1
      local why = not ok_enc and tostring(bytes) or tostring(enc_err or "encode_failed")
      log_fn("MF3BRIDGE build capture encode error (" .. source_tag .. "): " .. why)
      return false, why
    end
    local ok_st, st_ok, st_err = pcall(native.stage_cmd, CMD_WORLD_BUILD_PROPOSAL, bytes)
    if not ok_st or not st_ok then
      if ok_st and st_err == "bridge_absent" then
        return false, "bridge_absent"
      end
      self.stats.encode_errors = self.stats.encode_errors + 1
      local why = not ok_st and tostring(st_ok) or tostring(st_err or "stage_failed")
      return false, why
    end
    if source_tag == "prepare" then
      self.stats.staged_prepare = self.stats.staged_prepare + 1
    else
      self.stats.staged_create = self.stats.staged_create + 1
    end
    self.last_staged = {
      tool = tool_id,
      at = source_tag,
      bytes = bytes,
    }
    return true, nil
  end

  function self.handle_event(id, name, param)
    if type(name) ~= "string" then
      return false, "ignored"
    end
    local tool_id = tostring(id or "default")

    if name == "builder.proposalPrepareForApply" then
      prepares_by_tool[tool_id] = true
      local prop = type(param) == "table" and (param[1] or param.proposal) or nil
      if prop == nil then
        return false, "missing_proposal"
      end
      return encode_and_stage(prop, "prepare", tool_id)
    end

    if name == "builder.proposalCreate" then
      if prepares_by_tool[tool_id] then
        return false, "uses_prepare"
      end
      if is_critical_preview(param) then
        self.stats.skipped_critical = self.stats.skipped_critical + 1
        if self.last_staged and self.last_staged.at == "create" then
          clear_pending_stage()
        end
        return false, "critical"
      end
      local now = clock()
      if (slow_until_by_tool[tool_id] or 0) > now then
        self.stats.skipped_cooldown = self.stats.skipped_cooldown + 1
        return false, "cooldown"
      end
      local prop = type(param) == "table" and (param[1] or param.proposal) or nil
      if prop == nil then
        return false, "missing_proposal"
      end
      local t0 = clock()
      local ok, err = encode_and_stage(prop, "create", tool_id)
      local dt = clock() - t0
      if dt > slow_threshold_s then
        slow_until_by_tool[tool_id] = clock() + slow_cooldown_s
        self.stats.skipped_slow_budget = self.stats.skipped_slow_budget + 1
        log_fn("MF3BRIDGE build preview for " .. tool_id .. " took " ..
          tostring(math.floor(dt * 1000)) .. "ms (>8ms): pausing create capture for 1s")
      end
      return ok, err
    end

    if name == "builder.proposalApply" then
      if clear_pending_stage() then
        self.stats.cleared_apply = self.stats.cleared_apply + 1
      end
      return true, "applied"
    end

    return false, "ignored"
  end

  return self
end

return M
