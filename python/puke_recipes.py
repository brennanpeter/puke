"""puke's recipe book: how to make effects, read by artists and assistants alike.

Each recipe is a folder in recipes/ with:

- recipe.md: the recipe, in Markdown, starting with a front matter block
  (title, summary, nodes, footage), then fixed sections (SECTIONS). The
  "Checking it" section has a table of numbers to measure, which the
  tests check against the example comp.
- example.puke: a working comp on the recipe's footage.

The footage is frames of Tears of Steel (CC-BY, Blender Foundation),
downloaded by get_footage() (recipes/get_footage.py, or puke-get-footage
where puke is installed). In the source tree it goes into
recipes/footage/; installed, the recipe book may not be writable (and
footage in site-packages would go with every upgrade), so it goes into a
folder of the user's own, WORK_DIR, with copies of the example comps next
to it, which read it by the same relative paths.
"""

from __future__ import annotations

import argparse
import math
import os
import re
import shutil
import sys
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path

_HERE = Path(__file__).resolve().parent
_SOURCE_RECIPES = _HERE.parent / "recipes"


def _recipes_dir() -> Path:
    """recipes/ in the source tree; share/puke/recipes where puke is
    installed (this file in <prefix>/lib/puke/python); puke_recipe_book
    next to this file, installed by pip."""
    for candidate in (_SOURCE_RECIPES, _HERE.parents[2] / "share" / "puke" / "recipes", _HERE / "puke_recipe_book"):
        if candidate.is_dir():
            return candidate
    return _SOURCE_RECIPES


def _work_dir() -> Path:
    """Where footage goes, with the example comps that read it: the recipe
    book itself in the source tree; otherwise $PUKE_RECIPES_HOME, or
    puke/recipes in the user's data folder ($XDG_DATA_HOME, ~/.local/share)."""
    if RECIPES_DIR == _SOURCE_RECIPES:
        return RECIPES_DIR
    if os.environ.get("PUKE_RECIPES_HOME"):
        return Path(os.environ["PUKE_RECIPES_HOME"]).expanduser()
    data = Path(os.environ.get("XDG_DATA_HOME") or Path.home() / ".local" / "share")
    return data / "puke" / "recipes"


RECIPES_DIR = _recipes_dir()  # where the recipes are read from
WORK_DIR = _work_dir()  # where footage is downloaded, next to the example comps that read it
FOOTAGE_DIR = WORK_DIR / "footage"

FRONT_MATTER = ("title", "summary", "nodes", "footage")
SECTIONS = ("What it is", "The graph", "Step by step", "Common mistakes", "Checking it")
CHECK_COLUMNS = ["Node", "Frame", "Region", "Channel", "Stat", "Expect", "Why"]
STATS = ("min", "max", "mean", "noise", "grain_size")  # the last two from measure_grain


@dataclass
class Check:
    """One row of a recipe's "Checking it" table: a stat of a node's channel over a region."""

    node: str
    frame: float
    region: tuple[int, int, int, int]
    channel: str
    stat: str
    low: float  # the expected range; -inf or inf for one-sided checks
    high: float
    why: str
    expect: str  # as written

    def passes(self, value: float) -> bool:
        return self.low <= value <= self.high


@dataclass
class Footage:
    shot: str
    first: int
    last: int

    def files(self) -> list[Path]:
        return [FOOTAGE_DIR / self.shot / f"{self.shot}_{f:05d}.exr" for f in range(self.first, self.last + 1)]

    def present(self) -> bool:
        return all(p.is_file() for p in self.files())


@dataclass
class Recipe:
    name: str  # the folder's name
    folder: Path
    title: str
    summary: str
    nodes: list[str]
    footage: Footage
    text: str  # the whole recipe.md
    sections: list[str] = field(default_factory=list)
    checks: list[Check] = field(default_factory=list)

    @property
    def example(self) -> Path:
        """The example comp to open: the copy next to the footage, once
        get_footage() has made one, else the recipe book's own."""
        copy = WORK_DIR / self.name / "example.puke"
        return copy if copy.is_file() else self.folder / "example.puke"


def parse_expect(text: str) -> tuple[float, float]:
    """'≤ 0.01', '>= 0.9' or '0.1 to 0.2' as a range."""
    t = text.strip().replace("<=", "≤").replace(">=", "≥")
    m = re.fullmatch(r"([≤≥])\s*(-?[\d.]+)", t)
    if m:
        v = float(m[2])
        return (-math.inf, v) if m[1] == "≤" else (v, math.inf)
    m = re.fullmatch(r"(-?[\d.]+)\s+to\s+(-?[\d.]+)", t)
    if m:
        return float(m[1]), float(m[2])
    raise ValueError(f"expected '≤ x', '≥ x' or 'x to y', not {text!r}")


def parse_checks(section: str) -> list[Check]:
    rows = [line.strip() for line in section.splitlines() if line.strip().startswith("|")]
    if not rows:
        return []
    cells = [[c.strip() for c in r.strip("|").split("|")] for r in rows]
    if cells[0] != CHECK_COLUMNS:
        raise ValueError(f"the checks table's columns should be {' | '.join(CHECK_COLUMNS)}")
    checks = []
    for row in cells[2:]:  # after the header and its --- line
        if len(row) != len(CHECK_COLUMNS):
            raise ValueError(f"a check row needs {len(CHECK_COLUMNS)} cells: {' | '.join(row)}")
        node, frame, region, channel, stat, expect, why = row
        box = tuple(int(v) for v in region.split())
        if len(box) != 4:
            raise ValueError(f"a region is x0 y0 x1 y1, not {region!r}")
        if stat not in STATS:
            raise ValueError(f"a stat is one of {', '.join(STATS)}, not {stat!r}")
        low, high = parse_expect(expect)
        checks.append(Check(node, float(frame), box, channel, stat, low, high, why, expect))
    return checks


