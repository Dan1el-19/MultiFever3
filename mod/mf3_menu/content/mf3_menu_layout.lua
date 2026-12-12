-- mf3_menu_layout: where the Multiplayer card sits on the game's main page (D-146). The owner's layout
-- decision (2026-12-12): the game's large "New game" card is split, "New game" stays on the left and
-- "Multiplayer" takes the right half of that card.
--
-- Pure arithmetic in the game's 1920 x 1080 layout units; nothing here touches the game. The card sizes are
-- [STAT] from main_menu_sizes.lua (docs/re_notes/menu_lua_load_40444.md §2.3: half card 794 x 314, quarter
-- card 391 x 151.5, margin 5). The page is centred, so the horizontal position follows from the row width
-- (794 + 391 + the gaps = 1205). The vertical position depends on the height of the edition logo above the
-- card grid, which is not known: `logo_h` is a [HYPOTHESIS] to be corrected after one look at the menu in
-- the game (probe M5 and the install check of M_tile log the numbers used).
--
-- The result is an alignment for a floating layout child: h and v in 0..1, 0 = left/top edge of the child
-- on the left/top edge of the parent, 1 = right/bottom edge on the right/bottom edge (the reading of the
-- anchors in mf3_menu_ui_game.floating, [TO VERIFY] M5).

local M = {}

M.SCREEN = { w = 1920, h = 1080 }
M.CARD = { w = 794, h = 314 }          -- the large "New game" card
M.QUARTER = { w = 391, h = 151.5 }     -- Map editor, Mod Hub, Continue, Load game
M.MARGIN = 5
M.ROWS = 2
M.LOGO_H = 120                         -- [HYPOTHESIS] edition logo above the grid

local floor = math.floor

local function num(v, default)
  v = tonumber(v)
  if v == nil or v ~= v then return default end
  return v
end

-- The right half of the "New game" card: { x, y, w, h } of its top-left corner and its size.
function M.right_half_of_new_game(opts)
  opts = opts or {}
  local screen_w, screen_h = num(opts.screen_w, M.SCREEN.w), num(opts.screen_h, M.SCREEN.h)
  local margin = num(opts.margin, M.MARGIN)
  local card_w, card_h = num(opts.card_w, M.CARD.w), num(opts.card_h, M.CARD.h)
  local quarter_w = num(opts.quarter_w, M.QUARTER.w)
  local logo_h = num(opts.logo_h, M.LOGO_H)
  local row_w = card_w + quarter_w + 4 * margin           -- 794 + 391 + 20 = 1205
  local row_h = card_h + 2 * margin                        -- 324
  local grid_h = M.ROWS * row_h
  local grid_left = (screen_w - row_w) / 2
  local grid_top = screen_h / 2 - (logo_h + grid_h) / 2 + logo_h
  local half = card_w / 2
  return {
    x = grid_left + margin + half,
    y = grid_top + margin,
    w = half,
    h = card_h,
    screen_w = screen_w, screen_h = screen_h,
  }
end

-- Alignment fractions of a child of size (w, h) placed with its top-left corner at (x, y).
function M.alignment(place, screen_w, screen_h)
  local sw, sh = num(screen_w, place.screen_w or M.SCREEN.w), num(screen_h, place.screen_h or M.SCREEN.h)
  local free_w, free_h = sw - place.w, sh - place.h
  local h = free_w > 0 and place.x / free_w or 0.5
  local v = free_h > 0 and place.y / free_h or 0.5
  if h < 0 then h = 0 elseif h > 1 then h = 1 end
  if v < 0 then v = 0 elseif v > 1 then v = 1 end
  return h, v
end

function M.describe(place)
  local h, v = M.alignment(place)
  return string.format("x=%d y=%d w=%d h=%d align=%.3f,%.3f", floor(place.x), floor(place.y), floor(place.w), floor(place.h), h, v)
end

return M
