-- mf3_codec.codec: serializacja i odtwarzanie komend api.cmd (Lua 5.2).
--
-- Format cmd_data (kategoria API_CMD w CMD_SUBMIT, docs/CMD_CODEC.md):
--   u8  codec_version (schema.CODEC_VERSION)
--   u16 type_id       (indeks wariantu CmdData z command_layer_40444.md, 0..62)
--   pola komendy w kolejności ze schema.commands[type_id].fields
-- Dekoder wymaga zużycia dokładnie całego bufora i kanonicznej kolejności kluczy tabel
-- (encode(decode(x)) == x), więc ten sam ładunek daje ten sam stan u wszystkich klientów.
--
-- Kodek nie ma stanu globalnego i nie zakłada niczego o api poza tym, co jest wprost
-- opisane w tealdef (api.type.*, api.cmd.make*Cmd, api.cmd.sendCommand).

-- Sąsiednie moduły: zwykłe `require` (testy, package.path) albo, w grze, nazwa z identyfikatorem
-- moda i końcówką .lua (wyszukiwarka z base/init.lua przyjmuje tylko nazwy z .lua lub .tl;
-- test w grze PR 25, 2026-12-02). Kodek jest dostarczany w modzie mf3_bridge_1.
local function require_sibling(name)
  local ok, mod = pcall(require, "mf3_codec." .. name)
  if ok and type(mod) == "table" then return mod end
  local ok_game, mod_game = pcall(require, "mf3_bridge_1::/mf3_codec/" .. name .. ".lua")
  if ok_game and type(mod_game) == "table" then return mod_game end
  error("mf3_codec." .. name .. " not found: " .. tostring(mod) .. " | " .. tostring(mod_game), 0)
end

local wire = require_sibling("wire")
local schema = require_sibling("schema")
local proposal = require_sibling("proposal")
local build_wire = require_sibling("build_wire")
local refs = require_sibling("refs")
local money = require_sibling("money")

local M = {}
M.money = money -- the build cost carried with type 52 (D-123), used by the capture

M.MAX_CMD_DATA = 512 * 1024 -- sufit z PROTOCOL.md (MAX_CMD_DATA)
M.MAX_ANY_DEPTH = 16
M.MAX_ANY_NODES = 65536

local unpack = table.unpack or unpack
local floor = math.floor

-- ------------------------------------------------------------------ pomocnicze

local function size_min(spec)
  if type(spec) == "string" then
    if spec == "entity" then return 4 end
    if spec == "int" or spec == "num" then return 8 end
    if spec == "str" then return 4 end
    return 1 -- bool, any
  end
  local kind = spec[1]
  if kind == "list" then return 4 end
  if kind == "opt" or kind == "enum" then return 1 end
  if kind == "flags" then return 4 end
  if kind == "struct" then
    local total = 0
    for _, f in ipairs(schema.structs[spec[2]].fields) do total = total + size_min(f[2]) end
    return total
  end
  error("nieznany spec: " .. tostring(kind))
end

local function safe_get(obj, key)
  local ok, v = pcall(function() return obj[key] end)
  if ok then return v end
  return nil
end

local function bytes_less(a, b)
  local n = #a < #b and #a or #b
  for i = 1, n do
    local x, y = a:byte(i), b:byte(i)
    if x ~= y then return x < y end
  end
  return #a < #b
end

local function default_ctx(ctx)
  ctx = ctx or {}
  if not ctx.list_len then
    ctx.list_len = function(l)
      if type(l) == "table" then return #l end
      return nil
    end
  end
  if not ctx.list_get then ctx.list_get = function(l, i) return l[i] end end
  return ctx
end

local function enum_index(def, name)
  for i = 1, #def.names do
    if def.names[i] == name then return i - 1 end
  end
  return nil
end

--- api.type.<a>.<b>... ; zwraca nil, opis gdy brak.
local function resolve(api, path)
  local cur = api and api.type
  if cur == nil then return nil, "brak api.type" end
  for part in path:gmatch("[^.]+") do
    cur = safe_get(cur, part)
    if cur == nil then return nil, "brak api.type." .. path end
  end
  return cur
end

-- ------------------------------------------------------------- znakowane `any`

local ANY_NIL, ANY_FALSE, ANY_TRUE, ANY_NUM, ANY_STR, ANY_TABLE = 0, 1, 2, 3, 4, 5

