-- mf3_menu: entry of the main-menu Multiplayer tile (D-102). The bridge prefixes gui/menu/main_menu.tl
-- with `pcall(require, "<modId>::/mf3_menu.lua")` (menu_tile=1, the `lua_load` hook of D-109) and the
-- statement that follows hands the game's menu environment to install().
--
-- install(env) never throws. It checks every precondition first and installs nothing unless all hold
-- (fail closed: the game's own menu stays untouched); the returned report says why.
--
-- env (all supplied by the prefix statement or by the tests):
--   env.load(name)      loads a sibling module of this mod (the prefix builds it from require + "<modId>::/")
--   env.app, env.api    the menu state's app and api tables
--   env.detail, env.react, env.ui, env.use_step   see mf3_menu_page
--   env.transport       function(body) -> reply: the bridge channel (mf3_native IPC), nil = no bridge
--   env.ui              optional ui adapter; default mf3_menu_ui_game (D-132, written before probe M5, not run
--                       in the game)
--   env.ug_require      optional: the game's module loader for mf3_menu_ui_game (default: the menu state's
--                       global `ug_require`)
--   env.await_info      adapter for the asynchronous app.getSavegameInfo ([TO VERIFY] M7)
--   env.clock, env.log, env.config  (config.name, port, address defaults)
--   env.game_build      optional integer: the game build the compatibility list is matched against
--   env.mp_version      optional string: version of the local MF3 mods; the host puts it in its manifest and a
--                       joining player compares it with the host's (MP_MOD_MISMATCH, detail "version")

local M = {}

local pcall, type = pcall, type

M.MODULES = { "ipc", "bridge", "manifest", "modcheck", "gate", "loader", "lobby", "view", "page", "layout", "ports", "ui_theme", "ui_model", "ui_kit", "ui_game", "compat_data", "compat" }

-- The test runner's automation (mf3_menu_auto, D-144) is loaded only when the game process has one of its
-- variables; returns the getenv function then, else nil. A player's game never has them.
local function auto_getenv(env)
  local getenv = env.getenv
  if getenv == nil then
    local ok, g = pcall(function() return os.getenv end)
    if ok then getenv = g end
  end
  if type(getenv) ~= "function" then return nil end
  for _, name in ipairs({ "MF3_AUTO_MENU_PROBES", "MF3_AUTO_MENU_LOBBY" }) do
    local ok, v = pcall(getenv, name)
    if ok and type(v) == "string" and v ~= "" then return getenv end
  end
  return nil
end

