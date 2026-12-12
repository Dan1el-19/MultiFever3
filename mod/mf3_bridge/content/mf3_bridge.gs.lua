-- Game script entry point for MultiFever3 command bridge (engine + GUI states).
-- Follows TF3 base mission.gs.lua / achievements.gs.lua and MPFever
-- (mod/mpfever_1/content/mpfever.gs.lua, commit a9e75db, GPL-3.0-or-later;
-- THIRD_PARTY_LICENSES.txt) callback names and event script layout.
function data()
  return {
    updateScript = { fileName = "mf3_bridge.script@update" },
    handleEventScript = { fileName = "mf3_bridge.script@handleEvent" },
    guiUpdateScript = { fileName = "mf3_bridge.script@guiUpdate" },
    guiHandleEventScript = { fileName = "mf3_bridge.script@guiHandleEvent" },
  }
end
