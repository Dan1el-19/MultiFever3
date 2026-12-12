-- mf3_ui_probe_menu: entry of the UI probe in the main-menu state. The bridge's `lua_load` prefix (menu_tile=1,
-- docs/testing/prompts/menu_tile_bridge.md task A) hands the menu's environment to install(env) before the
-- first statement of gui/menu/main_menu.tl; probe M4 of docs/research/menu_tile.md decides what is visible.
--
-- Mode "inventory" only logs. Mode "gallery" additionally replaces the `MainPage` recipe with a wrapper that
-- draws the game's page and floats one button ("MF3 UI probe") in the top-left corner; the button opens the
-- gallery page in place of the main page, Back returns. Fail closed: if anything is missing or errors, the
-- game's own page is returned unchanged.
--
-- env: everything of mf3_ui_probe_run plus detail (api.gui.react.detail) and react_internal (_react).

local M = {}

local pcall, type, tostring, getmetatable = pcall, type, tostring, getmetatable

-- [GAME] probe M4 (docs/testing/menu_tile_probes.md, 2026-12-09): `api.gui.react.detail.makeRecipeId` is a
-- table in the menu state, so the game's functions may be callable tables: a __call metatable counts.
local function callable(x)
  local t = type(x)
  if t == "function" then return true end
  if t ~= "table" and t ~= "userdata" then return false end
  -- a metatable the script cannot read (protected, or no getmetatable in this state) says nothing about
  -- __call: such a value is accepted and the call itself, under pcall, decides
  local ok, mt = pcall(getmetatable, x)
  if not ok then return true end
  if mt == nil then return false end
  if type(mt) ~= "table" then return true end
  return mt.__call ~= nil
end
M.callable = callable

-- main_page.tl calls detail.makeRecipeId(name) itself [STAT, probe M1], so a wrapper that calls it the same
-- way adds no failure the game would not hit; any function, table or userdata is accepted, whatever
-- getmetatable shows ([GAME] 2026-12-12: the stricter check refused it in the menu state).
local function game_callable(x)
  local t = type(x)
  return t == "function" or t == "table" or t == "userdata"
end
M.game_callable = game_callable

local function install_replacement(env, run, report)
  local sink = report.sink
  local detail, internal = env.detail, env.react_internal
  if type(detail) ~= "table" or detail.makeRecipeId == nil then return false, "no_makeRecipeId" end
  if not game_callable(detail.makeRecipeId) then return false, "makeRecipeId_not_callable" end
  if type(internal) ~= "table" or type(internal.recipeReplace) ~= "table" then return false, "no_recipeReplace" end

  local gallery, main_probe
  local function setup(id)
    local g, why = run.build_gallery(env, report)
    if not g then error("gallery: " .. tostring(why)) end
    gallery = g
    local modules = report.summary.modules
    local react, b = modules["::/gui/main/react.lua"], modules["::/gui/main/builtin.lua"]
    local base = g.base_ctx()
    main_probe = react.RegisterRecipe("MF3UIProbeMainPage", function(p)
      local show = react.useState(report.settings.open == true)
      if show:old() then
        return b.FloatingLayout({ children = {
          b.FloatingLayoutChild({ h = -1, v = -1, item = b.Component({ layout = b.BoxLayout({ children = {
            gallery.page({ back = function() sink.emit("menu", "back") show:set(false) end }),
          } }) }) }),
        } })
      end
      local orig = internal.originalRecipeFn and internal.originalRecipeFn[id]
      local children = {}
      if game_callable(orig) then
        children[#children + 1] = b.FloatingLayoutChild({ h = -1, v = -1,
          item = b.Component({ mouseTransparent = true, layout = b.BoxLayout({ children = { orig(p) } }) }) })
      end
      local button = b.Button({
        meta = { class = "primary", tooltip = "MultiFever3 UI probe" },
        content = base.text("MF3 UI probe", "font-scale-body"),
        onClick = function() sink.emit("menu", "open gallery") show:set(true) end,
      })
      children[#children + 1] = b.FloatingLayoutChild({ h = 0, v = 0, item = b.Component({
        mouseTransparent = true, meta = { styleSheet = base.style({ padding = { 96, 0, 0, 24 } }) },
        layout = b.BoxLayout({ children = { button } }),
      }) })
      return b.FloatingLayout({ children = children })
    end)
  end

  local original_make = detail.makeRecipeId
  local wrote = pcall(function()
    detail.makeRecipeId = function(name, ...)
      local id = original_make(name, ...)
      if name == "MainPage" and id ~= nil and internal.recipeReplace[id] == nil then
        sink.emit("menu", "MainPage recipe id caught")
        internal.recipeReplace[id] = function(...)
          if not main_probe then
            local ok, err = pcall(setup, id)
            if not ok or not main_probe then
              sink.emit("menu", "setup failed, game page restored: " .. tostring(err))
              internal.recipeReplace[id] = nil
              return internal.originalRecipeFn[id](...)
            end
            sink.emit("menu", "probe page ready")
          end
          return main_probe(...)
        end
      end
      return id
    end
  end)
  if not wrote then return false, "makeRecipeId_readonly" end
  return true
end

function M.install(env)
  env.state = "menu"
  local run = env.run
  if type(run) ~= "table" then
    local ok, mod = pcall(env.load, "mf3_ui_probe_run")
    if not ok then return { ok = false, reason = "no_run_module: " .. tostring(mod) } end
    run = mod
  end
  local report = run.open(env)
  if not report.ok then return report end
  -- the replacement is armed BEFORE the inventory loads game modules: loading a page module can register
  -- MainPage, and the recipe id is only caught while makeRecipeId is wrapped
  if report.settings.mode == "gallery" then
    local ok, why = install_replacement(env, run, report)
    report.replacement = ok
    report.sink.emit("menu", "replacement " .. (ok and "armed" or ("not armed: " .. tostring(why))))
  end
  return run.inventory(env, report)
end

return M
