-- Generator losowych danych komend o kształcie zwracanym przez gettery gry.
local schema = require("mf3_codec.schema")

local M = {}

local SPECIAL = { 0, -0.0, 1, -1, 0.1, 1e-310, 1.7976931348623157e308, 123456.789, -2 ^ 40, 3.4028234663852886e38 }

local function gen(t, rng, spec, depth)
  if type(spec) == "string" then
    if spec == "entity" then return rng.int(-1, 1000000) end
    if spec == "int" then
      if rng.int(0, 3) == 0 then return rng.int(-2 ^ 40, 2 ^ 40) end
      return rng.int(-5, 100)
    end
    if spec == "num" then
      if rng.int(0, 5) == 0 then return SPECIAL[rng.int(1, #SPECIAL)] end
      return (rng.float() - 0.5) * 10 ^ rng.int(-3, 6)
    end
    if spec == "bool" then return rng.int(0, 1) == 1 end
    if spec == "str" then
      local n = rng.int(0, 24)
      local b = {}
      for i = 1, n do b[i] = string.char(rng.int(0, 255)) end
      return table.concat(b)
    end
    if spec == "any" then return M.any(rng, 0) end
  end
  local kind, arg = spec[1], spec[2]
  if kind == "list" then
    local n = rng.int(0, 3)
    local out = {}
    for i = 1, n do out[i] = gen(t, rng, arg, depth + 1) end
    return out
  elseif kind == "opt" then
    if rng.int(0, 1) == 0 then return nil end
    return gen(t, rng, arg, depth + 1)
  elseif kind == "struct" then
    if arg == "ProposalConstruction" then
      local tr = {}
      if rng.int(0, 1) == 1 then
        for i = 1, 16 do tr[i] = (i % 5 == 1) and 1 or 0 end
      end
      return {
        fileName = "station/rail/modular_station.con",
        params = { seed = rng.int(1, 50000), size = rng.int(1, 4) },
        transf = tr,
        playerEntity = rng.int(0, 1) == 0 and -1 or rng.int(1, 100),
        name = "con_" .. rng.int(1, 999),
        setAsHeadquarterHack = rng.int(0, 1) == 1,
      }
    end
    local out = {}
    for _, f in ipairs(schema.structs[arg].fields) do out[f[1]] = gen(t, rng, f[2], depth + 1) end
    if arg == "SimpleProposal" then
      local key = rng.int(1, 20)
      for i = 1, #out.old2new do
        out.old2new[i].key = key
        key = key + rng.int(1, 10)
      end
      out.old2newByRank = {}
    elseif arg == "SimpleStreetProposal" then
      for _, k in ipairs({ "new2oldSegments", "old2newSegments", "new2oldNodes", "old2newNodes" }) do
        local key = rng.int(1, 20)
        for i = 1, #out[k] do
          out[k][i].key = key
          key = key + rng.int(1, 10)
        end
      end
      out.nodeConfigsToAdd = {}
      for i = 1, rng.int(0, 2) do
        out.nodeConfigsToAdd[i] = gen(t, rng, { "struct", "ProposalNodeConfig" }, depth + 1)
      end
    elseif arg == "BaseNodeConfig" then
      out.trafficLightPreference = rng.int(-1, 2)
      if not out.userModifiedTrafficLightStates then
        out.trafficLightConfig = nil
      end
    elseif arg == "ProposalEdgeComp" then
      out.type = rng.int(0, 2)
      out.roadType = rng.int(-1, 1)
      out.objects = {}
      for i = 1, rng.int(0, 2) do
        out.objects[i] = { entity = rng.int(-400000005, 500), side = rng.int(0, 2) }
      end
      if #out.laneConfigs == 0 then
        out.laneConfigs[1] = gen(t, rng, { "struct", "LaneConfig" }, depth + 1)
      end
    elseif arg == "ProposalSegment" then
      out.type = rng.int(-1, 1)
      out.precedenceNode0 = rng.int(-1, 2)
      out.precedenceNode1 = rng.int(-1, 2)
    end
    return out
  elseif kind == "enum" then
    local names = schema.enums[arg].names
    return names[rng.int(1, #names)]
  elseif kind == "flags" then
    local out = {}
    for _, n in ipairs(schema.enums[arg].names) do out[n] = rng.int(0, 1) == 1 end
    return out
  end
  error("spec " .. tostring(kind))
end

function M.any(rng, depth)
  local pick = rng.int(0, depth >= 3 and 4 or 6)
  if pick == 0 then return nil end
  if pick == 1 then return rng.int(0, 1) == 1 end
  if pick == 2 then return rng.int(-1000, 1000) + (rng.int(0, 1) == 1 and 0.5 or 0) end
  if pick == 3 or pick == 4 then
    local n = rng.int(0, 8)
    local b = {}
    for i = 1, n do b[i] = string.char(rng.int(0, 255)) end
    return table.concat(b)
  end
  local out = {}
  for i = 1, rng.int(0, 3) do out[i] = M.any(rng, depth + 1) or 0 end
  for _ = 1, rng.int(0, 3) do
    local k
    if rng.int(0, 1) == 0 then k = "k" .. rng.int(0, 50) else k = rng.int(-3, 9) + (rng.int(0, 3) == 0 and 0.25 or 0) end
    out[k] = M.any(rng, depth + 1) or true
  end
  return out
end

--- Zwraca (data, values): data = to co zwróciłyby gettery (z `sub` i aliasami),
--- values = oczekiwane zdekodowane wartości według nazw pól schematu.
function M.make(t, rng, c, alias_index)
  local data, values = {}, {}
  for _, f in ipairs(c.fields) do
    local v = gen(t, rng, f.type, 0)
    values[f.name] = v
    local names = f.get or { f.name }
    local key = names[alias_index and math.min(alias_index, #names) or 1]
    if f.sub then
      if v ~= nil then data[key] = { [f.sub] = v } end
    else
      data[key] = v
    end
  end
  return data, values
end

--- Odwrotność make: z wartości po nazwach pól buduje dane takie jak z getterów
--- (pole `sub` zawijane, nazwa gettera = pierwsza z listy `get`).
function M.data_from_values(c, values)
  local data = {}
  for _, f in ipairs(c.fields) do
    local v = values[f.name]
    if v ~= nil then
      local key = (f.get or { f.name })[1]
      if f.sub then data[key] = { [f.sub] = v } else data[key] = v end
    end
  end
  return data
end

return M
