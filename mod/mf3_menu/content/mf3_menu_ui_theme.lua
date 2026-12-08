-- mf3_menu_ui_theme: design tokens of the MF3 UI kit (D-106). Pure data, no game calls.
--
-- The kit never names colors or fonts. It speaks in tones and abstract spacing units; the game binding
-- of the ui adapter (mf3_menu_ui_game, probe M5) maps a tone to the game's own text class or color and a
-- spacing unit to the layout unit of the menu, so the components follow the game's look by construction.

local M = {}

-- Tones understood by every primitive. An adapter that does not know a tone must treat it as "normal".
M.TONES = { normal = true, muted = true, ok = true, warn = true, error = true, accent = true }

-- Abstract spacing units (the adapter multiplies them by its base unit).
M.SPACING = { tight = 1, normal = 2, loose = 4 }

-- Ping classes (milliseconds of round trip to the host). Integers only: the bridge channel has no floats.
M.PING = {
  good_ms = 60,        -- up to and including: "good"
  fair_ms = 150,       -- up to and including: "fair"; above: "poor"
  display_max_ms = 9999,
  bars = 4,            -- number of bars of the indicator
}

M.PING_TONE = { good = "ok", fair = "warn", poor = "error", unknown = "muted" }

-- Names are shortened to this many bytes (on a character boundary) before they reach the layout.
M.NAME_MAX_BYTES = 24

-- Plain ASCII on purpose: the glyph coverage of the game's UI font is unknown (D-81).
M.GLYPH = { self = ">", other = " ", bar_on = "|", bar_off = ".", ellipsis = "...", unknown = "--" }

return M
