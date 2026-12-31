# puke

puke is an open source, node-based VFX compositor modeled on Nuke, written
in C++20. It is a headless rendering library at heart. Three front ends sit
on top of the same public API: a desktop GUI, a command-line renderer and a
Python module.

It's early, but it already works end to end. You can read EXR sequences,
build a node graph, animate it, look at it through OpenColorIO, and render
Write nodes. That works from the GUI, from the command line and from
Python. See [Roadmap.md](Roadmap.md) for what's done and what's next.

## Features

- **Engine**: pull-based and region-driven, like OFX's regions of
  definition and interest. It renders in 64-pixel tiles on a thread pool,
  with a hash-keyed tile cache, so an edit only recomputes what's
  downstream of it, and the parts of a comp that don't change from frame
  to frame are rendered once. Images are float32 with any named channels, and keep
  EXR-style data and display windows.
- **Nodes**: Read, Write, Constant, Grade, Merge, Transform, CornerPin, STMap, LensDistortion, Crop,
  Reformat, Shuffle, Premult/Unpremult, Blur, ColorSpace, Roto, Keyer,
  Despill, Erode, LightWrap, AddGrain, Denoise, TimeOffset, FrameHold, FrameBlend, TimeBlur, Retime, Tracker,
  PlanarTracker, MotionVectors (optical flow), VectorWarp, VectorBlur, Camera, Card, Backdrop,
  HDRMerge, Stitch360.
- **3D from Blender**: track and solve the camera in Blender, export it
  with puke's script, and import it as a Camera keyed on every frame.
  Cards put images on flat planes in 3D, seen through it (signs, set
  extensions, skies). CG rendered in Blender with puke's set extension
  script brings its shadows and bounce onto the real set, as a pass
  that multiplies the plate.
- **HDRIs from a 360 camera**: HDRMerge merges bracketed exposures (best
  as camera raw DNGs, which Read decodes as linear light) and Stitch360
  turns an Insta360's dual fisheye image into an equirectangular
  panorama, with the camera's own lens calibration from its file, for
  lighting CG in Blender like the set it goes into.
- **OpenFX plugins**: filters, generators and transitions, with plugin
  overlays drawn in the viewer (with OpenGL, or the OFX 1.5 Draw suite)
  and plugins' own parameter controls in the properties panel. Plugins
  can read other frames (temporal clip access) and animated parameters
  at any time.
- **Color**: OpenColorIO 2. puke uses `$OCIO` when it's set, and
  otherwise a small built-in config. Read's "auto" color space goes by an
  EXR's chromaticities when it has them; float files that don't say are
  linear Rec.709 (Blender, Houdini and most footage), or whatever the
  project settings say (ACEScg for files from an ACES pipeline). The Read
  shows what auto chose. Write tags the EXRs it writes with their
  primaries, so they read back (here and elsewhere) in the right space.
- **Animation**: keyframes on every parameter (smooth, linear or
  constant, with optional key tangents), and a curve editor.
- **Projects**: text project files (`.puke`, JSON), meant to be easy to
  diff. They hold the frame range, fps and project format. Relative file
  paths are taken from the project file's folder.
