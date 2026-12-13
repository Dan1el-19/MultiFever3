-- mf3_menu_page: react side of the tile. Replaces the game's `MainPage` recipe with a wrapper that draws
-- the original page and floats the Multiplayer card over it (the lobby is drawn inside the same
-- replacement, because an unknown page name disables mod management, re_notes/menu_lua_load_40444.md
-- §2.6), and replaces `ProgressPage` so that the load shows the barrier state while the session runs.
--
-- Everything the game provides arrives through `env`, so the whole file is testable with mocks:
--   env.detail       api.gui.react.detail (makeRecipeId)           [STAT] M1
--   env.react        _react (recipeReplace, originalRecipeFn)      [STAT] M1; visibility from a required file [TO VERIFY] M4
--   env.ui           tree builders over the game's primitives (see below)   [TO VERIFY] M5
--   env.kit          optional UI kit (mf3_menu_ui_kit instance) with env.kit_data = { model, theme }; when
--                    present the lobby and loading pages draw the session bar, the player list and the
--                    mod bar through it, otherwise the plain text rendering below is used (D-106)
--   env.use_step     optional: use_step(fn) registers a per-step callback (engine_react_util.useStepState)
-- ui interface: floating({ {node=, anchor={x,y}, fill=bool}... }) (fill: the node fills the page, as the
--   game's original page does), card_button{title,subtitle,onClick},
--   panel{title, children, message}, text{text,tone}, button{label,enabled,onClick},
--   text_field{label,value,onChange}, list_item{text,selected,onClick}, banner{text}; optional react
--   helpers recipe(name, fn), use_refresh(), use_step(fn) of the game adapter (mf3_menu_ui_game, D-132).
-- Fail closed: any error inside a replacement returns the original page unchanged; a missing piece at
-- install time installs nothing and reports why.

local M = {}

M.WANTED = { MainPage = true, ProgressPage = true }

-- [GAME] probe M4 (docs/testing/menu_tile_probes.md, 2026-12-09): `type(api.gui.react.detail.makeRecipeId)`
-- is "table" in the menu state, so the game's functions may be callable tables, as the engine functions
-- of the game state are (D-118). A table or userdata counts as callable when its metatable has __call, or
-- when its metatable cannot be read at all (protected, D-145: the PR 107 build refused makeRecipeId for that
-- reason); the call itself, under pcall, then decides. A table without a metatable is not callable.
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

-- One-line description of a value for the log: its type and what its metatable shows.
function M.describe(x)
  local t = type(x)
  if t ~= "table" and t ~= "userdata" then return t end
  local ok, mt = pcall(getmetatable, x)
  if not ok then return t .. " getmetatable_error" end
  if mt == nil then return t .. " mt=none" end
  if type(mt) ~= "table" then return t .. " mt=protected:" .. type(mt) end
  local keys = {}
  for k in pairs(mt) do keys[#keys + 1] = tostring(k) end
  table.sort(keys)
  return t .. " mt={" .. table.concat(keys, ",") .. "}"
end

-- How a value would be called, for the log: "function", "__call", "no_call" (a visible metatable
-- without __call), "hidden" (getmetatable fails or the metatable is protected), "no_metatable" or
-- "not_callable" (any other type).
local function call_shape(x)
  local t = type(x)
  if t == "function" then return "function" end
  if t ~= "table" and t ~= "userdata" then return "not_callable" end
  local ok, mt = pcall(getmetatable, x)
  if not ok then return "hidden" end
  if mt == nil then return "no_metatable" end
  if type(mt) ~= "table" then return "hidden" end
  return mt.__call ~= nil and "__call" or "no_call"
end
M.call_shape = call_shape

-- The game's own code calls these values: main_page.tl calls api.gui.react.detail.makeRecipeId(name)
-- [STAT, probe M1] and react calls _react.originalRecipeFn[id] when no replacement is set. A wrapper that
-- calls them the same way adds no failure the game would not hit itself, so any function, table or
-- userdata is accepted, whatever getmetatable shows. [GAME] 2026-12-12 (PR 107 at 7de04a3): the
-- stricter check refused makeRecipeId in the menu state (`makeRecipeId_not_callable`).
local function game_callable(x)
  local t = type(x)
  return t == "function" or t == "table" or t == "userdata"
end
M.game_callable = game_callable

local function render_panel(ui, vm, act, kit)
  local kids = {}
  local function add(n) kids[#kids + 1] = n end
  if kit and vm.session then add(kit:session_status_bar({ summary = vm.session })) end
  for _, f in ipairs(vm.fields) do
    add(ui.text_field({ label = f.label, value = f.value, onChange = function(v) act("set_field", { name = f.name, value = v }) end }))
  end
  for _, s in ipairs(vm.saves) do
    add(ui.list_item({ text = s.name, selected = s.selected, onClick = function() act("select_save", s.index) end }))
  end
  if kit and vm.player_rows then
    add(kit:player_list({ rows = vm.player_rows }))
  else
    for _, p in ipairs(vm.players) do
      add(ui.text({ text = (p.self and "> " or "  ") .. p.name .. (p.ready and "  [ready]" or "") .. (p.loaded and "  [loaded]" or ""), tone = "normal" }))
    end
  end
  if kit and vm.mod_summary then add(kit:mod_status_bar({ summary = vm.mod_summary })) end
  if kit and vm.compat_view then
    add(kit:compat_list({ view = vm.compat_view }))
  else
    for _, m in ipairs(vm.mods) do
      local good = m.state == "MATCH" or m.state == "DLC_OK"
      -- with the kit the bar summarizes the matching mods; only the others are listed
      if not (kit and vm.mod_summary and good) then
        add(ui.text({ text = m.name .. ": " .. m.text, tone = m.tone or (good and "normal" or "warn") }))
      end
    end
  end
  for _, l in ipairs(vm.lines) do add(ui.text({ text = l.text, tone = l.tone })) end
  for _, b in ipairs(vm.buttons) do
    add(ui.button({ label = b.label, enabled = b.enabled, onClick = function() act(b.id, b.arg) end }))
  end
  return ui.panel({ title = vm.title, children = kids, message = vm.message })
end

-- Builds the tree for one draw; returns a node or nil (caller falls back to the original).
function M.render(name, env, ctl, orig_tree, after_act)
  local ui = env.ui
  local act = function(id, arg)
    ctl:act(id, arg)
    if after_act then after_act() end
  end
  local kit = env.kit
  local vm = env.view.build(ctl, kit and env.kit_data or nil)
  if name == "MainPage" then
    if vm.page == "none" then
      -- D-146: the card covers the right half of the game's "New game" card; without the layout module
      -- (or when its arithmetic fails) it sits at the bottom centre as before
      local anchor, size, gap = { 0.5, 0.95 }, nil, nil
      if env.layout then
        local lok, place = pcall(env.layout.right_half_of_new_game, env.layout_opts)
        if lok and type(place) == "table" then
          local h, v = env.layout.alignment(place)
          anchor, size, gap = { h, v }, { place.w, place.h }, place.gap
        end
      end
      local card = ui.card_button({ title = vm.card.title, subtitle = vm.card.subtitle, size = size, gap = gap, onClick = function() act("open") end })
      return ui.floating({ { node = orig_tree, anchor = { 0.5, 0.5 }, fill = true }, { node = card, anchor = anchor } })
    end
    return ui.floating({ { node = render_panel(ui, vm, act, kit), anchor = { 0.5, 0.5 } } })
  end
  -- ProgressPage: draw the game's page; during a session add the barrier banner
  if ctl.in_session or vm.page == "loading" then
    local title = vm.lines[1] and vm.lines[1].text or "Multiplayer session"
    local parts = { { node = orig_tree, anchor = { 0.5, 0.5 }, fill = true } }
    if kit and vm.session and vm.player_rows then
      -- who has finished loading: the barrier waits for every row to read "loaded". Title, session bar and
      -- player rows share one panel with a solid background, as the lobby window has, so they stay readable
      -- over the loading picture ([GRA] 2026-12-12: rows on the bare picture were hard to read)
      local rows = { kit:session_status_bar({ summary = vm.session }), kit:player_list({ rows = vm.player_rows, compact = true }) }
      -- the picture of the loading page covers everything below y ~ 200 (of 1080): the panel sits at the top
      parts[#parts + 1] = { node = ui.panel({ title = title, children = rows, compact = true }), anchor = { 0.5, 0.02 } }
    else
      parts[#parts + 1] = { node = ui.banner({ text = title }), anchor = { 0.5, 0.05 } }
    end
    return ui.floating(parts)
  end
  return nil
end

local function inline_replacement(name, id, env, ctl)
  return function(...)
    local orig = env.react.originalRecipeFn and env.react.originalRecipeFn[id]
    if not game_callable(orig) then return nil end
    local tree = orig(...)
    local ok, out = pcall(function()
      if env.use_step then env.use_step(function(source) ctl:step(source) end) else ctl:step() end
      return M.render(name, env, ctl, tree)
    end)
    if ok and out ~= nil then return out end
    if not ok and env.log then env.log("page " .. name .. " failed: " .. tostring(out)) end
    return tree
  end
end

-- Body of the page recipe of the game adapter (D-132). The hooks come first and run on every draw, so
-- their order never changes; a hook the game refuses fails the same way on every draw. The lobby
-- controller steps on the adapter's timer and the page draws again while the lobby page is open or a
-- session runs, and after every action of the player.
local function recipe_body(name, id, env, ctl)
  local ui, log = env.ui, env.log or function() end
  return function(...)
    local rok, refresh = pcall(ui.use_refresh)
    if not rok then refresh = nil end
    pcall(ui.use_step, function(source)
      local sok, err = pcall(function() ctl:step(source) end)
      if not sok then log("page " .. name .. " step failed: " .. tostring(err)) end
      if refresh and (ctl.in_session or (ctl.page ~= nil and ctl.page ~= "none")) then refresh() end
    end)
    local orig = env.react.originalRecipeFn and env.react.originalRecipeFn[id]
    if not game_callable(orig) then return nil end
    local tree = orig(...)
    local ok, out = pcall(M.render, name, env, ctl, tree, refresh)
    if ok and out ~= nil then return out end
    if not ok then log("page " .. name .. " failed: " .. tostring(out)) end
    -- the root of a recipe must be a layout ([GRA] 2026-12-12: "Recipe child must be a layout" took the UI
    -- down on a plain world load from the menu, when no session ran and the game's own page was handed back
    -- as it came): the game's page goes in a floating layout of its own, as in the session overlay
    local wok, wrapped = pcall(ui.floating, { { node = tree, anchor = { 0.5, 0.5 }, fill = true } })
    if wok and wrapped ~= nil then return wrapped end
    return tree
  end
end

-- With the game adapter (ui.recipe, ui.use_refresh, ui.use_step) the replacement returns an element of
-- a recipe of our own, registered on the first draw, and the original page is drawn inside it, as
-- MPFever's menu page does [THEIR CODE]; react hooks then belong to that recipe. If the recipe cannot be
-- registered, the replacement removes itself and the game's page is drawn. Without the adapter (the
-- test fakes) the replacement draws inline.
local function make_replacement(name, id, env, ctl)
  local ui = env.ui
  if not (type(ui) == "table" and callable(ui.recipe) and callable(ui.use_refresh) and callable(ui.use_step)) then
    return inline_replacement(name, id, env, ctl)
  end
  local log = env.log or function() end
  local recipe = nil
  local function original(...)
    local orig = env.react.originalRecipeFn and env.react.originalRecipeFn[id]
    if game_callable(orig) then return orig(...) end
    return nil
  end
  return function(...)
    if recipe == nil then
      local ok, r = pcall(ui.recipe, "MF3Menu" .. name, recipe_body(name, id, env, ctl))
      if ok and callable(r) then
        recipe = r
      else
        recipe = false
        log("page " .. name .. ": recipe not registered, game page kept: " .. tostring(r))
        pcall(function() env.react.recipeReplace[id] = nil end)
      end
    end
    if recipe then
      local ok, el = pcall(recipe, ...)
      if ok and el ~= nil then return el end
      log("page " .. name .. ": recipe call failed: " .. tostring(el))
    end
    return original(...)
  end
end

-- Wraps detail.makeRecipeId so that the ids of the wanted recipes are caught when the game registers
-- them (main_menu.tl requires our file before it requires the pages). Returns report.
function M.install(env, ctl)
  local report = { installed = {}, ok = false }
  local detail, react, ui = env.detail, env.react, env.ui
  if type(detail) ~= "table" or detail.makeRecipeId == nil then report.reason = "no_makeRecipeId"; return report end
  if not game_callable(detail.makeRecipeId) then
    report.reason, report.info = "makeRecipeId_not_callable", M.describe(detail.makeRecipeId)
    return report
  end
  report.make_shape = call_shape(detail.makeRecipeId)
  if env.log then pcall(env.log, "page makeRecipeId shape=" .. report.make_shape) end
  if type(react) ~= "table" or type(react.recipeReplace) ~= "table" then report.reason = "no_recipeReplace"; return report end
  if type(ui) ~= "table" then report.reason = "no_ui_adapter"; return report end
  local orig = detail.makeRecipeId
  local wrote = pcall(function()
    detail.makeRecipeId = function(name, ...)
      local cok, id = pcall(orig, name, ...)
      if not cok then
        -- the game's function could not be called as assumed: step aside and let the game's error stand
        pcall(function() detail.makeRecipeId = orig end)
        if env.log then env.log("page: makeRecipeId call failed, wrapper removed: " .. tostring(id)) end
        error(id, 0)
      end
      if M.WANTED[name] and id ~= nil and react.recipeReplace[id] == nil then
        react.recipeReplace[id] = make_replacement(name, id, env, ctl)
        report.installed[#report.installed + 1] = name
      end
      return id
    end
  end)
  if not wrote then report.reason = "makeRecipeId_readonly"; return report end
  report.ok = true
  report.uninstall = function() pcall(function() detail.makeRecipeId = orig end) end
  return report
end

return M
