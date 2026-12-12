-- Atrapa api (api.type.*, api.cmd.*) zgodna z tealdef, tylko tyle ile potrzebuje kodek.
-- Obiekty struktur to zwykłe tabele z polem __struct (nazwa), wartości enumów to unikalne
-- tabele-wartownicy, więc test sprawdza także, że kodek używa api.type.enum.* a nie nazw.
local schema = require("mf3_codec.schema")

local M = {}

local function nested(root, path)
  local cur = root
  local parts = {}
  for p in path:gmatch("[^.]+") do parts[#parts + 1] = p end
  for i = 1, #parts - 1 do
    cur[parts[i]] = cur[parts[i]] or {}
    cur = cur[parts[i]]
  end
  return cur, parts[#parts]
end

function M.new(opts)
  opts = opts or {}
  local api = {
    type = {},
    cmd = { debug = {} },
    engine = { util = { getPlayer = function() return 1 end } },
    made = {},
    sent = {},
    enum_values = {},
  }

  -- enumy: api.type.<path>.<NAZWA> = wartownik
  for name, def in pairs(schema.enums) do
    local holder, last = nested(api.type, def.path)
    holder[last] = holder[last] or {}
    for _, n in ipairs(def.names) do
      local v = { __enum = name, name = n }
      holder[last][n] = v
      api.enum_values[v] = n
    end
  end

  local tf3_enums = {
    BaseEdgeType = { "NORMAL", "BRIDGE", "TUNNEL" },
    RoadType = { "TRACK", "STREET" },
    TrafficLightPreference = { "YES", "NO", "AUTO" },
    EdgeObjectType = { "STOP_LEFT", "STOP_RIGHT", "SIGNAL" },
    PrecedencePreference = { "YES", "NO", "AUTO" },
  }
  api.type.enum = api.type.enum or {}
  for ename, names in pairs(tf3_enums) do
    api.type.enum[ename] = api.type.enum[ename] or {}
    for _, n in ipairs(names) do
      local v = { __enum = ename, name = n }
      api.type.enum[ename][n] = v
      api.enum_values[v] = n
    end
  end

  local strict_allowed = {
    ProposalNodeComp = { position = true },
    ProposalEdgeComp = {
      node0 = true, node1 = true, tangent0 = true, tangent1 = true,
      type = true, typeIndex = true, roadType = true, roadTemplate = true,
      roadStyle = true, roadDevelopmentLocked = true, objects = true,
      position0 = true, position1 = true, distance = true,
      laneConfigs = true, edgeDecorations = true,
    },
    ProposalSegment = {
      entity = true, type = true, comp = true, streetEdge = true,
      playerOwned = true, emissionEmitter = true,
    },
    LaneConfig = {
      speed = true, width = true, height = true,
      forward = true, transportModes = true, offset = true,
    },
    LaneConnection = {
      segment0 = true, lane0 = true, segment1 = true, lane1 = true,
      withRoad = true, withTram = true,
    },
    BaseNodeConfig = {
      laneConnections = true, crosswalks = true, trafficLightPreference = true,
      trafficLightConfig = true, doubleSlipSwitch = true,
      userModifiedLaneConnections = true, userModifiedTrafficLightStates = true,
    },
    ProposalNodeConfig = { entity = true, comp = true },
    TrafficLightState = { lockedLanes = true, duration = true, minDuration = true, canSkip = true },
    TrafficLightConfig = { trafficLightType = true, states = true },
    BaseEdgeStreet = { precedenceNode0 = true, precedenceNode1 = true },
    PlayerOwned = { player = true },
  }

  local function copy_table(src)
    if type(src) ~= "table" or src.__enum ~= nil then return src end
    local out = {}
    for k, v in pairs(src) do out[k] = copy_table(v) end
    return out
  end

  local function make_strict_struct(struct_name, initial)
    local state = initial or { __struct = struct_name }
    if not opts.strict_tf3_userdata then
      return state
    end
    local allowed = strict_allowed[struct_name]
    local proxy = {}
    setmetatable(proxy, {
      __index = function(_, k)
        return state[k]
      end,
      __newindex = function(_, k, v)
        if allowed and not allowed[k] then
          error("strict TF3 userdata: invalid field " .. tostring(struct_name) .. "." .. tostring(k), 2)
        end
        state[k] = v
      end,
      __pairs = function()
        return pairs(state)
      end,
    })
    return proxy
  end

  local function make_copy_on_read_proxy(state, cor_fields)
    local cor_set = {}
    for k, sub in pairs(cor_fields) do
      cor_set[k] = true
      if type(sub) == "string" then
        state[k] = make_strict_struct(sub, { __struct = sub })
      end
    end
    local proxy = {}
    setmetatable(proxy, {
      __index = function(_, k)
        local v = state[k]
        if cor_set[k] and type(v) == "table" and not opts.strict_tf3_userdata then
          return copy_table(v)
        end
        return v
      end,
      __newindex = function(_, k, v)
        if opts.strict_tf3_userdata then
          local allowed = strict_allowed[state.__struct]
          if allowed and not allowed[k] then
            error("strict TF3 userdata: invalid field " .. tostring(state.__struct) .. "." .. tostring(k), 2)
          end
        end
        if cor_set[k] and type(v) == "table" and not opts.strict_tf3_userdata then
          state[k] = copy_table(v)
        else
          state[k] = v
        end
      end,
      __pairs = function()
        return pairs(state)
      end,
    })
    return proxy
  end

  -- struktury
  for name, def in pairs(schema.structs) do
    if not (opts.missing and opts.missing[def.ctor]) then
      local holder, last = nested(api.type, def.ctor)
      holder[last] = holder[last] or {}
      local ctor = holder[last]
      if def.new == "positional" then
        ctor.new = function(...)
          local obj = { __struct = name }
          for i, f in ipairs(def.fields) do obj[f[1]] = (select(i, ...)) end
          return obj
        end
      elseif name == "SimpleProposal" then
        ctor.new = function() return make_copy_on_read_proxy({ __struct = name }, { streetProposal = false }) end
      elseif name == "ProposalNode" then
        ctor.new = function() return make_copy_on_read_proxy({ __struct = name }, { comp = "ProposalNodeComp" }) end
      elseif name == "ProposalSegment" then
        ctor.new = function()
          return make_copy_on_read_proxy({ __struct = name }, {
            comp = "ProposalEdgeComp",
            streetEdge = "BaseEdgeStreet",
            playerOwned = false,
          })
        end
      elseif name == "ProposalNodeConfig" then
        ctor.new = function()
          return make_copy_on_read_proxy({ __struct = name }, { comp = "BaseNodeConfig" })
        end
      elseif name == "LaneConfig" then
        ctor.new = function()
          local tm_store = {}
          for j = 0, 15 do tm_store[j] = false end
          local state = { __struct = name, transportModes = tm_store }
          if not opts.simulate_transport_modes_shift then
            return state
          end
          local proxy = {}
          setmetatable(proxy, {
            __index = function(_, k)
              if k == "transportModes" then
                local copy = {}
                for j = 0, 15 do copy[j] = tm_store[j] == true end
                return copy
              end
              return state[k]
            end,
            __newindex = function(_, k, v)
              if k == "transportModes" and type(v) == "table" then
                -- Simulate FUN_141a61870 iterating Lua 5.2 table via lua_next (1..15 before 0):
                -- writing keys 1..16 lands in bits 0..15; writing keys 0..15 shifts bits down by 1.
                local order = {}
                for q = 1, 32 do
                  if v[q] ~= nil then order[#order + 1] = v[q] == true end
                end
                if v[0] ~= nil then order[#order + 1] = v[0] == true end
                local next_store = {}
                for j = 0, 15 do next_store[j] = order[j + 1] == true end
                tm_store = next_store
                return
              end
              state[k] = v
            end,
            __pairs = function() return pairs(state) end,
          })
          return proxy
        end
      elseif strict_allowed[name] then
        ctor.new = function() return make_strict_struct(name) end
      else
        ctor.new = function() return { __struct = name } end
      end
    end
  end
  api.type.BaseEdgeStreet = {
    new = function() return make_strict_struct("BaseEdgeStreet") end,
  }
  api.type.PlayerOwned = {
    new = function() return make_strict_struct("PlayerOwned") end,
  }
  api.type.Vec4f = {
    new = function(x, y, z, w) return { __struct = "Vec4f", x = x, y = y, z = z, w = w } end,
  }
  api.type.Mat4f = {
    new = function(v1, v2, v3, v4)
      return {
        v1.x, v1.y, v1.z, v1.w,
        v2.x, v2.y, v2.z, v2.w,
        v3.x, v3.y, v3.z, v3.w,
        v4.x, v4.y, v4.z, v4.w,
      }
    end,
  }

  api.type.ComponentType = { BASE_NODE_CONFIG = 17 }
  api.engine = {
    util = {
      getPlayer = function() return opts.player_entity or 27060 end,
    },
    getComponent = function(ent, ctype)
      if ctype == api.type.ComponentType.BASE_NODE_CONFIG and opts.existing_node_configs then
        return opts.existing_node_configs[ent]
      end
      return nil
    end,
  }

  -- Native Proposal and the engine's removal proposal (MPFever's native form, D-121).
  api.removal_calls = {}
  if opts.native_api then
    api.type.Proposal = {
      new = function() return { __struct = "Proposal", proposal = {}, toRemove = {}, toAdd = {} } end,
    }
    api.engine.util.proposal = {
      makeSegmentsRemoveProposal = function(ids)
        api.removal_calls[#api.removal_calls + 1] = ids
        local segs, nodes = {}, {}
        for i, e in ipairs(ids) do segs[i] = { entity = e } end
        for _, e in ipairs(opts.engine_extra_segments or {}) do segs[#segs + 1] = { entity = e } end
        for i, e in ipairs(opts.engine_removed_nodes or {}) do nodes[i] = { entity = e } end
        return {
          __struct = "Proposal",
          proposal = { removedSegments = segs, removedNodes = nodes },
          toRemove = {},
          toAdd = {},
        }
      end,
    }
  end

  local default_lanes = {
    { speed = 50, width = 4, height = 0.3, forward = false, transportModes = { [0] = true }, offset = -6 },
    { speed = 50, width = 4, height = 0.3, forward = false, transportModes = { [1] = true, [2] = true, [3] = true, [4] = true }, offset = -2 },
    { speed = 50, width = 4, height = 0.3, forward = true, transportModes = { [1] = true, [2] = true, [3] = true, [4] = true }, offset = 2 },
    { speed = 50, width = 4, height = 0.3, forward = true, transportModes = { [0] = true }, offset = 6 },
  }
  local template_names = {
    "standard/town_large_two_lane_old.lua",
    "standard/town_small_new.lua",
    "infrastructure/street/country/country_new_small.street_template",
  }
  local templates_by_id = {}
  local templates_by_name = {}
  if not opts.disable_street_templates then
    for idx, tname in ipairs(template_names) do
      local lanes = (opts.templates and opts.templates[tname]) or default_lanes
      templates_by_id[idx - 1] = { laneConfigs = lanes }
      templates_by_name[tname] = idx - 1
    end
    if opts.templates then
      for tname, lanes in pairs(opts.templates) do
        if templates_by_name[tname] == nil then
          local nid = #template_names
          template_names[#template_names + 1] = tname
          templates_by_id[nid] = { laneConfigs = lanes }
          templates_by_name[tname] = nid
        end
      end
    end
  end
  api.res = {
    streetTemplateRep = {
      find = function(name) return templates_by_name[name] or -1 end,
      get = function(idx) return templates_by_id[idx] end,
    },
  }

  -- fabryki komend
  for _, c in ipairs(schema.commands) do
    if c.maker and not c.unsupported then
      local holder = c.debug and api.cmd.debug or api.cmd
      holder[c.maker] = function(...)
        local n = select("#", ...)
        if c.id == 52 and (opts.strict_tf3_userdata or opts.strict_tf3_proposals) then
          local sp = ...
          local ssp = sp and sp.streetProposal or nil
          if ssp ~= nil then
            local nodes = ssp.nodesToAdd or {}
            local edges = ssp.edgesToAdd or {}
            local bv_entities = {}
            local node_entities = {}
            local edge_entities = {}
            -- [BIN] TF3 40444 street_util::CreateShapes (FUN_14265f4a0, construction_util_street.cpp:1496 & 1502):
            -- nodeShapes and edgeShapes both emplace into the same boundingVolumes unordered_map
            -- keyed by ecs::Entity and assert pr.second. Node and edge IDs must be mutually disjoint.
            for i = 1, #nodes do
              local ne = nodes[i].entity
              if type(ne) ~= "number" then
                error("strict TF3 proposal: nodesToAdd entity not integer: " .. tostring(ne), 2)
              end
              if bv_entities[ne] then
                error("strict TF3 proposal: street_util::CreateShapes: Assertion 'pr.second' failed (duplicate node " .. tostring(ne) .. ")", 2)
              end
              bv_entities[ne] = "node"
              node_entities[ne] = true
            end
            for i = 1, #edges do
              local se = edges[i]
              local ee = se.entity
              if type(ee) ~= "number" then
                error("strict TF3 proposal: edgesToAdd entity not integer: " .. tostring(ee), 2)
              end
              if bv_entities[ee] then
                error("strict TF3 proposal: street_util::CreateShapes: Assertion 'pr.second' failed (edge " .. tostring(ee) .. " collides with " .. tostring(bv_entities[ee]) .. ")", 2)
              end
              bv_entities[ee] = "edge"
              edge_entities[ee] = true
              if type(se.comp.node0) == "number" and se.comp.node0 < 0 and not node_entities[se.comp.node0] then
                error("strict TF3 proposal: edgesToAdd[" .. i .. "].node0 missing from nodesToAdd: " .. tostring(se.comp.node0), 2)
              end
              if type(se.comp.node1) == "number" and se.comp.node1 < 0 and not node_entities[se.comp.node1] then
                error("strict TF3 proposal: edgesToAdd[" .. i .. "].node1 missing from nodesToAdd: " .. tostring(se.comp.node1), 2)
              end
              if se.type == 0 and (se.comp.laneConfigs == nil or #se.comp.laneConfigs == 0) then
                error("strict TF3 proposal: StreetGeometry::SidewalkIdx0: Assertion '!laneConfigs.empty()' failed", 2)
              end
            end
            -- [BIN] TF3 40444 scripting::Convert (FUN_1410d9570, proposal_util.cpp:189):
            -- eo.edgeEntity.GetId() < 0 && eo.edgeEntity.GetId() >= -(int)addedSegments.size()
            for _, eo in ipairs(ssp.edgeObjectsToAdd or {}) do
              if type(eo.edgeEntity) ~= "number" or eo.edgeEntity >= 0 or eo.edgeEntity < -#edges or not edge_entities[eo.edgeEntity] then
                error("strict TF3 proposal: eo.edgeEntity out of range: " .. tostring(eo.edgeEntity), 2)
              end
            end
            for _, nc in ipairs(ssp.nodeConfigsToAdd or {}) do
              if type(nc.entity) == "number" and nc.entity < 0 and not node_entities[nc.entity] then
                error("strict TF3 proposal: nodeConfigsToAdd negative entity missing from nodesToAdd: " .. tostring(nc.entity), 2)
              end
              local lcs = nc.comp and nc.comp.laneConnections or {}
              for _, lc in ipairs(lcs) do
                if type(lc.segment0) == "number" and lc.segment0 < 0 and not edge_entities[lc.segment0] then
                  error("strict TF3 proposal: LaneConnection.segment0 missing from edgesToAdd: " .. tostring(lc.segment0), 2)
                end
                if type(lc.segment1) == "number" and lc.segment1 < 0 and not edge_entities[lc.segment1] then
                  error("strict TF3 proposal: LaneConnection.segment1 missing from edgesToAdd: " .. tostring(lc.segment1), 2)
                end
              end
            end
          end
        end
        local obj = { __cmd = c.name, args = { n = n, ... } }
        api.made[#api.made + 1] = obj
        return obj
      end
    end
  end
  api.cmd.sendCommand = function(cmd, callback)
    if opts.send_error then error(opts.send_error) end
    api.sent[#api.sent + 1] = cmd
    if callback ~= nil then
      api.callbacks = api.callbacks or {}
      api.callbacks[#api.callbacks + 1] = callback
    end
  end
  return api
end

--- Zamienia obiekt zbudowany przez kodek na czyste drzewo wartości (jak z decode).
function M.flatten(api, v)
  if type(v) ~= "table" then return v end
  if api.enum_values[v] then return api.enum_values[v] end
  local out = {}
  for k, x in pairs(v) do
    if k ~= "__struct" then
      local key = k
      if type(k) == "table" and api.enum_values[k] then key = api.enum_values[k] end
      out[key] = M.flatten(api, x)
    end
  end
  return out
end

return M
