-- mf3_codec.reflect: complete reflective dump of native (LuaBridge) objects into plain Lua trees,
-- with a per-class field cache (Lua 5.2, zero globals, AGENTS.md §2.6).
--
-- Why (D-113): the hand-written extraction in proposal.lua only reads fields somebody already knew
-- about, and every in-game test of type 52 exposed one more (laneConfigs, nodeConfigsToAdd, context,
-- ...). The dump reads *every* data member the engine reports through `__members` and leaves the
-- decision of which of them matter to the replay side.
--
-- Cost model (prior art: MPFever issue "failed field read = crash dump of ~0.1 s"): a read that
-- throws is expensive, so each native class (identified by its metatable) is probed exactly once.
-- The first real object of a class teaches the cache which members are data, which are methods and
-- which fail to read; every later object of the class is read from the cached list with no probing.
-- The cache lives in RAM only and is filled on first real use (no preload, no artificial builds).
--
-- Rules for reading native objects:
--   * a member list comes from rawget(metatable, "__members") (array of names or name->truthy map;
--     function-valued members are methods and are skipped after the first read);
--   * a class without members that answers `#` is a list (index 1..n); a class without members
--     whose element 16 is a number is a fixed 16 element matrix;
--   * a class without members and without `#` is walked with pairs() inside pcall and never
--     indexed by key (indexing a native map inserts the key and corrupts the live object);
--   * anything else is opaque and is reported once, not guessed.

local M = {}

M.LIMITS = {
  max_depth = 24,
  max_nodes = 400000,
  max_list = 100000,
  max_map = 100000,
  max_opaque_paths = 8,
}

local type, pairs, pcall, tostring, getmetatable, rawget =
  type, pairs, pcall, tostring, getmetatable, rawget
local os_clock = os.clock

