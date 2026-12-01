local M = { passed = 0, failed = 0, names = {} }

function M.test(name, fn)
  local ok, err = pcall(fn)
  if ok then
    M.passed = M.passed + 1
    io.write("  ok   ", name, "\n")
  else
    M.failed = M.failed + 1
    io.write("  FAIL ", name, "\n       ", tostring(err), "\n")
  end
end

function M.eq(a, b, msg)
  if a ~= b then
    error((msg or "eq") .. ": " .. tostring(a) .. " ~= " .. tostring(b), 2)
  end
end

-- porównanie głębokie (NaN == NaN, -0 odróżnione od 0)
local function deep(a, b, path, seen)
  if type(a) ~= type(b) then return false, path .. ": typ " .. type(a) .. " vs " .. type(b) end
  if type(a) == "number" then
    if a ~= a and b ~= b then return true end
    if a ~= b then return false, path .. ": " .. tostring(a) .. " vs " .. tostring(b) end
    if a == 0 and 1 / a ~= 1 / b then return false, path .. ": znak zera" end
    return true
  end
  if type(a) ~= "table" then
    if a ~= b then return false, path .. ": " .. tostring(a) .. " vs " .. tostring(b) end
    return true
  end
  for k, v in pairs(a) do
    local ok, err = deep(v, b[k], path .. "." .. tostring(k))
    if not ok then return false, err end
  end
  for k in pairs(b) do
    if a[k] == nil then return false, path .. "." .. tostring(k) .. ": nadmiarowy klucz" end
  end
  return true
end

function M.deep_eq(a, b, msg)
  local ok, err = deep(a, b, msg or "")
  if not ok then error("deep_eq " .. err, 2) end
end

function M.truthy(v, msg)
  if not v then error(msg or "oczekiwano prawdy", 2) end
end

function M.is_nil_err(v, err, pattern, msg)
  if v ~= nil then error((msg or "") .. " oczekiwano błędu, jest wynik", 2) end
  if pattern and not tostring(err):find(pattern, 1, true) then
    error((msg or "") .. " błąd '" .. tostring(err) .. "' nie zawiera '" .. pattern .. "'", 2)
  end
end

function M.hex(s)
  return (s:gsub(".", function(c) return string.format("%02X", c:byte()) end))
end

function M.unhex(h)
  return (h:gsub("%x%x", function(x) return string.char(tonumber(x, 16)) end))
end

-- deterministyczny LCG (niezależny od math.random i seedowania gry)
function M.rng(seed)
  local state = seed % 2147483646 + 1
  local r = {}
  function r.next() -- minstd (Park-Miller), iloczyn < 2^53, wynik w [1, 2^31-2]
    state = (state * 48271) % 2147483647
    return state
  end
  function r.int(lo, hi) return lo + r.next() % (hi - lo + 1) end
  function r.float() return r.next() / 2147483647 end
  return r
end

function M.summary()
  io.write(string.format("\n%d ok, %d niepowodzeń\n", M.passed, M.failed))
  return M.failed == 0
end

return M
