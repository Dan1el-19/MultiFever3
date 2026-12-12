"""Testy tools/check_docs.py: fixture w katalogu tymczasowym oraz prawdziwe repo."""

import contextlib
import importlib.util
import io
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
_spec = importlib.util.spec_from_file_location("check_docs", REPO / "tools" / "check_docs.py")
check_docs = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(check_docs)

DECISIONS = """# Rejestr

| ID | Decyzja |
| :--- | :--- |
| D-01 | pierwsza |
| D-02 | druga |
"""


def make_repo(root: Path, entry: str = "`game_bridge/src/foo.cpp` i `docs/STATUS.md`\n", status: str = "Patrz `ENTRY.md` i D-01.\n") -> None:
    (root / "docs").mkdir()
    (root / "game_bridge" / "src").mkdir(parents=True)
    (root / "game_bridge" / "src" / "foo.cpp").write_text("// x\n", encoding="utf-8")
    (root / "ENTRY.md").write_text(entry, encoding="utf-8")
    (root / "docs" / "STATUS.md").write_text(status, encoding="utf-8")
    (root / "docs" / "DECISIONS.md").write_text(DECISIONS, encoding="utf-8")


def run(root: Path) -> tuple[int, str]:
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        code = check_docs.main(["--root", str(root)])
    return code, out.getvalue()


class CheckDocsFixture(unittest.TestCase):
    def setUp(self):
        self._tmp = tempfile.TemporaryDirectory()
        self.root = Path(self._tmp.name)

    def tearDown(self):
        self._tmp.cleanup()

    def test_clean_repo_passes(self):
        make_repo(self.root)
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_broken_link_fails(self):
        make_repo(self.root, status="Patrz `docs/NIE_MA.md`.\n")
        code, out = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn("docs/NIE_MA.md", out)

    def test_broken_markdown_link_fails(self):
        make_repo(self.root, status="Patrz [plan](docs/NIE_MA.md).\n")
        code, out = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn("docs/NIE_MA.md", out)

    def test_allowlist_silences_known_missing_file(self):
        make_repo(self.root, status="Patrz `docs/NIE_MA.md`.\n")
        (self.root / "tools").mkdir()
        (self.root / "tools" / "check_docs_allow.txt").write_text(
            "# powód\ndocs/STATUS.md\tdocs/NIE_MA.md\n", encoding="utf-8"
        )
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_allowlist_accepts_patterns(self):
        make_repo(self.root, status="Wynik: `docs/re_notes/x_40444.md`.\n")
        (self.root / "tools").mkdir()
        (self.root / "tools" / "check_docs_allow.txt").write_text("docs/*\t*_40444.md\n", encoding="utf-8")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_code_fence_and_urls_ignored(self):
        make_repo(self.root, status="```\n`docs/NIE_MA.md`\n```\n[x](https://example.com/a.md)\n")
        code, out = run(self.root)
        self.assertEqual(code, 0, out)

    def test_cpp_missing_in_entry_fails(self):
        make_repo(self.root, entry="nic tu nie ma\n")
        code, out = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn("game_bridge/src/foo.cpp", out)

    def test_cpp_in_prose_without_backticks_does_not_count(self):
        make_repo(self.root, entry="plik foo.cpp jest ważny\n")
        code, _ = run(self.root)
        self.assertEqual(code, 1)

    def test_duplicate_decision_id_fails(self):
        make_repo(self.root)
        path = self.root / "docs" / "DECISIONS.md"
        path.write_text(DECISIONS + "| D-02 | drugie D-02 |\n", encoding="utf-8")
        code, out = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn("D-02", out)

    def test_undefined_decision_reference_fails(self):
        make_repo(self.root, status="Decyzja D-77.\n")
        code, out = run(self.root)
        self.assertEqual(code, 1)
        self.assertIn("D-77", out)

    def test_not_a_repo_root(self):
        code, _ = run(self.root)
        self.assertEqual(code, 2)


class CheckDocsRealRepo(unittest.TestCase):
    def test_repository_is_consistent(self):
        code, out = run(REPO)
        self.assertEqual(code, 0, out)


if __name__ == "__main__":
    unittest.main()
