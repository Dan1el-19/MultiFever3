local schema = require("mf3_codec.schema")
local codec = require("mf3_codec.codec")
local wire = require("mf3_codec.wire")
local samples = require("samples")
local mock = require("mock_api")

return function(t)
  local test, eq = t.test, t.eq

  local function le32(v)
    local w = wire.writer()
    w:u32(v)
    return w:bytes()
  end

  local function payloads(rng, per_type)
    local out = {}
    for _, c in ipairs(schema.commands) do
      if not c.unsupported then
        for _ = 1, per_type do
          out[#out + 1] = { c = c, bytes = codec.encode(c.id, (samples.make(t, rng, c))) }
        end
      end
    end
    return out
  end

  test("fuzz: każdy właściwy prefiks poprawnego ładunku jest błędem", function()
    local rng = t.rng(1)
    local n = 0
    for _, p in ipairs(payloads(rng, 6)) do
      for len = 0, #p.bytes - 1 do
        local ok, d, err = pcall(codec.decode, p.bytes:sub(1, len))
        t.truthy(ok, p.c.name .. " prefiks " .. len .. " rzucił: " .. tostring(d))
        t.truthy(d == nil and err, p.c.name .. ": prefiks " .. len .. " z " .. #p.bytes .. " zdekodowany")
        n = n + 1
      end
    end
    t.truthy(n > 1000)
  end)

  test("fuzz: zmutowane ładunki nigdy nie rzucają, a udane dekodowanie jest stabilne", function()
    local rng = t.rng(2)
    local decoded_ok, decoded_err = 0, 0
    local api
    for _, p in ipairs(payloads(rng, 5)) do
      for _ = 1, 150 do
        local b = p.bytes
        local kind = rng.int(1, 5)
        if #b > 0 then
          local pos = rng.int(1, #b)
          if kind == 1 then -- zmiana bajtu
            b = b:sub(1, pos - 1) .. string.char(rng.int(0, 255)) .. b:sub(pos + 1)
          elseif kind == 2 then -- usunięcie
            b = b:sub(1, pos - 1) .. b:sub(pos + 1)
          elseif kind == 3 then -- wstawienie
            b = b:sub(1, pos - 1) .. string.char(rng.int(0, 255)) .. b:sub(pos)
          elseif kind == 4 then -- bajt 0xFF (pęczniejące count/len)
            b = b:sub(1, pos - 1) .. "\255" .. b:sub(pos + 1)
          else -- kilka zmian
            for _ = 1, rng.int(2, 6) do
              local q = rng.int(1, #b)
              b = b:sub(1, q - 1) .. string.char(rng.int(0, 255)) .. b:sub(q + 1)
            end
          end
        end
        local ok, d, err = pcall(codec.decode, b)
        t.truthy(ok, p.c.name .. ": decode rzucił: " .. tostring(d))
        if d then
          decoded_ok = decoded_ok + 1
          -- ponowne kodowanie z zdekodowanych wartości musi się udać i dać stabilny wynik
          local c = schema.by_id[d.id]
          local b2, e2 = codec.encode(d.id, samples.data_from_values(c, d.values))
          t.truthy(b2, c.name .. ": re-encode: " .. tostring(e2))
          eq(t.hex(b2), t.hex(b), c.name .. ": udane decode musi być kanoniczne (encode(decode(x)) == x)")
          local d2 = codec.decode(b2)
          t.truthy(d2, c.name .. ": re-decode")
          t.deep_eq(d2.values, d.values, c.name)
          eq(t.hex(codec.encode(d.id, samples.data_from_values(c, d2.values))), t.hex(b2), c.name .. ": idempotencja")
          -- replay zdekodowanej mutacji też nie rzuca
          api = mock.new()
          local rok, r1, r2 = pcall(codec.replay, api, b)
          t.truthy(rok, c.name .. ": replay rzucił: " .. tostring(r1))
          t.truthy(r1 == true or (r1 == nil and r2), c.name .. ": replay bez wyniku")
        else
          decoded_err = decoded_err + 1
          t.truthy(type(err) == "string" and #err > 0, "brak opisu błędu")
        end
      end
    end
    t.truthy(decoded_err > 1000, "mutacje zbyt łagodne? błędów: " .. decoded_err)
    t.truthy(decoded_ok > 100, "mutacje zbyt agresywne? udanych: " .. decoded_ok)
  end)

  test("fuzz: losowe bajty (także z poprawnym nagłówkiem) nie rzucają", function()
    local rng = t.rng(3)
    for i = 1, 4000 do
      local n = rng.int(0, 80)
      local b = {}
      for j = 1, n do b[j] = string.char(rng.int(0, 255)) end
      local s = table.concat(b)
      if i % 2 == 0 and n >= 3 then
        s = string.char(schema.CODEC_VERSION, rng.int(0, 62), 0) .. s:sub(4)
      end
      local ok, d = pcall(codec.decode, s)
      t.truthy(ok, "decode rzucił: " .. tostring(d))
      local ok2, r = pcall(codec.replay, mock.new(), s)
      t.truthy(ok2, "replay rzucił: " .. tostring(r))
    end
  end)

  test("fuzz: fałszywe count/len nie powodują alokacji ani wyjątku", function()
    local V = string.char(schema.CODEC_VERSION)
    local huge = "\255\255\255\255"
    -- LineUpdate: lineEntity + count stops = 0xFFFFFFFF
    local d, err = codec.decode(V .. "\26\0" .. "\1\0\0\0" .. huge)
    t.is_nil_err(d, err, "count")
    -- EntitySetName: name len = 0xFFFFFFFF
    d, err = codec.decode(V .. "\10\0" .. "\1\0\0\0" .. huge)
    t.is_nil_err(d, err)
    -- TownConnectWithIndustries: lista list z fałszywym count w środku
    d, err = codec.decode(V .. "\32\0" .. "\1\0\0\0" .. "\1\0\0\0" .. "\0\0\0\0" .. "\0\0\0\0")
    t.truthy(d == nil)
    -- count zgodny z długością ładunku, ale elementy większe niż 1 B (list<struct>)
    d, err = codec.decode(V .. "\26\0" .. "\1\0\0\0" .. "\200\0\0\0" .. string.rep("\0", 200))
    t.is_nil_err(d, err)
  end)

  test("fuzz: `any` - głębokie zagnieżdżenie i szerokie tabele odrzucane szybko", function()
    local function any_msg(body) -- ScriptingSendEvent: fileName,id,name puste, param = body
      return string.char(schema.CODEC_VERSION) .. "\27\0" .. string.rep("\0\0\0\0", 3) .. body
    end
    local TABLE = "\5"
    -- 1000 zagnieżdżonych tabel jednoelementowych
    local nested = string.rep(TABLE .. "\1\0\0\0", 1000) .. "\2" .. string.rep("\0\0\0\0", 1000)
    local d, err = codec.decode(any_msg(nested))
    t.is_nil_err(d, err, "zbyt głęboka")
    -- szeroka tabela: 70000 elementów `true` przekracza MAX_ANY_NODES
    local wide = TABLE .. le32(70000) .. string.rep("\2", 70000) .. "\0\0\0\0"
    d, err = codec.decode(any_msg(wide))
    t.is_nil_err(d, err, "za dużo węzłów")
    -- nil w części tablicowej
    d, err = codec.decode(any_msg(TABLE .. "\1\0\0\0" .. "\0" .. "\0\0\0\0"))
    t.is_nil_err(d, err, "nil")
    -- klucze poza kolejnością kanoniczną: "b" przed "a"
    local function skey(k, v) return "\4" .. le32(#k) .. k .. v end
    local bad = TABLE .. "\0\0\0\0" .. "\2\0\0\0" .. skey("b", "\2") .. skey("a", "\2")
    d, err = codec.decode(any_msg(bad))
    t.is_nil_err(d, err, "poza kolejnością kanoniczną")
    local good = TABLE .. "\0\0\0\0" .. "\2\0\0\0" .. skey("a", "\2") .. skey("b", "\2")
    d, err = codec.decode(any_msg(good))
    t.truthy(d, err)
    t.deep_eq(d.values.param, { a = true, b = true })
    -- powtórzony klucz
    bad = TABLE .. "\0\0\0\0" .. "\2\0\0\0" .. skey("a", "\2") .. skey("a", "\2")
    d, err = codec.decode(any_msg(bad))
    t.is_nil_err(d, err, "poza kolejnością kanoniczną")
    -- NaN jako klucz numeryczny
    local nan = "\3" .. "\0\0\0\0\0\0\248\127"
    d, err = codec.decode(any_msg(TABLE .. "\0\0\0\0" .. "\1\0\0\0" .. nan .. "\2"))
    t.is_nil_err(d, err, "NaN")
    -- nieznany tag
    d, err = codec.decode(any_msg("\9"))
    t.is_nil_err(d, err, "tag")
  end)
end
