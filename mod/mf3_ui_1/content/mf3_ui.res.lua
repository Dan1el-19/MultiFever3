-- Registers the MF3 session window as a plugin on the game's ModEntryPointExtension (an invisible
-- component mounted for the whole game; it opens the window once the bridge answers).
-- Form taken from MPFever's mpfever_bar.res.lua (GPL-3.0-or-later, THIRD_PARTY_LICENSES.txt): the game
-- composes `filePath` "<modId>::/<file>.script@<RecipeName>"; the recipe name is a field of the table
-- that data() of mf3_ui.script returns (M.MF3Entry). [DO WERYFIKACJI W GRZE, build 40444]
function data()
  return {
    type = "react-plugin ::ModEntryPointExtension",
    data = {
      filePath = "mf3_ui_1::/mf3_ui.script@MF3Entry",
      order = 100,
    },
  }
end