local function sorted_names(mem)
  local names, seen = {}, {}
  local n = #mem
  for i = 1, n do
    local v = mem[i]
    if type(v) == "string" and not seen[v] then
      seen[v] = true
      names[#names + 1] = v
    end
  end
  if n == 0 then
    for k, v in pairs(mem) do
      if type(k) == "string" and v and not seen[k] then
        seen[k] = true
        names[#names + 1] = k
      end
    end
  end
  table.sort(names)
  return names
end

--- Creates a reflector. opts: clock (function, default os.clock), on_event(text) for diagnostics,
--- skip = { [member_name] = true } member names never read on any class (known bad members).
function M.new(opts)
  opts = opts or {}
  local clock = opts.clock or os_clock
  local on_event = opts.on_event
  local skip_all = opts.skip or {}
  local limits = M.LIMITS

  local self = {
    classes = setmetatable({}, { __mode = "k" }), -- metatable -> class record
    stats = {
      dumps = 0,
      nodes = 0,
      classes_learned = 0,
      cache_hits = 0,    -- struct objects read from a cached member list
      probe_reads = 0,   -- reads made while learning a class
      failed_reads = 0,  -- reads that threw (each costs a crash dump in the game)
      opaque = 0,
      elapsed_s = 0,
    },
    opaque_paths = {},
  }

  local function event(text)
    if type(on_event) == "function" then pcall(on_event, text) end
  end

  local function mark_opaque(path)
    self.stats.opaque = self.stats.opaque + 1
    if #self.opaque_paths < limits.max_opaque_paths then
      self.opaque_paths[#self.opaque_paths + 1] = path
    end
  end

  local dump_value

  local function read_member(obj, name)
    local ok, v = pcall(function() return obj[name] end)
    return ok, v
  end

  local function dump_list(obj, n, depth, path, budget)
    if n > limits.max_list then return nil, path .. ": list of " .. n .. " exceeds the limit" end
    local out = {}
    for i = 1, n do
      local ok, v = read_member(obj, i)
      if not ok then
        self.stats.failed_reads = self.stats.failed_reads + 1
        return nil, path .. "[" .. i .. "]: read failed"
      end
      if v ~= nil then
        local dv, err = dump_value(v, depth + 1, path .. "[" .. i .. "]", budget)
        if err then return nil, err end
        out[i] = dv
      end
    end
    return out
  end

  local function classify(v, mt)
    -- returns the class record for a native object, learning it on first sight
    local cls = self.classes[mt]
    if cls ~= nil then return cls, true end
    cls = { kind = "opaque", names = nil, methods = {}, bad = {}, reads = 0 }
    local okm, mem = pcall(rawget, mt, "__members")
    if okm and type(mem) == "table" then
      local names = sorted_names(mem)
      if #names > 0 then
        cls.kind = "struct"
        cls.names = names
      end
    end
    if cls.kind == "opaque" then
      local okn, n = pcall(function() return #v end)
      if okn and type(n) == "number" and n > 0 then
        cls.kind = "list"
      else
        local ok16, v16 = pcall(function() return v[16] end)
        if ok16 and type(v16) == "number" then
          cls.kind = "matrix"
        elseif okn and type(n) == "number" then
          cls.kind = "list" -- empty list instance: still a list
        else
          cls.kind = "map"
        end
      end
    end
    self.classes[mt] = cls
    self.stats.classes_learned = self.stats.classes_learned + 1
    return cls, false
  end

  dump_value = function(v, depth, path, budget)
    budget.nodes = budget.nodes + 1
    if budget.nodes > limits.max_nodes then
      return nil, "dump too large (" .. budget.nodes .. " nodes)"
    end
    local tv = type(v)
    if tv == "nil" or tv == "boolean" or tv == "number" or tv == "string" then
      return v
    end
    if depth >= limits.max_depth then
      return nil, path .. ": nesting deeper than " .. limits.max_depth
    end

    if tv == "table" then
      local mt = getmetatable(v)
      -- plain tables are copied by value; a table whose metatable exposes members, an index,
      -- a length or pairs behaves like a native object (mocks, proxies) and is classified
      if mt == nil or type(mt) ~= "table" or
         (rawget(mt, "__members") == nil and rawget(mt, "__index") == nil and
          rawget(mt, "__len") == nil and rawget(mt, "__pairs") == nil) then
        local out = {}
        for k, x in pairs(v) do
          if type(k) == "number" or type(k) == "string" then
            local dv, err = dump_value(x, depth + 1, path .. "." .. tostring(k), budget)
            if err then return nil, err end
            out[k] = dv
          end
        end
        return out
      end
    elseif tv ~= "userdata" then
      return nil, path .. ": unsupported value of type " .. tv
    end

    local okmt, mt = pcall(getmetatable, v)
    if not okmt or type(mt) ~= "table" then
      mark_opaque(path)
      return nil
    end
    local cls, cached = classify(v, mt)
    if cached then self.stats.cache_hits = self.stats.cache_hits + 1 end

    if cls.kind == "struct" then
      local out = {}
      for _, name in ipairs(cls.names) do
        if not cls.methods[name] and not cls.bad[name] and not skip_all[name] then
          if not cached then self.stats.probe_reads = self.stats.probe_reads + 1 end
          local ok, x = read_member(v, name)
          if not ok then
            cls.bad[name] = true
            self.stats.failed_reads = self.stats.failed_reads + 1
            event("reflect: read of '" .. name .. "' failed at " .. path .. ", remembered as bad for this class")
          elseif type(x) == "function" then
            cls.methods[name] = true
          elseif x ~= nil then
            local dv, err = dump_value(x, depth + 1, path .. "." .. name, budget)
            if err then return nil, err end
            out[name] = dv
          end
        end
      end
      return out
    elseif cls.kind == "list" then
      local okn, n = pcall(function() return #v end)
      if not okn or type(n) ~= "number" then
        self.stats.failed_reads = self.stats.failed_reads + 1
        return nil, path .. ": length read failed"
      end
      return dump_list(v, n, depth, path, budget)
    elseif cls.kind == "matrix" then
      return dump_list(v, 16, depth, path, budget)
    elseif cls.kind == "map" then
      -- never index by key: walk with pairs inside pcall
      local out, count = {}, 0
      local okw, werr = pcall(function()
        for k, x in pairs(v) do
          count = count + 1
          if count > limits.max_map then error("map exceeds the limit", 0) end
          if type(k) == "number" or type(k) == "string" then
            local dv, err = dump_value(x, depth + 1, path .. "." .. tostring(k), budget)
            if err then error(err, 0) end
            out[k] = dv
          end
        end
      end)
      if not okw then return nil, path .. ": " .. tostring(werr) end
      return out
    end
    mark_opaque(path)
    return nil
  end

  --- Dumps `value` into a plain tree. Returns tree, or nil, error.
  --- An opaque native object becomes nil (and is counted in stats.opaque).
  function self.dump(value)
    local t0 = clock()
    local budget = { nodes = 0 }
    local ok, tree, err = pcall(dump_value, value, 0, "$", budget)
    self.stats.dumps = self.stats.dumps + 1
    self.stats.nodes = self.stats.nodes + budget.nodes
    self.stats.elapsed_s = self.stats.elapsed_s + (clock() - t0)
    if not ok then return nil, "dump raised: " .. tostring(tree) end
    if err then return nil, err end
    return tree, nil, budget.nodes
  end

  --- Cached member list of the class of `value` (diagnostics, probes): array of names or nil.
  function self.members_of(value)
    local okmt, mt = pcall(getmetatable, value)
    if not okmt or type(mt) ~= "table" then return nil end
    local cls = self.classes[mt]
    if cls == nil or cls.names == nil then return nil end
    local out = {}
    for _, n in ipairs(cls.names) do
      if not cls.methods[n] and not cls.bad[n] then out[#out + 1] = n end
    end
    return out
  end

  --- Learned classes as short lines for the diagnostic log (probe of `__members` in the game):
  --- "struct{a,b,c} methods=x,y bad=z", "list", "matrix", "map", "opaque". At most `max` lines
  --- (default 32), members cut at 60 names. Order is not stable between runs.
  function self.describe(max)
    local out = {}
    for _, cls in pairs(self.classes) do
      if #out >= (max or 32) then break end
      local line = cls.kind
      if cls.names ~= nil then
        local shown = {}
        for i, n in ipairs(cls.names) do
          if i > 60 then shown[#shown + 1] = "..." break end
          shown[#shown + 1] = n
        end
        line = line .. "{" .. table.concat(shown, ",") .. "}"
        local m, b = {}, {}
        for n in pairs(cls.methods) do m[#m + 1] = n end
        for n in pairs(cls.bad) do b[#b + 1] = n end
        table.sort(m)
        table.sort(b)
        if #m > 0 then line = line .. " methods=" .. table.concat(m, ",") end
        if #b > 0 then line = line .. " bad=" .. table.concat(b, ",") end
      end
      out[#out + 1] = line
    end
    table.sort(out)
    return out
  end

  --- Forgets all learned classes (tests, world reload where classes could differ).
  function self.reset()
    self.classes = setmetatable({}, { __mode = "k" })
  end

  return self
end

return M
