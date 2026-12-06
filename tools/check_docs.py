#!/usr/bin/env python3
"""Spójność dokumentów MultiFever3 (bez zależności, tylko stdlib).

Sprawdza:
  1. odnośniki do plików repo w żywych dokumentach (`ścieżka` w backtickach i
     [tekst](ścieżka)) wskazują istniejące pliki;
  2. każdy plik `*.cpp` z `game_bridge/src`, `sync/src` i `net/src` jest wymieniony
     w `ENTRY.md` (jako token w backtickach (`plik.cpp`, `plik`, `plik.*`));
  3. identyfikatory D-xx w `docs/DECISIONS.md` są unikalne, a każde D-xx użyte
     w żywych dokumentach jest tam zdefiniowane.

Użycie: python3 -I tools/check_docs.py [--root KATALOG]
Kod wyjścia: 0 = bez błędów, 1 = są błędy, 2 = zły katalog.

Wyjątki (odwołania do planowanych plików, plików na innych gałęziach, plików
poza repo) są w `tools/check_docs_allow.txt`: jedna linia `dokument<TAB>token`
albo `*<TAB>token`; `#` zaczyna komentarz.
"""

from __future__ import annotations

import argparse
import fnmatch
import re
import sys
from pathlib import Path

# Żywe dokumenty. Historyczne (docs/re_notes, docs/reviews, docs/testing/archive,
# docs/HANDOFF.md, docs/SPIKE.md) celowo pominięte: opisują stan z chwili powstania.
LIVE_DOCS = (
    "ENTRY.md",
    "AGENTS.md",
    "CLAUDE.md",
    "README.md",
    "docs/*.md",
    "docs/testing/*.md",
    "docs/testing/prompts/*.md",
)
HISTORICAL_DOCS = {"docs/HANDOFF.md", "docs/SPIKE.md", "docs/spike_40444.md"}

# Katalogi źródeł, których pliki .cpp muszą być w ENTRY.md.
CPP_DIRS = ("game_bridge/src", "sync/src", "net/src")

TOP_DIRS = (
    "core",
    "net",
    "sync",
    "game_bridge",
    "mod",
    "proxy",
    "tests",
    "tools",
    "docs",
    ".github",
)
ROOT_FILES = (
    "ENTRY.md",
    "AGENTS.md",
    "CLAUDE.md",
    "README.md",
    "LICENSE",
    "THIRD_PARTY_LICENSES.txt",
    "CMakeLists.txt",
    "CMakePresets.json",
    "vcpkg.json",
)
# Rozszerzenia, które traktujemy jako odnośnik do pliku repo.
PATH_EXT = (
    ".md",
    ".cpp",
    ".hpp",
    ".h",
    ".lua",
    ".tl",
    ".json",
    ".ps1",
    ".psd1",
    ".py",
    ".txt",
    ".yml",
    ".yaml",
    ".cmake",
    ".sh",
)
# Rozszerzenia sprawdzane także dla samej nazwy pliku (bez katalogu).
# (.cpp/.hpp pominięte: dokumenty RE często podają nazwy źródeł gry, np. `Bulldozer.cpp`.)
BARE_EXT = (".md", ".ps1", ".py")

# Dokumenty skracają ścieżki względem tych katalogów (np. `net/frame.hpp` w ENTRY.md §2a).
SEARCH_PREFIXES = (
    "",
    "core/include/mf3/core/",
    "core/src/",
    "game_bridge/include/mf3/bridge/",
    "sync/include/mf3/sync/",
    "net/include/mf3/net/",
)

TOKEN_RE = re.compile(r"`([^`\n]+)`")
LINK_RE = re.compile(r"\[[^\]\n]*\]\(([^)\s]+)\)")
SAFE_PATH_RE = re.compile(r"^[A-Za-z0-9_.\-/]+$")
D_REF_RE = re.compile(r"\bD-(\d{2,3})\b")
D_DEF_RE = re.compile(r"^\|\s*(D-\d{2,3})\s*\|")


def load_allow(root: Path) -> set[tuple[str, str]]:
    allow: set[tuple[str, str]] = set()
    path = root / "tools" / "check_docs_allow.txt"
    if not path.is_file():
        return allow
    for raw in path.read_text(encoding="utf-8").splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        doc, _, token = line.partition("\t")
        if not token:
            continue
        allow.add((doc.strip(), token.strip()))
    return allow


def live_docs(root: Path) -> list[Path]:
    seen: dict[str, Path] = {}
    for pattern in LIVE_DOCS:
        for p in sorted(root.glob(pattern)):
            rel = p.relative_to(root).as_posix()
            if p.is_file() and rel not in HISTORICAL_DOCS:
                seen[rel] = p
    return list(seen.values())


def candidate(token: str) -> str | None:
    """Zwraca ścieżkę do sprawdzenia albo None, gdy token nie jest odnośnikiem do pliku."""
    token = token.strip().rstrip(".,;:")
    token = token.split("#", 1)[0]
    if token.startswith(("./", "../")):
        token = token[2:] if token.startswith("./") else token
    if not token or not SAFE_PATH_RE.match(token):
        return None
    if token.endswith("/"):
        head = token.split("/", 1)[0]
        return token if head in TOP_DIRS else None
    if "/" in token:
        head = token.split("/", 1)[0]
        if head in TOP_DIRS and token.endswith(PATH_EXT):
            return token
        return None
    if token in ROOT_FILES:
        return token
    if token.endswith(BARE_EXT):
        return token
    return None


