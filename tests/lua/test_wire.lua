local wire = require("mf3_codec.wire")

return function(t)
  local test, eq = t.test, t.eq

  test("samotest wire", function()
    local ok, err = wire.selftest()
    t.truthy(ok, err)
  end)

  test("f64 zgodne z wektorami z Pythona (bity i %.17g)", function()
    local fx = dofile((arg and arg[0]:match("^(.*)[/\\]run%.lua$") or "tests/lua") .. "/fixtures_f64.lua")
    t.truthy(#fx > 300, "za mało wektorów")
    for i, v in ipairs(fx) do
      local hex, dec = v[1], v[2]
      local x = tonumber(dec)
      eq(t.hex(wire.f64_bytes(x)), hex, "kodowanie wektora " .. i .. " (" .. dec .. ")")
      local back = wire.reader(t.unhex(hex)):f64()
      eq(string.format("%.17g", back), dec, "dekodowanie wektora " .. i)
      t.deep_eq(back, x)
    end
  end)

  test("f64: NaN kanoniczny, inf, -0", function()
    eq(t.hex(wire.f64_bytes(0 / 0)), "000000000000F87F")
    eq(t.hex(wire.f64_bytes(-(0 / 0))), "000000000000F87F")
    local x = wire.reader(t.unhex("000000000000F87F")):f64()
    t.truthy(x ~= x, "NaN kanoniczny przyjęty")
    -- niekanoniczne NaN: ładunek, sygnalizujący, znak, ładunek w górnych bitach: błąd (fail-closed)
    for _, hex in ipairs({ "010000000000F07F", "010000000000F87F", "000000000000F07F", "000000000000F8FF",
                           "0000000000F0F87F", "FFFFFFFFFFFFFF7F", "FFFFFFFFFFFFFFFF", "000000000001F87F" }) do
      local r = wire.reader(t.unhex(hex))
      local v = r:f64()
      if hex == "000000000000F07F" then
        t.truthy(v == math.huge, "+inf") -- nie NaN: mantysa 0
      else
        t.truthy(v == nil and r.err and r.err:find("NaN", 1, true), "niekanoniczny NaN " .. hex .. " odrzucony")
      end
    end
    t.truthy(wire.reader(t.unhex("000000000000F0FF")):f64() == -math.huge)
  end)

  test("całkowite: granice u8 u16 u32 i32 i64", function()
    local w = wire.writer()
    w:u8(255); w:u16(65535); w:u32(4294967295); w:i32(-2147483648); w:i32(2147483647)
    w:i64(-9007199254740992); w:i64(9007199254740992); w:i64(-1); w:i64(0)
    eq(w.err, nil)
    local r = wire.reader(w:bytes())
    eq(r:u8(), 255); eq(r:u16(), 65535); eq(r:u32(), 4294967295)
    eq(r:i32(), -2147483648); eq(r:i32(), 2147483647)
    eq(r:i64(), -9007199254740992); eq(r:i64(), 9007199254740992); eq(r:i64(), -1); eq(r:i64(), 0)
    eq(r.err, nil); eq(r:remaining(), 0)
  end)

  test("całkowite: zakres i niecałkowite odrzucane po stronie zapisu", function()
    for _, case in ipairs({
      { "u8", 256 }, { "u8", -1 }, { "u16", 65536 }, { "u32", 4294967296 }, { "u32", -1 },
      { "i32", 2147483648 }, { "i32", -2147483649 }, { "i32", 1.5 }, { "i64", 9007199254740994 },
      { "i64", 0.5 }, { "i64", math.huge }, { "u8", "7" },
    }) do
      local w = wire.writer()
      t.truthy(not w[case[1]](w, case[2]) and w.err, case[1] .. " " .. tostring(case[2]))
    end
  end)

  test("i64: odczyt poza 2^53 odrzucony", function()
    local r = wire.reader(t.unhex("0000000000004000")) -- hi = 0x400000 (2^54)
    t.truthy(r:i64() == nil and r.err, "powinien odrzucić")
  end)

  test("bool ścisłe 0/1", function()
    local w = wire.writer()
    t.truthy(not w:bool(1))
    eq(wire.reader("\2"):bool(), nil)
    eq(wire.reader("\1"):bool(), true)
    eq(wire.reader("\0"):bool(), false)
  end)

  test("napisy: bajty dowolne i granice długości", function()
    local s = "a\0b\255\n"
    local w = wire.writer(); w:str(s); w:str("")
    local r = wire.reader(w:bytes())
    eq(r:str(), s); eq(r:str(), ""); eq(r:remaining(), 0)
    -- długość większa niż dane: błąd bez wycinania
    local r2 = wire.reader(t.unhex("FFFFFF7F61"))
    eq(r2:str(), nil); t.truthy(r2.err)
    -- limit
    local r3 = wire.reader(t.unhex("0500000061626364 65"):gsub(" ", ""))
    eq(r3:str(4), nil); t.truthy(r3.err)
  end)

  test("count nie przekracza pozostałych danych", function()
    local r = wire.reader(t.unhex("FFFFFFFF0000"))
    eq(r:count(1), nil); t.truthy(r.err)
    local r2 = wire.reader(t.unhex("02000000AABB"))
    eq(r2:count(1), 2)
    local r3 = wire.reader(t.unhex("02000000AABB"))
    eq(r3:count(8), nil)
  end)

  test("błąd czytnika jest lepki", function()
    local r = wire.reader("\1")
    eq(r:u32(), nil)
    local first = r.err
    eq(r:u8(), nil)
    eq(r.err, first)
  end)
end
