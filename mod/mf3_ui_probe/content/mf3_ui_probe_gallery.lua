-- mf3_ui_probe_gallery: the page of the UI probe. One recipe per stage (mf3_ui_probe_stages) so that react hook
-- order is stable inside every stage, and one page recipe with a stage selector, a "risky stages" switch, an
-- optional automatic tour and a Back button. The same page runs in the main menu (inside a MainPage
-- replacement) and in the game (inside a window).
--
-- Crash trail: before a stage is entered the log gets `stage|enter <id>` (flushed); the stage recipe adds
-- `built <id>` after its first successful build and `drawn <id>` one second later. The last `enter` without
-- `built`/`drawn` names the stage that crashed or asserted.
--
-- env:
--   env.react, env.builtin, env.api     game modules (react.lua, builtin.lua) and api
--   env.menuUi, env.guiUtil             optional game helper modules
--   env.sink                            mf3_ui_probe_core sink
--   env.stages                          mf3_ui_probe_stages (or a test double)
--   env.classes                         class names collected by the inventory
--   env.mod_id, env.clock, env.getenv
--   env.settings = { allow_risky, only (set of ids), start (id), auto (seconds) }   read by the entry from env vars

local M = {}

local pcall, type, tostring, ipairs, pairs = pcall, type, tostring, ipairs, pairs
local sfmt = string.format

local CATEGORY_ORDER = { "text", "widget", "layout", "style", "image", "motion", "input", "menu" }

