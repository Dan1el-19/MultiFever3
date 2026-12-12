-- Verifies the one-line Lua 5.2 prefixes emitted by game_bridge/src/menu_tile.cpp:
-- syntax, line-number preservation, zero global assignment under strict _G,
-- _ug_filePathRequireStack / _currentModIdTr restoration on failure, and install(env) wiring.

local function extract_cpp_prefix(src, fn_name)
  local start = src:find("std::string_view " .. fn_name .. "%(%) noexcept", 1)
  if not start then return nil, "function not found: " .. fn_name end
  local next_fn = src:find("return k", start)
  if not next_fn then return nil, "return not found: " .. fn_name end
  local block = src:sub(start, next_fn)
  local parts = {}
  -- Concatenate all C++ string literals inside the static constexpr string_view initializer.
  local eq = block:find("=", 1, true)
  if not eq then return nil, "initializer not found: " .. fn_name end
  local i = eq + 1
  while i <= #block do
    local q = block:find('"', i, true)
    if not q then break end
    local j = q + 1
    local buf = {}
    while j <= #block do
      local c = block:sub(j, j)
      if c == "\\" then
        local nxt = block:sub(j + 1, j + 1)
        if nxt == '"' then buf[#buf + 1] = '"'
        elseif nxt == "\\" then buf[#buf + 1] = "\\"
        elseif nxt == "n" then buf[#buf + 1] = "\n"
        elseif nxt == "r" then buf[#buf + 1] = "\r"
        else buf[#buf + 1] = nxt end
        j = j + 2
      elseif c == '"' then
        break
      else
        buf[#buf + 1] = c
        j = j + 1
      end
    end
    parts[#parts + 1] = table.concat(buf)
    i = j + 1
  end
  return table.concat(parts)
end

local function make_strict_env(base)
  local env = {}
  for k, v in pairs(base) do env[k] = v end
  env._G = env
  env._ENV = env
  local created = {}
  setmetatable(env, {
    __newindex = function(tbl, key, val)
      if key == "_currentModIdTr" or key == "_" then
        rawset(tbl, key, val)
        return
      end
      created[#created + 1] = tostring(key)
      error("creating globals by assignment is not allowed (variable was " .. tostring(key) .. ")")
    end,
  })
  return env, created
end

return function(t)
  local here = (arg and arg[0] or "tests/lua/run.lua"):match("^(.*)[/\\]run%.lua$") or "tests/lua"
  local f = assert(io.open(here .. "/../../game_bridge/src/menu_tile.cpp", "rb"))
  local cpp = f:read("*a")
  f:close()

  local prod_prefix = assert(extract_cpp_prefix(cpp, "menu_tile_prefix"))
  local m4_prefix = assert(extract_cpp_prefix(cpp, "menu_probe_m4_prefix"))

  t.test("both prefixes are strictly one line and preserve game line numbers", function()
    t.truthy(prod_prefix:find("[\r\n]") == nil, "prod prefix has no newline")
    t.truthy(m4_prefix:find("[\r\n]") == nil, "m4 prefix has no newline")
    local sample = "local _l1 = debug.getinfo(1, 'l').currentline\nlocal _l2 = debug.getinfo(1, 'l').currentline\nreturn _l1, _l2\n"
    local fn, err = load(prod_prefix .. sample, "::/gui/menu/main_menu.tl", "t", {
      pcall = pcall, type = type, tostring = tostring, error = error,
      debug = debug,
      require = function() error("missing") end,
    })
    t.truthy(fn ~= nil, "prod prefix + sample compiles: " .. tostring(err))
    local l1, l2 = fn()
    t.eq(l1, 1, "first game line stays line 1")
    t.eq(l2, 2, "second game line stays line 2")

    local fn4, err4 = load(m4_prefix .. sample, "::/gui/menu/main_menu.tl", "t", {
      pcall = pcall, type = type, tostring = tostring, debug = debug,
      getmetatable = getmetatable,
      require = function() error("missing") end,
    })
    t.truthy(fn4 ~= nil, "m4 prefix + sample compiles: " .. tostring(err4))
    local m1, m2 = fn4()
    t.eq(m1, 1, "m4 first game line stays line 1")
    t.eq(m2, 2, "m4 second game line stays line 2")
  end)

  t.test("prod prefix restores require stack and creates zero globals on require failure", function()
    local stack = { "::/gui/menu/main_menu.tl" }
    local logs = {}
    local env, created = make_strict_env({
      pcall = pcall, type = type, tostring = tostring, error = error,
      print = function(m) logs[#logs + 1] = m end,
      _ug_filePathRequireStack = stack,
      _currentModIdTr = "",
      os = {
        getenv = function(arg_s)
          logs[#logs + 1] = "IPC:" .. arg_s
          return "OK"
        end,
        clock = os.clock,
      },
      require = function(p)
        stack[#stack + 1] = p
        rawset(env, "_currentModIdTr", "mf3_menu_1")
        error("file not found: " .. p)
      end,
    })
    local fn = assert(load(prod_prefix .. "return 'menu_ok'", "::/gui/menu/main_menu.tl", "t", env))
    local ret = fn()
    t.eq(ret, "menu_ok", "game chunk still executes after failed require")
    t.eq(#created, 0, "no globals created")
    t.eq(#stack, 1, "require stack restored to depth 1")
    t.eq(stack[1], "::/gui/menu/main_menu.tl", "original stack entry intact")
    t.eq(env._currentModIdTr, "", "_currentModIdTr restored")
    t.truthy(#logs >= 1 and logs[1]:find("menu_tile require failed", 1, true) ~= nil, "failure logged via IPC")
  end)

  t.test("prod prefix wires env into mf3_menu.install and restores stack if submodule fails", function()
    local stack = { "::/gui/menu/main_menu.tl" }
    local captured_env = nil
    local logs = {}
    local fake_detail = { makeRecipeId = function(n) return "id:" .. n end }
    local fake_api = { gui = { react = { detail = fake_detail } } }
    local fake_app = { findAllSavegames = function() return {} end }
    local fake_react = { recipeReplace = {}, originalRecipeFn = {} }

    local env, created = make_strict_env({
      pcall = pcall, type = type, tostring = tostring, error = error,
      print = function() end,
      _ug_filePathRequireStack = stack,
      _currentModIdTr = "",
      app = fake_app,
      api = fake_api,
      _react = fake_react,
      os = {
        getenv = function(arg_s)
          logs[#logs + 1] = arg_s
          if arg_s:find(":ping$", 1) then return "OK:ipc_v1" end
          return "OK"
        end,
        clock = function() return 42.5 end,
      },
      require = function(p)
        if p == "mf3_menu_1::/mf3_menu.lua" then
          return {
            install = function(e)
              captured_env = e
              -- Verify env.load failure also restores the stack.
              local ok = pcall(e.load, "missing_sub")
              assert(not ok)
              return { ok = true, stage = "done" }
            end,
          }
        end
        stack[#stack + 1] = p
        rawset(env, "_currentModIdTr", "mf3_menu_1")
        error("missing submodule: " .. p)
      end,
    })

    local fn = assert(load(prod_prefix .. "return 'ran'", "::/gui/menu/main_menu.tl", "t", env))
    t.eq(fn(), "ran")
    t.eq(#created, 0, "no globals created")
    t.truthy(captured_env ~= nil, "install(env) called")
    t.eq(captured_env.app, fake_app)
    t.eq(captured_env.api, fake_api)
    t.eq(captured_env.detail, fake_detail)
    t.eq(captured_env.react, fake_react)
    t.eq(type(captured_env.load), "function")
    t.eq(type(captured_env.transport), "function")
    t.eq(captured_env.transport("ping"), "OK:ipc_v1")
    t.eq(captured_env.clock(), 42.5)
    t.eq(type(captured_env.log), "function")
    t.eq(#stack, 1, "stack restored after submodule load error")
    t.eq(env._currentModIdTr, "", "_currentModIdTr restored after submodule load error")
    t.truthy(#logs >= 1, "install report sent over IPC")
  end)

  t.test("prod prefix logs the adapter's reasons in the install line and routes the tile's log through the IPC", function()
    local ipc, printed, log_fn = {}, {}, nil
    local env = make_strict_env({
      pcall = pcall, type = type, tostring = tostring, error = error,
      print = function(m) printed[#printed + 1] = m end,
      _ug_filePathRequireStack = { "::/gui/menu/main_menu.tl" },
      _currentModIdTr = "",
      app = {}, api = {}, _react = {},
      os = { getenv = function(a) ipc[#ipc + 1] = a return "OK" end, clock = os.clock },
      require = function()
        return {
          install = function(e)
            log_fn = e.log
            e.log("probe line from the tile")
            return { ok = false, stage = "preconditions", reason = "no_ui_adapter", ui_reason = "no_ug_require", kit_reason = "kit_broke" }
          end,
        }
      end,
    })
    assert(load(prod_prefix .. "return 1", "::/gui/menu/main_menu.tl", "t", env))()
    local joined = table.concat(ipc, "\n")
    t.truthy(joined:find("auto.log:probe line from the tile", 1, true) ~= nil, "env.log reaches bridge.log, not print")
    t.truthy(joined:find("menu_tile install ok=false stage=preconditions reason=no_ui_adapter ui_reason=no_ug_require kit_reason=kit_broke", 1, true) ~= nil, "reasons in the install line")
    t.eq(#printed, 0, "nothing printed while the IPC works")
    t.eq(type(log_fn), "function")
  end)

  t.test("m4 probe prefix reports env without side effects or globals", function()
    local stack = { "::/gui/menu/main_menu.tl" }
    local ipc_msgs = {}
    local fake_react = { recipeReplace = {}, originalRecipeFn = {}, recipeReplacementAllowed = true }
    local env, created = make_strict_env({
      pcall = pcall, type = type, tostring = tostring, error = error,
      getmetatable = getmetatable,
      print = function() end,
      _ug_filePathRequireStack = stack,
      _currentModIdTr = "",
      app = {},
      api = { gui = { react = { detail = { makeRecipeId = function() end } } }, modhub = {} },
      _react = fake_react,
      package = { loaded = {} },
      os = {
        getenv = function(arg_s)
          ipc_msgs[#ipc_msgs + 1] = arg_s
          if arg_s == "__MF3_IPC_v1__:4:ping" then return "OK:ipc_v1" end
          return "OK"
        end,
        time = os.time,
        clock = os.clock,
      },
      require = function(p)
        stack[#stack + 1] = p
        rawset(env, "_currentModIdTr", "mf3_menu_1")
        error("not installed")
      end,
      ug_require = function(p)
        stack[#stack + 1] = p
        rawset(env, "_currentModIdTr", "mf3_menu_1")
        error("not installed ug")
      end,
    })

    local fn = assert(load(m4_prefix .. "return 'ok'", "::/gui/menu/main_menu.tl", "t", env))
    t.eq(fn(), "ok")
    t.eq(#created, 0, "m4 creates no globals")
    t.eq(#stack, 1, "m4 restores stack after both failed requires")
    t.eq(env._currentModIdTr, "", "m4 restores _currentModIdTr")
    t.eq(fake_react.recipeReplace["__mf3_m4_probe"], nil, "temporary write key removed")
    local joined = table.concat(ipc_msgs, "\n")
    t.truthy(joined:find("M4 env:", 1, true) ~= nil, "M4 env line logged")
    t.truthy(joined:find("M4 react:", 1, true) ~= nil, "M4 react line logged")
    t.truthy(joined:find("writable=true", 1, true) ~= nil, "writable check succeeded")
    t.truthy(joined:find("ping=OK:ipc_v1", 1, true) ~= nil, "IPC ping succeeded")
    t.truthy(joined:find("M4 require: FAIL", 1, true) ~= nil, "require failure logged")
    t.truthy(joined:find("M4 ug_require: FAIL", 1, true) ~= nil, "ug_require fallback tested")
  end)
end
