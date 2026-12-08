#!/usr/bin/env python3
"""Static inventory of the game's UI framework (read-only, standard library only).

Reads the game's own GUI sources (zip archives such as `gui.zip`, `base.zip`, loose `.tl` / `.lua` files and the
`api/tealdef` declarations) and writes a set of report files into an output directory that must lie outside the
game folder. It extracts identifiers and API declarations (record and enum shapes, recipe names, extension points,
style class names, asset references); it does not copy source files. The reports feed the runtime probe
`mod/mf3_ui_probe` and the stage definitions (docs/research/ui_framework_probe.md).

Usage:
    python3 tools/ui_inventory_static.py --game "C:/GOG Games/Transport Fever 3" --out C:/Users/me/mf3_re/ui_static

Everything the regular expressions below match is best-effort: the game's Teal sources were last read statically
for build 40444 (docs/re_notes/menu_lua_load_40444.md); a pattern that does not match simply yields an empty
report, which the summary lists.
"""

from __future__ import annotations

import argparse
import os
import re
import sys
import zipfile
from collections import defaultdict
from pathlib import Path
from typing import Callable, Iterator

MAX_READ = 4 * 1024 * 1024
TEXT_EXT = (".tl", ".lua", ".d.tl", ".txt", ".json", ".css")
ASSET_EXT = (".tga", ".png", ".dds", ".jpg", ".jpeg", ".ktx", ".ttf", ".otf", ".woff", ".woff2", ".svg")

CAPABILITY_PATTERNS = {
    "widget": ["slider", "checkbox", "combo", "dropdown", "listview", "list", "table", "tab", "tooltip", "popup",
               "menu", "dialog", "tree", "spin", "radio", "switch", "toggle", "separator", "splitter", "scroll",
               "progress"],
    "drawing": ["canvas", "shape", "line", "polygon", "path", "draw", "render", "texture", "image", "icon", "svg",
                "graph", "chart", "plot", "map", "minimap", "video", "clip", "mask", "blur", "opacity", "alpha",
                "gradient"],
    "motion": ["anim", "transition", "tween", "ease", "fade", "timer", "step"],
    "input": ["mouse", "key", "wheel", "drag", "drop", "hover", "focus", "click", "press", "gesture", "shortcut",
              "attention", "typing", "change"],
    "layout": ["layout", "box", "flow", "grid", "stack", "float", "dock", "anchor", "align", "spacer", "margin",
               "padding", "size", "resize"],
    "style": ["style", "color", "font", "text", "border", "background", "ninepatch", "theme", "class", "shadow"],
}

RE_RECORD = re.compile(r"^\s*(?:local\s+|global\s+)?record\s+([A-Za-z_][\w.]*)")
RE_ENUM = re.compile(r"^\s*(?:local\s+|global\s+)?enum\s+([A-Za-z_][\w.]*)")
RE_END = re.compile(r"^\s*end\b")
RE_FIELD = re.compile(r"^\s*([A-Za-z_]\w*)\s*:\s*(.+?)\s*(?:--.*)?$")
RE_ENUM_VALUE = re.compile(r'^\s*"([^"]+)"')
RE_RECIPE = re.compile(r"(RegisterRecipe|RegisterWrapperRecipe|RegisterPluginRecipe|RegisterExtensionPoint|"
                       r"RegisterBuiltin)\s*\(\s*(?:[\w.]+\s*,\s*)?\"([A-Za-z_][\w.]*)\"")
RE_PLUGIN_TYPE = re.compile(r"react-plugin\s*::\s*([A-Za-z_]\w*)")
RE_ASSET_REF = re.compile(r"([\w:/.\-]+\.(?:tga|png|dds|jpe?g|ktx|ttf|otf|woff2?|svg))", re.IGNORECASE)
RE_CLASS_KEY = re.compile(r"[\"']([a-z][a-z0-9\-]*(?:\s*,\s*[a-z][a-z0-9\-]*)*)[\"']")
RE_PROP = re.compile(r"\b([A-Za-z_]\w*)\s*=")

# GUI modules worth requiring from the runtime probe; page modules are excluded on purpose (loading a page module
# registers its recipe before the probe's replacement is armed).
RE_MODULE_KEEP = re.compile(r"(react_util|_util\.|css\.lua|sizes\.lua|globals|constants|colors|theme)", re.IGNORECASE)
RE_MODULE_SKIP = re.compile(r"(_page\.tl|main_menu\.tl|/game\.tl)")
RE_GAME_ONLY = re.compile(r"(entity_window|game_bar|game_react|/game/|mod_entry|radial|hud)")


class Source:
    """One readable file: where it lives, its archive-relative path, and a lazy reader."""

    def __init__(self, origin: str, path: str, size: int, reader: Callable[[], bytes]):
        self.origin, self.path, self.size, self._reader = origin, path, size, reader

    def text(self) -> str:
        data = self._reader()[:MAX_READ]
        return data.decode("utf-8-sig", errors="replace")


