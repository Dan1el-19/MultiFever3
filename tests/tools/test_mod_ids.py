"""Spójność identyfikatorów modów: każde odwołanie `<modId>::/plik` w kodzie modów i narzędzi musi
wskazywać `modId` z któregoś `mod.json` w repo.

Powód: id moda w grze pochodzi z `modId` w `mod.json`, a nazwa folderu nie ma znaczenia
(wiki TF3, "Mod Definition"; [GRA] PR 25: `mf3_bridge_1::` działa dla folderu `mf3_bridge`).
Literówka w prefiksie (np. brak `_1`) daje cichy brak modułu w grze, a nie błąd budowania.
"""

import json
import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
MOD_ROOTS = [ROOT / "mod", ROOT / "tools" / "auto" / "mod", ROOT / "docs" / "testing" / "mods"]
SCAN_ROOTS = [ROOT / "mod", ROOT / "tools" / "auto" / "mod", ROOT / "tools" / "auto" / "driver",
              ROOT / "docs" / "testing" / "mods"]
# Pliki wykonywane przez grę (Lua) i definicje modów; bez .tl/.json scenariuszy, gdzie `::` bywa C++.
SCAN_EXTENSIONS = {".lua", ".json"}
# Tylko odwołania z `::` po identyfikatorze moda, po którym idzie ścieżka albo nazwa pliku skryptu.
REFERENCE = re.compile(r'(?<![A-Za-z0-9_:])([a-z][a-z0-9_]*)::(?=[/A-Za-z])')
# Identyfikatory modów gry i moduły stanu, które nie są w repo.
EXTERNAL = {"base", "urbangames_no_costs_1"}
VALID_ID = re.compile(r"^[a-z0-9_]+$")


def mod_ids() -> dict[str, Path]:
    found: dict[str, Path] = {}
    for root in MOD_ROOTS:
        for path in sorted(root.rglob("mod.json")):
            if "_metadata" in path.parts:
                continue
            found[json.loads(path.read_text(encoding="utf-8"))["modId"]] = path
    return found


class ModIdTests(unittest.TestCase):
    def test_mod_ids_use_only_allowed_characters(self):
        for mod_id, path in mod_ids().items():
            self.assertRegex(mod_id, VALID_ID, f"{path}: modId poza a-z0-9_")

    def test_every_mod_reference_points_to_a_known_mod_id(self):
        known = set(mod_ids()) | EXTERNAL
        problems = []
        for root in SCAN_ROOTS:
            for path in sorted(root.rglob("*")):
                if path.suffix not in SCAN_EXTENSIONS or not path.is_file():
                    continue
                text = path.read_text(encoding="utf-8", errors="replace")
                for number, line in enumerate(text.splitlines(), 1):
                    for match in REFERENCE.finditer(line):
                        if match[1] not in known:
                            problems.append(f"{path.relative_to(ROOT)}:{number}: '{match[1]}::'")
        self.assertEqual(problems, [], "odwołania do nieznanego modId:\n" + "\n".join(problems))

    def test_known_mods_are_found(self):
        ids = mod_ids()
        for expected in ("mf3_bridge_1", "mf3_resync_1", "mf3_auto_1"):
            self.assertIn(expected, ids)


if __name__ == "__main__":
    unittest.main()
