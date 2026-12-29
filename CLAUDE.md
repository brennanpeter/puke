# puke: notes for Claude

puke is an open source, node-based VFX compositor modeled on Nuke, in
C++20, for hobbyists, students and indie artists. It's a library at
heart (`puke_core`), with three front ends on the same API: the Qt GUI
(`puke_gui`), the command line (`puke_render`) and a Python module
(`import puke`). An MCP server (`python/puke_mcp.py`) lets AI assistants
build and inspect comps, on their own or live in puke_gui.

`README.md` says what it does and how to use it. `Roadmap.md` is the
to-do list: what's done, what's next (in order) and known gaps. Keep it
current as work lands.

## Working with Peter

- **Commits** are authored as `brennanpeter
  <22202322+brennanpeter@users.noreply.github.com>`, never his old alias
  pepperjack-afk. Check `git config user.name` and `user.email` before the
  first commit of a session.
- **One branch and one PR per piece of work**, always against `main`. No
  stacked PRs (PRs based on other PRs' branches): they merge into that
  branch instead of `main` unless retargeted first, which once left
  `main` missing seven PRs. He merges with GitHub's "Rebase and merge".
  If new work needs an unmerged PR, wait for it to merge, or add the
  work to that PR's branch. Never push to `main`; don't force-push a branch he may
  have pulled.
- **Before committing**, build and run the whole test suite, and commit
  only when it passes. Run the tests as their own step, not chained to
  `git commit` or `git push`.
- **Commit messages** say what changed and why, in plain words; PR
  descriptions say what it does, how it was tested, and anything he
  should know before merging.
- He prefers the simpler, more stable option. When something is his
  decision (a default, a name, behavior users will notice), ask, or
  mark it as his to decide.

## Building

On his laptop (Pop!_OS 22.04): Qt 6.2.4, OpenImageIO 2.2, and
OpenColorIO 2.1.3 built from source into `~/.local/ocio-2.1` (22.04's
own OCIO is 1.x). Build with the system Python, not Anaconda (Anaconda's
libraries clash with OpenImageIO's):

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1 -DPython_EXECUTABLE=/usr/bin/python3
cmake --build build
ctest --test-dir build --output-on-failure
```

After targets are renamed or added, delete `build/` and configure again.
The linker warns that libOpenColorIO.so.1 (from OpenImageIO) may
conflict with .so.2.1: expected, and harmless so far.

Keep the code building on all of these:

- **Qt 6.2**: no APIs added in 6.3 or later (for example
  `QMenu::addAction(text, shortcut, receiver, slot)`), and nothing
  deprecated in newer Qt (it warns there). Include every Qt header you
  use: 6.2 pulls in fewer through other headers (`QAction` bit us).
- **OpenImageIO 2.2** and **OpenColorIO 2.1**.
- **OpenCV 4.5** (core, imgproc, video), from `libopencv-video-dev`,
  which has no CMake package: CMakeLists.txt finds the files itself.
- **And the newer ones `packaging/deps.sh` builds for the AppImage and
  wheel**: OpenImageIO 3.2, OpenColorIO 2.5, OpenCV 4.14. Test both:
  configure a second build directory with
  `-DCMAKE_PREFIX_PATH=$PWD/build-deps/prefix`.
- **MCP Python SDK 1.x and 2.x** (`puke_mcp.py` imports either).
- OCIO built from source uses SSE math, which is off by about 3e-5, so
  color tests compare to 1e-4.

## Tests

`ctest` runs 19 suites: C++ ones (`tests/test_*.cpp`, using `CHECK` from
`tests/TestUtil.h`), golden images, the CLI, Python, the MCP server
through a real MCP client (`test_mcp.py`), the MCP server live in a
real offscreen puke_gui (`test_mcp_gui.py`), the recipe book
(`test_recipes.py`: each example comp measured against its recipe's
checks; skipped per recipe without its footage, from
`recipes/get_footage.py`), and installing (`test_install.py`: `cmake
--install` into a temporary folder, everything run from there).

- GUI tests run with `QT_QPA_PLATFORM=offscreen`; `overlay_gl` needs
  OpenGL, so it runs under `xvfb-run`.
- `mcp` and `mcp_gui` skip without the MCP SDK
  (`/usr/bin/python3 -m pip install --user mcp`); `overlay_gl` skips
  without xvfb.
- Golden images live in `tests/golden/`: `test_golden --update [NAME...]`
  re-renders them. Look at the new images before committing them.
- New behavior gets tests in the matching suite. A bug fix gets a test
  that fails without it. For anything with threads or object lifetimes
  (the viewer, sockets), also run the GUI suite under ASan/UBSan.

## Where things are

| Path | What's there |
| --- | --- |
| `include/puke/`, `src/` | the library: `core` (images, boxes, frame patterns), `graph` (nodes, params, curves), `engine` (tiled, cached rendering), `nodes`, `color` (OCIO, display conversion), `ofx` (OFX host), `project` (`.puke` files) |
| `gui/` | the Qt GUI. `Document` owns the graph and the undo stack; `AssistantServer` is what `puke_mcp.py --gui` talks to |
| `tools/puke_render.cpp` | the command line |
| `python/module.cpp` | the Python bindings |
| `python/puke_mcp.py` | the MCP server: tools on top of a backend (its own project, or puke_gui's) |
| `recipes/` | the recipe book (format in `recipes/README.md`, read by `python/puke_recipes.py`) |
| `packaging/`, `pyproject.toml`, `.github/workflows/release.yml` | installing and bundling: the desktop entry, the logo (`puke-logo.png`, Peter's) and the icons `make_icons.py` makes from it, the `puke-mcp` launcher, the AppImage (`appimage.sh`) and wheel (`wheel.sh`) scripts, the libraries built for them (`deps.sh`), pip's build and cibuildwheel's settings, and the release builds on GitHub (a `v*` tag makes a draft release) |
| `tests/` | tests, golden images, OFX test plugins |
| `third_party/openfx/` | OpenFX headers (their own license) |

## How the code works

- **Engine**: pull-based and region-driven, like OFX. A node gives its
  output's info (data window, channels) and computes regions on request;
  the engine renders 64-pixel tiles on a thread pool and caches them by
  a hash of everything upstream (`Engine::renderKey`).
- **Pixels** are float, in the working color space (scene-linear ACEScg
  with the built-in OCIO config). Read nodes convert into it; Write
  nodes out of it. Coordinates are pixels, y down.
- **Nodes** declare their parameters (`ParamSpec`, with a hint for each)
  and a one-line `description()`. Every parameter can be animated. A new
  node also needs registering, Python and project-file support where it
  applies, and a description.
- **The GUI** changes the project only through `Document`, so every edit
  is undoable. Edits from an assistant are undo steps named
  "Assistant: ...".
- **Project files** (`.puke`) are JSON, meant to diff well. Format
  changes must keep older files loading (files saved as "comp", the old
  name, still load).
- **The MCP server**: a new tool goes in `build_server()` and works
  through the backend, so it behaves the same headless and in the GUI.
  Expected failures raise `ValueError` or `puke.Error`, and the assistant
  sees the message. File paths are checked against `--root`.

## Writing style

Comments and docs in plain, direct English: say what something does and
why, briefly. Name things for what they are.