function M.install(env)
  local report = { ok = false, stage = "start" }
  local ok, err = pcall(function()
    if type(env) ~= "table" or type(env.load) ~= "function" then report.reason = "no_loader" return end
    local mods = {}
    for _, name in ipairs(M.MODULES) do
      report.stage = "load_" .. name
      mods[name] = env.load("mf3_menu_" .. name)
    end

    report.stage = "preconditions"
    if type(env.transport) ~= "function" then report.reason = "no_bridge" return end
    if type(env.app) ~= "table" or type(env.api) ~= "table" then report.reason = "no_app_api" return end

    -- automated probes of the test runner (never present in a player's game)
    local auto, auto_settings
    local getenv = auto_getenv(env)
    if getenv then
      local aok, am = pcall(env.load, "mf3_menu_auto")
      if aok and type(am) == "table" then
        auto, auto_settings = am, am.settings(getenv)
      elseif env.log then
        env.log("MF3MENUAUTO start FAIL load mf3_menu_auto: " .. tostring(am))
      end
    end
    if auto and auto_settings then
      local probe_env = { log = env.log, clock = env.clock, api = env.api, app = env.app, react = env.react, detail = env.detail, ug_require = env.ug_require }
      report.auto = auto.run_probes(probe_env, auto_settings, mods)
      if auto_settings.probes.m5 then
        -- the UI probe and the tile both replace MainPage: the probe run leaves the tile out
        report.reason = "auto_m5"
        return
      end
    end
    local ui = env.ui
    if ui == nil then
      local built, why = mods.ui_game.build(env)
      ui = built
      report.ui_reason = why
    end
    if type(ui) ~= "table" then
      -- the adapter's reason goes into `reason` too: the menu prefix logs only one of the two fields
      report.reason = report.ui_reason and ("no_ui_adapter:" .. tostring(report.ui_reason)) or "no_ui_adapter"
      return
    end

    report.stage = "wire"
    local log = env.log or function() end
    local clock = env.clock or function() return os.clock() end
    local bridge = mods.bridge.new(env.transport, mods.ipc)
    local hub = mods.ports.hub(env.api, env.app, function(text) log("modhub: " .. text) end)
    local mp_ids = {}
    for id in pairs(mods.manifest.DEFAULT_MP_SELF) do mp_ids[#mp_ids + 1] = id end
    table.sort(mp_ids)
    local lp = mods.ports.local_port(env.app, bridge, function() return mp_ids end)
    -- app.getSavegameInfo is asynchronous: without an adapter from the environment the controller's own
    -- step polls the object (mf3_menu_ports.info_awaiter, [TO VERIFY] M7)
    local await_info, awaiter = env.await_info, nil
    if await_info == nil then
      awaiter = mods.ports.info_awaiter(clock, function(_, text) log("save info: " .. text) end)
      await_info = awaiter.await
    end
    local saves = mods.ports.saves(env.app, env.api, await_info)
    local loader = mods.loader.new({ app = env.app, api = env.api, saves = saves, make_mod_id = env.make_mod_id or lp.mod_id, log = log })
    local gate = mods.gate.new(env.app, log)
    -- the compatibility list is optional: without it the detected-mods screen reports "unavailable"
    local compat, compat_reason = mods.compat.new(mods.compat_data)
    if not compat then report.compat_reason = compat_reason end
    local ctl = mods.lobby.new({
      bridge = bridge, manifest = mods.manifest, modcheck = mods.modcheck, loader = loader, gate = gate,
      saves = saves, lp = lp, hub = hub or { logged_in = function() return false end }, clock = clock, log = log,
      mp_ids = mp_ids, defaults = env.config, compat = compat, game_build = env.game_build, mp_version = env.mp_version,
    })

    -- extra work on every step of the controller: the save info poll and the test runner's lobby script
    local player = auto and auto_settings and auto_settings.role and auto.lobby_player(ctl, auto_settings, { log = env.log, clock = clock }) or nil
    -- probe M8: the load and the start barrier driven from the menu state (the driver is not stepped there)
    local m8 = auto and auto_settings and auto_settings.probes.m8 and auto_settings.save
      and auto.m8_player(auto_settings, { log = env.log, clock = clock, app = env.app, saves = saves }) or nil
    if awaiter or player or m8 then
      local base_step = ctl.step
      ctl.step = function(self, ...)
        if awaiter then pcall(awaiter.poll) end
        local result = base_step(self, ...)
        if player then pcall(player.tick) end
        if m8 then pcall(m8.tick) end
        return result
      end
    end
    report.autoplay = player or m8

    report.stage = "page"
    local page_env = {
      detail = env.detail, react = env.react, ui = ui, use_step = env.use_step, log = log, view = mods.view,
      layout = mods.layout,
    }
    -- the UI kit is optional: an adapter without the required primitives keeps the plain rendering
    local kit, kit_reason = mods.ui_kit.new(ui, mods.ui_theme, mods.ui_model)
    if kit then
      page_env.kit, page_env.kit_data = kit, { model = mods.ui_model, theme = mods.ui_theme }
    else
      report.kit_reason = kit_reason
    end
    local lok, place = pcall(mods.layout.right_half_of_new_game)
    if lok then log("tile layout: right half of the New game card " .. mods.layout.describe(place)) end
    local page = mods.page.install(page_env, ctl)
    report.page = page
    if not page.ok then
      report.reason = page.reason
      log("page install failed: " .. tostring(page.reason) .. (page.info and (" makeRecipeId=" .. page.info) or ""))
      return
    end
    report.controller, report.ok, report.stage = ctl, true, "done"
  end)
  if not ok then report.ok, report.reason = false, "error: " .. tostring(err) end
  return report
end

return M
