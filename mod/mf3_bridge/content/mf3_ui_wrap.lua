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
  -- D-167: the game's notification events run locally on each instance (the native gate passes
  -- them without sending), so staged bytes would never be taken.
  if spec.id == SCRIPTING_SEND_EVENT_ID and raw_values.id == "Notifications" then
    return true
  end
  return false
end

-- Lines of one kind: the first LIMIT_FIRST in full, then every LIMIT_EVERY-th with the count, so a
-- mod that sends the same refused command every frame cannot flood bridge.log.
local LIMIT_FIRST = 20
local LIMIT_EVERY = 100

local function limited(fn)
  local count = 0
  return function(line)
    count = count + 1
    if count <= LIMIT_FIRST then
      fn(line)
    elseif count % LIMIT_EVERY == 0 then
      fn(line .. " (" .. tostring(count) .. " so far)")
    end
  end
end

local function short(v)
  local text = tostring(v)
  if #text > 64 then text = text:sub(1, 64) .. "..." end
  return (text:gsub("[^%w%p ]", "?"))
end

-- What a log line says about a command: for ScriptingSendEvent the event's file, id and name and
-- the Lua type of its param (the param itself may be large or private, D-167).
local function describe(tag)
  if tag.id ~= SCRIPTING_SEND_EVENT_ID then return "" end
  local v = tag.values or {}
  return " event file=" .. short(v.fileName) .. " id=" .. short(v.id) .. " name=" .. short(v.name)
    .. " param=" .. type(v.param)
end

local function object_text(obj)
  local ok, text = pcall(tostring, obj)
  if ok then return short(text) end
  return "?"
end

-- Installs wrappers on `api.cmd` (idempotent per api.cmd table).
-- `deps`: { codec = ..., schema = ..., native = ..., log = fn (optional), diag = fn (optional) }
-- `diag` writes to bridge.log (mf3_bridge.script.lua); refusals go there because a command that is
-- not staged is suppressed by the native gate and runs nowhere (D-167). `log` is stdout only.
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
  local diag_fn = deps.diag or log_fn
  local diag_refusal = limited(diag_fn)
  local diag_uncaptured = limited(diag_fn)
  local diag_resent = limited(diag_fn)
  local diag_outside = {} -- per type id: the codec does not carry it

  local tagged = setmetatable({}, { __mode = "k" })
  -- Commands that a wrapped factory made but that are deliberately not staged (speed, mf3_ui, types
  -- outside the codec), and commands already sent once: a later send of either is not "uncaptured".
  local made_unstaged = setmetatable({}, { __mode = "k" })
  local sent_once = setmetatable({}, { __mode = "k" })
  local stats = {
    wrapped_makers = 0,
    staged = 0,
    encode_errors = 0,
    stage_errors = 0,
    skipped = 0,
    uncaptured = 0, -- sent, but made by no factory this wrapper wrapped (D-167)
    resent = 0,     -- the same command object sent a second time
    outside_codec = 0,
  }

  -- Wrap every factory of the schema. Supported non-debug ones are tagged for staging; GameSetSpeed
  -- (it goes over SIM_CONTROL_REQ) and the debug and unsupported ones are only marked as made here,
  -- so that their send is told apart from a command of unknown origin.
  for _, spec in ipairs(schema.commands) do
    local stageable = not spec.unsupported and not spec.debug and spec.id ~= GAME_SET_SPEED_ID
    if spec.maker then
      local orig_maker = safe_get(cmd_tbl, spec.maker)
      if orig_maker ~= nil then
        local cspec = spec
        local wrapped_maker = function(...)
          local cmd_obj = orig_maker(...)
          if cmd_obj ~= nil and not (native.in_replay_scope and native.in_replay_scope()) then
            if not stageable then
              made_unstaged[cmd_obj] = cspec.id
            else
              local raw_values, encode_values = capture_values(cspec, cmd_obj, ...)
              if not should_skip_staging(cspec, raw_values) then
                tagged[cmd_obj] = { id = cspec.id, values = encode_values }
              else
                made_unstaged[cmd_obj] = cspec.id
                stats.skipped = stats.skipped + 1
              end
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
      local kept_prepared_now = false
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
          kept_prepared_now = true
        end
      end
      if tag ~= nil then
        tagged[cmd_obj] = nil
        sent_once[cmd_obj] = tag.id
        local bytes, err = codec.encode(tag.id, tag.values, { api = api })
        if bytes ~= nil then
          local ok_stage, serr = native.stage_cmd(tag.id, bytes)
          if ok_stage then
            staged_now = true
            stats.staged = stats.staged + 1
          elseif serr ~= "bridge_absent" then
            stats.stage_errors = stats.stage_errors + 1
            diag_refusal("MF3BRIDGE stage error id=" .. tostring(tag.id) .. " err=" .. short(serr)
              .. describe(tag))
          end
        else
          stats.encode_errors = stats.encode_errors + 1
          diag_refusal("MF3BRIDGE encode error id=" .. tostring(tag.id) .. " err=" .. short(err)
            .. describe(tag))
        end
      elseif made_unstaged[cmd_obj] ~= nil then
        local id = made_unstaged[cmd_obj]
        if id ~= GAME_SET_SPEED_ID and id ~= SCRIPTING_SEND_EVENT_ID and not diag_outside[id] then
          -- a type the codec does not carry: the native gate suppresses it in a session
          diag_outside[id] = true
          diag_fn("MF3BRIDGE send of type " .. tostring(id) .. " outside the codec (not staged)")
        end
        if id ~= GAME_SET_SPEED_ID and id ~= SCRIPTING_SEND_EVENT_ID then
          stats.outside_codec = stats.outside_codec + 1
        end
      elseif sent_once[cmd_obj] ~= nil then
        stats.resent = stats.resent + 1
        diag_resent("MF3BRIDGE send of a command already sent once id=" .. tostring(sent_once[cmd_obj])
          .. " (not staged again)")
      elseif kept_prepared_now ~= true then
        stats.uncaptured = stats.uncaptured + 1
        diag_uncaptured("MF3BRIDGE send without capture obj=" .. object_text(cmd_obj)
          .. " (made by a factory this wrapper did not wrap; not staged)")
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
