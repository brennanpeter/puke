# puke roadmap

puke is an open source, node-based VFX compositor modeled on Nuke. It is
being built as a headless C++ library first; a GUI comes later and sits on
top of the same public API as every other front end.

Guiding preference: when there's a choice, pick the simpler, more stable
option, and keep it behind an interface so it can be swapped later.

## Architecture

Layers, from the bottom up:

1. **Core types**: image buffers (float32, named channels), regions, frame
   and time (a double), formats with EXR-style data and display windows.
2. **Graph**: nodes, typed parameters, connections, and later animation
   curves and save/load. Holds no pixels.
3. **Evaluation engine**: turns "render this region at this frame" into
   work. Pull-based and region-driven; handles tiling, threading, caching.
4. **Services**: image I/O (OpenImageIO / OpenEXR), color (OpenColorIO),
   plugin hosting (OpenFX plus a native node API).
5. **Front ends**: command-line renderer, Python bindings, GUI. All use
   only the public API.

Key decisions:

- Pull-based, region-driven rendering, modeled on OFX's region of
  definition and region of interest.
- Nodes only compute a region they're given; they never manage threads.
- Hash-based caching, so an edit only recomputes what's downstream of it.
- Arbitrary named channels (depth, motion vectors, AOVs), float32 for
  processing, half or 8/16-bit only at file boundaries.
- CPU first, with pixel math kept behind a small interface so a GPU
  backend can be added later.
- Text project files, versioned and diff-friendly.
- Golden-image tests from the start, so the engine can be refactored safely.

## Done

- [x] **Core types**: `Box`, `Image`, `ImageInfo`, frame patterns
  (`####`, `%04d`, `@@@`).
- [x] **Read and Write nodes** (OpenImageIO): overscan, out-of-range frame
  modes, float/half/uint8/uint16 output, compression, atomic writes
  via `.partial` files; PNG and JPEG (no data windows) get the display
  window, overscan cropped.
- [x] **Evaluation engine**: plan, info, region and compute passes; shared
  inputs computed once; images freed as soon as they're no longer needed.
- [x] **Grade, Merge, Transform nodes**, with golden-image tests.
- [x] **Command-line renderer** (`puke_render`): runs a project's Write
  nodes over a frame range, or converts one input to one output.
- [x] **Tiles and threading**: 64×64 tiles on a fixed grid, built-in thread
  pool, `--threads` flag; output identical for any thread count or tile
  size.
- [x] **Tile cache**: memory-bounded LRU keyed on node hash and tile; off by
  default; Read invalidates on file changes. Nodes whose output doesn't
  change with the frame by itself (every built-in node; not OFX plugins)
  leave the frame out of their key, so the still parts of a comp are
  rendered once, not on every frame.
- [x] **Python bindings** (pybind11, `import puke`): graphs, nodes and
  parameters, rendering, Write execution, tile cache; images readable from
  numpy without copying. Optional in the build. Node types are created by
  name through a registry that project files will reuse.
- [x] **Project files** (`.puke`, JSON): versioned, diff-friendly, strict
  loading with errors that name the file and node; atomic saves. Saved and
  loaded from C++, Python and `puke_render`.
