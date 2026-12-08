-- Plugin on the game's ModEntryPointExtension (in-game GUI state): see mf3_ui_probe.script.lua.
-- Same form as mod/mf3_ui_1 (`<modId>::/<file>.script@<RecipeName>`). [DO WERYFIKACJI W GRZE, build 40444]
function data()
  return {
    type = "react-plugin ::ModEntryPointExtension",
    data = {
      filePath = "mf3_ui_probe_1::/mf3_ui_probe.script@MF3ProbeEntry",
      order = 120,
    },
  }
end
