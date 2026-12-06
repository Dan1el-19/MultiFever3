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
    RoadType = { "STREET", "TRACK" },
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
    },
    ProposalSegment = {
      entity = true, type = true, comp = true, streetEdge = true,
      playerOwned = true, emissionEmitter = true,
    },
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

  -- fabryki komend
  for _, c in ipairs(schema.commands) do
    if c.maker and not c.unsupported then
      local holder = c.debug and api.cmd.debug or api.cmd
      holder[c.maker] = function(...)
        local n = select("#", ...)
        local obj = { __cmd = c.name, args = { n = n, ... } }
        api.made[#api.made + 1] = obj
        return obj
      end
    end
  end
  api.cmd.sendCommand = function(cmd)
    if opts.send_error then error(opts.send_error) end
    api.sent[#api.sent + 1] = cmd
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
