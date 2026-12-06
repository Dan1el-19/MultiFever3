-- Game script entry point for MultiFever3 command bridge (engine + GUI states).
function data()
  return {
    updateScript = { fileName = "mf3_bridge.script@gsUpdate" },
    guiUpdateScript = { fileName = "mf3_bridge.script@gsGuiUpdate" },
    guiHandleEventScript = { fileName = "mf3_bridge.script@gsGuiHandleEvent" },
  }
end
