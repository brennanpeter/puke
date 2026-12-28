#!/usr/bin/env python3
"""Downloads the footage the recipes' example comps use, into recipes/footage/.

The footage is frames of Tears of Steel, (CC) Blender Foundation |
mango.blender.org, under the Creative Commons Attribution 3.0 license,
from the copy at media.xiph.org: 1920x1012 linear EXRs, about 7 MB a frame.

    python3 recipes/get_footage.py                 # every recipe's footage
    python3 recipes/get_footage.py green-screen-key
    python3 recipes/get_footage.py --from ~/tears_of_steel   # copy shot folders you already have

Frames already in recipes/footage/ are skipped.
"""

from __future__ import annotations

import argparse
import shutil
import sys
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
# puke_recipes: in python/ in the source tree, lib/puke/python installed.
sys.path[:0] = [str(HERE.parent / "python"), str(HERE.parents[2] / "lib" / "puke" / "python")]
import puke_recipes  # noqa: E402

SOURCE = "https://media.xiph.org/tearsofsteel/tearsofsteel-footage-exr/{shot}/linear_hd/{file}"


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("recipes", nargs="*", help="recipe names (default: all)")
    ap.add_argument("--from", dest="source", type=Path, help="a folder of shot folders (08_4a/...) to copy from")
    args = ap.parse_args(argv)

    recipes = puke_recipes.load_all()
    if args.recipes:
        unknown = set(args.recipes) - {r.name for r in recipes}
        if unknown:
            ap.error(f"no such recipe: {', '.join(sorted(unknown))}")
        recipes = [r for r in recipes if r.name in args.recipes]

    wanted = sorted({p for r in recipes for p in r.footage.files()})
    missing = [p for p in wanted if not p.is_file()]
    print(f"{len(wanted)} frames needed, {len(missing)} to get")
    for i, path in enumerate(missing, 1):
        path.parent.mkdir(parents=True, exist_ok=True)
        part = path.with_name(path.name + ".part")
        if args.source:
            src = args.source / path.parent.name / path.name
            print(f"[{i}/{len(missing)}] copying {src}")
            shutil.copyfile(src, part)
        else:
            url = SOURCE.format(shot=path.parent.name, file=path.name)
            print(f"[{i}/{len(missing)}] {url}")
            with urllib.request.urlopen(url) as response, open(part, "wb") as out:
                shutil.copyfileobj(response, out)
        part.replace(path)  # only whole frames get the real name


if __name__ == "__main__":
    main()
