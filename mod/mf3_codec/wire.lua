-- mf3_codec.wire: deterministyczne prymitywy bajtowe dla kodeka komend (Lua 5.2).
--
-- Zasady:
--   * little-endian, pola stałej szerokości, brak zależności od bit32 / string.pack
--     (Lua 5.2 ich nie gwarantuje poza bit32; liczymy arytmetyką na doublach),
--   * liczby zmiennoprzecinkowe jako surowe bity IEEE-754 binary64 (f64). Kodek nie robi
--     na nich arytmetyki poza dokładnymi frexp/ldexp, więc round-trip jest bitowo dokładny
--     (łącznie z -0, +-inf; NaN jest kanoniczny 0x7FF8000000000000),
--   * każdy odczyt jest sprawdzany względem długości bufora; błąd jest lepki
--     (Reader.err), więc dekoder nie rzuca wyjątków na złych danych.
--
-- Brak zmiennych globalnych (AGENTS.md §2.6).

local M = {}

local floor, huge = math.floor, math.huge
local char, byte, sub, concat = string.char, string.byte, string.sub, table.concat

local TWO32 = 4294967296
local TWO52 = 4503599627370496
local TWO53 = 9007199254740992

M.MAX_SAFE_INT = TWO53

-- ---------------------------------------------------------------- kodowanie

local function u32_bytes(v)
  local b0 = v % 256
  v = (v - b0) / 256
  local b1 = v % 256
  v = (v - b1) / 256
  local b2 = v % 256
  local b3 = (v - b2) / 256
  return char(b0, b1, b2, b3)
end

local function is_int(v)
  return type(v) == "number" and v == floor(v) and v ~= huge and v ~= -huge
end

--- Writer zbiera fragmenty; `err` jest lepki (pierwszy błąd zostaje).
local Writer = {}
Writer.__index = Writer

function M.writer()
  return setmetatable({ parts = {}, n = 0, len = 0, err = nil }, Writer)
end

local function put(w, s)
  w.n = w.n + 1
  w.parts[w.n] = s
  w.len = w.len + #s
end

function Writer:fail(msg)
  if not self.err then self.err = msg end
  return false
end

function Writer:u8(v)
  if not is_int(v) or v < 0 or v > 255 then return self:fail("u8 poza zakresem: " .. tostring(v)) end
  put(self, char(v))
  return true
end

function Writer:u16(v)
  if not is_int(v) or v < 0 or v > 65535 then return self:fail("u16 poza zakresem: " .. tostring(v)) end
  put(self, char(v % 256, floor(v / 256)))
  return true
end

function Writer:u32(v)
  if not is_int(v) or v < 0 or v >= TWO32 then return self:fail("u32 poza zakresem: " .. tostring(v)) end
  put(self, u32_bytes(v))
  return true
end

function Writer:i32(v)
  if not is_int(v) or v < -2147483648 or v > 2147483647 then
    return self:fail("i32 poza zakresem: " .. tostring(v))
  end
  put(self, u32_bytes(v % TWO32))
  return true
end

--- i64 tylko w zakresie dokładnie reprezentowalnym w double (|v| <= 2^53).
function Writer:i64(v)
  if not is_int(v) or v < -TWO53 or v > TWO53 then
    return self:fail("i64 poza bezpiecznym zakresem (2^53): " .. tostring(v))
  end
  local lo = v % TWO32
  local hi = floor(v / TWO32) % TWO32
  put(self, u32_bytes(lo) .. u32_bytes(hi))
  return true
end

function Writer:bool(v)
  if v ~= true and v ~= false then return self:fail("bool oczekiwany, jest: " .. type(v)) end
  put(self, v and "\1" or "\0")
  return true
end

--- Zwraca 8 bajtów IEEE-754 binary64 LE (bez Writera, do testów).
function M.f64_bytes(x)
  local sign, expo, mant = 0, 0, 0
  if x ~= x then
    -- kanoniczny cichy NaN
    return "\0\0\0\0\0\0\248\127"
  end
  if x < 0 or (x == 0 and 1 / x < 0) then
    sign = 1
    x = -x
  end
  if x == huge then
    expo = 0x7FF
  elseif x == 0 then
    expo = 0
  else
    local m, e = math.frexp(x) -- x = m * 2^e, 0.5 <= m < 1
    local be = e - 1 + 1023
    if be >= 1 then
      expo = be
      mant = (m * 2 - 1) * TWO52 -- dokładna liczba całkowita < 2^52
    else
      expo = 0
      mant = math.ldexp(x, 1074) -- podnormalna: dokładna liczba całkowita < 2^52
    end
  end
  local hi = floor(mant / TWO32)
  local lo = mant - hi * TWO32
  hi = hi + expo * 1048576 + sign * 2147483648 -- 2^20, 2^31
  return u32_bytes(lo) .. u32_bytes(hi)
end

function Writer:f64(v)
  if type(v) ~= "number" then return self:fail("f64: oczekiwano number, jest " .. type(v)) end
  put(self, M.f64_bytes(v))
  return true
end

