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
--   env.await_info      adapter for the asynchronous app.getSavegameInfo ([TO VERIFY] M7); default: mf3_menu_async
--                       (D-145), pumped from the lobby controller's step
--   env.clock, env.log, env.config  (config.name, port, address defaults)
--   env.getenv          optional: environment lookup for the test runner's install-time probe M5 (default
--                       os.getenv; MF3_AUTO_MENU_PROBES=m5 loads mf3_ui_probe_1 in place of the tile, D-145)
--   env.game_build      optional integer: the game build the compatibility list is matched against
--   env.mp_version      optional string: version of the local MF3 mods; the host puts it in its manifest and a
--                       joining player compares it with the host's (MP_MOD_MISMATCH, detail "version")

local M = {}

local pcall = pcall

-- os.getenv of the menu state, or nil
local function os_getenv()
  local ok, g = pcall(function() return os.getenv end)
  if ok and type(g) == "function" then return g end
  return nil
end

M.MODULES = { "ipc", "bridge", "manifest", "modcheck", "gate", "loader", "lobby", "view", "page", "layout", "ports", "ui_theme", "ui_model", "ui_kit", "ui_game", "compat_data", "compat", "async", "auto" }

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
    -- probe M5 of the test runner (MF3_AUTO_MENU_PROBES=m5, never set in a player's game): the UI framework
    -- probe replaces MainPage in place of the tile (D-145)
    local probes = mods.auto.env_probes(env.getenv or os_getenv())
    if probes and probes.m5 then
      report.m5 = mods.auto.probe_m5(env, env.getenv or os_getenv())
      report.reason = "auto_m5"
      return
    end
    local ui = env.ui
    if ui == nil then
      local built, why = mods.ui_game.build(env)
      ui = built
      report.ui_reason = why
    end
    if type(ui) ~= "table" then
      -- every check of the adapter, not only the first failure, as MF3MENUAUTO ui lines (D-145)
      if env.ui == nil then mods.auto.log_ui_diag(mods.ui_game, env, env.log) end
      -- the adapter's reason goes into `reason` too: the menu prefix logs only one of the two fields
      report.reason = report.ui_reason and ("no_ui_adapter:" .. tostring(report.ui_reason)) or "no_ui_adapter"
      return
    end

    report.stage = "wire"
    local log = env.log or function() end
    local clock = env.clock or function() return os.clock() end
    local bridge = mods.bridge.new(env.transport, mods.ipc)
    local hub = mods.ports.hub(env.api, env.app)
    local mp_ids = {}
    for id in pairs(mods.manifest.DEFAULT_MP_SELF) do mp_ids[#mp_ids + 1] = id end
    table.sort(mp_ids)
    local lp = mods.ports.local_port(env.app, bridge, function() return mp_ids end)
    -- the default await_info adapter (D-145) polls the AsyncResult on the controller's step
    local waiter, await_info = nil, env.await_info
    if await_info == nil then
      waiter = mods.async.new({ clock = clock, log = log })
      await_info = waiter:bind()
    end
    local saves = mods.ports.saves(env.app, env.api, await_info)
    local loader = mods.loader.new({ app = env.app, api = env.api, saves = saves, make_mod_id = env.make_mod_id })
    local gate = mods.gate.new(env.app, log)
    -- the compatibility list is optional: without it the detected-mods screen reports "unavailable"
    local compat, compat_reason = mods.compat.new(mods.compat_data)
    if not compat then report.compat_reason = compat_reason end
    local ctl = mods.lobby.new({
      bridge = bridge, manifest = mods.manifest, modcheck = mods.modcheck, loader = loader, gate = gate,
      saves = saves, lp = lp, hub = hub or { logged_in = function() return false end }, clock = clock, log = log,
      mp_ids = mp_ids, defaults = env.config, compat = compat, game_build = env.game_build, mp_version = env.mp_version,
    })
    -- automation agent (D-145): idle unless the bridge has auto_jobs=1; it and the default await_info
    -- adapter run on the controller's own step, so they need no timer of their own
    local agent = mods.auto.new({
      transport = env.transport, clock = clock, ctl = ctl, app = env.app, api = env.api, saves = saves,
      report = report, waiter = waiter, log = log,
    })
    local base_step = ctl.step
    ctl.step = function(c, ...)
      if waiter then waiter:pump() end
      local r = base_step(c, ...)
      agent:pump()
      return r
    end
    report.agent = agent.enabled and "armed" or "off"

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
    if not page.ok then report.reason = page.reason return end
    report.controller, report.ok, report.stage = ctl, true, "done"
  end)
  if not ok then report.ok, report.reason = false, "error: " .. tostring(err) end
  return report
end

return M
