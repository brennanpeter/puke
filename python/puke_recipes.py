"""puke's recipe book: how to make effects, read by artists and assistants alike.

Each recipe is a folder in recipes/ with:

- recipe.md: the recipe, in Markdown, starting with a front matter block
  (title, summary, nodes, footage), then fixed sections (SECTIONS). The
  "Checking it" section has a table of numbers to measure, which the
  tests check against the example comp.
- example.puke: a working comp on the recipe's footage.

The footage is frames of Tears of Steel (CC-BY, Blender Foundation),
downloaded into recipes/footage/ by recipes/get_footage.py.
"""

from __future__ import annotations

import math
import re
from dataclasses import dataclass, field
from pathlib import Path

def _recipes_dir() -> Path:
    """recipes/ in the source tree, or share/puke/recipes where puke is
    installed (this file in <prefix>/lib/puke/python)."""
    here = Path(__file__).resolve().parent
    for candidate in (here.parent / "recipes", here.parents[2] / "share" / "puke" / "recipes"):
        if candidate.is_dir():
            return candidate
    return here.parent / "recipes"


RECIPES_DIR = _recipes_dir()
FOOTAGE_DIR = RECIPES_DIR / "footage"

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
        return self.folder / "example.puke"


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
