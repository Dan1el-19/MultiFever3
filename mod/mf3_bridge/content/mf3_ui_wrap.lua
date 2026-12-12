-- mf3_ui_wrap: wraps api.cmd.make*Cmd and api.cmd.sendCommand in the GUI Lua state
-- so player commands encoded with mod/mf3_codec are staged into mf3_bridge right before
-- CommandList::Add executes on the same UI thread.
--
-- TF3 build 40444 fact (docs/spike_40444.md §4 [GRA]):
--   api.cmd, sendCommand and make*Cmd are CALLABLE TABLES (type == "table", NOT "function").
--   Never filter with `type(fn) == "function"` — check `fn ~= nil`.
--
-- Clean-room, zero global variables (AGENTS.md §2.6).

local M = {}

local GAME_SET_SPEED_ID = 17
local SCRIPTING_SEND_EVENT_ID = 27
local VEHICLE_REPLACE_ID = 43
local ENTITY_SET_NAME_ID = 10
local WORLD_BUILD_PROPOSAL_ID = 52

local unpack = table.unpack or unpack
local select = select
local pcall = pcall
local pairs = pairs
local ipairs = ipairs
local setmetatable = setmetatable
local tostring = tostring
local type = type

local function safe_get(obj, key)
  local ok, val = pcall(function() return obj[key] end)
  if ok then return val end
  return nil
end

local function safe_set(obj, key, val)
  local ok = pcall(function() obj[key] = val end)
  if ok then return true end
  if type(rawset) == "function" then
    return pcall(rawset, obj, key, val)
  end
  return false
end

local function capture_values(spec, cmd_obj, ...)
  local raw_values = {}
  local order = spec.args
  local argc = select("#", ...)
  if order then
    for i = 1, #order do
      if i <= argc then
        raw_values[order[i]] = select(i, ...)
      end
    end
  else
    for i = 1, #spec.fields do
      if i <= argc then
        raw_values[spec.fields[i].name] = select(i, ...)
      end
    end
  end
  -- VehicleReplace (43): factory accepts (vehicleEntity, config), while schema encodes
  -- applyPurchaseCost (default true when not exposed on cmd_obj).
  if spec.id == VEHICLE_REPLACE_ID and raw_values.applyPurchaseCost == nil then
    local existing = cmd_obj ~= nil and safe_get(cmd_obj, "applyPurchaseCost") or nil
    if type(existing) == "boolean" then
      raw_values.applyPurchaseCost = existing
    else
      raw_values.applyPurchaseCost = true
    end
  end
  -- EntitySetName (10): forceSameEntity is optional in api/tealdef, the codec needs a value
  -- (in-game test of PR 25, 2026-12-03: the two-argument call was rejected by the encoder).
  if spec.id == ENTITY_SET_NAME_ID and raw_values.forceSameEntity == nil then
    raw_values.forceSameEntity = false
  end
  if spec.id == WORLD_BUILD_PROPOSAL_ID then
    if raw_values.withCostRep == nil then raw_values.withCostRep = false end
    if raw_values.ignoreErrors == nil then raw_values.ignoreErrors = false end
  end
  -- Shape into the table layout expected by codec.encode's field_raw (respecting f.get and f.sub,
  -- e.g. LineCreate's {name={name=...}, playerOwned={player=...}} and ScriptingSendEvent's fileName).
  local encode_values = {}
  for _, f in ipairs(spec.fields) do
    local val = raw_values[f.name]
    local key = (f.get and f.get[1]) or f.name
    if f.sub and val ~= nil then
      encode_values[key] = { [f.sub] = val }
    else
      encode_values[key] = val
    end
  end
  return raw_values, encode_values
end

local function should_skip_staging(spec, raw_values)
  if spec.id == GAME_SET_SPEED_ID then
    return true
  end
  -- D-44: ScriptingSendEvent with id == "mf3_ui" is reserved for local MF3 UI intents.
  if spec.id == SCRIPTING_SEND_EVENT_ID and raw_values.id == "mf3_ui" then
    return true
  end
  return false
end

