-- MF3 Auto Test Driver: wlasciwy sterownik to content/mf3_auto_sN.lua (generuje tools/mf3_auto.ps1,
-- uruchamiany przez `TransportFever3.exe --script "mf3_auto_1::/mf3_auto_sN.lua"`).
-- Ten plik tylko spelnia wymog mod.json (preRun/run/postRun) i niczego nie zmienia w grze.

local mod = {}
mod.preRunFn = function() end
mod.runFn = function() end
mod.postRunFn = function() end

function data()
  return mod
end
return mod