function M.new(env)
  local react, b, api, sink = env.react, env.builtin, env.api, env.sink
  local stages = env.stages
  local settings = env.settings or {}
  local clock = env.clock or function() return 0 end
  
  local V = b.type and b.type.Orientation and b.type.Orientation.Vertical
  local H = b.type and b.type.Orientation and b.type.Orientation.Horizontal

  -- helpers handed to stages ------------------------------------------------------------------------
  local function style(t)
    local s = api.gui.StyleSheet.new()
    local function v4(x) return api.type.Vec4f.new(x[1], x[2], x[3], x[4]) end
    local function set(k, f)
      local ok, err = pcall(f)
      if not ok then sink.emit("style", "property " .. k .. " refused: " .. tostring(err)) end
    end
    if t.size then set("size", function() s.size = api.type.Vec2f.new(t.size[1], t.size[2]) end) end
    if t.padding then set("padding", function() s.padding = v4(t.padding) end) end
    if t.color then set("color", function() s.color = v4(t.color) end) end
    if t.background then set("backgroundColor", function() s.backgroundColor = v4(t.background) end) end
    if t.background1 then set("backgroundColor1", function() s.backgroundColor1 = v4(t.background1) end) end
    if t.border then set("borderColor", function() s.borderColor = v4(t.border) end) end
    if t.borderWidth then set("borderWidth", function() s.borderWidth = v4(t.borderWidth) end) end
    return s
  end

  local function text(s, class, width)
    return b.TextView({ meta = { class = class or "font-scale-body" }, text = s, width = width and math.floor(width) or nil })
  end

  local function box(orientation, children, class, st)
    return b.Component({
      meta = { class = class, styleSheet = st and style(st) or nil },
      layout = b.BoxLayout({ orientation = orientation, children = children }),
    })
  end

  local function gap(w, h)
    return b.Component({ meta = { styleSheet = style({ size = { w, h } }) } })
  end

  local function rect(w, h, rgba, extra, child)
    local st = { size = { w, h }, background = rgba }
    if extra then for k, v in pairs(extra) do st[k] = v end end
    return b.Component({
      meta = { styleSheet = style(st) },
      layout = b.BoxLayout({ children = child and { child } or {} }),
    })
  end

  local function base_ctx()
    return {
      b = b, react = react, api = api, menuUi = env.menuUi, guiUtil = env.guiUtil, classes = env.classes or {},
      mod_id = env.mod_id or "mf3_ui_probe_1", clock = clock,
      style = style, text = text, box = box, gap = gap, rect = rect, V = V, H = H,
    }
  end

  -- stage visibility ----------------------------------------------------------------------------------
  local function usable(stage)
    if stage.needs == "menuUi" and not env.menuUi then return false end
    if settings.only and not settings.only[stage.id] then return false end
    return true
  end

  local function visible(allow_risky)
    local out = {}
    for _, s in ipairs(stages.STAGES) do
      if usable(s) and (allow_risky or s.risk == "low") then out[#out + 1] = s end
    end
    return out
  end

  -- one recipe per stage ------------------------------------------------------------------------------
  local recipes, by_id = {}, {}
  for _, st in ipairs(stages.STAGES) do
    by_id[st.id] = st
    recipes[st.id] = react.RegisterRecipe("MF3UIProbeStage_" .. st.id, function(_p)
      local built = react.useRef(false)
      local drawn = react.useRef(false)
      react.onStepTimer(function()
        if not drawn:get() then
          drawn:set(true)
          sink.emit("stage", "drawn " .. st.id)
        end
      end, 1.0)
      local c = base_ctx()
      c.log = function(msg) sink.emit("stage." .. st.id, msg) end
      local ok, node = pcall(st.build, c, {})
      if not ok then
        sink.emit("stage", sfmt("build error %s: %s", st.id, tostring(node)))
        node = text("Stage " .. st.id .. " failed: " .. tostring(node), "font-scale-body, warning")
      elseif not built:get() then
        built:set(true)
        sink.emit("stage", "built " .. st.id)
      end
      -- [GRA] 2026-12-12 ("Recipe child must be a layout", recipe MF3UIProbeStage_T1): the root a recipe
      -- returns must be a layout, not a component (docs/research/menu_ui_mods.md §5.4)
      return b.BoxLayout({ orientation = V, children = { node } })
    end)
  end

  -- the page ---------------------------------------------------------------------------------------------
  local function initial_id()
    local list = visible(settings.allow_risky)
    if settings.start and by_id[settings.start] and usable(by_id[settings.start]) then return settings.start end
    return list[1] and list[1].id or nil
  end

  local page = react.RegisterRecipe("MF3UIProbePage", function(p)
    local cur = react.useState(initial_id())
    local risky = react.useState(settings.allow_risky and true or false)
    local tour = react.useRef({ started = clock(), done = false })

    local function enter(id)
      sink.emit("stage", "enter " .. tostring(id))
      cur:set(id)
    end

    -- automatic tour: every `auto` seconds the next visible stage, then a final marker
    if settings.auto and settings.auto > 0 then
      react.onStepTimer(function()
        local t = tour:get()
        if t.done then return end
        local now = clock()
        if now - t.started < settings.auto then return end
        t.started = now
        local list = visible(risky:old())
        local idx = 0
        for i, s in ipairs(list) do if s.id == cur:old() then idx = i end end
        if idx >= #list then
          t.done = true
          sink.emit("stage", "tour done")
        else
          enter(list[idx + 1].id)
        end
      end, 0.5)
    end

    local list = visible(risky:old())
    local rows = {}
    for _, cat in ipairs(CATEGORY_ORDER) do
      local btns = {}
      for _, s in ipairs(list) do
        if s.cat == cat then
          if #btns > 0 then btns[#btns + 1] = gap(4, 1) end
          local selected = s.id == cur:old()
          btns[#btns + 1] = b.Button({
            meta = { class = selected and "primary" or "secondary", tooltip = s.title },
            content = text(s.id, "font-scale-annotation"),
            onClick = function() enter(s.id) end,
          })
        end
      end
      if #btns > 0 then
        table.insert(btns, 1, text(cat .. ":", "font-scale-annotation", 70))
        rows[#rows + 1] = box(H, btns)
      end
    end

    local head = { text("MF3 UI probe (" .. tostring(sink.state) .. ")", "font-scale-title-4"), gap(16, 1) }
    head[#head + 1] = b.Button({
      meta = { class = "secondary", tooltip = "Stages marked guess use field names that are not confirmed" },
      content = text(risky:old() and "guess stages: ON" or "guess stages: off", "font-scale-annotation"),
      onClick = function()
        local v = not risky:old()
        sink.emit("stage", "guess stages " .. (v and "on" or "off"))
        risky:set(v)
      end,
    })
    if type(p) == "table" and type(p.back) == "function" then
      head[#head + 1] = gap(16, 1)
      head[#head + 1] = b.Button({ meta = { class = "primary" }, content = text("Back", "font-scale-annotation"), onClick = p.back })
    end

    local body = {}
    local st = cur:old() and by_id[cur:old()]
    if st then
      body[#body + 1] = text(sfmt("%s  %s  [%s]", st.id, st.title, st.risk), "font-scale-body")
      body[#body + 1] = text(st.note or "", "font-scale-annotation")
      body[#body + 1] = gap(1, 8)
      body[#body + 1] = recipes[st.id]({})
    else
      body[#body + 1] = text("No stage selected.", "font-scale-body")
    end

    -- a layout as the root, see the stage recipes
    return b.BoxLayout({ orientation = V, children = { box(H, head), gap(1, 6), box(V, rows), gap(1, 8), box(V, body) } })
  end)

  return { page = page, recipes = recipes, visible = visible, initial_id = initial_id, base_ctx = base_ctx }
end

return M
