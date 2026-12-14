-- Uruchamianie: lua5.2 tests/lua/run.lua   (z katalogu głównego repo)
-- Minimalny runner bez zależności; kod wyjścia 1 przy jakiejkolwiek porażce.
local here = (arg and arg[0] or "tests/lua/run.lua"):match("^(.*)[/\\]run%.lua$") or "."
package.path = here .. "/?.lua;" .. here .. "/../../mod/?.lua;" .. package.path

local t = require("harness")
local files = {
  "test_wire",
  "test_schema",
  "test_codec",
  "test_proposal",
  "test_build_wire",
  "test_refs",
  "test_money",
  "test_bridge_script",
  "test_replay",
  "test_fuzz",
  "test_bridge",
  "test_resync_mod",
  "test_auto_driver",
  "test_ui_mod",
  "test_menu",
  "test_menu_prefix",
  "test_menu_auto",
  "test_menu_ui",
  "test_menu_ui_game",
  "test_menu_compat",
  "test_ui_probe",
  "test_world_sums",
  "test_auto_agent",
  "test_speed_clamp",
}
for _, f in ipairs(files) do
  io.write("== ", f, "\n")
  require(f)(t)
end
os.exit(t.summary() and 0 or 1)
