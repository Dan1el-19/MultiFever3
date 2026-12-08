-- mf3_menu_ui_game: binds the ui interface of mf3_menu_page to the game's react primitives and the
-- helpers of menu_icon_react_util (CardButton, makeCardLabelBottomComponent, makePage,
-- makeMainOuterCard, makeTabAnalogue, FloatingLayout). NOT WRITTEN YET: the constructor calls, the
-- anchor convention and the text input primitive need probe M5 (docs/research/menu_tile.md §7). Until
-- then build() reports why, the entry installs nothing and the game's menu stays as it is.

local M = {}

function M.build(_env)
  return nil, "adapter_not_implemented (probe M5)"
end

return M
