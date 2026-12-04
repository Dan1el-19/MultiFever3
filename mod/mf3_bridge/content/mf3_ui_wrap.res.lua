-- Registers the wrap of api.cmd in the game's React UI Lua state (where the player's tools live).
-- The game composes `filePath .. "@" .. doReplaceFn` (::/gui/main/bootstrap_game.tl): filePath is a
-- script file of this mod ("<modId>::/<file>.script") and doReplaceFn the NAME (text) of a function
-- exported by it. Test in game 2026-12-02 (PR 25): a function in doReplaceFn and filePath
-- "game/ui/GameUI" broke the UI ("Reload UI"). Form taken from MPFever's mpfever_ui.res.lua
-- (GPL-3.0-or-later, THIRD_PARTY_LICENSES.txt). [DO WERYFIKACJI W GRZE, build 40444]
function data()
  return {
    type = "react-replacement-config",
    data = {
      filePath = "mf3_bridge_1::/mf3_bridge.script",
      doReplaceFn = "doReplace",
      order = 1000,
    },
  }
end
