local schema = require("mf3_codec.schema")

-- command_layer_40444.md, kolumna "W grze": 9 typów; 52 (WorldBuildProposal) obsługiwane przez proposal.lua
local OBSERVED = { 10, 17, 24, 26, 27, 42, 45, 47, 52 }
local UNSUPPORTED = { 1, 5, 6, 7, 13, 21, 23, 33, 35, 54, 56 }
-- niekodowane z założenia: każdy peer wykonuje je lokalnie (C++ bramka: kGameSaveType = 13)
local LOCAL_ONLY = { 13 }

local function collect_refs(spec, out)
  if type(spec) == "string" then return end
  if spec[1] == "list" or spec[1] == "opt" then
    collect_refs(spec[2], out)
  else
    out[#out + 1] = spec
  end
end

return function(t)
  local test, eq = t.test, t.eq

  test("schemat: 63 typy, id ciągłe 0..62, nazwy unikalne", function()
    eq(#schema.commands, 63)
    eq(schema.MAX_ID, 62)
    local names = {}
    for i, c in ipairs(schema.commands) do
      eq(c.id, i - 1, "id w kolejności tabeli")
      t.truthy(not names[c.name], "duplikat nazwy " .. c.name)
      names[c.name] = true
      eq(schema.by_id[c.id], c)
      eq(schema.by_name[c.name], c)
    end
  end)

  test("schemat: dokładnie 52 obsługiwanych, lista nieobsługiwanych zgodna z docs", function()
    local expected = {}
    for _, id in ipairs(UNSUPPORTED) do expected[id] = true end
    local supported = 0
    for _, c in ipairs(schema.commands) do
      eq(c.unsupported ~= nil, expected[c.id] == true, "typ " .. c.id .. " " .. c.name)
      if c.unsupported then
        eq(#c.fields, 0, c.name .. ": nieobsługiwana nie ma pól")
        t.truthy(#c.unsupported > 10, c.name .. ": powód")
      else
        supported = supported + 1
      end
    end
    eq(supported, 52)
  end)

  test("schemat: disposition rozdziela encode / local / debug / unsupported (13 = local)", function()
    local local_only = {}
    for _, id in ipairs(LOCAL_ONLY) do local_only[id] = true end
    local seen = { encode = 0, ["local"] = 0, debug = 0, unsupported = 0 }
    for _, c in ipairs(schema.commands) do
      local d = schema.disposition(c.id)
      seen[d] = (seen[d] or 0) + 1
      eq(c.local_only == true, local_only[c.id] == true, c.name .. ": local_only")
      if c.local_only then
        t.truthy(c.unsupported ~= nil, c.name .. ": local_only wymaga unsupported (brak kodera)")
        eq(d, "local")
      elseif c.unsupported then
        eq(d, "unsupported")
      elseif c.debug then
        eq(d, "debug")
      else
        eq(d, "encode")
      end
    end
    eq(schema.disposition(13), "local")
    eq(schema.disposition(52), "encode") -- budowa idzie siecią (proposal.lua)
    eq(schema.disposition(10), "encode")
    eq(schema.disposition(54), "unsupported")
    eq(schema.disposition(56), "unsupported") -- debug bez kodera
    eq(schema.disposition(999), nil)
    eq(seen["local"], #LOCAL_ONLY)
    eq(seen.unsupported, #UNSUPPORTED - #LOCAL_ONLY)
    -- 52 obsługiwanych = encode + debug
    eq(seen.encode + seen.debug, 52)
  end)

  test("schemat: local_only nie zmienia formatu (odcisk liczony bez tej flagi)", function()
    local c = schema.by_id[13]
    local a = schema.fingerprint()
    c.local_only = nil
    eq(schema.fingerprint(), a)
    c.local_only = true
    eq(schema.fingerprint(), a)
  end)

  test("schemat: klasyfikacja kind, zaobserwowane = 9 typów kodeka (z 52)", function()
    local seen = {}
    for _, c in ipairs(schema.commands) do
      t.truthy(({ observed = 1, plausible = 1, script = 1, debug = 1, native = 1 })[c.kind], c.name .. " kind=" .. tostring(c.kind))
      if c.kind == "observed" then seen[#seen + 1] = c.id end
      eq(c.kind == "debug", c.debug == true, c.name .. ": kind debug <=> flaga debug")
    end
    t.deep_eq(seen, OBSERVED)
  end)

  test("schemat: fabryki, args i pola są spójne", function()
    for _, c in ipairs(schema.commands) do
      if c.kind ~= "native" or c.maker then
        t.truthy(c.maker and c.maker:match("^make%u%w+$"), c.name .. ": nazwa fabryki " .. tostring(c.maker))
      end
      local names = {}
      for _, f in ipairs(c.fields) do
        t.truthy(not names[f.name], c.name .. ": duplikat pola " .. f.name)
        names[f.name] = true
        if f.get then t.truthy(#f.get >= 1, c.name .. "." .. f.name .. ": pusta lista getterów") end
      end
      if c.args then
        for _, a in ipairs(c.args) do t.truthy(names[a], c.name .. ": args wskazuje nieistniejące pole " .. a) end
      end
    end
  end)

  test("schemat: odwołania do struktur i enumów istnieją, struktury bez cykli", function()
    local function check(spec, where)
      local refs = {}
      collect_refs(spec, refs)
      for _, r in ipairs(refs) do
        if r[1] == "struct" then
          t.truthy(schema.structs[r[2]], where .. ": brak struktury " .. tostring(r[2]))
        elseif r[1] == "enum" or r[1] == "flags" then
          t.truthy(schema.enums[r[2]], where .. ": brak enuma " .. tostring(r[2]))
        else
          error(where .. ": nieznany spec " .. tostring(r[1]))
        end
      end
    end
    for n, s in pairs(schema.structs) do
      t.truthy(s.ctor, n .. ": brak ctor")
      for _, f in ipairs(s.fields) do check(f[2], "struct " .. n .. "." .. f[1]) end
    end
    for _, c in ipairs(schema.commands) do
      for _, f in ipairs(c.fields) do check(f.type, c.name .. "." .. f.name) end
    end
    local function visit(name, stack)
      t.truthy(not stack[name], "cykl struktur przez " .. name)
      stack[name] = true
      for _, f in ipairs(schema.structs[name].fields) do
        local refs = {}
        collect_refs(f[2], refs)
        for _, r in ipairs(refs) do if r[1] == "struct" then visit(r[2], stack) end end
      end
      stack[name] = nil
    end
    for n in pairs(schema.structs) do visit(n, {}) end
  end)

  test("schemat: enumy bez duplikatów, flags mieszczą się w u32", function()
    for n, e in pairs(schema.enums) do
      local seen = {}
      for _, name in ipairs(e.names) do
        t.truthy(not seen[name], n .. ": duplikat " .. name)
        seen[name] = true
      end
      t.truthy(#e.names <= 32, n .. ": za dużo nazw na maskę u32")
      t.truthy(#e.names <= 255, n .. ": indeks nie mieści się w u8")
    end
  end)

  test("odcisk schematu: deterministyczny i wrażliwy na zmianę formatu", function()
    local a = schema.fingerprint()
    eq(schema.fingerprint(), a)
    t.truthy(a >= 0 and a < 4294967296 and a == math.floor(a))
    local text = schema.canonical_text()
    t.truthy(text:find("v" .. schema.CODEC_VERSION, 1, true) == 1)
    -- zmiana kolejności pól struktury zmienia tekst kanoniczny
    local f = schema.structs.Vec2f.fields
    f[1], f[2] = f[2], f[1]
    t.truthy(schema.canonical_text() ~= text, "kolejność pól niewidoczna w odcisku")
    t.truthy(schema.fingerprint() ~= a, "odcisk nie reaguje na kolejność pól")
    f[1], f[2] = f[2], f[1]
    eq(schema.fingerprint(), a)
    -- zmiana wersji kodeka też
    schema.CODEC_VERSION = schema.CODEC_VERSION + 1
    t.truthy(schema.fingerprint() ~= a, "odcisk nie reaguje na wersję")
    schema.CODEC_VERSION = schema.CODEC_VERSION - 1
    eq(schema.fingerprint(), a)
  end)

  test("odcisk schematu: wartość przypięta (zmiana formatu wymaga świadomego bumpu)", function()
    -- Jeśli ten test padł po zmianie schema.lua: to zmiana formatu na drucie. Podbij
    -- CODEC_VERSION, zaktualizuj docs/CMD_CODEC.md i dopiero wtedy ten wektor.
    eq(schema.fingerprint(), 58489932) -- 2026-12-09: folds in the tree-mode marker (D-113); the schema itself is unchanged
  end)
end
