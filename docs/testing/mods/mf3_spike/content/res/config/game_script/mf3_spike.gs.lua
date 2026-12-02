-- Eksperyment: czy TF3 laduje game script z moda i w jakich watkach (engine/gui) go wola.
-- Struktura wg strony wiki "Game Scripts", ktora jest oznaczona jako "not yet adapted for Transport Fever 3".
function data()
  return {
    updateScript = { fileName = "mf3_spike::mod.script@gsUpdate" },
    postUpdateScript = { fileName = "mf3_spike::mod.script@gsPostUpdate" },
    handleEventScript = { fileName = "mf3_spike::mod.script@gsHandleEvent" },
    guiUpdateScript = { fileName = "mf3_spike::mod.script@gsGuiUpdate" },
    guiHandleEventScript = { fileName = "mf3_spike::mod.script@gsGuiHandleEvent" },
  }
end