def is_text(path: str) -> bool:
    return path.lower().endswith(TEXT_EXT)


def iter_sources(game: Path) -> Iterator[Source]:
    """Zip entries and loose files below `game` (depth-limited walk; the game folder is only read)."""
    base_depth = len(game.parts)
    for root, dirs, files in os.walk(game):
        if len(Path(root).parts) - base_depth >= 5:
            dirs[:] = []
        for name in files:
            full = Path(root) / name
            rel = full.relative_to(game).as_posix()
            if name.lower().endswith(".zip"):
                try:
                    zf = zipfile.ZipFile(full)
                except (zipfile.BadZipFile, OSError):
                    continue
                for info in zf.infolist():
                    if info.is_dir():
                        continue
                    yield Source(rel, info.filename.replace("\\", "/"), info.file_size,
                                 (lambda z=zf, i=info: _read_zip(z, i)))
            elif is_text(name) or name.lower().endswith(ASSET_EXT):
                try:
                    size = full.stat().st_size
                except OSError:
                    continue
                yield Source("(loose)", rel, size, (lambda p=full: _read_file(p)))


def _read_zip(zf: zipfile.ZipFile, info: zipfile.ZipInfo) -> bytes:
    try:
        with zf.open(info) as handle:
            return handle.read(MAX_READ)
    except (OSError, RuntimeError, zipfile.BadZipFile):
        return b""


def _read_file(path: Path) -> bytes:
    try:
        with open(path, "rb") as handle:
            return handle.read(MAX_READ)
    except OSError:
        return b""


# parsing ---------------------------------------------------------------------------------------------------

def parse_declarations(text: str) -> tuple[dict, dict]:
    """Records and enums of a Teal declaration file. Returns ({record: [(field, type)]}, {enum: [values]}).

    Nested records get dotted names. The parser counts `record`/`enum`/`end` only, which is enough for `.d.tl`
    files (no function bodies); on a file with bodies it can mis-nest and is only used for declaration files.
    """
    records: dict[str, list[tuple[str, str]]] = {}
    enums: dict[str, list[str]] = {}
    stack: list[tuple[str, str]] = []  # (kind, name)
    for line in text.splitlines():
        m = RE_RECORD.match(line)
        if m:
            name = ".".join([n for k, n in stack if k == "record"] + [m.group(1)])
            records.setdefault(name, [])
            stack.append(("record", m.group(1)))
            continue
        m = RE_ENUM.match(line)
        if m:
            name = ".".join([n for k, n in stack if k == "record"] + [m.group(1)])
            enums.setdefault(name, [])
            stack.append(("enum", m.group(1)))
            continue
        if RE_END.match(line):
            if stack:
                stack.pop()
            continue
        if not stack:
            continue
        kind, _ = stack[-1]
        if kind == "enum":
            v = RE_ENUM_VALUE.match(line)
            if v:
                enums[".".join([n for k, n in stack if k == "record"] + [stack[-1][1]])].append(v.group(1))
        else:
            f = RE_FIELD.match(line)
            if f:
                rec = ".".join(n for k, n in stack if k == "record")
                records[rec].append((f.group(1), f.group(2)))
    return records, enums


def capability_hits(name: str) -> list[str]:
    lower = name.lower()
    return [cat for cat, pats in CAPABILITY_PATTERNS.items() if any(p in lower for p in pats)]


# report ----------------------------------------------------------------------------------------------------