- **GUI** (Qt 6):
  - Node graph, viewer, properties panel and timeline.
  - Undo and redo for every edit.
  - Number boxes in the properties changed by dragging up or down on
    them (Shift: finer, Ctrl: coarser), or by typing.
  - Copy and paste, and backdrops.
  - Roto shapes drawn and edited in the viewer.
  - CornerPin corners dragged in the viewer.
  - Transform moved, scaled and rotated in the viewer: drag inside the
    picture to move it, a corner to scale it, a side to stretch it, the
    ring to rotate it, or the pivot to move the pivot.
  - Tracking in the viewer: place a Tracker's points (up to four) and
    their pattern and search squares, or a PlanarTracker's four corners
    round a flat surface (with a matte of anything passing in front),
    then track forwards or backwards, with Stop;
    make a CornerPin that follows four tracks or the corners.
  - Colors picked from the viewer into a parameter (a pixel, or a box's
    average), such as the Keyer's screen color.
  - Proxy resolution.
  - Playback with a frame cache (up to a quarter of the computer's memory).
  - Rendering of Write nodes.
- **AI assistants**: an MCP server, so an assistant like Claude can build,
  look at and render comps with you, on its own or live in the GUI.
- **Recipe book** ([recipes/](recipes/README.md)): how to make effects,
  step by step with the reasons, common mistakes and numbers to check,
  each with an example comp. Assistants read the same recipes.
- **Tests**: unit, golden-image, CLI, Python, MCP, recipe and GUI tests, run with
  `ctest`.

## Building

You need CMake 3.20+, a C++20 compiler, and these libraries:

| Library | Needed for |
| --- | --- |
| OpenImageIO | everything (image files) |
| OpenColorIO 2.1+ | everything (color) |
| nlohmann/json 3.2+ | everything (project files) |
| OpenCV 4 (core, imgproc, video) | everything (optical flow: MotionVectors) |
| Qt 6.2+ (Widgets, OpenGL) and OpenGL | the GUI (optional) |
| pybind11 2.6+ and Python 3.8+ headers | the Python module (optional) |
| xvfb | the OpenGL overlay test (optional) |

On Ubuntu 24.04:

```sh
sudo apt install build-essential cmake ninja-build \
    libopenimageio-dev libopencolorio-dev nlohmann-json3-dev libopencv-video-dev \
    qt6-base-dev libgl-dev pybind11-dev python3-dev xvfb
```

Then:

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build
```

#### Ubuntu 22.04 (and Pop!_OS 22.04)

22.04's OpenColorIO is version 1, so build OCIO 2.1 into your home folder
first (nothing system-wide changes):

```sh
git clone --branch v2.1.3 --depth 1 https://github.com/AcademySoftwareFoundation/OpenColorIO.git
cmake -S OpenColorIO -B ocio-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX=$HOME/.local/ocio-2.1 -DOCIO_INSTALL_EXT_PACKAGES=MISSING \
    -DOCIO_BUILD_APPS=OFF -DOCIO_BUILD_PYTHON=OFF -DOCIO_BUILD_OPENFX=OFF \
    -DOCIO_BUILD_TESTS=OFF -DOCIO_BUILD_GPU_TESTS=OFF -DOCIO_BUILD_DOCS=OFF
cmake --build ocio-build && cmake --install ocio-build
```

Install the other packages above (without `libopencolorio-dev`), then add
`-DCMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1` when configuring puke.

If you use Anaconda or another Python distribution, build the Python
module for the system Python with `-DPython_EXECUTABLE=/usr/bin/python3`.
A module built for Anaconda's Python loads Anaconda's copies of system
libraries (Pango, for one), which clash with the ones OpenImageIO needs.

The GUI and the Python module are built when their libraries are found.
To skip them, pass `-DPUKE_GUI=OFF` or `-DPUKE_PYTHON=OFF`.

So far puke is built and tested on Linux: Ubuntu 24.04, and 22.04 with the notes above. The OFX test plugins are built
on Linux only.

### Installing

```sh
cmake --install build --prefix ~/.local
```

puts puke where your desktop and shell find it, without touching the
rest of the system (any prefix works; `/usr/local` needs `sudo`):

| Where | What |
| --- | --- |
| `bin/` | `puke_gui`, `puke_render`, and `puke-mcp` (the MCP server) |
| `lib/puke/python/` | the Python module, the MCP server and the recipe reader |
| `share/puke/recipes/` | the recipe book (`get_footage.py` there downloads its footage into `~/.local/share/puke/recipes`, with copies of the example comps) |
| `share/puke/blender/` | the Blender add-ons |
| `share/applications/`, `share/icons/` | puke_gui's menu entry and icon |

Keep the installed folders together: the Python files find each other
and the recipes by where they are. To `import puke` from your own
scripts, add `<prefix>/lib/puke/python` to `PYTHONPATH`. `puke-mcp` runs
with the Python puke was built for (set `PUKE_PYTHON` to use another of
the same version).

### Smaller bundles: the libraries built for puke

The AppImage and the wheel below carry the libraries puke links to.
A distribution's OpenImageIO and OpenCV bring along video codecs, GDAL,
MySQL and more that puke never uses, so build them first with only what
puke needs (OpenImageIO 3.2, OpenColorIO 2.5, OpenCV 4.14; a few
minutes on a fast machine, once):

```sh
packaging/deps.sh              # into build-deps/prefix
export CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$PWD/build-deps/prefix
```

Image formats kept: OpenEXR, TIFF, PNG, JPEG, DPX, Cineon, HDR, Targa
and the rest of OpenImageIO's built-in ones, and camera raw. With them
the AppImage is 43 MB instead of 117 and the wheel 17 MB instead of 113.

### An AppImage

```sh
packaging/appimage.sh          # on Ubuntu 22.04, first: export CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1
```

builds `build-appimage/puke-<version>-x86_64.AppImage`: puke_gui and
puke_render with the libraries they need (Qt, OpenImageIO, OpenColorIO,
OpenCV...), 43 MB with the libraries above, as one file to copy to another machine and
run, without installing anything:

```sh
./puke-0.1.0-x86_64.AppImage [shot.puke]           # puke_gui
./puke-0.1.0-x86_64.AppImage render shot.puke      # puke_render
```

It runs on Linux systems with a C library as new as the one it was
built on or newer, so build it on the oldest system it's for (22.04
covers 22.04 and later). It doesn't need libfuse2. It has no Python
module or MCP server (those are tied to a Python version: pip installs
them); the recipe book and Blender add-ons are in the source tree.

### With pip: the Python module, MCP server and recipe book

```sh
pip install .                  # on Ubuntu 22.04: CMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1 pip install .
```

builds and installs puke's Python side (`pyproject.toml`; it needs the
libraries above, but not Qt): `import puke`, `puke-mcp` (the MCP server,
with the MCP SDK it needs) and the recipe book, with `puke-get-footage`
to download its footage into `~/.local/share/puke/recipes`, next to
copies of the example comps that read it.

```sh
packaging/wheel.sh             # with CMAKE_ARGS as for the AppImage
```

builds a wheel with the libraries inside it, in `build-wheel/dist/`,
which pip installs on machines without them (as new as this one or
newer, for the same Python version):
`pip install puke_vfx-0.1.0-cp310-cp310-manylinux_2_35_x86_64.whl`.
It's 17 MB with the libraries built by `packaging/deps.sh` (113 MB
with Ubuntu's, over PyPI's 100 MB limit).

### Releases

`.github/workflows/release.yml` builds the downloads on GitHub: the
AppImage (on Ubuntu 22.04) and a wheel for each Python version from 3.10
to 3.14 (with cibuildwheel, settings in `pyproject.toml`, in a
manylinux_2_28 container, so they install on glibc 2.28 and newer:
Ubuntu 20.04, Debian 10, RHEL 8 and later). Each is tried before it's
kept: the AppImage renders a file; each wheel, installed, passes the MCP
client test.

To release: set the version in `CMakeLists.txt` (`project(puke VERSION
...)`), merge, then tag that commit and push the tag:

```sh
git tag v0.1.0 && git push origin v0.1.0
```

The workflow makes a draft release with the files attached, to check
and publish on GitHub's Releases page. "Run workflow" on the Actions tab
builds them without a release, to download from the run's page.

## Using it

### The GUI

```sh
build/puke_gui
```

| Key | Does |
| --- | --- |
| Tab | create a node (in the node graph) |
| 1 | view the selected node |
| F | fit the node graph, or the viewer |
| Home | the viewer at 100% |
| F2 | rename the selected node |
| S | project settings |
| Space | play / stop |
| Left / Right | previous / next frame (in the viewer, timeline, node graph and curve editor) |
| F7 | render Write nodes |
| Ctrl+Z / Ctrl+Shift+Z | undo / redo |
| Ctrl+D | duplicate |

Change them in **Edit > Keyboard Shortcuts** (search for an action, click
the shortcut box and press the new key), and give keys to actions that
have none, such as creating a Grade from the Nodes menu. A key two actions
share in the same place is shown in orange, as pressing it does neither.
They're kept per user, in `~/.config/puke/puke.conf`.

Images come in through Read nodes. The easiest way is to drag image files
from your file manager onto the node graph. You get one Read per sequence
(dropping any frame of `shot.1001.exr`, `shot.1002.exr`, … brings in
`shot.####.exr` with its frame range), and one per other image. Or create a
Read with Tab and pick a file with the **…** button next to its file,
which finds the sequence in the same way. Numbered files far apart (icon
sizes such as `16.png`, `32.png`, `64.png`) stay single images: a sequence
needs at least half its frames there. Typing a path with a frame token
(`####`, `%04d` or `@@@`) fills in the range from the files on disk.

When a file a Read uses changes on disk (a frame re-rendered in Blender, a
plate replaced, missing frames written), the viewer shows it again by
itself, once the file has stopped changing. Only the frames whose files
changed are rendered again. If one doesn't show (a network drive may not
say a file changed), press **Reload** by the Read's file, or use **File >
Reload All Reads**.

