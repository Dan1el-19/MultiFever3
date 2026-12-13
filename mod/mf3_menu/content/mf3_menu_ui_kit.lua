-- mf3_menu_ui_kit: small component library of the MF3 UI (D-106). Four components built from a handful
-- of primitives of the injected `ui` adapter, so every MF3 screen looks the same and follows the game's
-- own text classes and layout units (tones and abstract spacing only, see mf3_menu_ui_theme):
--
--   kit:player_list{ rows, title }      players with a ready / loaded badge and a ping indicator
--   kit:ping_indicator{ ping }          bars + milliseconds
--   kit:mod_status_bar{ summary }       "Mods: 41/43 checking" and a progress bar
--   kit:session_status_bar{ summary }   phase, role, player count, save
--   kit:compat_list{ view }             detected mods with compatible / untested / broken (D-110)
--
-- Props come from mf3_menu_ui_model (rows = model.player_rows, ping = model.ping,
-- summary = model.mod_summary / model.session_summary); a component never reads the controller or the
-- game. Every component tolerates missing props and always returns a node.
--
-- Primitive contract of the `ui` adapter (the game binding is probe M5, not written; the tests use a
-- recording fake):
--   required  ui.text{ text, tone }          ui.row{ children, gap }          ui.column{ children, gap }
--   optional  ui.dot{ tone }                 ui.bar{ value, max, tone }
-- Optional primitives fall back to ASCII text, so an adapter that has only the required ones still
-- renders every component. A missing required primitive makes new() return nil + a reason; the page then
-- keeps its plain rendering.

local M = {}
M.__index = M

local type, ipairs = type, ipairs

local REQUIRED = { "text", "row", "column" }

function M.new(ui, theme, model)
  if type(ui) ~= "table" then return nil, "no_ui" end
  for _, k in ipairs(REQUIRED) do
    if type(ui[k]) ~= "function" then return nil, "missing_primitive:" .. k end
  end
  if type(theme) ~= "table" or type(model) ~= "table" then return nil, "no_theme_or_model" end
  return setmetatable({ ui = ui, theme = theme, model = model }, M)
end

local function tone_of(self, tone)
  if self.theme.TONES[tone] then return tone end
  return "normal"
end

function M:_text(text, tone)
  return self.ui.text({ text = tostring(text), tone = tone_of(self, tone) })
end

function M:_row(children)
  return self.ui.row({ children = children, gap = self.theme.SPACING.normal })
end

function M:_column(children)
  return self.ui.column({ children = children, gap = self.theme.SPACING.tight })
end

-- A meter: the adapter's bar when it has one, "[|||.]" otherwise.
function M:_meter(value, max, tone, ascii)
  if type(self.ui.bar) == "function" then
    return self.ui.bar({ value = value, max = max, tone = tone_of(self, tone) })
  end
  return self:_text(ascii, tone)
end

-- Stacks finished nodes (used by pages that combine several components).
function M:column_of(children)
  return self:_column(children)
end

function M:ping_indicator(props)
  local ping = type(props) == "table" and props.ping or nil
  if type(ping) ~= "table" then ping = self.model.ping(self.theme, nil) end
  return self:_row({
    self:_meter(ping.bars, ping.max_bars, ping.tone, ping.ascii),
    self:_text(ping.text, ping.tone),
  })
end

function M:player_list(props)
  props = type(props) == "table" and props or {}
  local rows = type(props.rows) == "table" and props.rows or {}
  local kids = {}
  -- compact: no header line (the loading overlay has only the strip above the picture)
  if not props.compact then
    kids[#kids + 1] = self:_text((props.title or "Players") .. " (" .. #rows .. ")", "muted")
  end
  if #rows == 0 then
    kids[#kids + 1] = self:_text("nobody here yet", "muted")
  end
  for _, r in ipairs(rows) do
    kids[#kids + 1] = self:_row({
      self:_text(r.marker .. " " .. r.name, r.self and "accent" or "normal"),
      self:_text("[" .. r.status .. "]", r.tone),
      self:ping_indicator({ ping = r.ping }),
    })
  end
  return self:_column(kids)
end

function M:mod_status_bar(props)
  local s = type(props) == "table" and props.summary or nil
  if type(s) ~= "table" then s = self.model.mod_summary(nil, nil) end
  local kids = { self:_text(s.text, s.tone) }
  if s.total > 0 then
    local g, n = self.theme.GLYPH, 10
    local lit = math.floor(s.ok * n / s.total)
    kids[#kids + 1] = self:_meter(s.ok, s.total, s.tone, "[" .. g.bar_on:rep(lit) .. g.bar_off:rep(n - lit) .. "]")
  end
  return self:_column(kids)
end

function M:compat_list(props)
  local v = type(props) == "table" and props.view or nil
  if type(v) ~= "table" then v = self.model.compat_view(self.theme, nil) end
  local kids = { self:_text(v.text, v.tone) }
  for _, r in ipairs(v.rows or {}) do
    local cells = {
      self:_text(r.name, "normal"),
      self:_text("[" .. r.status .. "]", r.status_tone),
    }
    if r.detail ~= "" then cells[#cells + 1] = self:_text(r.detail, "muted") end
    kids[#kids + 1] = self:_row(cells)
  end
  return self:_column(kids)
end

function M:session_status_bar(props)
  local s = type(props) == "table" and props.summary or nil
  if type(s) ~= "table" then s = self.model.session_summary(nil, nil) end
  local kids = {}
  if type(self.ui.dot) == "function" then kids[#kids + 1] = self.ui.dot({ tone = tone_of(self, s.tone) }) end
  kids[#kids + 1] = self:_text(s.text, s.tone)
  if s.role then kids[#kids + 1] = self:_text(s.role == "host" and "host" or "guest", "muted") end
  if s.players and s.players > 0 then
    kids[#kids + 1] = self:_text(s.players .. (s.players == 1 and " player" or " players"), "muted")
  end
  if s.save then kids[#kids + 1] = self:_text("save: " .. s.save, s.save_warn and "warn" or "muted") end
  if s.error then kids[#kids + 1] = self:_text("error: " .. s.error, "error") end
  local row = self:_row(kids)
  if s.save_warn then return self:_column({ row, self:_text(s.save_warn, "warn") }) end
  return row
end

return M
