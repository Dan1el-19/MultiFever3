-- mf3_menu_ui_game: binds the ui interface of mf3_menu_page and of the UI kit to the game's react
-- framework in the main-menu state (D-132).
--
-- Status: written before probe M5 and NOT run in the game. Every constructor call and every property
-- below has the shape that MPFever's menu page (mod/mpfever_1/content/mpfever_menu.lua, commit a9e75db;
-- API shapes only, no code copied) and our own UI probe (mod/mf3_ui_probe, D-108) use in the same
-- state: `ug_require` of `::/gui/main/react.lua`, `::/gui/main/builtin.lua` and
-- `::/gui/menu/menu_icon_react_util.tl`; builtin.TextView / Component / BoxLayout / FloatingLayout /
-- FloatingLayoutChild{h,v,item} / Button{meta,content,onClick} / TextInputField{value,placeholderText,
-- onTyping} / ProgressBar{value}; api.gui.StyleSheet with Vec2f / Vec4f values; menuUi.CardButton with
-- makeCardLabelBottomComponent; react.RegisterRecipe / useState / onStepTimer [THEIR CODE]. How these
-- draw in build 40444 is [TO VERIFY] in probe M5 (docs/testing/prompts/ui_probe_m5.md). Run the probe
-- first; when it shows a different shape, only this file changes.
--
-- build(env) -> ui | nil, reason. Fail closed: a missing module or a required constructor that cannot
-- be called returns nil and the reason, and mf3_menu.install then installs nothing. Optional pieces
-- (the card helper, the progress bar, style sheets) degrade to plainer drawing instead.
--
-- env.ug_require   the game's module loader; when absent, the global `ug_require` of the menu state is
--                  used (probe M4: ug_req=function [GAME]), read with rawget and then through the
--                  metatable of _G
-- env.api          the menu state's api table (StyleSheet, Vec2f, Vec4f)
-- env.log          optional logger
--
-- Besides the drawing primitives the returned table carries three react helpers for the page:
--   ui.recipe(name, fn)   registers a page recipe (react.RegisterRecipe)
--   ui.use_refresh()      inside a recipe: a function that makes the recipe draw again
--   ui.use_step(fn)       inside a recipe: fn(source) runs about every REFRESH_S seconds, from react.onStep
--                         (every frame, main thread) and react.onStepTimer (worker thread), D-151

local M = {}

local pcall, type, tostring, tonumber, ipairs, getmetatable, rawget = pcall, type, tostring, tonumber, ipairs, getmetatable, rawget

M.PATHS = {
  react = "::/gui/main/react.lua",
  builtin = "::/gui/main/builtin.lua",
  menu = "::/gui/menu/menu_icon_react_util.tl",
}

-- Seconds between two steps of the lobby controller while the page is shown (the bridge answers
-- without blocking, so a quarter second keeps the lobby current without drawing every frame).
M.REFRESH_S = 0.25
M.FRAMES_PER_STEP = 15  -- frames per controller step when no clock is available
M.PUMP_LOG_EVERY = 200  -- runs between two log lines of the pump (after the first of each source)

-- Base layout unit of the menu: one spacing unit of the theme is this many layout units [HYPOTHESIS].
M.UNIT = 6

-- Text colours of the tones (RGBA). "normal" keeps the class colour of the game.
M.TONE_COLOR = {
  muted = { 0.62, 0.62, 0.62, 1 },
  ok = { 0.45, 0.80, 0.45, 1 },
  warn = { 0.95, 0.75, 0.25, 1 },
  error = { 0.95, 0.40, 0.35, 1 },
  accent = { 0.40, 0.70, 1.00, 1 },
  gold = { 0.93, 0.76, 0.25, 1 },
}

-- The look of the Multiplayer card (D-147): drawn from primitives, in colours of the game's logo, with no
-- picture. A picture card would be the game's CardButton with the game's pictures, which is what other
-- multiplayer mods show; ours is a plain dark panel with a gold frame and its own text.
M.CARD_LOOK = {
  background = { 0.07, 0.11, 0.17, 0.96 },
  frame = { 0.93, 0.76, 0.25, 1 },
  frame_width = 3,
  gap_fill = { 0.05, 0.08, 0.13, 1 },     -- the strip between the halves, near the menu's background
  bar = { 0.10, 0.16, 0.25, 1 },           -- the label bar at the bottom, like the game's cards
  bar_height = 64,
  bar_padding = { 14, 18, 8, 18 },
  body_padding = { 96, 24, 0, 24 },
}