def resolve(root: Path, doc_rel: str, cand: str, basenames: set[str]) -> bool:
    variants = [cand]
    head, _, rest = cand.partition("/")
    if rest and head in ("core", "net", "sync", "game_bridge"):
        # `core/net/frame.hpp` = `core/include/mf3/core/net/frame.hpp`
        variants += [pre + rest for pre in SEARCH_PREFIXES[1:] if pre.startswith(head + "/")]
    if cand.endswith("/"):
        return any((root / pre / v).is_dir() for v in variants for pre in SEARCH_PREFIXES)
    if any((root / pre / v).exists() for v in variants for pre in SEARCH_PREFIXES):
        return True
    if "/" not in cand:
        # sama nazwa: obok dokumentu albo gdziekolwiek w repo
        if (root / Path(doc_rel).parent / cand).exists():
            return True
        return cand in basenames
    return False


def tracked_basenames(root: Path) -> set[str]:
    skip = {".git", "build", "node_modules", ".vcpkg-cache"}
    names: set[str] = set()
    for p in root.rglob("*"):
        if any(part in skip for part in p.relative_to(root).parts):
            continue
        if p.is_file():
            names.add(p.name)
    return names


def allowed(allow: set[tuple[str, str]], rel: str, token: str) -> bool:
    return any(fnmatch.fnmatchcase(rel, d) and fnmatch.fnmatchcase(token, t) for d, t in allow)


def check_links(root: Path, docs: list[Path], allow: set[tuple[str, str]]) -> list[str]:
    errors: list[str] = []
    basenames = tracked_basenames(root)
    for doc in docs:
        rel = doc.relative_to(root).as_posix()
        text = doc.read_text(encoding="utf-8")
        in_fence = False
        for lineno, line in enumerate(text.splitlines(), 1):
            if line.lstrip().startswith("```"):
                in_fence = not in_fence
                continue
            if in_fence:
                continue
            tokens = TOKEN_RE.findall(line)
            tokens += [t for t in LINK_RE.findall(line) if "://" not in t]
            for token in tokens:
                cand = candidate(token)
                if cand is None:
                    continue
                if allowed(allow, rel, token) or allowed(allow, rel, cand):
                    continue
                if not resolve(root, rel, cand, basenames):
                    errors.append(f"{rel}:{lineno}: brak pliku `{token}`")
    return errors


def entry_names(text: str) -> set[str]:
    """Nazwy plików z ENTRY.md: tokeny w backtickach, bez katalogu i rozszerzenia,
    także z `.*`/`.cpp`/`.hpp` (np. `lua_ipc`, `probe_report.*`, `net/session.cpp`)."""
    names: set[str] = set()
    for token in TOKEN_RE.findall(text):
        base = token.strip().rsplit("/", 1)[-1]
        base = re.sub(r"\.(\*|cpp|hpp)$", "", base)
        if re.fullmatch(r"[A-Za-z0-9_]+", base):
            names.add(base)
    return names


def check_cpp_in_entry(root: Path) -> list[str]:
    entry = root / "ENTRY.md"
    if not entry.is_file():
        return ["ENTRY.md: brak pliku"]
    names = entry_names(entry.read_text(encoding="utf-8"))
    errors: list[str] = []
    for d in CPP_DIRS:
        base = root / d
        if not base.is_dir():
            continue
        for cpp in sorted(base.glob("*.cpp")):
            if cpp.stem not in names:
                errors.append(f"ENTRY.md: nie wymienia `{d}/{cpp.name}` (nazwa w backtickach)")
    return errors


def check_decisions(root: Path, docs: list[Path]) -> list[str]:
    path = root / "docs" / "DECISIONS.md"
    if not path.is_file():
        return ["docs/DECISIONS.md: brak pliku"]
    errors: list[str] = []
    defined: dict[str, int] = {}
    for lineno, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        m = D_DEF_RE.match(line)
        if not m:
            continue
        did = m.group(1)
        if did in defined:
            errors.append(
                f"docs/DECISIONS.md:{lineno}: {did} zdefiniowane drugi raz (pierwszy raz w linii {defined[did]})"
            )
        else:
            defined[did] = lineno
    for doc in docs:
        rel = doc.relative_to(root).as_posix()
        for lineno, line in enumerate(doc.read_text(encoding="utf-8").splitlines(), 1):
            for m in D_REF_RE.finditer(line):
                did = f"D-{m.group(1)}"
                if did not in defined:
                    errors.append(f"{rel}:{lineno}: {did} nie jest zdefiniowane w docs/DECISIONS.md")
    return errors


def run(root: Path) -> list[str]:
    docs = live_docs(root)
    allow = load_allow(root)
    errors: list[str] = []
    errors += check_links(root, docs, allow)
    errors += check_cpp_in_entry(root)
    errors += check_decisions(root, docs)
    return errors


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    ap.add_argument("--root", default=str(Path(__file__).resolve().parent.parent))
    args = ap.parse_args(argv)
    root = Path(args.root).resolve()
    if not (root / "ENTRY.md").is_file():
        print(f"check_docs: {root} nie wygląda na korzeń repo (brak ENTRY.md)", file=sys.stderr)
        return 2
    errors = run(root)
    for e in errors:
        print(e)
    if errors:
        print(f"check_docs: {len(errors)} błędów")
        return 1
    print("check_docs: OK")
    return 0


if __name__ == "__main__":
    sys.exit(main())