Cameras come from Blender. Solve the shot's camera there (or animate
one), then export it with
[`tools/blender/puke_export_camera.py`](tools/blender/puke_export_camera.py):
open it in Blender's Text Editor and press Run Script (or install it as an
add-on), and use **File > Export > puke Camera (.json)**. In puke,
**File > Import Camera...** makes a Camera node keyed on every frame. Plug
it into a Card's camera input, the image into the Card's other input, and
merge the Card over the plate. Positions and rotations are Blender's (Z
up, degrees), so a plane placed in Blender gives the Card its values: its
Location, its Rotation, and twice its X scale as the width. Set the
project's format to the shot's resolution, since the camera sees the
project's frame.

CG goes the other way: render it in Blender and comp it in puke.
[`tools/blender/puke_set_extension.py`](tools/blender/puke_set_extension.py)
(Render Properties > puke Set Extension) makes rough geometry of the
filmed set into shadow catchers showing the plate, and sets the render up
for puke: multilayer EXRs with the CG and a light ratio, its shadows and
bounce on the set, to multiply the plate by. Its De-light Set gives the
set its own colour (the plate divided by the set's light, rendered in
Blender), so CG reflecting the set or lit by its bounce doesn't see the
set's light twice. puke reads Blender's
multilayer EXRs (and Blender 5's multi-part ones) with the Combined pass
as R, G, B and A and the other passes by name. A Vector pass works as
motion vectors wherever MotionVectors' do, so VectorBlur can blur CG with
its exact motion. The "Set extension with Blender" recipe goes through it.

### The command line

```sh
# Render a project's Write nodes over its frame range, or part of it:
build/puke_render shot.puke
build/puke_render shot.puke --frames 1001-1100 --write Write1

# Convert an image or sequence (#### is the frame number):
build/puke_render plates/shot.####.exr out/shot.####.exr --frames 1001-1100 --compression zip
```

`--threads N` limits the threads used (the default, 0, uses every core).

Ctrl+C stops a render within a moment: the frame it's on isn't written,
the files already written stay, and it exits with status 130. A second
Ctrl+C stops it at once.

### Python

The module is built into `build/python` (installed, into
`<prefix>/lib/puke/python`):

```sh
PYTHONPATH=build/python python3
```

```python
import puke

g = puke.Graph()
read = g.create("Read", file="plates/shot.####.exr")
grade = g.create("Grade", multiply=(1.2, 1.1, 1.0, 1.0))
write = g.create("Write", file="out/shot.####.exr")
g.connect(read, grade)
g.connect(grade, write)
g.save("shot.puke")

engine = puke.Engine()
for frame in range(1001, 1011):
    write.execute(engine, frame)
```

Ctrl+C stops `engine.render()`, `Write.execute()` and `Node.track()`
part way and raises `KeyboardInterrupt`, writing nothing for the frame
it was on.

### With an AI assistant (MCP)

`python/puke_mcp.py` is an [MCP](https://modelcontextprotocol.io) server:
it lets an AI assistant such as Claude build and inspect comps with you.
The assistant can see what node types there are and what their
parameters do. It can create and connect nodes, set values and keys,
look at rendered previews (as puke's viewer shows them) and exact pixel
statistics, undo, save `.puke` projects you open in the GUI, and render
Write nodes. It reads puke's [recipe book](recipes/README.md), so it
builds effects the tested way and checks the result against the
recipe's numbers.

It needs the MCP Python SDK (`pip install mcp`; versions 1.x and 2.x both
work; installing puke with pip brings it). Then, for Claude Code, with
puke installed (by CMake or pip):

```sh
claude mcp add puke -- puke-mcp --root ~/shots
```

or from the source tree, `python3 /path/to/puke/python/puke_mcp.py`
in place of `puke-mcp`.

`--root` is a folder the assistant may use (repeat it for more; the
default is the folder it starts in). It can't read or write files
outside them. `--project shot.puke` opens a project to start from. If the
script isn't next to puke's `build` folder, set `PYTHONPATH` to
`build/python`.

**Working together in the GUI.** Add `--gui` and the assistant works on
the project open in puke_gui instead of one of its own:

```sh
claude mcp add puke -- puke-mcp --gui --root ~/shots
```

Then turn on **Assistant > Listen for AI assistants** in puke_gui (or
start it with `puke_gui --listen`). You'll see the assistant's nodes
appear in the node graph as it works, and the status bar shows when it's
connected. Each of its edits is one undo step named "Assistant: ...",
which you can undo like your own. Its undo only undoes its own edits.
It can put a node in your viewer, and its previews use your viewer's
frame and display settings. It won't throw away unsaved changes without
being told to, so it should ask you first. puke_gui listens on a socket
only your user account can open, and only while the menu item is on.

### OpenFX plugins

puke loads OFX plugins from the directories in `$OFX_PLUGIN_PATH` and from
`/usr/OFX/Plugins`. Their node types are named `ofx:<plugin identifier>`.

## Layout

| Path | What's there |
| --- | --- |
| `include/puke/`, `src/` | the library: core types, graph, engine, nodes, color, OFX host, projects |
| `gui/` | the Qt GUI (`AssistantServer` is what the MCP server talks to) |
| `tools/puke_render.cpp` | the command-line renderer |
| `tools/blender/` | Blender scripts: exporting cameras for puke, and setting up CG renders for a puke comp |
| `python/module.cpp` | the Python bindings |
| `python/puke_mcp.py` | the MCP server for AI assistants |
| `recipes/` | the recipe book and its example comps (`python/puke_recipes.py` reads it) |
| `.github/workflows/` | the release builds |
| `packaging/` | what installing needs besides the build (the desktop entry, the logo and the icons made from it by `make_icons.py`, and `puke-mcp`), and the scripts that build the AppImage, the wheel and their libraries |
| `tests/` | tests, golden images and OFX test plugins |
| `third_party/openfx/` | the OpenFX headers |

## License

puke is released under the [MIT License](LICENSE). The OpenFX headers in
`third_party/openfx/` keep their own license
([third_party/openfx/LICENSE.txt](third_party/openfx/LICENSE.txt)).