-- Pictures of the fallback card (no style sheets): the game's own menu pictures, loaded from the game's
-- files by the game's CardButton. Not used by the card of D-147.
M.CARD_IMAGES = {
  "::/gui/menu/images/temperate_ingame.tga",
  "::/gui/menu/images/subarctic_ingame.tga",
  "::/gui/menu/images/tropical_ingame.tga",
  "::/gui/menu/images/dry_ingame.tga",
}

-- [GAME] probe M4: the game's functions may be callable tables; a __call metatable counts.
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

local function field(t, k)
  if type(t) ~= "table" and type(t) ~= "userdata" then return nil end
  local ok, v = pcall(function() return t[k] end)
  if ok then return v end
  return nil
end

local function find_loader(env)
  if callable(env.ug_require) then return env.ug_require end
  local ok, g = pcall(function() return rawget(_G, "ug_require") end)
  if ok and callable(g) then return g end
  -- a strict menu state may serve declared globals through the metatable of _G, which rawget does
  -- not see [HYPOTHESIS]; an ordinary read under pcall covers that and fails closed when strict mode
  -- raises an error for an undeclared name
  ok, g = pcall(function() return _G.ug_require end)
  if ok and callable(g) then return g end
  return nil
end

local function load(ug, path)
  local ok, mod = pcall(ug, path)
  if ok and (type(mod) == "table" or type(mod) == "userdata") then return mod end
  return nil, ok and ("nil module " .. path) or ("load " .. path .. ": " .. tostring(mod))
end

-- Required pieces: the drawing does not work without any of them.
M.REQUIRED_BUILTIN = { "TextView", "Component", "BoxLayout", "FloatingLayout", "FloatingLayoutChild", "Button", "TextInputField" }
M.REQUIRED_REACT = { "RegisterRecipe", "useState", "onStepTimer" }

-- Loads the game's modules and checks them. Returns { react, builtin, menu, api, V, H } or nil, reason.
function M.resolve(env)
  if type(env) ~= "table" then return nil, "no_env" end
  local ug = find_loader(env)
  if not ug then return nil, "no_ug_require" end
  local react, rerr = load(ug, M.PATHS.react)
  if not react then return nil, "no_react: " .. tostring(rerr) end
  local builtin, berr = load(ug, M.PATHS.builtin)
  if not builtin then return nil, "no_builtin: " .. tostring(berr) end
  for _, k in ipairs(M.REQUIRED_REACT) do
    if not callable(field(react, k)) then return nil, "missing_react:" .. k end
  end
  for _, k in ipairs(M.REQUIRED_BUILTIN) do
    if not callable(field(builtin, k)) then return nil, "missing_builtin:" .. k end
  end
  local orient = field(field(builtin, "type"), "Orientation")
  local V, H = field(orient, "Vertical"), field(orient, "Horizontal")
  if V == nil or H == nil then return nil, "missing_builtin:type.Orientation" end
  -- the card helper is optional: without it the card is a plain button
  local menu = load(ug, M.PATHS.menu)
  return { react = react, builtin = builtin, menu = menu, api = env.api, V = V, H = H, log = env.log, clock = env.clock }
end

