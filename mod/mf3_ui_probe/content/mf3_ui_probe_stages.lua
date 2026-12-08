-- mf3_ui_probe_stages: the specimens of the UI gallery. Each stage draws a few components of one kind so that a
-- person (or a screenshot-taking agent) can see what the game's react framework renders and how it reacts.
--
-- A stage is { id, cat, title, risk, needs, note, build = function(c, p) -> node }. `build` runs inside its own
-- recipe, so it may call react hooks (c.react.useState, ...). `c` is the context made by mf3_ui_probe_gallery:
--   c.b            game's builtin module (components and enums)       c.react   game's react module
--   c.api          api table of the state                             c.log(msg) one line to the probe log
--   c.style(t)     StyleSheet from { size, padding, color, background, background1, border, borderWidth, image1 }
--   c.text(s, class, width), c.box(orientation, children, class, st), c.gap(w, h), c.rect(w, h, rgba, st)
--   c.V, c.H       Orientation values; c.menuUi / c.guiUtil game helper modules or nil; c.classes class names
--   c.mod_id       id of this mod; c.clock() seconds
--
-- risk "low": only constructs that existing mods use in build 40444 (MPFever a9e75db, our mf3_ui_1), with the
-- same field names. risk "guess": field names or values that are not confirmed (they may be ignored, logged
-- as errors, or in the worst case trip an engine assertion that pcall cannot catch). Guess stages are off until
-- the operator enables them, and the probe log is flushed before every stage is entered, so the last
-- `STAGE enter` without `STAGE built` names the culprit.
--
-- Facts the low-risk stages rely on are [STAT] from third-party code; the gallery verifies them in the game:
-- docs/research/ui_framework_probe.md section 3.

local M = {}

local ipairs, tostring, pcall, type, select = ipairs, tostring, pcall, type, select
local sfmt = string.format

local function label(c, s, class) return c.text(s, class or "font-scale-annotation") end

-- stages ----------------------------------------------------------------------------------------------

