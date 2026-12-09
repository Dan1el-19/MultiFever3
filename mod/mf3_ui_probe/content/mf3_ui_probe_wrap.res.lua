-- Fallback entry in the in-game GUI state: the mechanism mf3_bridge already uses (react-replacement-config,
-- `<filePath>@<doReplaceFn>`, doReplaceFn is the NAME of a function exported by the script). It only runs
-- the read-only inventory. [DO WERYFIKACJI W GRZE, build 40444]
function data()
  return {
    type = "react-replacement-config",
    data = {
      filePath = "mf3_ui_probe_1::/mf3_ui_probe.script",
      doReplaceFn = "doReplace",
      order = 1100,
    },
  }
end