- [x] **Color management** (OpenColorIO 2.1+): one linear working space
  (the config's `scene_linear` role); Read and Write convert in and out
  (`colorspace`, default `auto`: float files linear, by their
  chromaticities or the project's float color space; integer files sRGB);
  ColorSpace node. Config from `$OCIO`, or puke's small built-in ACES config
  with ACES studio-config names.
- [x] **OpenFX plugin hosting** (OFX 1.4, Linux): plugins from
  `$OFX_PLUGIN_PATH` and `/usr/OFX/Plugins` become `ofx:<id>` node types;
  Filter and General contexts, float RGBA/Alpha, tiles, declared thread
  safety, all common parameter types. Tested with puke's own test plugins
  and the official OpenFX examples.
- [x] **Render snapshots**: renders work from a frozen copy of the graph
  (copy-on-write parameters, shared node ownership), so it can be edited
  while renders run. Python releases the GIL during renders.
- [x] **GUI, first milestone** (`puke_gui`, Qt 6 Widgets): node graph editor
  (Tab to create, drag to connect, positions saved in projects), properties
  panel built from each node type's parameter descriptions (OFX included),
  viewer on its own render thread with the tile cache, OCIO display/view,
  exposure, channels, pan/zoom and a pixel readout; open/save projects.
- [x] **GUI, second milestone**: undo/redo for every edit; rename, cut/copy/
  paste/duplicate (the clipboard holds project text), Backdrop nodes;
  project frame range and fps (saved in projects, used by `puke_render`);
  a timeline with playback that never skips frames, backed by a cache of
  the frames the viewer has shown; rendering Write nodes in the background
  with progress, a log and cancel, while editing goes on; the viewer
  renders only what's on screen.
- [x] **Project format**: a project width and height (saved in project
  settings, set in Edit > Project Settings with common presets), carried
  to every node in the render context and part of the cache key.
  Constant, the first generator, makes it (or a size of its own).
- [x] **More nodes**: Crop, Reformat (Nuke's resize modes, sharing
  Transform's filters), Shuffle (with an optional second input),
  Premult/Unpremult and Blur (gaussian or box, separable). Nodes can read
  their inputs' infos while rendering (Node::inputInfo()).
- [x] **OFX generators**: the Generator context (preferred over General
  when a plugin offers both); plugins with no input connected get the
  project format as their frame and default region of definition.
- [x] **Roto**: one shape per node (closed Bezier curves, stored as SVG
  path data), feather, opacity, invert, alpha or color output over an
  optional bg. Drawn and edited in the viewer: points, handles,
  smooth/corner, several shapes per node.
- [x] **Keyframe animation** for every parameter: curves (smooth, linear,
  constant) evaluated per frame by the engine, so nodes need no changes;
  shapes animate point by point. Key buttons in the properties panel,
  editing an animated value keys it, keys marked on the timeline. Saved
  in projects; Python set_key/keys/value_at.
- [x] **Curve editor**: a tab beside the node graph; select, move and add
  keys, drag tangent handles (keys can have their own slopes), set
  interpolation.
- [x] **Proxy resolution**: RenderContext::scale; every node scales the
  distances it reads (Read area-averages its file down), OFX plugins get
  the render scale with canonical/pixel conversions; the viewer's proxy
  menu (full, 1/2, 1/4, 1/8) draws the smaller picture at full size.
- [x] **OFX overlays** (OFX 1.4 overlay interacts): the selected node's
  plugin draws over the viewer with OpenGL (offscreen, composited; skipped
  where no OpenGL context can be made) and gets pen and key events first;
  values it sets are undoable edits.
- [x] **Other frames**: a node can read its inputs at other frames than
  the one rendering (`Node::inputFrames`, `Node::inputAt`), each rendered
  by the engine just before the node computes, and its own parameters at
  any frame (`Node::paramAt`); its computeInfo sees the inputs' infos at
  those frames (`Node::inputInfoAt`). Cache keys cover the inputs at those
  frames. OFX plugins get it as temporal clip access
  (kOfxImageEffectActionGetFramesNeeded, clipGetImage at any time asked
  for), with paramGetValueAtTime at any time and the project's frame
  range as their clips'.
- [x] **Time nodes**: TimeOffset (shows its input `offset` frames later),
  FrameHold (one frame on every frame; puke_gui starts it on the current
  frame) and FrameBlend (averages frames f - before to f + after).
- [x] **Motion blur (TimeBlur)**: averages its input at `samples` times
  across the shutter (`shutter` frames long, centred on the frame,
  starting or ending at it), so anything animated upstream smears along
  its motion. A Read between frames gives the nearest one, so a plate
  holds still. In one render, frames where an input has the same cache key
  are rendered once (a plate's samples that fall on one file).
- [x] **Retime**: a speed from the project's first frame (animated speeds
  add up as they change, negative plays backwards) or a keyed frame to
  show; between the input's frames, the nearest one, the two either
  side blended by how close each is, or blended following their motion
  (with motion vectors).
- [x] **OFX 1.5 Draw suite**: overlays a plugin gives as OverlayInteractV2
  draw with the Draw suite (lines, shapes, text) onto a QPainter, so they
  show without OpenGL; puke prefers them to a plugin's OpenGL overlay.
  The OpenFX headers are release 1.5.1; the host still reports API 1.4,
  as it doesn't host the rest of 1.5 (colour management, GPU rendering).
- [x] **Project-relative paths**: relative Read and Write files are taken
  from the project file's folder (`ProjectSettings::folder`, set when a
  project is loaded or saved, not stored in it), so a shot folder can be
  moved or rendered from anywhere. Without a project file, the working
  directory.
- [x] **MCP server** (`python/puke_mcp.py`) for AI assistants, on the
  Python module: node types with descriptions and parameter hints, graph
  edits with undo, previews through the viewer's display transform
  (`toDisplay8`, shared with the GUI), pixel statistics, projects and
  Write renders; file access limited to chosen folders.
- [x] **MCP in the GUI** (`puke_mcp.py --gui`): puke_gui's AssistantServer
  takes the MCP server's edits over a local socket (only while Assistant >
  Listen is on), each through Document as one "Assistant: ..." undo step;
  the assistant can only undo its own steps, can show nodes in the viewer,
  previews with the viewer's frame and display settings, and needs leave
  to discard unsaved changes.
- [x] **GUI, fourth milestone**
  - **OFX 1.5 Draw suite** (see above).
  - The viewer caches the range's frames ahead in the background,
    and an edit drops only the cached frames it changes (each is kept with
    the engine's render key, `Engine::renderKey`). It keeps only their
    pictures (the working-space pixels, three times the size, come from
    rendering a frame again once you stop on it), up to a quarter of the
    computer's memory: a 1280x1080 shot of 189 frames fits whole, where
    before about 47 frames did.
  - **Transform in the viewer** (`TransformTool`), as a paint program's
    free transform: the input's frame drawn where the transform puts it;
    drag inside to move, a corner to scale evenly about the pivot, a side
    to stretch, a ring round the pivot to rotate, the pivot to move it
    (translate makes up the difference, so the picture stays put). Each
    drag is one undo step, keyed when animated.
  - **OFX parameter interacts** (`ParamInteract`): a plugin's own
    control for a parameter, in the properties panel instead of the usual
    one. Drawn offscreen with OpenGL at the plugin's preferred size; pen,
    key and focus events; values it sets are undoable edits, a drag's one
    step.
  - **cancelling mid-frame**. `RenderContext::cancel` stops a render
    before its next node or tile (`puke::Cancelled`), and backs OFX's
    `abort()` so plugins can stop sooner. The render dialog's Cancel stops
    the frame it's on and writes nothing for it; a screen render cancels
    the viewer's caching ahead instead of waiting behind it.
- [x] **Keying and color**
  Found by testing the MCP server on Tears of Steel shot 08_4a, a green
  screen plate.
  - **Keyer** and **Despill** nodes. Keyer: a color difference
    matte against a screen color, the other two channels as a weighted
    average or their max, gain, black and white clip, softness, and
    premultiplied, unpremultiplied or matte output. Despill: green or
    blue limited to the average or max of the other two, with the spill
    removed available as a matte. A key that took 9 nodes takes 2.
  - **picking a color from the viewer** into a Color parameter (the
    Keyer's screen_color, a Grade's whitepoint): the Pick button by the
    parameter, then click a pixel or drag a box for its average. Picks the
    working-space values (before the display transform and exposure); the
    parameter keeps its alpha. Each pick is an undo step.
  - **Read's "auto" colorspace**. Float files go by their EXR
    chromaticities (linear Rec.709, ACEScg or ACES2065-1); without them, the
    project's float color space (Project Settings, `float_colorspace`),
    linear Rec.709 by default, as Peter decided. The Read shows what auto
    chose and why. Write's auto writes float files in the same space, so
    files round-trip.
  - **color tags in EXRs**. Write tags the EXRs it writes with their
    color space's chromaticities (linear spaces only), so other software and
    Read's auto read them in the right space. Read also knows Linear P3-D65
    and Linear Rec.2020, when the OCIO config has them. The MCP server's
    `image_info` says what a Read's auto chose.
- [x] **Tracking**
  - **Tracker** node (one point, translation; up to four since Tracker v2). `trackFrames()`
    follows a pattern from the first frame by zero-mean normalized
    cross-correlation of brightness, to a fraction of a pixel, and stops
    where the match falls below `min_score`; the node keys `track` and can
    stabilize its input or match-move it relative to a reference frame.
    Python (`Node.track`) and the MCP server's `track` tool run it.
  - Tracking in puke_gui. The selected Tracker's track and its
    pattern and search squares are drawn in the viewer, to drag and resize;
    the viewer's Track buttons track forwards or backwards on a thread of
    their own, with Stop, keying the result as one undo step. A new Tracker
    starts on the current frame, at the middle of its input.

## Next

Where puke is going: a compositor that junior artists can take hard shots
on with, and learn new kinds of effects in, with an assistant that knows
compositing working beside them (the MCP server, live in puke_gui).

In planned order (Peter's, as of 31 December 2026). Items further down
are less settled. What's been built so far is under "Done, by theme".

### 1. Workflow and GUI
- Done: **Left and Right step frames** in the node graph and curve
  editor too, not only with the viewer or timeline focused (the
  properties keep their arrow keys, for fields and sliders).
- Done: **number boxes changed by dragging** up or down on them in the
  properties (one step of their arrows every 4 pixels; Shift finer, Ctrl
  coarser), for the x/y pairs, colors and whole numbers that have no
  slider.
- Done: **Reload** for Reads, for when watching files misses a change
  (network drives; a copy that keeps the old file's size and time; more
  than 4000 files watched): a Reload button by a Read's file, and File >
  Reload All Reads. A reloaded Read's cached tiles and open files aren't
  used again (`ReadNode::reload`).
- Done: a **keyboard shortcuts editor** (Edit > Keyboard Shortcuts):
  every menu action's keys, searchable, changed by pressing the new key,
  cleared or set back to their defaults, kept per user. Keys two actions
  share where both act are flagged. Node types in the Nodes menu can be
  given keys too, and the node graph's and viewer's own keys (Tab, 1, F,
  F2, Home) are actions now, so they can be changed.
- Done: **cancelling** `puke_render` and Python renders. Ctrl+C stops
  `puke_render` within about a tile's work, writing nothing for the frame
  it's on (status 130), and Python's renders, `Write.execute()` and
  `Node.track()` (`KeyboardInterrupt`). A tile computed while a render
  was being cancelled is thrown away rather than cached, as a node may
  have stopped part way (Erode did). HDRMerge, which renders a whole
  frame at once, checks for cancel as it goes; tiled nodes take at most
  tens of milliseconds a tile even at their largest sizes.

### 2. A set extension, start to finish
- Doing one on a real shot with the Blender tools (see "Set extension
  with Blender" under Done, by theme), to find what's missing or awkward
  along the way, and fixing that.

### 3. Getting puke into people's hands
- Publishing the wheels on PyPI as puke-vfx (trusted publishing from the
  workflow, once set up on PyPI), and trying the downloads on a clean
  system.
- Recipes in puke_gui itself (a Help menu that shows them), rather than
  only on GitHub.
- The assistant opening a recipe's example comp (as an untitled project,
  footage paths made absolute so saving can't overwrite the example), or
  bringing its nodes in beside the artist's own comp. For now it teaches
  from `read_recipe`, building the recipe in the artist's comp.

### 4. For shots like the sign replacement practice
- CornerPin's `from` corners dragged in the viewer too: a from/to switch,
  showing the pin's input (a flat card, say) with the `from` corners on
  it, to choose by eye which part of it goes onto the `to` corners.
- Measuring grain in puke_gui (drag a box in the viewer, as for picking
  a color), so artists can match grain without Python or the assistant.
- Roto: per-point feather, motion blur, open strokes (paint).
- Motion blur built into Transform and Roto, rendering the input once
  rather than at every sample.
- Transform and CornerPin not aliasing when they shrink by more than
  about 2× (see Known gaps).

### 5. Recipes waiting on footage
- Tracking behind a matte (PlanarTracker's matte input), once we have
  open footage of something passing in front of a surface.
- Lens distortion (undistort, comp, redistort), once we have footage
  with a known lens.
- A sign or sky on a solved shot, once we have a shot solved in Blender.

### 6. Blender and 3D
- Exporting planes from Blender as Cards, so placing one there places it
  in puke.
- The solve's lens distortion in the camera export, to set up
  LensDistortion.
- Lens shift and non-square pixels (the script warns about them).
- Card images much smaller on screen than they are can shimmer (no
  filtering for shrinking yet; a Blur or Reformat before the Card helps).
- Several cards at once, in depth order (a Scene node), geometry, and
  projecting the plate onto it.
- Stitch360 lining up the seams by itself (the back lens's turn is
  parameters, 0 by default; fitting it to the overlap wasn't reliable
  enough), and raw vignetting for cameras other than the X3.
- LensDistortion: Blender's Nuke and Brown models if anyone needs them;
  an identity ST map from puke, for lenses puke can't model.

### 7. Optical flow
- VectorBlur: a shutter that opens on the frame or closes on it, not
  only centred; a depth pass, to know what's in front.
- MotionVectors working out only the direction asked for (VectorWarp
  uses one, and pays for both), and only the region asked for (see Known
  gaps); holding paint out where something passes in front (occlusion).

### 8. Color
- A switch for straight-alpha (unpremultiplied) images.
- Camera log spaces (LogC, S-Log3, Log3G10...) and P3 and Rec.2020 in
  the built-in config.
- An OCIO config per project (frame range and format are project
  settings already). Pixel aspect ratio in formats (square pixels only
  now).

### 9. Performance and foundations
- Run independent branches of the graph at the same time.
- Faster large blurs (see Known gaps).
- A tile cache policy, such as caching only expensive nodes or the
  viewer's output.
- GPU backend behind the existing pixel-math interface.
- Nodes written in Python (needs GIL handling around compute()).
- Deep compositing.
- puke's own camera solver, if importing Blender's turns out not to be
  enough.
- Look at Natron (open source, OFX-based, modeled on Nuke) for ideas and
  pitfalls.

Not planned: a shot list in puke (a spreadsheet does it, and the
assistant can work from one).

## Done, by theme

### Recipe book
- How to make an effect, read by both the artist (in puke's docs) and the
  assistant (through the MCP server, as resources or a tool), from the
  same files. Each recipe: what the effect is, the node graph, why each
  node is there, common mistakes, and how to check the result (with
  numbers the assistant can measure: `view`, `pixel_stats`).
- Each recipe comes with a working example comp on open footage (Tears
  of Steel, CC-BY), which CI loads, renders and checks, so a recipe
  can't quietly break when a node changes.
- Started: the format (`recipes/README.md`), `list_recipes` and
  `read_recipe` in the MCP server, the `recipes` test, footage
  downloaded per recipe (`recipes/get_footage.py`), and five recipes:
  green screen key and despill, glow, sign replacement with a tracked
  patch, motion blur on an animated element, retime and speed ramp.
- What they showed is missing: grain (every recipe that adds a clean
  element), a corner pin (signs in perspective), optical flow (retimes
  without ghosting), a light wrap and an erode for keys. More recipes
  as those nodes land.
- Done: **Erode** (shrinks or grows by fractions of a pixel, in a
  circle, without eating in from the frame's edges) and **LightWrap**
  (the background blurred, just inside the foreground's edge, added to
  it); the green screen recipe uses LightWrap, and Erode for fringes and
  core mattes.

### Packaging
- Install rules, and a pip-installable Python module, then downloadable
  builds: junior artists won't build from source.
- Done: install rules (`cmake --install`): the programs, `puke-mcp`, the
  Python module, the recipe book and Blender add-ons, a desktop entry
  and icon, and `--version` (0.1.0); the `install` test installs into a
  temporary folder and runs it all from there.
- Done: puke's logo, drawn by Peter in Grease Pencil
  (`packaging/puke-logo.png`), as the menu entry's, the AppImage's and
  puke_gui's window icon, in sizes from 16 to 512 pixels
  (`packaging/make_icons.py`, which also makes its fills solid so it
  stays clear on dark panels).
- Done: a Linux AppImage (`packaging/appimage.sh`, with linuxdeploy):
  puke_gui and puke_render with their libraries, about 120 MB, for
  systems as new as the one it's built on. Its render matched the
  build's exactly, and puke_gui ran from it on a bare X display.
- Done: pip (`pyproject.toml`, scikit-build-core): the Python module,
  `puke-mcp` (bringing the MCP SDK) and the recipe book, with
  `puke-get-footage` downloading footage into the user's data folder
  beside copies of the example comps. `packaging/wheel.sh` builds a
  wheel with the libraries inside (auditwheel); the MCP client test
  passed against both kinds of install.
- Done: the libraries built for puke (`packaging/deps.sh`): OpenImageIO
  3.2, OpenColorIO 2.5 and OpenCV 4.14 with only what puke uses, so
  without the GDAL, MySQL and video codecs Ubuntu's bring along. The
  AppImage went from 117 MB to 43, the wheel from 113 MB to 17 (six
  libraries instead of 240). The suite, the recipes and a camera raw
  read gave the same results as on Ubuntu's libraries.
- Done: release builds on GitHub (`.github/workflows/release.yml`): the
  AppImage on Ubuntu 22.04, and wheels for Python 3.10 to 3.14 with
  cibuildwheel in a manylinux_2_28 container, each tried once built;
  a tag (v0.1.0) makes a draft release with them attached.

### Grain
- Done: **AddGrain** (size and intensity per channel, a brightness
  response, the same however it's tiled, grained through alpha), and
  **grain matching**: `measure_grain` (Python and the MCP server, which
  suggests AddGrain settings) and a recipe for it.
- Done: **Denoise**, spatial (edge-aware: neighbours weighted by how
  they differ compared with the grain, set from `measure_grain`) or
  temporal (a median over frames, for locked-off shots, or over frames
  lined up by motion vectors, for moving ones), and
  **regrain** as a recipe with Merge nodes (plate minus denoised, added
  over the comp).

### Tracker v2 and corner pinning
- Done: **CornerPin** (a perspective warp taking four points to four
  others; unset corners are the input's; its corners dragged in the
  viewer).
- Done: **Tracker v2**: up to four points; stabilize and match-move by
  translation, or rotation and scale too (the best fit to the points); a
  pattern from the first frame or every frame; a viewer button and an
  MCP tool (`make_corner_pin`) that make a CornerPin following four
  tracks; tracks drawn and dragged where they are on a stabilized or
  match-moved view of the Tracker.
- Done: a **screen replacement recipe** (a picture on a panel seen in
  perspective, tracked by four tape markers and pinned with two
  CornerPins). CornerPin now takes any four points on a surface, not
  only a shape's corners (tape markers seldom make a neat shape).
- Done: **PlanarTracker**: follows a flat surface by every pixel inside
  its four corners (a perspective warp fitted to them, with brightness
  and contrast, coarse to fine), keys the corners, and makes a CornerPin
  like the Tracker's. Copes with little detail, turning and corners off
  the frame; on the screen replacement shot it lines the panel up better
  than the four tape tracks do.
- Done: PlanarTracker's **matte input**: what passes in front of the
  surface (a person, a hand; a Roto, say) is left out of the match, and
  it follows the surface by what can still be seen, down to a twentieth
  of it. On a shot of a person walking past a van's back panel,
  covering up to nine tenths of it for twenty frames, it tracked all 189
  frames in one go, where it stopped at frame 53 without; the panel
  lined up better through the gap than hand keys did.
- Done: PlanarTracker **keeps the surface's shape** behind a matte when
  too little of it is seen to tell the shape from (a strip beside someone
  in front): when a full fit loses the surface, or can't place its
  corners to within half a pixel, it only moves, turns and scales the
  shape it had. Once the surface is seen well again, the drift that
  shape built up (as the surface turned, unseen) is spread back over the
  frames it was kept, so they join smoothly instead of jumping. On the
  van shot, the bottom corners had swung down 14 pixels behind the
  person and jumped back as she passed; now the panel grows steadily
  through the gap.

### Lens distortion
- Done: **STMap**: moves pixels by a UV map (v up, as in Blender and
  Nuke), so distortion from Blender, 3DEqualizer and others can be used
  as it is.
- Done: **LensDistortion**: Blender's polynomial and divisions models
  with its camera solve's numbers (focal length, sensor width, optical
  centre, k1-k3), undistort and distort, with overscan in the data
  window; where strong distortion folds back, no picture.

### Camera import and cards
- Done: **Camera** and **Card**. A Blender script
  (`tools/blender/puke_export_camera.py`) exports the scene's camera,
  baked on every frame, to JSON; File > Import Camera (or
  `Graph.import_camera`, or the assistant's `import_camera`) makes a
  Camera keyed where it moves. Card puts an image on a plane in 3D seen
  through it. Blender's coordinates throughout (Z up, XYZ Euler degrees).
  Checked against Blender's own projection, within a pixel, for a moving
  camera, a zoom, portrait frames and each sensor fit.

### Optical flow
- Done: **MotionVectors** (step 1 of 4): forward and backward vectors
  as channels, with OpenCV's DIS (fast, medium or fine). OpenCV is now a
  required dependency (core, imgproc and video only).
- Done: **VectorWarp** (step 2): an image made on a reference frame
  follows the vectors to every other frame (paint, textures, fixes on
  skin and cloth), with the "Paint that follows skin" recipe. Shuffle
  now takes any channel by name, to view vectors. On the recipe's shot
  the paint stays within 0.5 pixels of a Tracker for 12 frames each way,
  2 at 23.
- Done: **Retime and Denoise following motion** (step 3): Retime's
  `filter` motion moves the two frames either side part of the way
  along the vectors before blending (in the Retime recipe, half speed
  keeps its highlights at 0.887 where a blend drops them to 0.54), and
  Denoise's `method` motion lines the frames up along the vectors before
  the median (the Denoise recipe's moving hair stays sharp where
  temporal smears it). puke_render and the render dialog now keep a 2 GB
  tile cache, so neighbouring frames share their vectors: the "Paint
  that follows skin" movie renders in 65 s instead of 3.5 minutes.
- Done: **VectorBlur** (step 4): motion blur along the vectors, for a
  shutter in frames, centred as in Blender; in the Retime recipe, a
  double-speed retime with the blur a 180° shutter would have recorded.
  Optical flow's four steps are done.

### Set extension with Blender
Blender does the 3D (geometry, lighting, shadows), puke the comp, with
the plate never re-rendered: Blender gives the CG and a light ratio (its
shadows and bounce on the set), and puke multiplies the plate by it.
- Done (item 1): `tools/blender/puke_set_extension.py` (set geometry as
  Cycles shadow catchers showing the plate, projected through the
  camera; multilayer EXR output with the Shadow Catcher pass), the "Set
  extension with Blender" recipe (CG on the desk in 04_4a, made by a
  script in its folder), and Read taking Blender's multilayer EXRs
  (Combined as RGBA, other passes by name; Blender 5's multi-part ones
  too). Tried in Blender 4.1 and 5.2.
- Done (item 2): puke_gui shows a Read's file again when it changes on
  disk (written over, replaced by a rename, or appearing), once it has
  stopped changing for 0.4 s, so a render from Blender updates the comp.
- Done (item 3): Blender's Vector pass works wherever MotionVectors'
  vectors do (VectorBlur, VectorWarp, Retime, Denoise), and Set Up for
  puke turns it on. VectorBlur now smears moving things out past their
  edges, over what's behind them: on a square moving 40 pixels a frame,
  it's within 0.03 of Blender's own motion blur along the streak.
- Done (item 4): HDRIs from a 360 camera's brackets. Read decodes camera
  raw files (DNG) as linear light; HDRMerge merges up to 8 exposures,
  measuring how bright each is from the images (so flickering lights and
  white balance drift between shots are taken out); Stitch360 makes an
  Insta360's dual fisheye image (its .insp, or its DNG's lenses one above
  the other) an equirectangular panorama with the lens calibration the
  camera stores in the file, and can take out the raw files' vignetting
  (measured on an X3). Tried on an X3's DNG brackets of two stations:
  within 1% of a separate Python merge and stitch, and lit test balls in
  Cycles as expected.
- Done (item 5): Compify-style de-lighting, in the Blender add-on (De-light
  Set): it renders the set's light alone on every frame (white to the
  camera, its own colour to bounce light, twice so the bounce is
  coloured right) and gives the set the plate divided by it. On a test
  scene with a known answer (a chrome ball, a white ball and a glowing
  cube on a checked desk), the CG's error against the truth went from
  0.031 to 0.008 in Blender 4.1 and 5.2. The add-on's Bounce slider is
  gone: it was a hand-made stand-in for this.

## Known gaps

Smaller items already marked in the code:

- **Files changing on disk**: puke_gui watches at most 4000 of the
  files Reads use (`ReadWatcher`), and network drives may not report
  changes at all (Reload is the fallback).
- **MotionVectors**: works out the whole frame's flow on every render,
  even when only part of the frame is asked for, so the viewer showing a
  different part of the same frame works it out again (0.3 s an HD frame
  at medium). Vectors are 0 outside the display window (no overscan).
- **Following motion**: Retime's `filter` motion and Denoise's `method`
  motion read the whole frame of their input and vectors for any
  region, since things can move in from anywhere in it. Neither knows
  about occlusion (things coming out from behind others), so a retime
  can tear at the edges of moving things.
- **VectorBlur**: with no depth, the faster of two things is taken to be
  in front, so a slow thing passing in front of a fast one blurs wrong
  at its edges; optical flow's soft edges blur a little of the
  background with what moves. Blurs stop at 128 pixels each way.

- **Read**: reads whole rows however narrow the region asked for. Each
  render thread opens a frame's file once (open files are kept and reused
  between bands), so with as many threads as bands every band still
  opens its file (`ReadNode.cpp`).
- **Read**: deep images aren't supported yet (`ReadNode.cpp`).
- **Transform** and **CornerPin**: shrinking by more than about 2×
  aliases (in CornerPin, the far side of a steep angle), because the
  filter doesn't widen (`TransformNode.h`, `Resample.h`).
- **Blur**: a gaussian is an exact convolution, so its cost grows with
  the size: on the Tears of Steel plate, 400 pixels both ways takes about
  100 ms, 800 pixels 230 ms (a box blur is a sliding sum: 35 ms at 400).
  Three box blurs approximate a gaussian, but were no faster at these
  sizes in tiles; blurring a scaled-down copy might be (`BlurNode.cpp`).
- **Memory**: the engine reuses its own whole-frame buffers between nodes
  and renders, but every render hands its caller a new image.
  Crop and Transform still read through bounds-checked `Image::at()`.
- **GUI**: keys widgets handle themselves can't be changed in the
  shortcuts editor: Delete and Backspace in the node graph, the viewer's
  tools and the curve editor, and OFX overlays' keys. OFX plugins (a
  submenu) aren't listed.
- **Animation**: OFX plugins' paramGetDerivative() and paramGetIntegral()
  treat parameters as constant, and their key functions see no keys.
  Python's `node.params` lists plain values only (animated ones: `keys()`).
  ThreadSanitizer reports remain inside Qt's own event posting (Qt isn't
  built with TSan); puke's data is race-free (`gui/`).
- **OFX**: an output image only at the frame rendering, parameter interacts (and
  overlays without an OverlayInteractV2) still need OpenGL, no viewport positions for overlay pen
  events. Parameter interacts keep their preferred size rather than
  their aspect ratio as the panel resizes, and only show for parameters
  with a value (not groups, pages or buttons).
  Linux bundles only. Plugins' own multithreading runs on one thread
  (puke already renders tiles on every core). Parametric parameters
  (curves) aren't hosted. Plugins are never unloaded (`src/ofx/`).
- **Color**: Write converts on one thread (Read converts each band of
  rows on its own thread). Color is always treated
  as premultiplied when there's an alpha channel; there's no switch for
  straight-alpha images yet. The built-in config has no camera log spaces
  (LogC, S-Log3, Log3G10...); studios with an ACES config get those via
  `$OCIO` (`ColorConfig.cpp`).
- **Color tags**: only EXRs are tagged. The built-in config has no P3 or
  Rec.2020 color spaces, so files tagged with those primaries fall back to
  the project's default unless `$OCIO` is a config that has them
  (`ColorConfig.cpp`).
- **Cancelling**: takes about one tile's work (a few nodes and OFX
  plugins, through `abort()`, stop sooner). A file being written is
  finished first. Python checks for Ctrl+C only on the main thread.
- **Other frames**: each node that reads an input at another frame gets
  its own render of it, so two such nodes reading the same input at the
  same frame render it twice (once, with the tile cache on). Every frame
  asked for is rendered whole for the region, so long frame ranges are
  slow; a node may ask for at most 1000 frames of an input (`Engine.cpp`).
- **Tile cache**: caches every node's tiles; may need a policy such as
  caching only expensive nodes or the viewer's output. Partial edge tiles
  are recomputed when the requested region shifts.
