"""Tests of tools/ui_inventory_static.py on a synthetic game folder (no game files are used).

Run from the repository root: python3 -I -m unittest discover -s tests/tools -v
"""

from __future__ import annotations

import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import ui_inventory_static as ui  # noqa: E402

BUILTIN_DTL = '''
global record builtin
  record TextView
    meta: Meta
    text: string
    width: number
  end
  record Button
    meta: Meta
    content: TreeNodeId
    onClick: function()
    onMouseEnter: function(x: number, y: number)
  end
  record Slider
    value: number
    onValueChange: function(number)
  end
  enum Orientation
    "Vertical"
    "Horizontal"
  end
  record Meta
    class: string
    styleSheet: StyleSheet
  end
end
'''

MENU_UTIL = 'local m = {}\nfunction m.makePage() end\nreturn m\n'
MAIN_PAGE = 'return react.RegisterRecipe("MainPage", function(p) return nil end)\n'
CSS = '''return {
  ["font-scale-body"] = { fontSize = 18, color = {1, 1, 1, 1} },
  ["small-rectangle-card"] = { size = {316, 181} },
  ["primary, large"] = { backgroundColor = {0, 0, 1, 1} },
}
'''
PLUGIN = 'return { type = "react-plugin ::ModEntryPointExtension" }\n'
IMG_REF = 'local img = "::/gui/menu/images/main.tga"\nlocal f = "font/ui.ttf"\n'


def make_game(root: Path) -> Path:
    game = root / "game"
    (game / "base" / "content").mkdir(parents=True)
    (game / "api" / "tealdef").mkdir(parents=True)
    with zipfile.ZipFile(game / "base" / "content" / "gui.zip", "w") as zf:
        zf.writestr("gui/menu/menu_icon_react_util.tl", MENU_UTIL)
        zf.writestr("gui/menu/main_page.tl", MAIN_PAGE)
        zf.writestr("gui/menu/main_menu.css.lua", CSS)
        zf.writestr("gui/main/gui_react_util.tl", MENU_UTIL)
        zf.writestr("gui/main/game_react_globals.tl", MENU_UTIL)
        zf.writestr("gui/main/mod_entry.tl", PLUGIN + IMG_REF)
        zf.writestr("gui/menu/images/main.tga", b"\x00" * 32)
    (game / "api" / "tealdef" / "builtin.d.tl").write_text(BUILTIN_DTL, encoding="utf-8")
    return game


class DeclarationParser(unittest.TestCase):
    def test_records_enums_and_events(self):
        recs, enums = ui.parse_declarations(BUILTIN_DTL)
        self.assertIn("builtin.TextView", recs)
        self.assertEqual(recs["builtin.Button"][0], ("meta", "Meta"))
        self.assertIn(("onClick", "function()"), recs["builtin.Button"])
        self.assertEqual(enums["builtin.Orientation"], ["Vertical", "Horizontal"])

    def test_unbalanced_input_does_not_raise(self):
        recs, enums = ui.parse_declarations("end\nend\nrecord X\n  a: b\n")
        self.assertEqual(recs["X"], [("a", "b")])

    def test_capability_hits(self):
        self.assertIn("widget", ui.capability_hits("Slider"))
        self.assertIn("input", ui.capability_hits("onMouseEnter"))
        self.assertEqual(ui.capability_hits("zzz"), [])


class Reports(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.game = make_game(Path(self.tmp.name))
        self.out = Path(self.tmp.name) / "out"

    def run_tool(self):
        rc = ui.main(["--game", str(self.game), "--out", str(self.out)])
        self.assertEqual(rc, 0)

    def test_reports_content(self):
        self.run_tool()
        read = lambda n: (self.out / n).read_text(encoding="utf-8")
        self.assertIn("MainPage\tRegisterRecipe\tgui/menu/main_page.tl", read("recipes.txt"))
        self.assertIn("ModEntryPointExtension", read("extension_points.txt"))
        self.assertIn("record builtin.Button", read("records.txt"))
        self.assertIn("onClick: function()  [event]", read("records.txt"))
        self.assertIn("enum builtin.Orientation", read("enums.txt"))
        self.assertIn("builtin.Button.onMouseEnter", read("events.txt"))
        self.assertIn("[widget] record builtin.Slider", read("capabilities.txt"))
        self.assertIn("font-scale-body", read("css.txt"))
        self.assertIn("primary, large", read("css.txt"))
        self.assertIn("::/gui/menu/images/main.tga", read("asset_refs.txt"))
        self.assertIn("font/ui.ttf", read("asset_refs.txt"))
        self.assertIn("gui/menu/images/main.tga\t32", read("assets.txt"))
        self.assertIn("gui/menu/main_page.tl", read("files_gui.txt"))
        self.assertIn("sources read: 8", read("SUMMARY.md"))

    def test_generated_module_list(self):
        self.run_tool()
        lua = (self.out / "mf3_ui_probe_modules.lua").read_text(encoding="utf-8")
        self.assertIn('"::/gui/menu/menu_icon_react_util.tl"', lua)
        self.assertIn('"::/gui/menu/main_menu.css.lua"', lua)
        self.assertIn('"::/gui/main/gui_react_util.tl"', lua)
        self.assertIn('"::/gui/main/game_react_globals.tl"', lua)
        # page modules must never be offered to the runtime probe
        self.assertNotIn("main_page.tl", lua)
        # the game-only list holds the in-game helper, the menu list does not
        menu_block = lua.split("menu = {")[1].split("}")[0]
        game_block = lua.split("game = {")[1].split("}")[0]
        self.assertNotIn("game_react_globals", menu_block)
        self.assertIn("game_react_globals", game_block)

    def test_refuses_output_inside_game_folder(self):
        rc = ui.main(["--game", str(self.game), "--out", str(self.game / "out")])
        self.assertEqual(rc, 2)
        self.assertFalse((self.game / "out").exists())

    def test_missing_game_folder(self):
        self.assertEqual(ui.main(["--game", str(self.game / "nope"), "--out", str(self.out)]), 2)

    def test_empty_game_folder_yields_empty_reports(self):
        empty = Path(self.tmp.name) / "empty"
        empty.mkdir()
        self.assertEqual(ui.main(["--game", str(empty), "--out", str(self.out)]), 0)
        self.assertIn("empty", (self.out / "SUMMARY.md").read_text(encoding="utf-8"))

    def test_game_folder_is_not_modified(self):
        before = sorted(p.relative_to(self.game).as_posix() for p in self.game.rglob("*"))
        self.run_tool()
        after = sorted(p.relative_to(self.game).as_posix() for p in self.game.rglob("*"))
        self.assertEqual(before, after)


if __name__ == "__main__":
    unittest.main()
