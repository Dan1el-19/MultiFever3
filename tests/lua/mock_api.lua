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
  local api = { type = {}, cmd = { debug = {} }, made = {}, sent = {}, enum_values = {} }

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
      else
        ctor.new = function() return { __struct = name } end
      end
    end
  end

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