local function enc_any(w, v, depth, budget)
  budget.n = budget.n + 1
  if budget.n > M.MAX_ANY_NODES then return false, "za dużo węzłów any" end
  local t = type(v)
  if v == nil then
    w:u8(ANY_NIL)
  elseif t == "boolean" then
    w:u8(v and ANY_TRUE or ANY_FALSE)
  elseif t == "number" then
    w:u8(ANY_NUM)
    w:f64(v)
  elseif t == "string" then
    w:u8(ANY_STR)
    w:str(v)
  elseif t == "table" then
    if depth >= M.MAX_ANY_DEPTH then return false, "tabela zbyt głęboka (cykl?)" end
    local n = 0
    while v[n + 1] ~= nil do n = n + 1 end
    local nums, strs = {}, {}
    for k in pairs(v) do
      local kt = type(k)
      if kt == "number" then
        if not (k == floor(k) and k >= 1 and k <= n) then nums[#nums + 1] = k end
      elseif kt == "string" then
        strs[#strs + 1] = k
      else
        return false, "klucz tabeli typu " .. kt .. " nieobsługiwany"
      end
    end
    table.sort(nums)
    table.sort(strs, bytes_less)
    w:u8(ANY_TABLE)
    w:u32(n)
    for i = 1, n do
      local ok, err = enc_any(w, v[i], depth + 1, budget)
      if not ok then return false, "[" .. i .. "]" .. err end
    end
    w:u32(#nums + #strs)
    for _, k in ipairs(nums) do
      w:u8(ANY_NUM)
      w:f64(k)
      local ok, err = enc_any(w, v[k], depth + 1, budget)
      if not ok then return false, "[" .. tostring(k) .. "]" .. err end
    end
    for _, k in ipairs(strs) do
      w:u8(ANY_STR)
      w:str(k)
      local ok, err = enc_any(w, v[k], depth + 1, budget)
      if not ok then return false, "." .. k .. err end
    end
  else
    return false, ": typ " .. t .. " nieobsługiwany w any"
  end
  if w.err then return false, ": " .. w.err end
  return true
end

local function dec_any(r, depth, budget)
  budget.n = budget.n + 1
  if budget.n > M.MAX_ANY_NODES then return false, "za dużo węzłów any" end
  local tag = r:u8()
  if tag == nil then return false, r.err end
  if tag == ANY_NIL then return true, nil end
  if tag == ANY_FALSE then return true, false end
  if tag == ANY_TRUE then return true, true end
  if tag == ANY_NUM then
    local v = r:f64()
    if v == nil then return false, r.err end
    return true, v
  end
  if tag == ANY_STR then
    local v = r:str()
    if v == nil then return false, r.err end
    return true, v
  end
  if tag == ANY_TABLE then
    if depth >= M.MAX_ANY_DEPTH then return false, "tabela zbyt głęboka" end
    local n = r:count(1)
    if n == nil then return false, r.err end
    local t = {}
    for i = 1, n do
      local ok, v = dec_any(r, depth + 1, budget)
      if not ok then return false, v end
      if v == nil then return false, "nil w części tablicowej" end
      t[i] = v
    end
    local h = r:count(2)
    if h == nil then return false, r.err end
    local prev_kind, prev
    for _ = 1, h do
      local ktag = r:u8()
      if ktag == nil then return false, r.err end
      local key
      if ktag == ANY_NUM then
        key = r:f64()
        if key == nil then return false, r.err end
        if key ~= key then return false, "NaN jako klucz" end
        if key == floor(key) and key >= 1 and key <= n then return false, "klucz w części tablicowej" end
        if prev_kind == ANY_STR then return false, "klucze poza kolejnością kanoniczną" end
        if prev_kind == ANY_NUM and not (key > prev) then return false, "klucze poza kolejnością kanoniczną" end
      elseif ktag == ANY_STR then
        key = r:str()
        if key == nil then return false, r.err end
        if prev_kind == ANY_STR and not bytes_less(prev, key) then
          return false, "klucze poza kolejnością kanoniczną"
        end
      else
        return false, "klucz o złym tagu " .. ktag
      end
      prev_kind, prev = ktag, key
      local ok, v = dec_any(r, depth + 1, budget)
      if not ok then return false, v end
      if v == nil then return false, "nil jako wartość klucza" end
      t[key] = v
    end
    return true, t
  end
  return false, "nieznany tag any " .. tag
end

-- --------------------------------------------------------------------- kodowanie

local enc

local function enc_struct(w, name, raw, ctx)
  local def = schema.structs[name]
  if raw == nil then return false, ": brak wartości (" .. name .. ")" end
  for _, f in ipairs(def.fields) do
    local ok, err = enc(w, f[2], safe_get(raw, f[1]), ctx)
    if not ok then return false, "." .. f[1] .. err end
  end
  return true
end

-- wartość enuma z gry (userdata/liczba) -> nazwa; bez api (testy) wartość jest nazwą
local function enum_name(def, raw, ctx)
  if ctx.api then
    local holder, err = resolve(ctx.api, def.path)
    if holder == nil then return nil, err end
    for _, n in ipairs(def.names) do
      if raw == safe_get(holder, n) then return n end
    end
    return nil
  end
  if type(raw) == "string" and enum_index(def, raw) then return raw end
  return nil
end

enc = function(w, spec, raw, ctx)
  local ok
  if type(spec) == "string" then
    if spec == "entity" then
      ok = w:i32(raw)
    elseif spec == "int" then
      ok = w:i64(raw)
    elseif spec == "num" then
      ok = w:f64(raw)
    elseif spec == "bool" then
      ok = w:bool(raw)
    elseif spec == "str" then
      ok = w:str(raw)
    elseif spec == "any" then
      return enc_any(w, raw, 0, { n = 0 })
    else
      error("nieznany prymityw " .. spec)
    end
    if not ok then return false, ": " .. w.err end
    return true
  end
  local kind, arg = spec[1], spec[2]
  if kind == "list" then
    if raw == nil then return false, ": brak listy" end
    local n = ctx.list_len(raw)
    if type(n) ~= "number" then return false, ": nie da się odczytać długości listy" end
    if not w:u32(n) then return false, ": " .. w.err end
    for i = 1, n do
      local ok2, err = enc(w, arg, ctx.list_get(raw, i), ctx)
      if not ok2 then return false, "[" .. i .. "]" .. err end
    end
    return true
  elseif kind == "opt" then
    if raw == nil then
      w:u8(0)
      return true
    end
    w:u8(1)
    return enc(w, arg, raw, ctx)
  elseif kind == "struct" then
    return enc_struct(w, arg, raw, ctx)
  elseif kind == "enum" then
    local def = schema.enums[arg]
    local nm, err = enum_name(def, raw, ctx)
    if not nm then return false, ": wartość enuma " .. arg .. " nieznana" .. (err and (" (" .. err .. ")") or "") end
    w:u8(enum_index(def, nm))
    return true
  elseif kind == "flags" then
    if raw == nil then return false, ": brak mapy flag" end
    local def = schema.enums[arg]
    local holder
    if ctx.api then
      local err
      holder, err = resolve(ctx.api, def.path)
      if holder == nil then return false, ": " .. err end
    end
    local mask, bit = 0, 1
    for _, n in ipairs(def.names) do
      local v
      if holder then v = safe_get(raw, safe_get(holder, n)) else v = safe_get(raw, n) end
      if v == true then
        mask = mask + bit
      elseif v ~= false and v ~= nil then
        return false, ": flaga " .. n .. " nie jest bool"
      end
      bit = bit * 2
    end
    w:u32(mask)
    return true
  end
  error("nieznany spec " .. tostring(kind))
end

local function field_raw(c, f, data)
  local names = f.get or { f.name }
  local v
  for _, n in ipairs(names) do
    v = safe_get(data, n)
    if v ~= nil then break end
  end
  if f.sub and v ~= nil then v = safe_get(v, f.sub) end
  return v
end

local function unsupported_reason(c)
  local where = c.local_only and " (wykonywana lokalnie, nie przesyłana)" or ""
  return c.name .. " nieobsługiwana" .. where .. ": " .. c.unsupported
end

--- Rozstrzygnięcie sesji dla typu: "encode" | "local" | "debug" | "unsupported" (nil: nieznany).
M.disposition = schema.disposition

--- Koduje komendę typu `id` z danych `data` (userdata z getterami albo zwykła tabela).
--- ctx (opcjonalny): api, list_len(l), list_get(l,i), max_len.
--- Zwraca bajty albo nil, opis_błędu.
function M.encode(id, data, ctx)
  ctx = default_ctx(ctx)
  local c = schema.by_id[id]
  if not c then return nil, "nieznany typ komendy " .. tostring(id) end
  if c.unsupported then return nil, unsupported_reason(c) end
  if c.custom_proposal and ctx.build_wire then
    -- tree mode (D-113): complete reflective dump, session dictionary; `ctx.build_wire` is a
    -- build_wire session (build_wire.shared() or build_wire.new())
    return ctx.build_wire:encode(data, ctx)
  end
  if c.custom_proposal then
    local norm, nerr = proposal.normalize_command(data, ctx)
    if not norm then return nil, c.name .. ": " .. tostring(nerr) end
    data = norm
    ctx = default_ctx({ max_len = ctx.max_len })
  end
  local w = wire.writer()
  w:u8(schema.CODEC_VERSION)
  w:u16(id)
  for _, f in ipairs(c.fields) do
    local ok, err = enc(w, f.type, field_raw(c, f, data), ctx)
    if not ok then return nil, c.name .. "." .. f.name .. err end
  end
  if w.err then return nil, c.name .. ": " .. w.err end
  local bytes = w:bytes()
  if #bytes > (ctx.max_len or M.MAX_CMD_DATA) then
    return nil, c.name .. ": ładunek " .. #bytes .. " B przekracza limit " .. (ctx.max_len or M.MAX_CMD_DATA)
  end
  return bytes
end

-- --------------------------------------------------------------------- dekodowanie

local dec

local function dec_struct(r, name, ctx)
  local def = schema.structs[name]
  local out = {}
  for _, f in ipairs(def.fields) do
    local ok, v = dec(r, f[2], ctx)
    if not ok then return false, "." .. f[1] .. v end
    out[f[1]] = v
  end
  return true, out
end

dec = function(r, spec, ctx)
  if type(spec) == "string" then
    local v
    if spec == "entity" then
      v = r:i32()
    elseif spec == "int" then
      v = r:i64()
    elseif spec == "num" then
      v = r:f64()
    elseif spec == "bool" then
      v = r:bool()
    elseif spec == "str" then
      v = r:str(M.MAX_CMD_DATA)
    elseif spec == "any" then
      return dec_any(r, 0, { n = 0 })
    else
      error("nieznany prymityw " .. spec)
    end
    if v == nil then return false, ": " .. r.err end
    return true, v
  end
  local kind, arg = spec[1], spec[2]
  if kind == "list" then
    local n = r:count(size_min(arg))
    if n == nil then return false, ": " .. r.err end
    local out = {}
    for i = 1, n do
      local ok, v = dec(r, arg, ctx)
      if not ok then return false, "[" .. i .. "]" .. v end
      out[i] = v
    end
    return true, out
  elseif kind == "opt" then
    local flag = r:u8()
    if flag == nil then return false, ": " .. r.err end
    if flag == 0 then return true, nil end
    if flag ~= 1 then return false, ": opt musi być 0 albo 1" end
    return dec(r, arg, ctx)
  elseif kind == "struct" then
    return dec_struct(r, arg, ctx)
  elseif kind == "enum" then
    local def = schema.enums[arg]
    local i = r:u8()
    if i == nil then return false, ": " .. r.err end
    if i >= #def.names then return false, ": indeks enuma " .. arg .. " poza zakresem" end
    return true, def.names[i + 1]
  elseif kind == "flags" then
    local def = schema.enums[arg]
    local mask = r:u32()
    if mask == nil then return false, ": " .. r.err end
    if mask >= 2 ^ #def.names then return false, ": nieznane bity flag " .. arg end
    local out = {}
    for _, n in ipairs(def.names) do
      out[n] = (mask % 2) == 1
      mask = floor(mask / 2)
    end
    return true, out
  end
  error("nieznany spec " .. tostring(kind))
end

--- Dekoduje ładunek. Zwraca { id=, name=, kind=, values={pole=wartość} } albo nil, błąd.
--- Wartości to zwykłe tabele Lua (struktury jako tabele pól, enumy jako nazwy).
function M.decode(bytes, ctx)
  ctx = default_ctx(ctx)
  if type(bytes) ~= "string" then return nil, "ładunek nie jest napisem" end
  if #bytes > (ctx.max_len or M.MAX_CMD_DATA) then return nil, "ładunek przekracza limit" end
  local r = wire.reader(bytes)
  local ver = r:u8()
  if ver == nil then return nil, r.err end
  if ver ~= schema.CODEC_VERSION then
    return nil, "wersja kodeka " .. ver .. " zamiast " .. schema.CODEC_VERSION
  end
  local id = r:u16()
  if id == nil then return nil, r.err end
  local c = schema.by_id[id]
  if not c then return nil, "nieznany typ komendy " .. id end
  if c.unsupported then return nil, unsupported_reason(c) end
  if c.custom_proposal and bytes:sub(r.pos, r.pos + #build_wire.MAGIC - 1) == build_wire.MAGIC then
    -- tree mode (D-113): complete reflective dump with a session dictionary
    return (ctx.build_wire or build_wire.shared()):decode(bytes, ctx)
  end
  local values = {}
  for _, f in ipairs(c.fields) do
    local ok, v = dec(r, f.type, ctx)
    if not ok then return nil, c.name .. "." .. f.name .. v end
    values[f.name] = v
  end
  if r:remaining() ~= 0 then return nil, c.name .. ": " .. r:remaining() .. " zbędnych bajtów na końcu" end
  if c.custom_proposal then
    local okv, verr = proposal.validate_decoded(values)
    if not okv then return nil, c.name .. ": " .. tostring(verr) end
  end
  return { id = id, name = c.name, kind = c.kind, values = values }
end

-- ------------------------------------------------------------------ odtwarzanie

local build

local function build_struct(api, name, value, ctx)
  local def = schema.structs[name]
  local ctor, err = resolve(api, def.ctor)
  if ctor == nil then return nil, err end
  if safe_get(ctor, "new") == nil then return nil, "brak api.type." .. def.ctor .. ".new" end
  local obj
  if def.new == "positional" then
    local args = {}
    for i, f in ipairs(def.fields) do
      local v, e = build(api, f[2], value[f[1]], ctx)
      if e then return nil, "." .. f[1] .. e end
      args[i] = v
    end
    obj = ctor.new(unpack(args, 1, #def.fields))
  else
    obj = ctor.new()
    for _, f in ipairs(def.fields) do
      local v, e = build(api, f[2], value[f[1]], ctx)
      if e then return nil, "." .. f[1] .. e end
      if ctx.assign then ctx.assign(obj, f[1], v) else obj[f[1]] = v end
    end
  end
  return obj
end

--- Zwraca wartość albo nil, błąd (wartość nil dla opt None zwraca nil bez błędu).
build = function(api, spec, value, ctx)
  if type(spec) == "string" then return value end
  local kind, arg = spec[1], spec[2]
  if kind == "list" then
    local out = {}
    for i = 1, #value do
      local v, e = build(api, arg, value[i], ctx)
      if e then return nil, "[" .. i .. "]" .. e end
      out[i] = v
    end
    return out
  elseif kind == "opt" then
    if value == nil then return nil end
    return build(api, arg, value, ctx)
  elseif kind == "struct" then
    return build_struct(api, arg, value, ctx)
  elseif kind == "enum" then
    local holder, err = resolve(api, schema.enums[arg].path)
    if holder == nil then return nil, ": " .. err end
    local v = safe_get(holder, value)
    if v == nil then return nil, ": brak wartości enuma " .. arg .. "." .. value end
    return v
  elseif kind == "flags" then
    local def = schema.enums[arg]
    local holder, err = resolve(api, def.path)
    if holder == nil then return nil, ": " .. err end
    local out = {}
    for _, n in ipairs(def.names) do
      local key = safe_get(holder, n)
      if key == nil then return nil, ": brak wartości enuma " .. arg .. "." .. n end
      out[key] = value[n] and true or false
    end
    return out
  end
  error("nieznany spec " .. tostring(kind))
end

--- Zamienia zdekodowane wartości na listę argumentów fabryki make*Cmd.
--- Zwraca { n = liczba, [1..n] = argumenty } albo nil, błąd.
function M.build_args(api, decoded, ctx)
  ctx = ctx or {}
  local c = schema.by_id[decoded.id]
  if c.custom_proposal then
    return proposal.rebuild_args(api, decoded.values, ctx)
  end
  local order = c.args
  local byname = {}
  for _, f in ipairs(c.fields) do byname[f.name] = f end
  if not order then
    order = {}
    for i, f in ipairs(c.fields) do order[i] = f.name end
  end
  local args = { n = #order }
  for i, name in ipairs(order) do
    local f = byname[name]
    local v, e = build(api, f.type, decoded.values[name], ctx)
    if e then return nil, c.name .. "." .. name .. e end
    args[i] = v
  end
  return args
end

local function emit_prop_diag(ctx, msg)
  if type(ctx) ~= "table" or type(ctx.diag) ~= "function" then return end
  if #msg > 300 then msg = msg:sub(1, 297) .. "..." end
  pcall(ctx.diag, msg)
end

local function short_prop_err(v)
  local s = tostring(v or ""):gsub("[\r\n]+", " ")
  s = s:gsub("^%[string \"[^\"]*\"%]:%d+: ", "")
  if #s > 120 then s = s:sub(1, 117) .. "..." end
  return s
end

local function format_prop_diag(tag, stage, info, err)
  local base = "MF3BRIDGE prop " .. tag
    .. " n=" .. tostring(info and info.nodes or "?")
    .. " e=" .. tostring(info and info.edges or "?")
    .. " c=" .. tostring(info and info.cons or "?")
    .. " crm=" .. tostring(info and info.cons_rm or "?")
    .. " nc=" .. tostring(info and info.nca or "?")
    .. " ncr=" .. tostring(info and info.ncr or "?")
    .. " eo=" .. tostring(info and info.eoa or "?")
    .. " lc=" .. tostring(info and info.lc1_src or "?") .. "/" .. tostring(info and info.lc1_built or "?")
    .. ":" .. tostring(info and info.lc1_mode or "?")
    .. " rt=" .. tostring(info and info.seg1_rt or "?")
    .. " p=" .. tostring(info and info.ctx_player or "?")
    .. " var=" .. tostring(info and info.variant or "-")
    .. " ncs=" .. tostring(info and info.nc_sent or "-") .. "/" .. tostring(info and info.nc_dropped or "-")
    .. " ncr_gone=" .. tostring(info and info.ncr_gone or 0)
    .. " conf=" .. tostring(info and info.con_filter or "-")
  if stage then base = base .. " st=" .. tostring(stage) end
  if err then base = base .. " err=" .. short_prop_err(err) end
  if info and info.rm_tool ~= nil then base = base .. " rm_tool=" .. tostring(info.rm_tool) end
  return base
end

-- Balance of the local player (nil where the account cannot be read): logged before a replayed build is sent and
-- again in its result, so that what a replay cost on this game can be set against the builder's `costs=`.
local function player_balance(api)
  local ok, v = pcall(function()
    local ct = api.type.ComponentType
    local acc = api.engine.getComponent(api.engine.util.getPlayer(), ct.ACCOUNT)
    return acc and acc.balance or nil
  end)
  if ok and type(v) == "number" then return v end
  return nil
end

function M.describe_result(res, success, extra, opts)
  local parts = { "success=" .. tostring(success) }
  if extra ~= nil then parts[#parts + 1] = extra end
  local function get(o, k)
    if o == nil then return nil end
    local ok, v = pcall(function() return o[k] end)
    if ok then return v end
    return nil
  end
  local rpd = get(res, "resultProposalData")
  local rcosts = get(rpd, "costs")
  if type(rcosts) == "number" then parts[#parts + 1] = "costs=" .. rcosts end
  local es = get(rpd, "errorState")
  local msgs = get(es, "messages")
  local crit = get(es, "critical")
  parts[#parts + 1] = "critical=" .. tostring(crit)
  local n = 0
  local texts = {}
  if msgs ~= nil then
    local okn, len = pcall(function() return #msgs end)
    n = okn and len or 0
    for i = 1, math.min(n, 6) do texts[#texts + 1] = tostring(get(msgs, i)) end
  end
  parts[#parts + 1] = "messages=" .. n
  if #texts > 0 then parts[#parts + 1] = "msg=" .. table.concat(texts, "|") end
  if opts and opts.build_native_forms == true then
    local infos = get(es, "infos")
    local n_infos = 0
    local info_texts = {}
    if infos ~= nil then
      local okn, len = pcall(function() return #infos end)
      n_infos = (okn and type(len) == "number") and len or 0
      for i = 1, math.min(n_infos, 6) do info_texts[#info_texts + 1] = tostring(get(infos, i)) end
    end
    parts[#parts + 1] = "infos=" .. n_infos
    if #info_texts > 0 then parts[#parts + 1] = "info=" .. table.concat(info_texts, "|") end
  end
  local ents = get(rpd, "entities")
  if ents ~= nil then
    local okn, len = pcall(function() return #ents end)
    if okn then parts[#parts + 1] = "entities=" .. len end
  end
  return table.concat(parts, " ")
end

-- The factory throws without side effects, so the variants of the street part (proposal.REPLAY_VARIANTS)
-- are tried in order; the first that the engine accepts is built. Every attempt is logged.
-- Returns the command and the summary of the winning attempt, or nil, nil, error.
local function script_variants(api, d, ctx, c, maker)
  local variants = proposal.REPLAY_VARIANTS or { false }
  local last_err
  local attempt = 0
  for vi = 1, #variants do
    local v = variants[vi] or nil
    local vctx = ctx
    if v then vctx = setmetatable({ variant = v }, { __index = ctx }) end
    local built, res_args, stage_err, b_sum = pcall(proposal.rebuild_args_staged, api, d.values, vctx)
    if not built then
      emit_prop_diag(ctx, format_prop_diag("stage_fail", "pcall", nil, res_args))
      return nil, nil, c.name .. ": budowa argumentów rzuciła błąd: " .. tostring(res_args)
    end
    local args, e2, prop_summary = res_args, stage_err, b_sum
    if not args then
      if e2 == proposal.NA then
        -- the variant does not apply to this proposal: not an attempt
        emit_prop_diag(ctx, "MF3BRIDGE prop skip var=" .. tostring(v and v.name))
      elseif v and (v.kind or v.native) then
        -- engine-form variants may fail to build (missing API, a removal the engine merges differently):
        -- the next variant is tried
        emit_prop_diag(ctx, format_prop_diag("stage_fail", "stage", prop_summary, e2))
        last_err = e2
      else
        emit_prop_diag(ctx, format_prop_diag("stage_fail", "stage", prop_summary, e2))
        return nil, nil, e2
      end
    else
      attempt = attempt + 1
      emit_prop_diag(ctx, format_prop_diag("pre", nil, prop_summary, nil))
      local ok, made = pcall(maker, unpack(args, 1, args.n))
      if ok then
        if attempt > 1 then
          emit_prop_diag(ctx, "MF3BRIDGE prop variant_ok var=" .. tostring(prop_summary and prop_summary.variant)
            .. " attempt=" .. attempt)
        end
        return made, prop_summary
      end
      last_err = made
      emit_prop_diag(ctx, format_prop_diag("factory_fail", "factory", prop_summary, made))
      -- Only a street part has variants: a proposal without one has nothing else to try.
      if not (prop_summary and prop_summary.variant) then break end
    end
  end
  local p_ok, p_lc, p_err = proposal.probe_min_edge(api, maker, d.values, ctx)
  emit_prop_diag(ctx, "MF3BRIDGE prop min_edge_probe ok=" .. tostring(p_ok)
    .. " lc=" .. tostring(p_lc) .. " err=" .. short_prop_err(p_err))
  if last_err == nil and attempt == 0 then
    -- every variant was skipped as not applicable (e.g. a build that removes existing segments without a native
    -- form available, D-156): nothing was sent
    return nil, nil, c.name .. ": no replay variant applies to this proposal"
  end
  return nil, nil, c.name .. ": fabryka rzuciła błąd: " .. tostring(last_err)
end

-- The money side of a confirmed replay (D-123): the builder's cost (`mny.costs`, carried with the build) is set
-- against what this game's engine charged; the difference is booked on the local account when the bridge reports
-- `build_costs=1` (`ctx.build_costs`) and a replay scope can be re-entered (`ctx.with_scope`). Returns the extra
-- words of the `prop result` line; the outcome of the booking itself is logged as `MF3BRIDGE money book`.
local money_inventory_logged = false
local function settle_money(api, ctx, mny, success, rcosts, before, after, where, kind)
  if mny == nil then return " host_costs=- book=no_cost_carried" end
  local lc, lsrc = money.local_costs(rcosts, before, after)
  local amount = money.correction(mny.costs, lc)
  local words = " host_costs=" .. tostring(mny.costs) .. " local_costs=" .. tostring(lc) .. ":" .. tostring(lsrc)
    .. " correction=" .. tostring(amount or 0)
  if not success then return words .. " book=no_build" end
  if lc == nil then return words .. " book=no_local_cost" end
  if amount == nil then return words .. " book=equal" end
  -- building is free on this game (the engine prices the build, the balance does not move): the builder's game
  -- moved no money either, so a booked difference would be the divergence (D-126)
  if money.free_build(lc, lsrc, before, after) then return words .. " book=free_build" end
  if ctx.build_costs ~= true then return words .. " book=off" end
  if type(ctx.with_scope) ~= "function" then return words .. " book=no_scope" end
  if not money_inventory_logged then
    money_inventory_logged = true
    local oki, inv = pcall(money.inventory, api)
    emit_prop_diag(ctx, "MF3BRIDGE money inventory " .. (oki and inv or ("failed: " .. tostring(inv))))
  end
  local booked, via, cat = false, nil, nil
  ctx.with_scope(function()
    booked, via, cat = money.book(api, amount, {
      position = where,
      kind = kind,
      balance = function() return player_balance(api) end,
      on_done = function(ok, line)
        emit_prop_diag(ctx, "MF3BRIDGE money book done ok=" .. tostring(ok) .. " amount=" .. tostring(amount)
          .. " " .. line)
      end,
    })
  end)
  emit_prop_diag(ctx, "MF3BRIDGE money book sent=" .. tostring(booked == true) .. " amount=" .. tostring(amount)
    .. " kind=" .. tostring(kind or "-")
    .. " " .. (booked and ("via=" .. tostring(via) .. " cat=" .. tostring(cat)) or ("why=" .. tostring(via))))
  return words .. " book=" .. (booked and "sent" or "failed")
end

-- A position for the booking (where the game shows the amount): the first added node of the build, else nil.
local function build_position(values)
  local st = values and values.proposal and values.proposal.streetProposal or nil
  local n1 = st and st.nodesToAdd and st.nodesToAdd[1] or nil
  local p = n1 and n1.comp and n1.comp.position or nil
  if type(p) == "table" and type(p.x) == "number" then return { x = p.x, y = p.y or 0, z = p.z or 0 } end
  return nil
end

-- Sends a built command. A type-52 build carries a callback that reports the engine's own verdict (a command that
-- the factory accepted can still be refused when it executes); where the state does not allow callbacks the
-- command is sent without one. `mny` (type 52 only) is the builder's cost carried with the build (D-123).
local function send_built(api, c, ctx, cmdobj, prop_summary, mny, where, kind)
  local before = c.custom_proposal and player_balance(api) or nil
  local function on_result(res, success)
    local after = player_balance(api)
    local extra = "balance=" .. tostring(before) .. ">" .. tostring(after)
    local okr, line = pcall(M.describe_result, res, success, extra,
      { build_native_forms = ctx ~= nil and ctx.build_native_forms == true })
    local rcosts = nil
    pcall(function() rcosts = res.resultProposalData.costs end)
    local okm, mline = pcall(settle_money, api, ctx, mny, success == true, tonumber(rcosts), before, after, where, kind)
    if not okm then mline = " book=error:" .. tostring(mline) end
    emit_prop_diag(ctx, "MF3BRIDGE prop result " .. (okr and line or ("unreadable: " .. tostring(line))) .. mline)
  end
  local sent, serr
  if c.custom_proposal then
    sent, serr = pcall(api.cmd.sendCommand, cmdobj, on_result)
    if not sent and tostring(serr):lower():find("callback", 1, true) then
      sent, serr = pcall(api.cmd.sendCommand, cmdobj)
    end
  else
    sent, serr = pcall(api.cmd.sendCommand, cmdobj)
  end
  if not sent then
    if c.custom_proposal then
      emit_prop_diag(ctx, format_prop_diag("send_fail", "send", prop_summary, serr))
    end
    return nil, c.name .. ": sendCommand rzucił błąd: " .. tostring(serr)
  end
  return true, c.name
end

-- References that must outlive the conversion's callback (MPFever `G.convKeep`: the engine's own objects inside the
-- conversion were collected by Lua before the command that uses them ran, and the command failed now and then).
M.conversion_keep = nil

-- MPFever's native form for a construction attached to the network (D-121): the engine converts the construction
-- in a dry run (the first construction twice, a guaranteed collision, so nothing is built); the native proposal is
-- then made of the converted construction and the tool's complete street part. Returns true when the dry run was
-- sent (the build follows in its callback, inside the replay scope, with the script variants as the fallback),
-- or nil, error when it could not start.
function M.replay_station_native(api, d, ctx, c, maker)
  local dry_variant = proposal.STATION_DRY
  local vctx = setmetatable({ variant = dry_variant }, { __index = ctx })
  local okb, dry_args, derr = pcall(proposal.rebuild_args_staged, api, d.values, vctx)
  if not okb then return nil, "dry build: " .. tostring(dry_args) end
  if not dry_args then return nil, derr end
  local okm, dry = pcall(maker, unpack(dry_args, 1, dry_args.n))
  if not okm then return nil, "dry factory: " .. tostring(dry) end

  local function fall_back(why)
    emit_prop_diag(ctx, "MF3BRIDGE prop station_native fallback: " .. short_prop_err(why))
    local cmdobj, psum = script_variants(api, d, ctx, c, maker)
    if cmdobj ~= nil then
      local ok, e = send_built(api, c, ctx, cmdobj, psum, d.money, build_position(d.values), money.kind_of(d.values))
      if not ok then emit_prop_diag(ctx, "MF3BRIDGE prop station_native fallback send: " .. short_prop_err(e)) end
    end
  end

  local function on_conversion(res, success)
    ctx.with_scope(function()
      if success then
        -- the conversion was built instead of refused: nothing more is sent (the engine has the construction)
        emit_prop_diag(ctx, "MF3BRIDGE prop station_native conversion_built (the dry run was accepted)")
        return
      end
      local okc, conv = pcall(function() return res.proposal end)
      local n = 0
      if okc and conv ~= nil then
        local okn, len = pcall(function() return #conv.toAdd end)
        n = okn and len or 0
      end
      if n < 1 then return fall_back("no converted construction in the result (" .. tostring(n) .. ")") end
      local keep = { res = res, conv = conv }
      pcall(function() keep.p = conv.proposal end)
      pcall(function() keep.eo = conv.proposal.edgeObjectsToAdd end)
      pcall(function() keep.ta = conv.toAdd end)
      M.conversion_keep = keep
      emit_prop_diag(ctx, "MF3BRIDGE prop station_native conversion cons=" .. n)
      local nctx = setmetatable({ variant = proposal.STATION_NATIVE, conv = conv }, { __index = ctx })
      local okr, args, err, psum = pcall(proposal.rebuild_args_staged, api, d.values, nctx)
      if not okr then return fall_back("build: " .. tostring(args)) end
      if not args then return fall_back(err) end
      emit_prop_diag(ctx, format_prop_diag("pre", nil, psum, nil))
      local okf, cmdobj = pcall(maker, unpack(args, 1, args.n))
      if not okf then
        emit_prop_diag(ctx, format_prop_diag("factory_fail", "factory", psum, cmdobj))
        return fall_back("factory: " .. tostring(cmdobj))
      end
      local ok_s, e_s = send_built(api, c, ctx, cmdobj, psum, d.money, build_position(d.values),
        money.kind_of(d.values))
      if not ok_s then return fall_back(e_s) end
      emit_prop_diag(ctx, "MF3BRIDGE prop variant_ok var=station_native attempt=1")
    end)
  end

  local sent, serr = pcall(api.cmd.sendCommand, dry, on_conversion)
  if not sent then return nil, "dry send: " .. tostring(serr) end
  emit_prop_diag(ctx, "MF3BRIDGE prop station_native dry_sent cons=" .. tostring(dry_args.n and #(d.values.proposal.constructionsToAdd or {})))
  return true
end

-- Prefix of the error of a replay that the reference guard refused (D-156); the replay loop asks the host for a
-- resync when it sees it, because the two worlds no longer describe the same network.
M.REFS_GUARD = "refs_guard"

--- Dekoduje ładunek, tworzy komendę fabryką make*Cmd i wysyła ją api.cmd.sendCommand
--- (stan silnika wykonuje komendę natychmiast; callbacków nie używamy: w grze 40444
--- sendCommand z callbackiem w stanie silnika kończy się błędem, docs/spike_40444.md).
--- Zwraca true, nazwa_komendy albo nil, błąd.
-- One line about the engine's verdict on a replayed command (`res` is the command's result).
function M.replay(api, bytes, ctx)
  ctx = default_ctx(ctx)
  local d, err = M.decode(bytes, ctx)
  if not d then return nil, err end
  if d.tree ~= nil then
    -- tree mode (D-113): size and decode cost of every received build, next to the replay stages
    local bw = ctx.build_wire or build_wire.shared()
    emit_prop_diag(ctx, "MF3BRIDGE build wire replay: bytes=" .. #bytes .. " | " .. bw:summary())
    -- what the decoder found next to the proposal: the builder's cost (D-123) and the keys of the root of the tree,
    -- so that a replay that reports `no_cost_carried` shows whether the payload carried the cost at all (PR 99 run 3)
    local keys = {}
    for k in pairs(d.tree) do keys[#keys + 1] = tostring(k) end
    table.sort(keys)
    emit_prop_diag(ctx, "MF3BRIDGE build wire money: " ..
      (d.money and ("host_costs=" .. tostring(d.money.costs) .. " src=" .. tostring(d.money.src)) or "none") ..
      " root=" .. table.concat(keys, ","))
  end
  local c = schema.by_id[d.id]
  local args, e2, prop_summary
  local rstats = nil
  if c.custom_proposal and d.tree ~= nil then
    -- entity references of the host are translated into this instance's ids (D-119); the ids of the
    -- host and of this instance are logged before and after, for the next in-game comparison
    local okb, before = pcall(refs.id_summary, d.values)
    if okb then
      for _, l in ipairs(refs.chunks("MF3BRIDGE refs ids host", before)) do emit_prop_diag(ctx, l) end
    end
    local oke, ex = pcall(refs.extras, d.tree)
    if oke then
      for _, l in ipairs(refs.chunks("MF3BRIDGE refs extras", ex)) do emit_prop_diag(ctx, l) end
    end
    if d.refs ~= nil then
      local okr, st = pcall(refs.apply, d.values, d.refs, api)
      for _, l in ipairs(refs.chunks("MF3BRIDGE refs resolve", okr and st.line or ("failed: " .. tostring(st)))) do
        emit_prop_diag(ctx, l)
      end
      if okr then rstats = st end
      local oka, after = pcall(refs.id_summary, d.values)
      if oka then
        for _, l in ipairs(refs.chunks("MF3BRIDGE refs ids join", after)) do emit_prop_diag(ctx, l) end
      end
    else
      emit_prop_diag(ctx, "MF3BRIDGE refs resolve: no descriptors in the payload")
    end
  end
  if c.custom_proposal then
    -- the translated proposal must describe this world before the engine sees it: a removal of an entity that is not
    -- here, or not what the other instance removed, asserts in the engine instead of failing the command (D-156)
    local okg, gok, gline, ginfo = pcall(refs.guard, d.values, api, rstats)
    if not okg then
      gok, gline, ginfo = false, "refs guard: failed " .. tostring(gok), nil
    end
    -- a build that names no existing entity and carried no descriptors has nothing to report
    local quiet = gok and rstats == nil and type(ginfo) == "table" and ginfo.checked + ginfo.skipped == 0
    if not quiet then
      for _, l in ipairs(refs.chunks("MF3BRIDGE refs guard", gline)) do emit_prop_diag(ctx, l) end
    end
    if not gok then
      return nil, M.REFS_GUARD .. ": " .. tostring(gline)
    end
  end
  local holder = c.debug and api.cmd.debug or api.cmd
  local maker = holder and holder[c.maker]
  if maker == nil then return nil, "brak api.cmd." .. (c.debug and "debug." or "") .. c.maker end
  local cmdobj, prop_summary
  if c.custom_proposal then
    -- A construction attached to the network (a station on a track) takes the native route of MPFever: the engine
    -- converts the construction in a refused dry run, then the native proposal is built from that conversion
    -- (D-121). It needs the replay scope again when the conversion arrives, so it only runs where the caller supplies
    -- `with_scope`; any failure falls back to the script variants below.
    if type(ctx.with_scope) == "function" and proposal.station_plan(d.values) then
      local started, serr0 = M.replay_station_native(api, d, ctx, c, maker)
      if started then return true, c.name end
      emit_prop_diag(ctx, "MF3BRIDGE prop station_native not started: " .. short_prop_err(serr0))
    end
    local cerr
    cmdobj, prop_summary, cerr = script_variants(api, d, ctx, c, maker)
    if cmdobj == nil then return nil, cerr end
  else
    local built, res_args, stage_err = pcall(M.build_args, api, d, ctx)
    if not built then return nil, c.name .. ": budowa argumentów rzuciła błąd: " .. tostring(res_args) end
    local args, e2 = res_args, stage_err
    if not args then return nil, e2 end
    local ok, made = pcall(maker, unpack(args, 1, args.n))
    if not ok then return nil, c.name .. ": fabryka rzuciła błąd: " .. tostring(made) end
    cmdobj = made
  end
  return send_built(api, c, ctx, cmdobj, prop_summary, d.money, build_position(d.values), money.kind_of(d.values))
end

return M