def build_reports(sources: list[Source]) -> dict[str, str]:
    gui_files, assets = [], []
    recipes, plugin_types = [], defaultdict(set)
    asset_refs: dict[str, list] = {}
    records_all: dict[str, tuple[str, list]] = {}
    enums_all: dict[str, tuple[str, list]] = {}
    css_classes: dict[str, set] = defaultdict(set)
    css_props: dict[str, set] = defaultdict(set)
    modules = {"common": [], "menu": [], "game": []}

    for src in sources:
        low = src.path.lower()
        if "gui/" in low:
            gui_files.append((src.path, src.size, src.origin))
        if low.endswith(ASSET_EXT):
            assets.append((src.path, src.size, src.origin))
            continue
        if not is_text(low):
            continue
        text = src.text()
        for m in RE_RECIPE.finditer(text):
            recipes.append((m.group(2), m.group(1), src.path))
        for m in RE_PLUGIN_TYPE.finditer(text):
            plugin_types[m.group(1)].add(src.path)
        for m in RE_ASSET_REF.finditer(text):
            ref = m.group(1)
            entry = asset_refs.setdefault(ref, [0, src.path])
            entry[0] += 1
        if low.endswith(".d.tl"):
            recs, ens = parse_declarations(text)
            for k, v in recs.items():
                records_all[k] = (src.path, v)
            for k, v in ens.items():
                enums_all[k] = (src.path, v)
        if low.endswith(".css.lua") or low.endswith("sizes.lua"):
            for m in RE_CLASS_KEY.finditer(text):
                css_classes[src.path].add(m.group(1))
            for m in RE_PROP.finditer(text):
                css_props[src.path].add(m.group(1))
        if (low.endswith(".tl") or low.endswith(".lua")) and low.startswith("gui/") and not low.endswith(".d.tl"):
            if RE_MODULE_KEEP.search(low) and not RE_MODULE_SKIP.search(low):
                path = "::/" + src.path
                if low.startswith("gui/menu/"):
                    modules["menu"].append(path)
                elif RE_GAME_ONLY.search(low):
                    modules["game"].append(path)
                else:
                    modules["common"].append(path)

    out: dict[str, str] = {}
    out["files_gui.txt"] = "".join(f"{p}\t{s}\t{o}\n" for p, s, o in sorted(gui_files))
    out["assets.txt"] = "".join(f"{p}\t{s}\t{o}\n" for p, s, o in sorted(assets))
    out["asset_refs.txt"] = "".join(f"{r}\t{c}\t{f}\n" for r, (c, f) in sorted(asset_refs.items()))
    out["recipes.txt"] = "".join(f"{n}\t{k}\t{f}\n" for n, k, f in sorted(set(recipes)))
    out["extension_points.txt"] = "".join(
        f"{n}\t{', '.join(sorted(fs)[:3])}\n" for n, fs in sorted(plugin_types.items()))

    lines = []
    for name in sorted(records_all):
        path, fields = records_all[name]
        lines.append(f"record {name}\t{path}")
        for fname, ftype in fields:
            tag = ""
            if fname.startswith("on") and len(fname) > 2 and fname[2].isupper():
                tag = "  [event]"
            lines.append(f"  {fname}: {ftype}{tag}")
    out["records.txt"] = "\n".join(lines) + ("\n" if lines else "")

    lines = []
    for name in sorted(enums_all):
        path, values = enums_all[name]
        lines.append(f"enum {name}\t{path}\t{', '.join(values)}")
    out["enums.txt"] = "\n".join(lines) + ("\n" if lines else "")

    events = [(r, f, t) for r, (_, fs) in records_all.items() for f, t in fs
              if f.startswith("on") and len(f) > 2 and f[2].isupper()]
    out["events.txt"] = "".join(f"{r}.{f}: {t}\n" for r, f, t in sorted(events))

    cap_lines = []
    for r, (_, fs) in sorted(records_all.items()):
        for cat in capability_hits(r):
            cap_lines.append(f"[{cat}] record {r}")
        for f, t in fs:
            for cat in capability_hits(f):
                cap_lines.append(f"[{cat}] {r}.{f}: {t}")
    out["capabilities.txt"] = "\n".join(cap_lines) + ("\n" if cap_lines else "")

    lines = []
    for path in sorted(css_classes):
        lines.append(f"{path}")
        lines.append("  classes: " + ", ".join(sorted(css_classes[path])))
        lines.append("  properties: " + ", ".join(sorted(css_props[path])))
    out["css.txt"] = "\n".join(lines) + ("\n" if lines else "")

    def lua_list(items: list[str]) -> str:
        return "".join(f'    "{p}",\n' for p in sorted(set(items))[:150])

    out["mf3_ui_probe_modules.lua"] = (
        "-- Generated by tools/ui_inventory_static.py; extra module paths for the runtime inventory.\n"
        "-- Copy into mod/mf3_ui_probe/content/ (it is not part of the repository).\n"
        "return {\n"
        f"  common = {{\n{lua_list(modules['common'])}  }},\n"
        f"  menu = {{\n{lua_list(modules['menu'])}  }},\n"
        f"  game = {{\n{lua_list(modules['game'])}  }},\n"
        "}\n")

    summary = ["# UI static inventory\n"]
    summary.append(f"sources read: {len(sources)}\n")
    for name, content in sorted(out.items()):
        n = content.count("\n")
        summary.append(f"- `{name}`: {n} lines" + ("  **(empty: pattern did not match)**" if n == 0 else ""))
    summary.append("")
    summary.append("Builtin-like records (names containing View, Layout, Button, Window, Field, Box, Area, Bar):")
    comp = sorted(r for r in records_all if re.search(r"(View|Layout|Button|Window|Field|Box|Area|Bar|Component)", r))
    summary.append(", ".join(comp[:200]) if comp else "(none found)")
    out["SUMMARY.md"] = "\n".join(summary) + "\n"
    return out


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", required=True, help="game installation folder (read only)")
    ap.add_argument("--out", required=True, help="output folder, outside the game folder")
    args = ap.parse_args(argv)
    game = Path(args.game).resolve()
    out = Path(args.out).resolve()
    if not game.is_dir():
        print(f"game folder not found: {game}", file=sys.stderr)
        return 2
    if out == game or game in out.parents:
        print("refusing to write inside the game folder", file=sys.stderr)
        return 2
    sources = list(iter_sources(game))
    reports = build_reports(sources)
    out.mkdir(parents=True, exist_ok=True)
    for name, content in reports.items():
        (out / name).write_text(content, encoding="utf-8")
    print(f"{len(sources)} sources, {len(reports)} reports written to {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
