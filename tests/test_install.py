"""Installs puke into a temporary folder and runs what's installed, from
there: the programs, the Python module, the MCP server and the recipe book.

    python3 tests/test_install.py CMAKE BUILD_DIR
"""

import os
import subprocess
import sys
import tempfile
from pathlib import Path

failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print(f"FAIL: {what}")


def run(args, **kw):
    return subprocess.run([str(a) for a in args], capture_output=True, text=True, **kw)


def main():
    cmake, build = sys.argv[1], Path(sys.argv[2]).resolve()
    with tempfile.TemporaryDirectory() as tmp:
        prefix = Path(tmp) / "puke"
        r = run([cmake, "--install", build, "--prefix", prefix])
        check(r.returncode == 0, f"cmake --install: {r.stderr}")
        version = (build / "CMakeCache.txt").read_text().split("CMAKE_PROJECT_VERSION:STATIC=")[1].split()[0]

        # The files, where they belong; no footage or Python caches.
        for f in ["bin/puke_render", "bin/puke-mcp", "lib/puke/python/puke_mcp.py", "lib/puke/python/puke_recipes.py",
                  "share/puke/recipes/README.md", "share/puke/recipes/get_footage.py",
                  "share/puke/recipes/green-screen-key/example.puke", "share/puke/blender/puke_set_extension.py",
                  "share/puke/blender/puke_export_camera.py", "share/doc/puke/LICENSE"]:
            check((prefix / f).is_file(), f"installed {f}")
        check(not (prefix / "share/puke/recipes/footage").exists(), "no footage installed")
        check(not list(prefix.rglob("__pycache__")), "no __pycache__ installed")
        check(len(list((prefix / "lib/puke/python").glob("puke*.so"))) == 1, "the Python module is installed")

        # Everything runs from a folder of its own, away from the build.
        work = Path(tmp) / "work"
        work.mkdir()
        env = dict(os.environ, PYTHONPATH=str(prefix / "lib/puke/python"))
        r = run([prefix / "bin/puke_render", "--version"])
        check(r.returncode == 0 and r.stdout.strip() == f"puke_render {version}", f"puke_render --version: {r.stdout}")
        if (build / "puke_gui").exists():
            check((prefix / "bin/puke_gui").is_file(), "puke_gui is installed")
            check((prefix / "share/applications/puke.desktop").is_file(), "its desktop entry")
            check(all((prefix / f"share/icons/hicolor/{s}x{s}/apps/puke.png").is_file() for s in (16, 32, 48, 256, 512)), "its icons")
            r = run([prefix / "bin/puke_gui", "--version"])
            check(r.returncode == 0 and r.stdout.strip() == f"puke_gui {version}", f"puke_gui --version: {r.stdout}")

        # The installed module (not the build's) makes a project, which the
        # installed puke_render renders; the recipe book is found installed.
        script = f"""
import puke, puke_recipes
assert puke.__file__.startswith({str(prefix)!r}), puke.__file__
assert puke.__version__ == {version!r}
g = puke.Graph()
c = g.create("Constant", "C", color=[0.25, 0.5, 0.75, 1])
w = g.create("Write", "W", file="out.exr")
g.connect(c, w, 0)
g.save("shot.puke")
assert puke_recipes.RECIPES_DIR == puke_recipes.Path({str(prefix / "share/puke/recipes")!r}), puke_recipes.RECIPES_DIR
assert len(puke_recipes.load_all()) >= 10
print("ok")
"""
        r = run([sys.executable, "-c", script], cwd=work, env=env)
        check(r.stdout.strip() == "ok", f"the installed Python module and recipes: {r.stdout}{r.stderr}")
        r = run([prefix / "bin/puke_render", "shot.puke"], cwd=work)
        check(r.returncode == 0 and (work / "out.exr").is_file(), f"puke_render on a project: {r.stderr}")

        # get_footage.py finds the recipe reader installed, and puts footage
        # in the user's data folder (the installed recipe book may not be
        # writable), with a copy of the example comp that reads it. Copied
        # from the source tree's footage, where it's downloaded.
        r = run([sys.executable, prefix / "share/puke/recipes/get_footage.py", "--help"], cwd=work)
        check(r.returncode == 0 and "footage" in r.stdout, f"get_footage.py --help: {r.stderr}")
        footage = Path(__file__).resolve().parent.parent / "recipes" / "footage"
        if (footage / "08_4a" / "08_4a_00223.exr").is_file():
            data = Path(tmp) / "data"
            r = run([sys.executable, prefix / "share/puke/recipes/get_footage.py", "green-screen-key", "--from", footage],
                    cwd=work, env=dict(env, XDG_DATA_HOME=str(data)))
            home = data / "puke" / "recipes"
            check(r.returncode == 0 and (home / "footage/08_4a/08_4a_00200.exr").is_file(), f"footage copied: {r.stderr}")
            check((home / "green-screen-key/example.puke").is_file(), "the example comp copied next to it")
            script = f"""
import puke, puke_recipes
r = [r for r in puke_recipes.load_all() if r.name == "green-screen-key"][0]
assert r.footage.present() and r.example == puke_recipes.Path({str(home / "green-screen-key/example.puke")!r}), r.example
g = puke.Graph.load(str(r.example))
img = puke.Engine().render(g["Plate"], frame=200, region=puke.Box(100, 100, 101, 101))
assert img.pixel(100, 100)[1] > 0.1
print("ok")
"""
            r = run([sys.executable, "-c", script], cwd=work, env=dict(env, XDG_DATA_HOME=str(data)))
            check(r.stdout.strip() == "ok", f"the copied example comp reads the footage: {r.stdout}{r.stderr}")
        else:
            print("skipped the footage: none downloaded (recipes/get_footage.py green-screen-key)")

        # The MCP server starts and answers (needs the MCP SDK).
        try:
            import mcp  # noqa: F401
        except ImportError:
            print("skipped the MCP server: no MCP SDK")
        else:
            r = run([prefix / "bin/puke-mcp", "--help"], cwd=work, env={k: v for k, v in env.items() if k != "PYTHONPATH"})
            check(r.returncode == 0 and "--gui" in r.stdout, f"puke-mcp --help: {r.stdout}{r.stderr}")

    if failures:
        print(f"{failures} failure(s)")
        sys.exit(1)
    print("all install tests passed")


if __name__ == "__main__":
    main()