-- Installs wrappers on `api.cmd` (idempotent per api.cmd table).
-- `deps`: { codec = ..., schema = ..., native = ..., log = fn (optional) }
-- Returns `stats_table` or `(nil, err)`.
function M.install(api, deps)
  if api == nil then return nil, "missing_api" end
  if type(deps) ~= "table" or not deps.codec or not deps.schema or not deps.native then
    return nil, "missing_deps"
  end
  local cmd_tbl = safe_get(api, "cmd")
  if cmd_tbl == nil then return nil, "missing_api_cmd" end

  local orig_send = safe_get(cmd_tbl, "sendCommand")
  if orig_send == nil then return nil, "missing_sendCommand" end

  -- Idempotence guard via weak-keyed table (TF3 rejects new keys on api.cmd).
  M._installed = M._installed or setmetatable({}, { __mode = "k" })
  if M._installed[cmd_tbl] then
    return M._installed[cmd_tbl], nil
  end

  local codec = deps.codec
  local schema = deps.schema
  local native = deps.native
  local log_fn = deps.log or function() end

  local tagged = setmetatable({}, { __mode = "k" })
  local stats = {
    wrapped_makers = 0,
    staged = 0,
    encode_errors = 0,
    stage_errors = 0,
    skipped = 0,
  }

  -- Wrap supported non-debug factories (skip GameSetSpeed which goes over SIM_CONTROL_REQ).
  for _, spec in ipairs(schema.commands) do
    if not spec.unsupported and not spec.debug and spec.maker and spec.id ~= GAME_SET_SPEED_ID then
      local orig_maker = safe_get(cmd_tbl, spec.maker)
      if orig_maker ~= nil then
        local cspec = spec
        local wrapped_maker = function(...)
          local cmd_obj = orig_maker(...)
          if cmd_obj ~= nil and not (native.in_replay_scope and native.in_replay_scope()) then
            local raw_values, encode_values = capture_values(cspec, cmd_obj, ...)
            if not should_skip_staging(cspec, raw_values) then
              tagged[cmd_obj] = { id = cspec.id, values = encode_values }
            else
              stats.skipped = stats.skipped + 1
            end
          end
          return cmd_obj
        end
        if safe_set(cmd_tbl, spec.maker, wrapped_maker) then
          stats.wrapped_makers = stats.wrapped_makers + 1
        end
      end
    end
  end

  local wrapped_send = function(cmd_obj, ...)
    local staged_now = false
    local in_replay = native.in_replay_scope and native.in_replay_scope() or false
    if cmd_obj ~= nil and not in_replay then
      local tag = tagged[cmd_obj]
      -- A build that the capture prepared (Prepare event, tree mode) is already staged in the richer form that
      -- carries the references and the cost; staging the schema form over it would replace that one (D-134)
      local cap = deps.capture
      if tag ~= nil and tag.id == WORLD_BUILD_PROPOSAL_ID and type(cap) == "table"
          and type(cap.has_prepared_stage) == "function" then
        local okp, prepared = pcall(cap.has_prepared_stage)
        if okp and prepared then
          tagged[cmd_obj] = nil
          stats.kept_prepared = (stats.kept_prepared or 0) + 1
          tag = nil
        end
      end
      if tag ~= nil then
        tagged[cmd_obj] = nil
        local bytes, err = codec.encode(tag.id, tag.values, { api = api })
        if bytes ~= nil then
          local ok_stage, serr = native.stage_cmd(tag.id, bytes)
          if ok_stage then
            staged_now = true
            stats.staged = stats.staged + 1
          elseif serr ~= "bridge_absent" then
            stats.stage_errors = stats.stage_errors + 1
            log_fn("MF3BRIDGE stage error id=" .. tostring(tag.id) .. " err=" .. tostring(serr))
          end
        else
          stats.encode_errors = stats.encode_errors + 1
          log_fn("MF3BRIDGE encode error id=" .. tostring(tag.id) .. " err=" .. tostring(err))
        end
      end
    end

    local results = { pcall(orig_send, cmd_obj, ...) }
    if staged_now then
      pcall(native.clear_stage)
    end
    if not results[1] then
      error(results[2], 0)
    end
    return unpack(results, 2, #results)
  end

  if not safe_set(cmd_tbl, "sendCommand", wrapped_send) then
    return nil, "cannot_wrap_sendCommand"
  end

  M._installed[cmd_tbl] = stats
  return stats, nil
end

return M
