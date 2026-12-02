-- React GUI Lua state entry point for api.cmd wrapping (docs/spike_40444.md §4.1 [GRA]).
-- [DO WERYFIKACJI W GRZE, build 40444]: filePath targets the game's top-level React entry
-- script so doReplaceFn runs once before the React UI mounts and wraps api.cmd in the React
-- Lua state without modifying the returned recipe.
function data()
  return {
    type = "react-replacement-config",
    data = {
      filePath = "game/ui/GameUI",
      order = -1000,
      doReplaceFn = function(original)
        local ok_script, script = pcall(require, "mf3_bridge.script")
        if not ok_script or type(script) ~= "table" then
          ok_script, script = pcall(require, "mf3_bridge_1::/mf3_bridge.script")
        end
        if ok_script and type(script) == "table" and type(script.installReactWrap) == "function" then
          pcall(script.installReactWrap)
        end
        return original
      end,
    },
  }
end
