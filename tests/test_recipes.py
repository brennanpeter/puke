"""Checks the recipe book: every recipe reads, names real node types, and its
example comp loads and measures as its "Checking it" table says.

The measuring needs the recipe's footage (recipes/get_footage.py); without
it that recipe's checks are skipped, and said so.

Run with PYTHONPATH=<build>/python.
"""

import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))

import puke  # noqa: E402
import puke_recipes  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print(f"FAIL: {what}")


def check_recipe(recipe, types, engine):
    check(recipe.example.is_file(), f"{recipe.name}: has example.puke")
    if not recipe.example.is_file():
        return
    graph = puke.Graph.load(str(recipe.example))
    nodes = {n.name: n for n in graph.nodes}
    in_comp = {n.type for n in graph.nodes}
    for t in recipe.nodes:
        check(t in types, f"{recipe.name}: {t} is a node type")
        check(t in in_comp, f"{recipe.name}: the example uses {t}")
    reads = [n for n in graph.nodes if n.type == "Read"]
    check(reads, f"{recipe.name}: the example reads its footage")
    for r in reads:
        # The shot's footage, or a file of the recipe's own (a render made by a
        # script in its folder), both by relative paths.
        f = str(r["file"])
        own = "/" not in f and (recipe.example.parent / f).is_file()
        check(f.startswith(f"../footage/{recipe.footage.shot}/") or own,
              f"{recipe.name}: {r.name} reads the recipe's footage, or a file in its folder, by a relative path")
    check(recipe.checks, f"{recipe.name}: has checks")
    for c in recipe.checks:
        check(c.node in nodes, f"{recipe.name}: checked node {c.node} is in the example")

    if not recipe.footage.present():
        print(f"SKIP: {recipe.name}'s checks: no footage (python3 recipes/get_footage.py {recipe.name})")
        return
    for c in recipe.checks:
        if c.node not in nodes:
            continue
        image = engine.render(nodes[c.node], region=puke.Box(*c.region), frame=c.frame)
        if c.stat in ("noise", "grain_size"):
            grain = puke.measure_grain(image).get(c.channel, {})
            value = grain.get("size" if c.stat == "grain_size" else "noise")
        else:
            value = image.stats().get(c.channel, {}).get(c.stat)
        check(value is not None and c.passes(value),
              f"{recipe.name}: {c.node} {c.channel} {c.stat} at frame {c.frame:g} is {value}, expected {c.expect}"
              f" ({c.why})")


def test_parsing():
    check(puke_recipes.parse_expect("≤ 0.01") == (float("-inf"), 0.01), "≤")
    check(puke_recipes.parse_expect(">= 2") == (2, float("inf")), ">=")
    check(puke_recipes.parse_expect("0.1 to 0.2") == (0.1, 0.2), "a range")
    try:
        puke_recipes.parse_expect("about 3")
        check(False, "a bad expectation is refused")
    except ValueError:
        pass
    table = """
| Node | Frame | Region | Channel | Stat | Expect | Why |
| --- | --- | --- | --- | --- | --- | --- |
| Key | 200 | 0 0 10 10 | A | median | ≤ 1 | no such stat |
"""
    try:
        puke_recipes.parse_checks(table)
        check(False, "an unknown stat is refused")
    except ValueError as e:
        check("median" in str(e), f"the error names the stat: {e}")


def main():
    test_parsing()
    recipes = puke_recipes.load_all()
    # In the source tree, footage goes into the recipe book itself.
    check(puke_recipes.WORK_DIR == puke_recipes.RECIPES_DIR, f"footage goes into {puke_recipes.RECIPES_DIR}")
    check(recipes, "there are recipes")
    types = set(puke.node_types())
    engine = puke.Engine()
    for recipe in recipes:
        check_recipe(recipe, types, engine)
    if failures:
        print(f"{failures} failure(s)")
        sys.exit(1)
    print(f"all recipe tests passed ({len(recipes)} recipes)")


if __name__ == "__main__":
    main()
