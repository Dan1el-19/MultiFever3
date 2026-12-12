-- mf3_build_capture: przechwytuje zdarzenia GUI narzędzi budowy (builder.proposal*),
-- koduje WorldBuildProposal (typ 52) binarnie przez mf3_codec i buforuje je w mf3_native
-- przed wywołaniem CommandList::Add. Zero zmiennych globalnych (AGENTS.md §2.6).
--
-- Reguły przejęte z MPFever (z atrybucją w THIRD_PARTY_LICENSES.txt):
--   - narzędzia konstrukcyjne przygotowują budowę przez builder.proposalPrepareForApply,
--   - narzędzia uliczne nie wysyłają Prepare, więc buforują podgląd z builder.proposalCreate,
--   - pomijanie podglądów z errorState.critical == true oraz 1s cooldown gdy kodowanie > 8 ms,
--   - odmowa w podglądzie: zwrot { errorMessages = { [tekst] = true }, skipRender = false } z
--     guiHandleEvent (kształt z MPFever, mpfever_bridge.script.lua, G.streetVeto; [HIPOTEZA] że
--     TF3 40444 go respektuje: do potwierdzenia w grze). Tylko za `build_preview_refuse=1`.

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

-- Bounded description of a proposal's shape for the diagnostic log (which members exist, their
-- types and list lengths). Reads only named members through pcall, never indexes maps (indexing a
-- native map inserts the key). Never throws.
local function kind_of(v)
  local t = type(v)
  if t == "table" or t == "userdata" then
    local ok, n = pcall(function() return #v end)
    if ok and type(n) == "number" then return t .. "#" .. tostring(n) end
  end
  return t
end

local function members_of(obj, names)
  local parts = {}
  for i = 1, #names do
    local v = safe_get(obj, names[i])
    if v ~= nil then parts[#parts + 1] = names[i] .. "=" .. kind_of(v) end
  end
  return "{" .. table.concat(parts, ",") .. "}"
end

local PROPOSAL_MEMBERS = { "toAdd", "toRemove", "constructionsToAdd", "constructionsToRemove",
  "proposal", "streetProposal", "terrain", "old2new" }
local STREET_MEMBERS = { "addedNodes", "addedSegments", "removedNodes", "removedSegments",
  "nodesToAdd", "edgesToAdd", "nodesToRemove", "edgesToRemove", "edgeObjectsToAdd",
  "edgeObjectsToRemove", "nodeConfigsToAdd", "nodeConfigsToRemove", "frozenNodes" }
local NODE_MEMBERS = { "entity", "comp", "position" }
local SEGMENT_MEMBERS = { "entity", "type", "comp", "streetEdge", "trackEdge", "playerOwned",
  "emissionEmitter", "node0", "node1", "tangent0", "tangent1", "typeIndex", "roadType",
  "roadTemplate", "roadStyle", "roadDevelopmentLocked", "objects", "laneConfigs",
  "edgeDecorations", "position0", "position1", "distance", "precedenceNode0",
  "precedenceNode1", "player" }

local function extract_param_proposal(param)
  return safe_get(param, 1) or safe_get(param, "proposal")
end

local function extract_param_data(param)
  return safe_get(param, 2) or safe_get(param, "data")
end

local function first_item(list)
  if list == nil then return nil end
  local ok, v = pcall(function() return list[1] end)
  if ok then return v end
  return nil
end

local function short_val(v)
  if v == nil then return "nil" end
  local s = tostring(v)
  if #s > 48 then s = s:sub(1, 45) .. "..." end
  return s
end

local function describe_proposal(p)
  local ok, out = pcall(function()
    local parts = { "p=" .. kind_of(p) .. members_of(p, PROPOSAL_MEMBERS) }
    local st = safe_get(p, "streetProposal") or safe_get(p, "proposal")
    if st ~= nil then
      parts[#parts + 1] = "street=" .. members_of(st, STREET_MEMBERS)
      local n1 = first_item(safe_get(st, "addedNodes") or safe_get(st, "nodesToAdd"))
      if n1 ~= nil then
        local c = safe_get(n1, "comp")
        parts[#parts + 1] = "node1=" .. members_of(n1, NODE_MEMBERS) ..
          (c ~= nil and ("comp" .. members_of(c, NODE_MEMBERS)) or "")
      end
      local s1 = first_item(safe_get(st, "addedSegments") or safe_get(st, "edgesToAdd"))
      if s1 ~= nil then
        local c = safe_get(s1, "comp")
        local ste = safe_get(s1, "streetEdge")
        local po = safe_get(s1, "playerOwned")
        local seg_desc = "seg1=" .. members_of(s1, SEGMENT_MEMBERS)
        if c ~= nil then seg_desc = seg_desc .. "comp" .. members_of(c, SEGMENT_MEMBERS) end
        if ste ~= nil then seg_desc = seg_desc .. "streetEdge" .. members_of(ste, SEGMENT_MEMBERS) end
        if po ~= nil then seg_desc = seg_desc .. "playerOwned" .. members_of(po, SEGMENT_MEMBERS) end
        parts[#parts + 1] = seg_desc
        local bc = c or s1
        local function count_of(v)
          if v == nil then return 0 end
          local okc, cnt = pcall(function() return #v end)
          return okc and cnt or 0
        end
        local lcs = safe_get(bc, "laneConfigs") or safe_get(bc, "laneConfig")
        local ncs = safe_get(st, "nodeConfigsToAdd")
        local eos = safe_get(st, "edgeObjectsToAdd")
        local nodes = safe_get(st, "addedNodes") or safe_get(st, "nodesToAdd")
        local segs = safe_get(st, "addedSegments") or safe_get(st, "edgesToAdd")
        local val_parts = {
          "type=" .. short_val(safe_get(s1, "type")),
          "ct=" .. short_val(safe_get(bc, "type")),
          "ti=" .. short_val(safe_get(bc, "typeIndex")),
          "rt=" .. short_val(safe_get(bc, "roadType")),
          "tmpl=" .. short_val(safe_get(bc, "roadTemplate")),
          "style=" .. short_val(safe_get(bc, "roadStyle")),
          "lock=" .. short_val(safe_get(bc, "roadDevelopmentLocked")),
          "po=" .. short_val(po ~= nil and (safe_get(po, "player") or po) or nil),
          "p0=" .. short_val(ste ~= nil and safe_get(ste, "precedenceNode0") or nil),
          "p1=" .. short_val(ste ~= nil and safe_get(ste, "precedenceNode1") or nil),
          "n=" .. count_of(nodes),
          "e=" .. count_of(segs),
          "lc=" .. count_of(lcs),
          "d=" .. short_val(safe_get(bc, "distance")),
          "dec=" .. count_of(safe_get(bc, "edgeDecorations")),
          "nc=" .. count_of(ncs),
          "eo=" .. count_of(eos),
        }
        parts[#parts + 1] = "seg1val{" .. table.concat(val_parts, ",") .. "}"
      end
    end
    return table.concat(parts, " ")
  end)
  if ok then return out end
  return "describe_failed:" .. tostring(out)
end

local function describe_param(param)
  local ok, out = pcall(function()
    if type(param) ~= "table" and type(param) ~= "userdata" then return "param=" .. kind_of(param) end
    return "param=" .. kind_of(param) ..
      " [1]=" .. kind_of(safe_get(param, 1)) ..
      " [2]=" .. kind_of(safe_get(param, 2)) ..
      " .proposal=" .. kind_of(safe_get(param, "proposal")) ..
      " .data=" .. kind_of(safe_get(param, "data"))
  end)
  if ok then return out end
  return "param=describe_failed"
end

M.describe_proposal = describe_proposal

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
  local data = extract_param_data(param)
  if data == nil then return false end
  local ok, crit = pcall(function()
    local es = data.errorState
    return es ~= nil and es.critical == true
  end)
  return ok and crit == true
end

-- Domyślne teksty odmowy (angielski; gra nie ujawnia języka UI w znanych nam notatkach).
M.DEFAULT_MESSAGES = {
  unsupported = "MultiFever3: this build cannot be sent to the other player (unsupported shape).",
  resync = "MultiFever3: resynchronization in progress, building is paused.",
}

-- Czas ważności odpowiedzi `refuse_state` z bridge'a (sekundy). Wyłączony klucz = odpowiedź
-- ostateczna (konfiguracja nie zmienia się w trakcie procesu).
M.REFUSE_STATE_TTL_S = 0.5
M.REFUSE_ABSENT_RETRY_S = 5.0

local function veto_result(text)
  return { errorMessages = { [text] = true }, skipRender = false }
end

function M.new(deps)
  assert(type(deps) == "table", "mf3_build_capture.new wymaga tabeli deps")
  local codec = assert(deps.codec, "brak deps.codec")
  local native = assert(deps.native, "brak deps.native")
  local log_fn = deps.log or function(_) end
  -- Diagnostic sink (stdout and the bridge log of this process). Each distinct event / result is
  -- written once, at most MAX_DIAG lines per process: the log must show what the tools send without
  -- being flooded by the mouse-move previews.
  local diag_fn = deps.diag or log_fn
  local diag_seen = {}
  local diag_count = 0
  local MAX_DIAG = 40
  local function diag_once(key, text)
    if diag_seen[key] or diag_count >= MAX_DIAG then return end
    diag_seen[key] = true
    diag_count = diag_count + 1
    pcall(diag_fn, "MF3BRIDGE build capture: " .. text)
  end
  local clock = deps.clock or os_clock
  local slow_threshold_s = deps.slow_threshold_s or 0.008
  local slow_cooldown_s = deps.slow_cooldown_s or 1.0

  local messages = deps.refuse_messages or M.DEFAULT_MESSAGES
  local prepares_by_tool = {}
  local slow_until_by_tool = {}
  local refuse_cache = nil  -- { enabled = bool, session = string, until_s = number }
  local wire_cache = nil    -- { session = build_wire session or false, until_s = number }
  local WIRE_ABSENT_RETRY_S = 5.0
  local MAX_WIRE_LOG = 50
  local wire_logged = 0
  local wire_classes_logged = 0

  -- Tree mode (D-113, config `build_wire=1`): returns the build_wire session or nil. The switch is
  -- asked of the bridge lazily (the IPC is not ready when the script loads) and re-asked at most
  -- every WIRE_ABSENT_RETRY_S while the answer is unavailable; a definite "off" is final.
  local function wire_session()
    if type(deps.build_wire_session) ~= "function" then return nil end
    local now = clock()
    if wire_cache ~= nil and now < wire_cache.until_s then
      return wire_cache.session or nil
    end
    local enabled = false
    local definite = false
    if type(native.build_wire_enabled) == "function" then
      local ok, en, err = pcall(native.build_wire_enabled)
      if ok and type(en) == "boolean" then
        enabled, definite = en, true
      elseif ok and en == nil and err == nil then
        definite = false
      end
    end
    if enabled then
      local ok_s, sess = pcall(deps.build_wire_session)
      wire_cache = { session = ok_s and sess or false, until_s = math.huge }
      if ok_s and sess then
        pcall(diag_fn, "MF3BRIDGE build wire: tree mode on (D-113)")
      end
    elseif definite then
      wire_cache = { session = false, until_s = math.huge }
    else
      wire_cache = { session = false, until_s = now + WIRE_ABSENT_RETRY_S }
    end
    return wire_cache.session or nil
  end

  local self = {
    stats = {
      staged_prepare = 0,
      staged_create = 0,
      applied = 0,
      cleared_apply = 0,
      skipped_replay = 0,
      skipped_critical = 0,
      skipped_cooldown = 0,
      skipped_slow_budget = 0,
      skipped_empty = 0,
      encode_errors = 0,
      refused_unsupported = 0,
      refused_resync = 0,
      events = 0,
      builder_events = 0,
    },
    last_staged = nil,
  }

  -- True while a build prepared by the game's own event (Prepare) waits for its command: the command wrapper of
  -- mf3_ui_wrap must not stage its own (schema) form over it, or the other game never gets the tree form (D-134)
  function self.has_prepared_stage()
    return self.last_staged ~= nil and self.last_staged.at == "prepare"
  end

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

  -- `data` is the builder's proposal data of the event (its `costs` is what the builder's engine charges);
  -- tree mode carries that cost with the build so that a replaying game can book the difference (D-123).
  local function encode_and_stage(prop, source_tag, tool_id, data)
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
      ignoreErrors = false,
      playerInitiated = true,
    }
    local enc_ctx = type(deps.get_api) == "function" and { api = deps.get_api() } or nil
    local wsess = wire_session()
    if wsess ~= nil then
      enc_ctx = enc_ctx or {}
      enc_ctx.build_wire = wsess
      local money = codec.money
      if type(money) == "table" and data ~= nil then
        local okm, mv = pcall(function() return money.describe(money.costs_of(data), source_tag) end)
        if okm and mv ~= nil then enc_ctx.money = mv end
      end
    end
    local ok_enc, bytes, enc_err = pcall(codec.encode, CMD_WORLD_BUILD_PROPOSAL, payload_in, enc_ctx)
    local wire_info = nil
    if ok_enc and bytes and wsess ~= nil and type(enc_err) == "table" then wire_info = enc_err end
    if not ok_enc or not bytes then
      self.stats.encode_errors = self.stats.encode_errors + 1
      local why = not ok_enc and tostring(bytes) or tostring(enc_err or "encode_failed")
      log_fn("MF3BRIDGE build capture encode error (" .. source_tag .. "): " .. why)
      if wsess ~= nil then
        local okc, classes = pcall(function() return wsess.reflector.describe(16) end)
        if okc and type(classes) == "table" then
          for i = 1, #classes do pcall(diag_fn, "MF3BRIDGE build wire class (after failure) " .. i .. "/" .. #classes .. ": " .. classes[i]) end
        end
        local oks, sum = pcall(function() return wsess:summary() end)
        if oks then pcall(diag_fn, "MF3BRIDGE build wire failure summary: " .. tostring(sum)) end
      end
      return false, why, "encode"
    end
    local stage_fn = native.stage_cmd
    if source_tag == "create" and type(native.stage_preview) == "function" then
      stage_fn = native.stage_preview
    end
    local ok_st, st_ok, st_err = pcall(stage_fn, CMD_WORLD_BUILD_PROPOSAL, bytes)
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
      wire = wsess,
      wire_info = wire_info,
    }
    return true, nil
  end

  -- Odpowiedź bridge'a: czy odmowa jest włączona i jaki jest stan sesji. nil = nie odmawiaj.
  local function refuse_state()
    if type(native.refuse_state) ~= "function" then return nil end
    local now = clock()
    if refuse_cache ~= nil and now < refuse_cache.until_s then
      return refuse_cache.enabled and refuse_cache or nil
    end
    local ok, st = pcall(native.refuse_state)
    if not ok or type(st) ~= "table" then
      -- brak bridge'a albo błąd: bez odmowy, ponowna próba nieprędko (podgląd przychodzi przy
      -- każdym ruchu myszy).
      refuse_cache = { enabled = false, until_s = now + M.REFUSE_ABSENT_RETRY_S }
      return nil
    end
    if st.enabled then
      refuse_cache = { enabled = true, session = st.session, until_s = now + M.REFUSE_STATE_TTL_S }
      return refuse_cache
    end
    -- klucz wyłączony: ostateczne dla procesu
    refuse_cache = { enabled = false, until_s = math.huge }
    return nil
  end

  local handle_event_inner

  function self.handle_event(id, name, param)
    if type(name) ~= "string" then
      return false, "ignored"
    end
    self.stats.events = self.stats.events + 1
    local is_builder = name:find("^builder%.") ~= nil
    if is_builder then
      wire_session() -- asks the bridge switch at the first builder event, so the log shows the mode
      self.stats.builder_events = self.stats.builder_events + 1
      diag_once("ev:" .. tostring(id) .. "/" .. name,
        "first event id=" .. tostring(id) .. " name=" .. name .. " " .. describe_param(param))
    end
    local ok, err, veto = handle_event_inner(id, name, param)
    if is_builder and name ~= "builder.proposalApply" then
      local reason = ok and "staged" or tostring(err)
      -- the shape is dumped with the first occurrence of each outcome, so a skipped proposal
      -- (empty, encode error, ...) shows what the game actually handed over
      local key = "res:" .. name .. "/" .. reason
      if not diag_seen[key] and diag_count < MAX_DIAG then
        local prop = extract_param_proposal(param)
        diag_once(key, "result id=" .. tostring(id) .. " name=" .. name .. " -> " .. reason ..
          (prop ~= nil and (" " .. describe_proposal(prop)) or ""))
      end
    end
    return ok, err, veto
  end

  handle_event_inner = function(id, name, param)
    local tool_id = tostring(id or "default")

    if name == "builder.proposalPrepareForApply" then
      prepares_by_tool[tool_id] = true
      local prop = extract_param_proposal(param)
      if prop == nil then
        return false, "missing_proposal"
      end
      return encode_and_stage(prop, "prepare", tool_id, extract_param_data(param))
    end

    if name == "builder.proposalCreate" then
      local rs = refuse_state()
      if prepares_by_tool[tool_id] then
        -- narzędzie z Prepare: kopia powstaje przy kliknięciu, podglądu nie kodujemy; odmowa tylko
        -- na czas resyncu (sieć nie przyjmie budowy).
        if rs ~= nil and rs.session == "resync" then
          self.stats.refused_resync = self.stats.refused_resync + 1
          return false, "uses_prepare", veto_result(messages.resync)
        end
        return false, "uses_prepare"
      end
      if is_critical_preview(param) then
        self.stats.skipped_critical = self.stats.skipped_critical + 1
        if self.last_staged and self.last_staged.at == "create" then
          clear_pending_stage()
        end
        return false, "critical"
      end
      if rs ~= nil and rs.session == "resync" then
        self.stats.refused_resync = self.stats.refused_resync + 1
        if self.last_staged and self.last_staged.at == "create" then
          clear_pending_stage()
        end
        return false, "refused_resync", veto_result(messages.resync)
      end
      local now = clock()
      if (slow_until_by_tool[tool_id] or 0) > now then
        self.stats.skipped_cooldown = self.stats.skipped_cooldown + 1
        return false, "cooldown"
      end
      local prop = extract_param_proposal(param)
      if prop == nil then
        return false, "missing_proposal"
      end
      local t0 = clock()
      local ok, err, kind = encode_and_stage(prop, "create", tool_id, extract_param_data(param))
      local dt = clock() - t0
      if dt > slow_threshold_s then
        slow_until_by_tool[tool_id] = clock() + slow_cooldown_s
        self.stats.skipped_slow_budget = self.stats.skipped_slow_budget + 1
        log_fn("MF3BRIDGE build preview for " .. tool_id .. " took " ..
          tostring(math.floor(dt * 1000)) .. "ms (>8ms): pausing create capture for 1s")
      end
      -- Odmowa tylko gdy kodek odrzucił kształt (nieobsługiwane pole), nigdy przy pustym podglądzie,
      -- braku bridge'a, błędzie etapu ani w zasięgu odtwarzania cudzych komend.
      if not ok and kind == "encode" and rs ~= nil and rs.session == "intercept" then
        self.stats.refused_unsupported = self.stats.refused_unsupported + 1
        if self.last_staged and self.last_staged.at == "create" then
          clear_pending_stage()
        end
        return false, err, veto_result(messages.unsupported)
      end
      return ok, err
    end

    if name == "builder.proposalApply" then
      if native ~= nil and type(native.in_replay_scope) == "function" and native.in_replay_scope() then
        self.stats.skipped_replay = self.stats.skipped_replay + 1
        return true, "in_replay_scope"
      end
      -- The command the game just executed was the one staged last: its dictionary strings are now
      -- known to the receiver (tree mode), and its size and timing are logged.
      local ls = self.last_staged
      if ls ~= nil and ls.wire ~= nil and ls.wire_info ~= nil then
        local committed = ls.wire:commit(ls.wire_info)
        if wire_logged < MAX_WIRE_LOG then
          wire_logged = wire_logged + 1
          local i = ls.wire_info
          pcall(diag_fn, string.format(
            "MF3BRIDGE build wire apply: via=%s bytes=%d nodes=%d defs=%d strings=%d committed=%d " ..
            "reflect_ms=%.2f validate_ms=%.2f encode_ms=%.2f | %s",
            tostring(ls.at), i.size or 0, i.nodes or 0, i.defs or 0, i.strings or 0, committed,
            (i.reflect_s or 0) * 1000, (i.validate_s or 0) * 1000, (i.encode_s or 0) * 1000,
            ls.wire:summary()))
          local okrf, rfm = pcall(require, "mf3_codec.refs")
          if not okrf then okrf, rfm = pcall(require, "mf3_bridge_1::/mf3_codec/refs.lua") end
          if okrf and type(rfm) == "table" then
            if i.refs_line then
              for _, l in ipairs(rfm.chunks("MF3BRIDGE refs describe", i.refs_line)) do pcall(diag_fn, l) end
            end
            if i.ids_line then
              for _, l in ipairs(rfm.chunks("MF3BRIDGE refs ids host", i.ids_line)) do pcall(diag_fn, l) end
            end
            if i.extras_line then
              for _, l in ipairs(rfm.chunks("MF3BRIDGE refs extras", i.extras_line)) do pcall(diag_fn, l) end
            end
          else
            if i.refs_line then pcall(diag_fn, "MF3BRIDGE " .. i.refs_line) end
            if i.ids_line then pcall(diag_fn, "MF3BRIDGE refs ids host: " .. i.ids_line) end
          end
          -- the classes the reflection learned so far (what `__members` reports in this game build),
          -- logged again whenever a new class appears; opaque paths show what could not be read
          local rf = ls.wire.reflector
          if rf.stats.classes_learned ~= wire_classes_logged then
            wire_classes_logged = rf.stats.classes_learned
            local lines = rf.describe(40)
            for li = 1, #lines do
              pcall(diag_fn, "MF3BRIDGE build wire class " .. li .. "/" .. #lines .. ": " .. lines[li])
            end
            if #rf.opaque_paths > 0 then
              pcall(diag_fn, "MF3BRIDGE build wire opaque: " .. table.concat(rf.opaque_paths, " "))
            end
          end
        end
      end
      -- the cost that travels with this build (tree mode, D-123): "-" when none was carried
      local sent_costs = (ls ~= nil and ls.wire_info ~= nil and ls.wire_info.money) or "-"
      if clear_pending_stage() then
        self.stats.cleared_apply = self.stats.cleared_apply + 1
      end
      self.stats.applied = self.stats.applied + 1
      if self.stats.applied <= 50 then
        -- What the builder's game paid (the proposal data's costs) and how many constructions the build
        -- removes: the two sides of the money comparison (round 7: the balances of the two instances
        -- differed after demolitions and a road through buildings).
        local okc, money = pcall(function()
          local data = extract_param_data(param)
          local prop = extract_param_proposal(param)
          local costs = data ~= nil and tonumber(safe_get(data, "costs")) or nil
          local rm = prop ~= nil and safe_get(prop, "toRemove") or nil
          local n_rm = 0
          if rm ~= nil then
            local okn, len = pcall(function() return #rm end)
            if okn and type(len) == "number" then n_rm = len end
          end
          return " costs=" .. tostring(costs) .. " sent_costs=" .. tostring(sent_costs) .. " to_remove=" .. n_rm
        end)
        pcall(diag_fn, "MF3BRIDGE build apply id=" .. tool_id ..
          " n=" .. tostring(self.stats.applied) .. (okc and money or ""))
      end
      return true, "applied"
    end

    return false, "ignored"
  end

  return self
end

return M