-- Every check of resolve() without stopping at the first failure, as text lines for the automated probe
-- (docs/testing/MENU_AUTOMATION.md): "<what>=<ok|reason>". The last line is the verdict of resolve().
function M.diagnose(env)
  local out = {}
  local function add(k, v) out[#out + 1] = k .. "=" .. tostring(v) end
  if type(env) ~= "table" then add("env", "no_env") return out end
  local ug = find_loader(env)
  add("ug_require", ug and "ok" or "missing")
  local mods = {}
  if ug then
    for _, k in ipairs({ "react", "builtin", "menu" }) do
      local m, err = load(ug, M.PATHS[k])
      mods[k] = m
      add("module_" .. k, m and "ok" or tostring(err))
    end
  end
  for _, k in ipairs(M.REQUIRED_REACT) do
    add("react." .. k, mods.react and (callable(field(mods.react, k)) and "ok" or "missing") or "no_module")
  end
  add("react.onStep", mods.react and (callable(field(mods.react, "onStep")) and "ok" or "missing") or "no_module")
  for _, k in ipairs(M.REQUIRED_BUILTIN) do
    add("builtin." .. k, mods.builtin and (callable(field(mods.builtin, k)) and "ok" or "missing") or "no_module")
  end
  local orient = field(field(mods.builtin, "type"), "Orientation")
  add("builtin.type.Orientation", (field(orient, "Vertical") ~= nil and field(orient, "Horizontal") ~= nil) and "ok" or "missing")
  add("menu.CardButton", callable(field(mods.menu, "CardButton")) and "ok" or "missing")
  local gui_t, type_t = field(env.api, "gui"), field(env.api, "type")
  add("api.gui.StyleSheet.new", callable(field(field(gui_t, "StyleSheet"), "new")) and "ok" or "missing")
  add("api.type.Vec2f.new", callable(field(field(type_t, "Vec2f"), "new")) and "ok" or "missing")
  add("api.type.Vec4f.new", callable(field(field(type_t, "Vec4f"), "new")) and "ok" or "missing")
  local g, why = M.resolve(env)
  add("resolve", g and "ok" or why)
  return out
end

-- Builds the ui table over resolved game modules (M.resolve). Exposed for tests.
function M.make(g)
  local b, react, api, log = g.builtin, g.react, g.api, g.log or function() end
  local ui = {}

  -- style sheets: each property on its own, a refused one only loses that property
  local gui_t, type_t = field(api, "gui"), field(api, "type")
  local style_new = field(field(gui_t, "StyleSheet"), "new")
  local vec2, vec4 = field(field(type_t, "Vec2f"), "new"), field(field(type_t, "Vec4f"), "new")
  local has_style = callable(style_new) and callable(vec2) and callable(vec4)
  local function style(t)
    if not has_style then return nil end
    local ok, s = pcall(style_new)
    if not ok or s == nil then return nil end
    local function set(k, f)
      local sok, err = pcall(f)
      if not sok then log("ui_game: style " .. k .. " refused: " .. tostring(err)) end
    end
    local function v4(x) return vec4(x[1], x[2], x[3], x[4]) end
    if t.size then set("size", function() s.size = vec2(t.size[1], t.size[2]) end) end
    if t.padding then set("padding", function() s.padding = v4(t.padding) end) end
    if t.color then set("color", function() s.color = v4(t.color) end) end
    if t.background then set("backgroundColor", function() s.backgroundColor = v4(t.background) end) end
    if t.border_color then set("borderColor", function() s.borderColor = v4(t.border_color) end) end
    if t.border_width then set("borderWidth", function() s.borderWidth = v4(t.border_width) end) end
    return s
  end
  ui.has_style = has_style

  local function text_view(s, class, tone)
    local color = M.TONE_COLOR[tone]
    return b.TextView({
      meta = { class = class or "font-scale-body", styleSheet = color and style({ color = color }) or nil },
      text = tostring(s),
    })
  end

  local function box(orientation, children, st)
    return b.Component({
      meta = { styleSheet = st and style(st) or nil },
      layout = b.BoxLayout({ orientation = orientation, children = children }),
    })
  end

  local function spaced(children, gap, horizontal)
    local out = {}
    local px = (tonumber(gap) or 0) * M.UNIT
    for i, c in ipairs(children or {}) do
      if i > 1 and px > 0 and has_style then
        out[#out + 1] = b.Component({ meta = { styleSheet = style({ size = horizontal and { px, 1 } or { 1, px } }) } })
      end
      if c ~= nil then out[#out + 1] = c end
    end
    return out
  end

  -- primitives of the UI kit (docs/research/menu_ui_kit.md §4) -----------------------------------
  function ui.text(a) return text_view(a.text, "font-scale-body", a.tone) end
  function ui.row(a) return box(g.H, spaced(a.children, a.gap, true)) end
  function ui.column(a) return box(g.V, spaced(a.children, a.gap, false)) end
  if has_style then
    function ui.dot(a)
      local c = M.TONE_COLOR[a.tone] or { 0.85, 0.85, 0.85, 1 }
      return b.Component({ meta = { styleSheet = style({ size = { 10, 10 }, background = c }) } })
    end
  end
  if callable(field(b, "ProgressBar")) then
    function ui.bar(a)
      local max = tonumber(a.max) or 0
      local v = max > 0 and (tonumber(a.value) or 0) / max or 0
      if v < 0 then v = 0 elseif v > 1 then v = 1 end
      return b.ProgressBar({ meta = { class = "font-scale-annotation", styleSheet = style({ size = { 120, 12 } }) }, value = v })
    end
  end

  -- primitives of the page (mf3_menu_page header) ------------------------------------------------
  -- parts: { { node, anchor = {h, v} | fill = true }... }; h = 0 left, 1 right; v = 0 top, 1 bottom
  function ui.floating(parts)
    local kids = {}
    for _, p in ipairs(parts) do
      if p.node ~= nil then
        local h, v = -1, -1
        if not p.fill and type(p.anchor) == "table" then h, v = p.anchor[1], p.anchor[2] end
        kids[#kids + 1] = b.FloatingLayoutChild({
          h = h, v = v,
          item = b.Component({ mouseTransparent = true, layout = b.BoxLayout({ children = { p.node } }) }),
        })
      end
    end
    return b.FloatingLayout({ children = kids })
  end

  local menu = g.menu
  local card_ok = callable(field(menu, "CardButton")) and callable(field(menu, "makeCardLabelBottomComponent"))
  function ui.card_button(a)
    local look = M.CARD_LOOK
    local w, h = a.size and tonumber(a.size[1]), a.size and tonumber(a.size[2])
    if has_style then
      local ok, card = pcall(function()
        local gap = tonumber(a.gap) or 0
        local fw, fh = (w and h) and (w - gap) or 391, h or 314
        local bw = look.frame_width
        local inner_w = fw - 2 * bw
        local bar_h = look.bar_height
        -- like the game's cards: a body above and a label bar at the bottom; the sizes are explicit because
        -- a box does not stretch its children ([GRA] 2026-12-12)
        local body = b.Component({
          meta = { styleSheet = style({ size = { inner_w, fh - 2 * bw - bar_h }, padding = look.body_padding }) },
          layout = b.BoxLayout({ orientation = g.V, children = {
            b.TextView({ meta = { class = "font-scale-title-1", styleSheet = style({ color = M.TONE_COLOR.gold }) }, text = tostring(a.title) }),
          } }),
        })
        local bar = b.Component({
          meta = { styleSheet = style({ size = { inner_w, bar_h }, padding = look.bar_padding, background = look.bar }) },
          layout = b.BoxLayout({ orientation = g.V, children = { text_view(a.subtitle or "", "font-scale-body") } }),
        })
        local face = b.Button({
          meta = { class = "secondary", tooltip = a.subtitle, styleSheet = style({
            size = { fw, fh }, padding = { 0, 0, 0, 0 }, background = look.background,
            border_color = look.frame, border_width = { bw, bw, bw, bw },
          }) },
          content = box(g.V, { body, bar }),
          onClick = a.onClick,
        })
        -- a filler strip on the left (the gap between the halves of the game's card) hides the game's card
        -- there; a separate child, not padding, so that no padding order has to be guessed
        if gap > 0 and w and h then
          local strip = b.Component({ meta = { styleSheet = style({ size = { gap, h }, background = look.gap_fill }) } })
          return b.Component({
            meta = { styleSheet = style({ size = { w, h } }) },
            layout = b.BoxLayout({ orientation = g.H, children = { strip, face } }),
          })
        end
        return face
      end)
      if ok and card ~= nil then return card end
      log("ui_game: custom card failed, trying the game's card: " .. tostring(card))
    end
    if card_ok then
      local ok, card = pcall(function()
        return menu.CardButton({
          bottomComponent = menu.makeCardLabelBottomComponent(a.title, a.subtitle or "", nil, nil, true),
          onClick = a.onClick,
          tooltip = a.subtitle,
          images = M.CARD_IMAGES,
          initialImageIndex = 1,
          displayDurationSeconds = 12,
          class = "small-rectangle-card",
        })
      end)
      if ok and card ~= nil then return card end
      log("ui_game: CardButton failed, plain button used: " .. tostring(card))
      card_ok = false
    end
    return b.Button({
      meta = { class = "primary", tooltip = a.subtitle },
      content = text_view(a.title, "font-scale-title-4"),
      onClick = a.onClick,
    })
  end

  function ui.button(a)
    return b.Button({
      meta = { class = "secondary", enabled = a.enabled ~= false },
      content = text_view(a.label, "font-scale-body"),
      onClick = a.onClick,
    })
  end

  function ui.text_field(a)
    local onChange = a.onChange
    local input = b.TextInputField({
      meta = { class = "font-scale-body", styleSheet = style({ size = { 360, 34 } }) },
      placeholderText = a.label,
      value = a.value ~= nil and tostring(a.value) or "",
      onTyping = function(v) if onChange then onChange(v) end end,
    })
    return box(g.H, spaced({ text_view(a.label, "font-scale-body"), input }, 2, true))
  end

  function ui.list_item(a)
    return b.Button({
      meta = { class = a.selected and "primary" or "secondary" },
      content = text_view(a.text, "font-scale-body"),
      onClick = a.onClick,
    })
  end

  function ui.panel(a)
    local kids = { text_view(a.title or "", "font-scale-title-4") }
    if a.message then kids[#kids + 1] = text_view(a.message, "font-scale-body", "warn") end
    for _, c in ipairs(a.children or {}) do kids[#kids + 1] = c end
    -- compact: the loading overlay must fit the black strip above the loading picture (~200 px)
    local pad = a.compact and { 10, 16, 10, 16 } or { 24, 24, 24, 24 }
    return box(g.V, spaced(kids, a.compact and 0.5 or 1, false), { padding = pad, background = { 0.06, 0.06, 0.07, 0.96 } })
  end

  function ui.banner(a)
    return box(g.H, { text_view(a.text, "font-scale-title-4") }, { padding = { 12, 24, 12, 24 }, background = { 0.06, 0.06, 0.07, 0.94 } })
  end

  -- react helpers of the page --------------------------------------------------------------------
  function ui.recipe(name, fn) return react.RegisterRecipe(name, fn) end
  function ui.use_refresh()
    local n = react.useState(0)
    return function() n:set(n:old() + 1) end
  end
  -- The lobby controller's pump (D-151). [GRA] 2026-12-12: once the world waits for the start, the step
  -- timer of the page stops (progress 0.80 to 0.94) while the game's own page still draws the Start
  -- button, so something that is stepped per frame keeps running. [HYPOTHESIS, menu_ui_mods.md §5.5]:
  -- `react.onStep` runs on the main thread every frame, `react.onStepTimer` on a worker thread that the
  -- world load holds. The hook of the frame is therefore registered next to the timer; both go through
  -- one pump: the timer runs when the engine calls it, a frame runs about every REFRESH_S seconds, and a call
  -- that arrives while another one runs is dropped. The throttle is shared by all draws of the
  -- page (every draw registers the hooks again with a new closure).
  local on_step = react.onStep
  local clock = g.clock
  if clock == nil and type(os) == "table" then clock = os.clock end
  local pump = { last = nil, since = 0, running = false, frames = 0, frame_runs = 0, timer_runs = 0 }
  ui.pump = pump
  local function pump_run(fn, source)
    if source == "frame" then
      pump.frames = pump.frames + 1
      pump.since = (pump.since or 0) + 1
    end
    if pump.running then return end
    local now
    if callable(clock) then
      local ok, v = pcall(clock)
      now = ok and tonumber(v) or nil
    end
    -- The timer is already paced by the engine and always runs. A frame runs when REFRESH_S has passed on
    -- the clock; a clock that does not advance (or none) is replaced by a count of frames, so that the frame
    -- path is never starved.
    if source == "frame" then
      local due
      if now and pump.last and now >= pump.last then
        due = now - pump.last >= M.REFRESH_S or pump.since >= M.FRAMES_PER_STEP * 4
      else
        due = pump.since >= M.FRAMES_PER_STEP
      end
      if not due then return end
    end
    pump.last, pump.since = now or pump.last, 0
    pump.running = true
    if source == "timer" then pump.timer_runs = pump.timer_runs + 1 else pump.frame_runs = pump.frame_runs + 1 end
    local first = (source == "frame" and pump.frame_runs == 1) or (source == "timer" and pump.timer_runs == 1)
    if first or (pump.frame_runs + pump.timer_runs) % M.PUMP_LOG_EVERY == 0 then
      log(("ui_game: step pump source=%s frame_runs=%d timer_runs=%d frames=%d"):format(
        source, pump.frame_runs, pump.timer_runs, pump.frames))
    end
    local ok, err = pcall(fn, source)
    pump.running = false
    if not ok then log("ui_game: step failed: " .. tostring(err)) end
  end
  function ui.use_step(fn)
    -- the order of the hooks is the same on every draw: the timer first, then (when it exists) the frame
    react.onStepTimer(function() pump_run(fn, "timer") end, M.REFRESH_S)
    if callable(on_step) then react.onStep(function() pump_run(fn, "frame") end) end
  end

  return ui
end

function M.build(env)
  local g, why = M.resolve(env)
  if not g then return nil, why end
  local ok, ui = pcall(M.make, g)
  if not ok then return nil, "make: " .. tostring(ui) end
  return ui
end

return M