--- Napis: u32 len + bajty (bez walidacji UTF-8, kodek jest przezroczysty).
function Writer:str(s)
  if type(s) ~= "string" then return self:fail("str: oczekiwano string, jest " .. type(s)) end
  if not self:u32(#s) then return false end
  put(self, s)
  return true
end

function Writer:raw(s)
  put(self, s)
  return true
end

function Writer:bytes()
  return concat(self.parts)
end

-- ----------------------------------------------------------------- dekodowanie

local Reader = {}
Reader.__index = Reader

function M.reader(data, pos)
  return setmetatable({ data = data, pos = pos or 1, len = #data, err = nil }, Reader)
end

function Reader:fail(msg)
  if not self.err then self.err = msg end
  return nil
end

function Reader:remaining()
  return self.len - self.pos + 1
end

function Reader:need(n)
  if self.err then return false end
  if n < 0 or self:remaining() < n then
    self:fail("za mało danych: potrzeba " .. n .. ", zostało " .. self:remaining())
    return false
  end
  return true
end

function Reader:u8()
  if not self:need(1) then return nil end
  local v = byte(self.data, self.pos)
  self.pos = self.pos + 1
  return v
end

function Reader:u16()
  if not self:need(2) then return nil end
  local b0, b1 = byte(self.data, self.pos, self.pos + 1)
  self.pos = self.pos + 2
  return b0 + b1 * 256
end

function Reader:u32()
  if not self:need(4) then return nil end
  local b0, b1, b2, b3 = byte(self.data, self.pos, self.pos + 3)
  self.pos = self.pos + 4
  return b0 + b1 * 256 + b2 * 65536 + b3 * 16777216
end

function Reader:i32()
  local v = self:u32()
  if v == nil then return nil end
  if v >= 2147483648 then v = v - TWO32 end
  return v
end

function Reader:i64()
  local lo = self:u32()
  local hi = self:u32()
  if lo == nil or hi == nil then return nil end
  if hi >= 2147483648 then hi = hi - TWO32 end
  local v = hi * TWO32 + lo
  if v > TWO53 or v < -TWO53 then
    return self:fail("i64 poza bezpiecznym zakresem (2^53)")
  end
  return v
end

function Reader:bool()
  local v = self:u8()
  if v == nil then return nil end
  if v > 1 then return self:fail("bool musi być 0 albo 1, jest " .. v) end
  return v == 1
end

function Reader:f64()
  local lo = self:u32()
  local hi = self:u32()
  if lo == nil or hi == nil then return nil end
  local sign = 1
  if hi >= 2147483648 then
    sign = -1
    hi = hi - 2147483648
  end
  local expo = floor(hi / 1048576)
  local mant = (hi - expo * 1048576) * TWO32 + lo
  local x
  if expo == 0x7FF then
    if mant == 0 then
      x = huge
    else
      -- tylko kanoniczny cichy NaN 7FF8000000000000; inny wzorzec bitów = błąd (fail-closed)
      if sign ~= 1 or mant ~= 2 ^ 51 then return self:fail("niekanoniczny NaN") end
      return 0 / 0
    end
  elseif expo == 0 then
    x = math.ldexp(mant, -1074)
  else
    x = math.ldexp(mant + TWO52, expo - 1075)
  end
  return sign * x
end

--- Napis: długość sprawdzana względem pozostałych bajtów PRZED wycięciem.
function Reader:str(max_len)
  local n = self:u32()
  if n == nil then return nil end
  if max_len and n > max_len then return self:fail("napis dłuższy niż limit " .. max_len) end
  if not self:need(n) then return nil end
  local s = sub(self.data, self.pos, self.pos + n - 1)
  self.pos = self.pos + n
  return s
end

--- Licznik elementów: każdy element zajmuje >= `min_elem` bajtów, więc count nie może
--- przekroczyć pozostałych bajtów (ochrona przed alokacją pod fałszywy count).
function Reader:count(min_elem)
  local n = self:u32()
  if n == nil then return nil end
  min_elem = min_elem or 1
  if n * min_elem > self:remaining() then
    return self:fail("count " .. n .. " przekracza pozostałe dane")
  end
  return n
end

-- ------------------------------------------------------------------ samotest

--- Szybki samotest (wektory znane z IEEE-754) do wywołania przy starcie moda.
--- Zwraca true albo false, opis. Niepowodzenie = fail-closed (Lua gry bez frexp/ldexp
--- albo z nietypową arytmetyką).
function M.selftest()
  local vectors = {
    { 1.0, "000000000000F03F" },
    { -2.5, "00000000000004C0" },
    { 0.1, "9A9999999999B93F" },
    { 0.0, "0000000000000000" },
    { -0.0, "0000000000000080" },
    { math.huge, "000000000000F07F" },
    { -math.huge, "000000000000F0FF" },
    { 4.9406564584124654e-324, "0100000000000000" },
    { 1.7976931348623157e308, "FFFFFFFFFFFFEF7F" },
  }
  for i = 1, #vectors do
    local got = M.f64_bytes(vectors[i][1]):gsub(".", function(c) return string.format("%02X", byte(c)) end)
    if got ~= vectors[i][2] then
      return false, "f64 wektor " .. i .. ": " .. got .. " zamiast " .. vectors[i][2]
    end
    local hex = vectors[i][2]
    local raw = hex:gsub("%x%x", function(h) return char(tonumber(h, 16)) end)
    local r = M.reader(raw)
    local back = r:f64()
    if back ~= vectors[i][1] or (back == 0 and 1 / back ~= 1 / vectors[i][1]) then
      return false, "f64 round-trip wektor " .. i
    end
  end
  return true
end

return M
