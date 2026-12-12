-- mf3_menu_layout: where the Multiplayer card sits on the game's main page (D-146). The owner's layout
-- decision (2026-12-12): the game's large "New game" card is split, "New game" stays on the left and
-- "Multiplayer" takes the right half of that card.
--
-- Pure arithmetic in the game's 1920 x 1080 layout units; nothing here touches the game. Numbers measured
-- on a screenshot of build 40444 at 1920 x 1080 (owner, 2026-12-12) and equal to main_menu_sizes.lua
-- ([STAT], docs/re_notes/menu_lua_load_40444.md §2.3): the "New game" card is 794 x 314 at x 362, y 378;
-- the column of the two small cards (391 wide) starts 12 further right (x 1168), the second row starts 12
-- below (y 704): gap 12, grid 1197 x 640, centred horizontally. A half of the New game card is therefore
-- (794 - 12) / 2 = 391 wide, as wide as a small card. The vertical position follows from the height of the
-- edition logo block above the grid (`LOGO_H`, 316 reproduces y 378).
--
-- The result is an alignment for a floating layout child: h and v in 0..1, 0 = left/top edge of the child
-- on the left/top edge of the parent, 1 = right/bottom edge on the right/bottom edge (the reading of the
-- anchors in mf3_menu_ui_game.floating; the screenshot of 2026-12-12 agrees within 6 units).

local M = {}

M.SCREEN = { w = 1920, h = 1080 }
M.CARD = { w = 794, h = 314 }          -- the large "New game" card
M.QUARTER = { w = 391, h = 151.5 }     -- Map editor, Mod Hub, Continue, Load game
M.GAP = 12
M.ROWS = 2
M.LOGO_H = 316                         -- edition logo block above the grid, from the screenshot

local floor = math.floor

local function num(v, default)
  v = tonumber(v)
  if v == nil or v ~= v then return default end
  return v
end

-- The right half of the "New game" card: { x, y, w, h } of its top-left corner and its size, and `gap`, the
-- strip on its left (between the halves) that belongs to the cover: the cover starts `gap` units left of
-- the half so that it hides the game's card there and shows the gap of the grid.
function M.right_half_of_new_game(opts)
  opts = opts or {}
  local screen_w, screen_h = num(opts.screen_w, M.SCREEN.w), num(opts.screen_h, M.SCREEN.h)
  local gap = num(opts.gap, M.GAP)
  local card_w, card_h = num(opts.card_w, M.CARD.w), num(opts.card_h, M.CARD.h)
  local quarter_w = num(opts.quarter_w, M.QUARTER.w)
  local logo_h = num(opts.logo_h, M.LOGO_H)
  local row_w = card_w + gap + quarter_w                   -- 794 + 12 + 391 = 1197
  local grid_h = M.ROWS * card_h + gap                     -- 640
  local grid_left = (screen_w - row_w) / 2
  local grid_top = screen_h / 2 - (logo_h + grid_h) / 2 + logo_h
  local half = (card_w - gap) / 2                          -- 391
  return {
    x = grid_left + half,                                  -- the cover, including its gap strip
    y = grid_top,
    w = half + gap,
    h = card_h,
    gap = gap,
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