def load(folder: Path) -> Recipe:
    """Reads a recipe folder; ValueError says what's wrong with it."""
    path = folder / "recipe.md"
    text = path.read_text(encoding="utf-8")
    m = re.match(r"---\n(.*?)\n---\n", text, re.S)
    if not m:
        raise ValueError(f"{path}: should start with a front matter block between --- lines")
    meta = {}
    for line in m[1].splitlines():
        key, sep, value = line.partition(":")
        if not sep:
            raise ValueError(f"{path}: front matter lines are 'key: value', not {line!r}")
        meta[key.strip()] = value.strip()
    missing = [k for k in FRONT_MATTER if not meta.get(k)]
    if missing:
        raise ValueError(f"{path}: front matter needs {', '.join(missing)}")
    fm = re.fullmatch(r"(\S+)\s+(\d+)-(\d+)", meta["footage"])
    if not fm:
        raise ValueError(f"{path}: footage is 'shot first-last', not {meta['footage']!r}")

    parts = re.split(r"^## (.+)$", text, flags=re.M)  # [before, heading, body, heading, body...]
    sections = dict(zip(parts[1::2], parts[2::2]))
    missing = [s for s in SECTIONS if s not in sections]
    if missing:
        raise ValueError(f"{path}: missing sections: {', '.join(missing)}")
    try:
        checks = parse_checks(sections["Checking it"])
    except ValueError as e:
        raise ValueError(f"{path}: {e}") from None
    return Recipe(
        name=folder.name,
        folder=folder,
        title=meta["title"],
        summary=meta["summary"],
        nodes=[n.strip() for n in meta["nodes"].split(",") if n.strip()],
        footage=Footage(fm[1], int(fm[2]), int(fm[3])),
        text=text,
        sections=list(sections),
        checks=checks,
    )


def load_all(root: Path = RECIPES_DIR) -> list[Recipe]:
    """Every recipe, by name."""
    if not root.is_dir():
        return []
    return [load(d) for d in sorted(root.iterdir()) if (d / "recipe.md").is_file()]


# ---------------------------------------------------------------- footage

FOOTAGE_URL = "https://media.xiph.org/tearsofsteel/tearsofsteel-footage-exr/{shot}/linear_hd/{file}"


def footage_command(name: str = "") -> str:
    """How to download a recipe's footage, as a command to run."""
    if RECIPES_DIR == _SOURCE_RECIPES:
        return f"python3 {RECIPES_DIR / 'get_footage.py'} {name}".rstrip()
    return f"puke-get-footage {name}".rstrip()


def get_footage(names: list[str] | None = None, source: Path | None = None, log=print) -> None:
    """Downloads the recipes' footage (all of them, or those named) into
    FOOTAGE_DIR, skipping frames already there; `source` copies shot folders
    from a folder instead. Outside the source tree, the recipes' folders
    are copied next to it too (replacing earlier copies), so their example
    comps find it."""
    recipes = load_all()
    if names:
        unknown = set(names) - {r.name for r in recipes}
        if unknown:
            raise ValueError(f"no such recipe: {', '.join(sorted(unknown))}")
        recipes = [r for r in recipes if r.name in names]

    wanted = sorted({p for r in recipes for p in r.footage.files()})
    missing = [p for p in wanted if not p.is_file()]
    log(f"{len(wanted)} frames needed, {len(missing)} to get, into {FOOTAGE_DIR}")
    for i, path in enumerate(missing, 1):
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_name(path.name + ".part")
        if source:
            src = source / path.parent.name / path.name
            log(f"[{i}/{len(missing)}] copying {src}")
            shutil.copyfile(src, part)
        else:
            url = FOOTAGE_URL.format(shot=path.parent.name, file=path.name)
            log(f"[{i}/{len(missing)}] {url}")
            with urllib.request.urlopen(url) as response, open(part, "wb") as out:
                shutil.copyfileobj(response, out)
        part.replace(path)  # only whole frames get the real name

    if WORK_DIR != RECIPES_DIR:
        for r in recipes:
            shutil.copytree(r.folder, WORK_DIR / r.name, dirs_exist_ok=True,
                            ignore=shutil.ignore_patterns("__pycache__"))
        log(f"example comps: {WORK_DIR}/<recipe>/example.puke")


def footage_main(argv: list[str] | None = None) -> None:
    """puke-get-footage (and recipes/get_footage.py)."""
    ap = argparse.ArgumentParser(
        prog="puke-get-footage",
        description="Downloads the footage the recipe book's example comps use: frames of Tears of Steel, "
                    "(CC) Blender Foundation | mango.blender.org. Frames already there are skipped.")
    ap.add_argument("recipes", nargs="*", help="recipe names (default: all)")
    ap.add_argument("--from", dest="source", type=Path, help="a folder of shot folders (08_4a/...) to copy from")
    args = ap.parse_args(argv)
    try:
        get_footage(args.recipes, args.source)
    except ValueError as e:
        ap.error(str(e))
    except OSError as e:
        sys.exit(f"puke-get-footage: {e}")
