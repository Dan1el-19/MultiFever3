-- mf3_speed_clamp (D-154): the game's speed buttons must not lower the session speed on their own.
local here = (arg and arg[0] or "tests/lua/run.lua"):match("^(.*)[/\\]run%.lua$") or "tests/lua"
local path = here .. "/../../mod/mf3_bridge/content/mf3_speed_clamp.lua"

local function load_module()
  return assert(loadfile(path))()
end

-- api.gui.game.getEstimatedMaximumGameSpeed as a callable table, like the engine's functions [GRA, D-118].
local function make_api(estimate)
  local box = { value = estimate }
  local fn = setmetatable({}, { __call = function() return box.value end, __metatable = false })
  local storage = { getEstimatedMaximumGameSpeed = fn }
  local game = setmetatable({}, {
    __index = storage,
    __newindex = function(_, k, v)
      if storage[k] == nil then error("api.gui.game rejects new field: " .. tostring(k)) end
      storage[k] = v
    end,
  })
  return { gui = { game = game } }, box
end

local function make_native(session)
  local st = { session = session, reads = 0, fail = false }
  st.native = {
    refuse_state = function()
      st.reads = st.reads + 1
      if st.fail then return nil, "bridge_absent" end
      return { enabled = false, session = st.session }, nil
    end,
  }
  return st
end

return function(t)
  local test, eq = t.test, t.eq

  test("speed clamp: no session keeps the game's estimate", function()
    local m = load_module()
    local api, box = make_api(2)
    local st = make_native("inactive")
    local stats = assert(m.install(api, { native = st.native, clock = function() return 0 end, getenv = function() return nil end }))
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 2)
    box.value = 3
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 3)
    eq(stats.overridden, 0)
  end)

  test("speed clamp: a session holds the estimate at 4 and logs a lower estimate once", function()
    local m = load_module()
    local api, box = make_api(3)
    local st = make_native("intercept")
    local logs = {}
    local stats = assert(m.install(api, {
      native = st.native, clock = function() return 0 end, getenv = function() return nil end,
      log = function(s) logs[#logs + 1] = s end,
    }))
    for _ = 1, 5 do eq(api.gui.game.getEstimatedMaximumGameSpeed(), 4) end
    box.value = 2
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 4)
    eq(stats.overridden, 6)
    local est = 0
    for _, l in ipairs(logs) do if l:find("game estimate", 1, true) then est = est + 1 end end
    eq(est, 2, "one line per distinct estimate")
    t.truthy(logs[1]:find("session, estimate held at 4", 1, true), logs[1])
  end)

  test("speed clamp: never returns 0 and leaves pause to the game", function()
    local m = load_module()
    local api = make_api(0)
    local st = make_native("resync")
    assert(m.install(api, { native = st.native, clock = function() return 0 end, getenv = function() return nil end }))
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 4)
  end)

  test("speed clamp: session state is read at most every REFRESH_S", function()
    local m = load_module()
    local api = make_api(1)
    local now = 0
    local st = make_native("intercept")
    assert(m.install(api, { native = st.native, clock = function() return now end, getenv = function() return nil end }))
    for _ = 1, 50 do api.gui.game.getEstimatedMaximumGameSpeed() end
    eq(st.reads, 1)
    now = 0.6
    st.session = "inactive"
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 1, "session end seen after the refresh")
    eq(st.reads, 2)
  end)

  test("speed clamp: without a clock the state is re-read after REFRESH_CALLS calls", function()
    local m = load_module()
    local api = make_api(2)
    local st = make_native("intercept")
    assert(m.install(api, { native = st.native, clock = function() return nil end, getenv = function() return nil end }))
    for _ = 1, m.REFRESH_CALLS do api.gui.game.getEstimatedMaximumGameSpeed() end
    eq(st.reads, 1)
    api.gui.game.getEstimatedMaximumGameSpeed()
    eq(st.reads, 2)
  end)

  test("speed clamp: bridge without an answer counts as no session", function()
    local m = load_module()
    local api = make_api(2)
    local st = make_native("intercept")
    st.fail = true
    local stats = assert(m.install(api, { native = st.native, clock = function() return 0 end, getenv = function() return nil end }))
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 2)
    eq(stats.state_errors, 1)
  end)

  test("speed clamp: MF3_SPEED_CLAMP=1 keeps the game's clamp in a session", function()
    local m = load_module()
    local api = make_api(2)
    local st = make_native("intercept")
    local stats = assert(m.install(api, {
      native = st.native, clock = function() return 0 end,
      getenv = function(k) if k == "MF3_SPEED_CLAMP" then return "1" end return nil end,
    }))
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 2)
    eq(stats.keep_clamp, true)
  end)

  test("speed clamp: install is idempotent and reports a missing API", function()
    local m = load_module()
    local api = make_api(2)
    local st = make_native("intercept")
    local deps = { native = st.native, clock = function() return 0 end, getenv = function() return nil end }
    local s1 = assert(m.install(api, deps))
    local s2 = assert(m.install(api, deps))
    eq(s1, s2)
    eq(api.gui.game.getEstimatedMaximumGameSpeed(), 4)
    t.is_nil_err(m.install({ gui = {} }, deps), select(2, m.install({ gui = {} }, deps)), "missing_api_gui_game")
    t.is_nil_err(m.install(api, {}), select(2, m.install(api, {})), "missing_deps")
  end)
end
