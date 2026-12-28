#!/usr/bin/env python3
"""Downloads the footage the recipes' example comps use.

The footage is frames of Tears of Steel, (CC) Blender Foundation |
mango.blender.org, under the Creative Commons Attribution 3.0 license,
from the copy at media.xiph.org: 1920x1012 linear EXRs, about 7 MB a frame.

    python3 recipes/get_footage.py                 # every recipe's footage
    python3 recipes/get_footage.py green-screen-key
    python3 recipes/get_footage.py --from ~/tears_of_steel   # copy shot folders you already have

In the source tree, it goes into recipes/footage/. Where puke is installed
(where this is puke-get-footage too), it goes into puke/recipes in your
data folder (~/.local/share), with copies of the example comps next to it.
Frames already there are skipped.
"""

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
# puke_recipes: in python/ in the source tree, lib/puke/python installed.
sys.path[:0] = [str(HERE.parent / "python"), str(HERE.parents[2] / "lib" / "puke" / "python")]
import puke_recipes  # noqa: E402

if __name__ == "__main__":
    puke_recipes.footage_main()