local function s_text_classes(c)
  local rows = {}
  for _, cls in ipairs({ "font-scale-title-1", "font-scale-title-2", "font-scale-title-3", "font-scale-title-4",
    "font-scale-body", "font-scale-annotation" }) do
    rows[#rows + 1] = c.text(cls .. ": The quick brown fox 0123456789", cls)
  end
  for _, cls in ipairs({ "font-scale-body, warning", "font-scale-title-4, success" }) do
    rows[#rows + 1] = c.text(cls .. ": modifier classes", cls)
  end
  return c.box(c.V, rows)
end

local function s_buttons(c)
  local function btn(title, meta, onclick)
    return c.b.Button({ meta = meta, content = c.text(title, "font-scale-body"), onClick = onclick })
  end
  local clicks = c.react.useState(0)
  local row = {
    btn("primary", { class = "primary" }, function() clicks:set(clicks:old() + 1) c.log("click primary") end),
    c.gap(10, 1),
    btn("secondary", { class = "secondary" }, function() clicks:set(clicks:old() + 1) c.log("click secondary") end),
    c.gap(10, 1),
    btn("default", {}, function() clicks:set(clicks:old() + 1) c.log("click default") end),
    c.gap(10, 1),
    btn("disabled", { class = "primary", enabled = false }, function() c.log("click disabled (must not happen)") end),
    c.gap(10, 1),
    btn("tooltip", { class = "secondary", tooltip = "Tooltip text from meta.tooltip" }, function() end),
  }
  return c.box(c.V, {
    c.box(c.H, row),
    c.text("clicks counted: " .. tostring(clicks:old()), "font-scale-body"),
  })
end

local function s_image_game(c)
  local function img(path, scaling, w, h)
    return c.b.ImageView({ meta = { styleSheet = c.style({ size = { w, h } }) }, path = path, scaling = scaling })
  end
  local E = c.b.type and c.b.type.ImageViewScaling or {}
  local paths = { "::/gui/menu/images/main.tga", "::/gui/menu/images/temperate_ingame.tga" }
  local rows = {}
  for _, p in ipairs(paths) do
    rows[#rows + 1] = label(c, p .. " AutoFit 160x90 / AutoZoom 160x90 / AutoFit 64x64")
    rows[#rows + 1] = c.box(c.H, { img(p, E.AutoFit, 160, 90), c.gap(8, 1), img(p, E.AutoZoom, 160, 90), c.gap(8, 1),
      img(p, E.AutoFit, 64, 64) })
  end
  return c.box(c.V, rows)
end

local function s_input_text(c)
  local val = c.react.useState("")
  local typed = c.react.useState(0)
  return c.box(c.V, {
    c.b.TextInputField({
      meta = { class = "search-field, font-scale-body" }, placeholderText = "type here (placeholderText)",
      value = val:old(),
      onTyping = function(v, ...)
        val:set(v)
        typed:set(typed:old() + 1)
        c.log(sfmt("onTyping value=%q extra_args=%d", tostring(v), select("#", ...)))
      end,
    }),
    c.text("value: " .. tostring(val:old()) .. "   events: " .. tostring(typed:old()), "font-scale-body"),
    label(c, "Check: Polish diacritics, paste (Ctrl+V), Backspace/Delete, Enter, Tab, IME; the log lists every onTyping."),
  })
end

local function s_checkbox_progress(c)
  local on = c.react.useState(0)
  local pct = c.react.useState(0.25)
  return c.box(c.V, {
    c.b.CheckBox({
      value = on:old(), label = "CheckBox (value 0/1)",
      onValueChange = function(v) on:set(v) c.log("CheckBox onValueChange " .. tostring(v) .. " (" .. type(v) .. ")") end,
    }),
    c.b.ProgressBar({ meta = { class = "font-scale-annotation", styleSheet = c.style({ size = { 400, 24 } }) }, value = pct:old() }),
    c.box(c.H, {
      c.b.Button({ meta = { class = "secondary" }, content = c.text("-10%", "font-scale-body"),
        onClick = function() pct:set(math.max(0, pct:old() - 0.1)) end }),
      c.gap(8, 1),
      c.b.Button({ meta = { class = "secondary" }, content = c.text("+10%", "font-scale-body"),
        onClick = function() pct:set(math.min(1, pct:old() + 0.1)) end }),
    }),
  })
end

local function s_scroll(c)
  local rows = {}
  for i = 1, 60 do rows[#rows + 1] = c.text(sfmt("row %02d  scroll me with the wheel or the bar", i), "font-scale-body") end
  local P = c.b.type and c.b.type.ScrollBarPolicy or {}
  return c.b.ScrollArea({
    meta = { styleSheet = c.style({ size = { 520, 260 } }) },
    content = c.box(c.V, rows),
    horizontalPolicy = P.AlwaysOff, verticalPolicy = P.AsNeeded,
  })
end

local function s_boxes(c)
  local function cell(s) return c.rect(70, 36, { 0.15, 0.35, 0.65, 1 }, nil, c.text(s, "font-scale-annotation")) end
  return c.box(c.V, {
    label(c, "vertical box of horizontal boxes (BoxLayout, Orientation)"),
    c.box(c.H, { cell("H1"), c.gap(6, 1), cell("H2"), c.gap(6, 1), cell("H3") }),
    c.gap(1, 6),
    c.box(c.H, { c.box(c.V, { cell("A"), c.gap(1, 4), cell("B") }), c.gap(6, 1), c.box(c.V, { cell("C"), c.gap(1, 4), cell("D") }) }),
    label(c, "orientation omitted (MPFever omits it): children laid out ->"),
    c.b.BoxLayout({ children = { cell("x"), cell("y") } }),
  })
end

local function s_padding(c)
  -- distinct value per side: the order is read from where the blue box ends up
  local box = c.rect(90, 40, { 0.15, 0.35, 0.65, 1 }, nil, c.text("inner", "font-scale-annotation"))
  return c.box(c.V, {
    label(c, "padding = {10, 40, 70, 100}; frame is a 320x200 box. CSS order top,right,bottom,left means: gap above=10, right=40, below=70, left=100"),
    c.b.Component({
      meta = { styleSheet = c.style({ size = { 320, 200 }, padding = { 10, 40, 70, 100 }, background = { 0.2, 0.2, 0.2, 1 } }) },
      layout = c.b.BoxLayout({ children = { box } }),
    }),
  })
end

local function s_floating(c)
  -- nine anchors h,v in {0,0.5,1} on a 420x240 panel, plus a fill child (h=v=-1) as in the game's pages
  local kids = {
    c.b.FloatingLayoutChild({ h = -1, v = -1, item = c.rect(420, 240, { 0.12, 0.12, 0.12, 1 }) }),
  }
  local k = 0
  for _, v in ipairs({ 0, 0.5, 1 }) do
    for _, h in ipairs({ 0, 0.5, 1 }) do
      k = k + 1
      kids[#kids + 1] = c.b.FloatingLayoutChild({
        h = h, v = v,
        item = c.b.Component({ mouseTransparent = true, layout = c.b.BoxLayout({ children = { c.text(sfmt("h%.1f v%.1f", h, v), "font-scale-annotation") } }) }),
      })
    end
  end
  return c.box(c.V, {
    label(c, "FloatingLayoutChild{h,v,item}: h=0 left, 1 right; v=0 top, 1 bottom; -1 = fill"),
    c.b.FloatingLayout({ children = kids }),
  })
end

local function s_spacers(c)
  local gu = c.guiUtil
  local rows = { label(c, "guiUtil spacers: " .. (gu and "present" or "module missing")) }
  if gu and gu.makeHorizontalSpacer and gu.makeVerticalSpacer then
    rows[#rows + 1] = c.box(c.H, { c.text("left", "font-scale-body"), gu.makeHorizontalSpacer(), c.text("right (pushed)", "font-scale-body") })
  end
  rows[#rows + 1] = c.text("Long text with width=240 should wrap: " .. string.rep("lorem ipsum dolor sit amet ", 6), "font-scale-body", 240)
  return c.box(c.V, rows)
end

local function s_colors(c)
  local rows = {}
  local function sw(name, st)
    return c.box(c.H, {
      c.b.Component({ meta = { styleSheet = c.style(st) }, layout = c.b.BoxLayout({ children = {} }) }),
      c.gap(8, 1), c.text(name, "font-scale-annotation"),
    })
  end
  rows[#rows + 1] = sw("background red", { size = { 120, 28 }, background = { 0.9, 0.1, 0.1, 1 } })
  rows[#rows + 1] = sw("background green 50% alpha", { size = { 120, 28 }, background = { 0.1, 0.8, 0.2, 0.5 } })
  rows[#rows + 1] = sw("gradient background -> background1", { size = { 120, 28 }, background = { 1, 0.8, 0, 1 }, background1 = { 0.8, 0, 0.4, 1 } })
  rows[#rows + 1] = sw("border 3px blue", { size = { 120, 28 }, background = { 0.1, 0.1, 0.1, 1 }, border = { 0.2, 0.5, 1, 1 }, borderWidth = { 3, 3, 3, 3 } })
  rows[#rows + 1] = sw("border only left/right 6px", { size = { 120, 28 }, background = { 0.1, 0.1, 0.1, 1 }, border = { 1, 1, 1, 1 }, borderWidth = { 0, 6, 0, 6 } })
  rows[#rows + 1] = c.b.TextView({ meta = { class = "font-scale-title-4", styleSheet = c.style({ color = { 1, 0.4, 0.1, 1 } }) }, text = "styleSheet.color on TextView (orange?)" })
  return c.box(c.V, rows)
end

local function s_chart(c)
  -- a hand-made bar chart and a sparkline from coloured components: arbitrary 2D drawing without a canvas
  local values = { 3, 8, 5, 9, 2, 7, 6, 10, 4, 8, 1, 6 }
  local bars = {}
  for _, v in ipairs(values) do
    bars[#bars + 1] = c.box(c.V, { c.gap(1, (10 - v) * 12), c.rect(18, v * 12, { 0.2, 0.7 - v * 0.04, 0.3 + v * 0.05, 1 }) })
    bars[#bars + 1] = c.gap(4, 1)
  end
  return c.box(c.V, {
    label(c, "bar chart built from sized, coloured Components (fractional sizes allowed? values are integers here)"),
    c.box(c.H, bars),
    label(c, "fractional sizes: 7.5 x 3.25 rectangle"),
    c.rect(7.5, 3.25, { 1, 1, 1, 1 }),
  })
end

local function s_ninepatch(c)
  -- NinePatch: api.gui.NinePatch with fileName, horizontal, vertical. Field value types are not confirmed.
  local api = c.api
  local ok, err = pcall(function()
    local n = api.gui.NinePatch.new()
    c.log("NinePatch object: " .. tostring(n))
  end)
  return c.box(c.V, {
    label(c, "NinePatch.new(): " .. (ok and "ok" or tostring(err))),
    label(c, "Fill in the real fileName / horizontal / vertical values from the static report (images and NinePatch refs) before drawing one."),
  })
end

local function s_class_sweep(c)
  local rows = {}
  local n = 0
  for _, cls in ipairs(c.classes or {}) do
    n = n + 1
    if n > 60 then break end
    rows[#rows + 1] = c.text(cls .. "  |  sample text", cls)
  end
  if n == 0 then rows[1] = label(c, "no class names collected: the css modules were not loaded (see the inventory)") end
  return c.box(c.V, rows)
end

local function s_glyphs(c)
  local lines = {
    "Latin: The quick brown fox jumps over the lazy dog 0123456789",
    "Polish: zażółć gęślą jaźń ZAŻÓŁĆ GĘŚLĄ JAŹŃ",
    "German/French: Straße ÄÖÜ äöü çéèêë œ",
    "Czech/Hungarian: řčšž ťďň őű",
    "Cyrillic: Съешь же ещё этих мягких французских булок",
    "Greek: Γαζέες καὶ μυρτιὲς",
    "CJK: 漢字 かな カナ 한글",
    "Arrows: ← → ↑ ↓ ↔ ⇒",
    "Symbols: ● ○ ■ □ ▲ ▼ ★ ☆ ✓ ✗ ♥ © ® ™ ° ± × ÷ €",
    "Box drawing: ─ │ ┌ ┐ └ ┘ ├ ┤",
  }
  local rows = {}
  for _, l in ipairs(lines) do rows[#rows + 1] = c.text(l, "font-scale-body") end
  rows[#rows + 1] = label(c, "Missing glyphs usually show as boxes or blanks; note which lines are complete.")
  return c.box(c.V, rows)
end

local function s_mod_image(c)
  -- the mod ships content/gfx/probe.png and probe.tga (64x64); the path forms below are candidates
  local E = c.b.type and c.b.type.ImageViewScaling or {}
  local id = c.mod_id
  local forms = {
    id .. "::/gfx/probe.tga", id .. "::/gfx/probe.png", "::/gfx/probe.tga", "gfx/probe.tga",
    "res/gfx/probe.tga", id .. "::/res/gfx/probe.tga",
  }
  local rows = { label(c, "Each row: path form, then the ImageView. Record which form shows the 64x64 test pattern.") }
  for _, p in ipairs(forms) do
    rows[#rows + 1] = c.box(c.H, {
      c.b.ImageView({ meta = { styleSheet = c.style({ size = { 64, 64 } }) }, path = p, scaling = E.AutoFit }),
      c.gap(8, 1), c.text(p, "font-scale-annotation"),
    })
  end
  return c.box(c.V, rows)
end

local function s_animation(c)
  -- animation from step callbacks: no built-in animation component is assumed
  local t0 = c.react.useRef(c.clock())
  local frame = c.react.useState(0)
  local count = c.react.useRef(0)
  local last = c.react.useRef(c.clock())
  c.react.onStep(function()
    count:set(count:get() + 1)
    local now = c.clock()
    if now - last:get() >= 1 then
      c.log(sfmt("onStep rate: %d steps in %.2f s", count:get(), now - last:get()))
      count:set(0)
      last:set(now)
    end
    frame:set(frame:old() + 1)
  end)
  local t = c.clock() - t0:get()
  local x = 0.5 + 0.5 * math.sin(t * 2)
  return c.box(c.V, {
    label(c, "onStep drives state each frame; the box slides (FloatingLayoutChild h), the bar follows; the log reports steps per second"),
    c.b.FloatingLayout({ children = {
      c.b.FloatingLayoutChild({ h = -1, v = -1, item = c.rect(420, 40, { 0.12, 0.12, 0.12, 1 }) }),
      c.b.FloatingLayoutChild({ h = x, v = 0.5, item = c.rect(24, 24, { 0.9, 0.7, 0.1, 1 }) }),
    } }),
    c.b.ProgressBar({ meta = { class = "font-scale-annotation", styleSheet = c.style({ size = { 420, 20 } }) }, value = x }),
    c.text(sfmt("frame %d", frame:old()), "font-scale-annotation"),
  })
end

local function s_timer(c)
  local n = c.react.useState(0)
  local stamps = c.react.useRef({})
  c.react.onStepTimer(function()
    local now = c.clock()
    local st = stamps:get()
    local prev = st[#st]
    st[#st + 1] = now
    n:set(n:old() + 1)
    if prev then c.log(sfmt("onStepTimer(0.1) interval %.3f s", now - prev)) end
  end, 0.1)
  return c.box(c.V, {
    label(c, "onStepTimer(fn, 0.1): the log records the real interval of each call (accuracy and paused-game behaviour)"),
    c.text("ticks: " .. tostring(n:old()), "font-scale-body"),
  })
end

local function s_events(c)
  local hits = c.react.useState(0)
  local function mark(name)
    return function(...)
      hits:set(hits:old() + 1)
      local kinds = {}
      for i = 1, select("#", ...) do kinds[#kinds + 1] = type((select(i, ...))) end
      c.log(sfmt("EVENT %s args=%s", name, table.concat(kinds, ",")))
    end
  end
  return c.box(c.V, {
    label(c, "Handlers below are the ones used by existing mods. Hover, click, right-click, double-click, wheel: the log lists what fires."),
    c.b.Button({ meta = { class = "primary", tooltip = "tooltip on a Button" }, content = c.text("onClick", "font-scale-body"), onClick = mark("onClick") }),
    c.text("events seen: " .. tostring(hits:old()), "font-scale-body"),
  })
end

local function s_event_sweep(c)
  -- candidate handler names on one Component and one Button; unknown names are expected to be ignored
  local names = { "onMouseEnter", "onMouseLeave", "onHover", "onMouseMove", "onMouseDown", "onMouseUp", "onWheel",
    "onScroll", "onKeyDown", "onKeyUp", "onFocus", "onBlur", "onDoubleClick", "onRightClick", "onContextMenu",
    "onDrag", "onDrop", "onPress", "onRelease", "onAttention", "onValueChange", "onTyping", "onSubmit",
    "onEnter", "onEscape", "onChange" }
  local p = { mouseTransparent = false, meta = { styleSheet = c.style({ size = { 260, 80 }, background = { 0.15, 0.15, 0.3, 1 } }) },
    layout = c.b.BoxLayout({ children = { c.text("hover / click / wheel here", "font-scale-body") } }) }
  for _, n in ipairs(names) do
    p[n] = function(...)
      local kinds = {}
      for i = 1, select("#", ...) do kinds[#kinds + 1] = type((select(i, ...))) .. ":" .. tostring((select(i, ...))) end
      c.log(sfmt("SWEEP %s fired args=%s", n, table.concat(kinds, ",")))
    end
  end
  return c.box(c.V, {
    label(c, "Component with every candidate handler. Interact with the blue box; only fired handlers appear in the log as `SWEEP`."),
    c.b.Component(p),
  })
end

local function s_menu_cards(c)
  local mu = c.menuUi
  if not mu then return c.text("menu_icon_react_util not loaded: no CardButton here", "font-scale-body") end
  local rows = { label(c, "CardButton variants of the game's menu helper (class, images, bottom component)") }
  local ok, err = pcall(function()
    local card = mu.CardButton({
      bottomComponent = mu.makeCardLabelBottomComponent("Probe card", "makeCardLabelBottomComponent", nil, nil, true),
      onClick = function() c.log("CardButton clicked") end, tooltip = "CardButton tooltip",
      images = { "::/gui/menu/images/temperate_ingame.tga", "::/gui/menu/images/subarctic_ingame.tga" },
      initialImageIndex = 1, displayDurationSeconds = 3, class = "small-rectangle-card",
      onAttention = function(x, y) c.log(sfmt("CardButton onAttention x=%s y=%s", tostring(x), tostring(y))) end,
    })
    rows[#rows + 1] = card
  end)
  if not ok then rows[#rows + 1] = c.text("CardButton failed: " .. tostring(err), "font-scale-body, warning") end
  return c.box(c.V, rows)
end

local function s_menu_page_helpers(c)
  local mu = c.menuUi
  if not mu then return c.text("menu_icon_react_util not loaded", "font-scale-body") end
  local names = {}
  for _, n in ipairs({ "makePage", "makeMainOuterCard", "makeTabAnalogue", "makeCardButton", "CardButton" }) do
    names[#names + 1] = n .. "=" .. type(mu[n])
  end
  return c.box(c.V, {
    label(c, "helpers: " .. table.concat(names, " ")),
    label(c, "Their use (makePage with a back button, makeTabAnalogue tabs) is written after the static report lists the exact parameters."),
  })
end

-- registry --------------------------------------------------------------------------------------------

M.STAGES = {
  { id = "T1", cat = "text", title = "Text classes", risk = "low", build = s_text_classes,
    note = "Which font-scale classes exist; relative sizes; colour modifiers." },
  { id = "T2", cat = "text", title = "Glyph coverage", risk = "low", build = s_glyphs,
    note = "Which scripts and symbols the UI font renders (Polish, Cyrillic, CJK, arrows, box drawing)." },
  { id = "T3", cat = "text", title = "Wrapping and spacers", risk = "low", build = s_spacers,
    note = "TextView width wrapping; guiUtil spacers." },
  { id = "C1", cat = "widget", title = "Buttons", risk = "low", build = s_buttons,
    note = "primary/secondary/default look, disabled state, tooltip, click handling." },
  { id = "C2", cat = "widget", title = "Text input", risk = "low", build = s_input_text,
    note = "TextInputField: typing, paste, diacritics, onTyping arguments." },
  { id = "C3", cat = "widget", title = "CheckBox and ProgressBar", risk = "low", build = s_checkbox_progress,
    note = "CheckBox value type; ProgressBar value range." },
  { id = "C4", cat = "widget", title = "ScrollArea", risk = "low", build = s_scroll,
    note = "Wheel scrolling, scroll bar policy, fixed-size clipping." },
  { id = "L1", cat = "layout", title = "Box layouts", risk = "low", build = s_boxes,
    note = "Nested BoxLayout; default orientation." },
  { id = "L2", cat = "layout", title = "Padding order", risk = "low", build = s_padding,
    note = "Which side each padding value applies to." },
  { id = "L3", cat = "layout", title = "Floating layout", risk = "low", build = s_floating,
    note = "h/v anchors of FloatingLayoutChild, fill child." },
  { id = "S1", cat = "style", title = "Colours and borders", risk = "low", build = s_colors,
    note = "StyleSheet colour, background (+gradient), border, alpha; text colour." },
  { id = "S2", cat = "style", title = "Hand-drawn chart", risk = "low", build = s_chart,
    note = "Bars and rectangles from coloured Components; fractional sizes." },
  { id = "S3", cat = "style", title = "Class sweep", risk = "guess", build = s_class_sweep,
    note = "Every class-like key from the game's css modules applied to a TextView." },
  { id = "S4", cat = "style", title = "NinePatch", risk = "guess", build = s_ninepatch,
    note = "NinePatch object only; real values come from the static report." },
  { id = "I1", cat = "image", title = "Game images", risk = "low", build = s_image_game,
    note = "ImageView with game .tga paths; AutoFit vs AutoZoom." },
  { id = "I2", cat = "image", title = "Images from this mod", risk = "guess", build = s_mod_image,
    note = "Which path form loads a file shipped inside a mod; png vs tga." },
  { id = "A1", cat = "motion", title = "Step animation", risk = "low", build = s_animation,
    note = "onStep rate, smoothness of a state-driven animation." },
  { id = "A2", cat = "motion", title = "Step timer", risk = "low", build = s_timer,
    note = "onStepTimer accuracy; behaviour in a paused game (in game)." },
  { id = "E1", cat = "input", title = "Event arguments", risk = "low", build = s_events,
    note = "Arguments of onClick." },
  { id = "E2", cat = "input", title = "Event name sweep", risk = "guess", build = s_event_sweep,
    note = "Which candidate handler names the engine calls (mouse, wheel, key, focus, drag)." },
  { id = "M1", cat = "menu", title = "CardButton", risk = "low", needs = "menuUi", build = s_menu_cards,
    note = "The game's own card widget with image rotation and onAttention." },
  { id = "M2", cat = "menu", title = "Menu page helpers", risk = "low", needs = "menuUi", build = s_menu_page_helpers,
    note = "Presence of makePage, makeMainOuterCard, makeTabAnalogue." },
}

function M.ids()
  local out = {}
  for _, s in ipairs(M.STAGES) do out[#out + 1] = s.id end
  return out
end

return M
