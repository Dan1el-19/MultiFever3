"""Tests of tools/gen_compat_data.py (compatibility list generator).

Run from the repository root: python3 -I -m unittest discover -s tests/tools -v
"""

from __future__ import annotations

import copy
import sys
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent.parent
sys.path.insert(0, str(ROOT / "tools"))

import gen_compat_data as gen  # noqa: E402

BASE = {
    "schema": 1,
    "data_rev": "2026-01-01",
    "multiplayer_mods": [{"id": "mpfever", "name": "MPFever", "source": "policy"}],
    "entries": [
        {"id": "zeta", "name": "Zeta", "status": "compatible", "build_min": 40444, "build_max": 40444, "note": "ok", "source": "test"},
        {"id": "alpha", "name": "Alpha", "status": "broken", "note": "crashes | badly", "issue": "x"},
    ],
}


def with_entry(**over):
    d = copy.deepcopy(BASE)
    d["entries"].append({"id": "extra", "name": "Extra", "status": "compatible", **over})
    return d


class ValidateTests(unittest.TestCase):
    def test_sorted_and_normalized(self):
        out = gen.validate(BASE)
        self.assertEqual([e["id"] for e in out["entries"]], ["alpha", "zeta"])
        self.assertEqual(out["entries"][0]["version"], "")
        self.assertIsNone(out["entries"][0]["build_min"])

    def test_rejects_bad_input(self):
        bad = [
            {**BASE, "schema": 2},
            {**BASE, "data_rev": None},
            with_entry(status="maybe"),
            with_entry(id="Upper_1"),
            with_entry(id="extra_1"),
            with_entry(build_min=0),
            with_entry(build_min=True),
            with_entry(build_min=5, build_max=4),
            with_entry(note="two\nlines"),
            with_entry(id="mpfever"),
        ]
        dup = copy.deepcopy(BASE)
        dup["entries"].append(dict(dup["entries"][0]))
        bad.append(dup)
        for data in bad:
            with self.assertRaises(gen.DataError, msg=str(data)[-80:]):
                gen.validate(data)

    def test_same_id_may_repeat_for_other_versions(self):
        d = with_entry(version="1")
        d["entries"].append({"id": "extra", "name": "Extra", "status": "broken", "version": "2"})
        self.assertEqual(len(gen.validate(d)["entries"]), 4)


class RenderTests(unittest.TestCase):
    def test_lua_is_deterministic_and_ascii(self):
        a = gen.render_lua(gen.validate(BASE))
        self.assertEqual(a, gen.render_lua(gen.validate(copy.deepcopy(BASE))))
        self.assertIn('{ id = "alpha", name = "Alpha", status = "broken", note = "crashes | badly", issue = "x" },', a)
        self.assertIn("build_min = 40444, build_max = 40444", a)
        self.assertTrue(a.isascii())

    def test_lua_escapes_and_refuses_non_ascii(self):
        d = with_entry(note='say "hi" \\ there')
        self.assertIn('note = "say \\"hi\\" \\\\ there"', gen.render_lua(gen.validate(d)))
        with self.assertRaises(gen.DataError):
            gen.render_lua(gen.validate(with_entry(note="zażółć")))

    def test_markdown_sections(self):
        s = gen.md_sections(gen.validate(BASE))
        self.assertIn("MPFever (`mpfever`, any revision)", s["incompatible"])
        self.assertIn("| Alpha (`alpha`) | any | any | crashes \\| badly |  |", s["incompatible"])
        self.assertIn("| Zeta (`zeta`) | any | 40444 | ok | test |", s["compatible"])
        self.assertIn("| Alpha (`alpha`) | any | any | x |  |", s["issues"])
        empty = gen.md_sections(gen.validate({**BASE, "entries": []}))
        self.assertIn("(none recorded yet)", empty["compatible"])
        self.assertIn("(none recorded yet)", empty["issues"])

    def test_apply_md_replaces_only_between_markers(self):
        text = "head\n" + "".join(f"<!-- compat:{n}:begin -->\nold\n<!-- compat:{n}:end -->\nmid\n" for n in ("incompatible", "compatible", "issues"))
        out = gen.apply_md(text, {"incompatible": "A", "compatible": "B", "issues": "C"})
        self.assertIn("<!-- compat:compatible:begin -->\nB\n<!-- compat:compatible:end -->\nmid", out)
        self.assertTrue(out.startswith("head\n"))
        self.assertNotIn("old", out)
        with self.assertRaises(gen.DataError):
            gen.apply_md("no markers", {"incompatible": "A"})


class RepositoryTests(unittest.TestCase):
    def test_generated_files_are_current(self):
        self.assertEqual(gen.main(["--check"]), 0, "run: python3 -I tools/gen_compat_data.py")


if __name__ == "__main__":
    unittest.main()
