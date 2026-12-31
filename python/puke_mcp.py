#!/usr/bin/env python3
"""An MCP server for puke: lets an AI assistant build and inspect comps.

Two ways to run it:

- On its own (headless): it holds one project in memory, which the
  assistant edits with tools, looks at with rendered previews, and saves
  as a .puke file you open in puke_gui.

      python3 puke_mcp.py [--root DIR ...] [--project shot.puke]

- With puke_gui (--gui): it works on the project open in puke_gui, so you
  watch the assistant's edits appear in the node graph and can undo them
  like your own. Turn on Assistant > Listen for AI assistants in puke_gui
  (or start it with --listen).

      python3 puke_mcp.py --gui [--root DIR ...]

--root: a folder the assistant may read images from and write files to
(repeatable; default: the current folder). Paths outside every root are
refused: in Read and Write nodes' files, and in loading, saving and
listing.

Claude Code, with puke installed (puke-mcp runs this file):

    claude mcp add puke -- puke-mcp --gui --root ~/shots

or from the source tree:

    claude mcp add puke -- python3 /path/to/puke/python/puke_mcp.py --gui --root ~/shots

The `puke` module must be importable: it is, installed (it's next to this
file) or in the source tree next to a build/ folder; otherwise set
PYTHONPATH to the folder it's in.
"""

from __future__ import annotations

import argparse
import functools
import json
import math
import os
import re
import socket
import sys
import threading
from collections import defaultdict
from pathlib import Path
from typing import Any

try:
    import puke
except ImportError:  # in the source tree, next to a build
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "build" / "python"))
    import puke

import puke_recipes  # next to this file

try:  # MCP Python SDK 2.x
    from mcp.server.mcpserver import Image, MCPServer
    from mcp.server.mcpserver.exceptions import ToolError
except ImportError:  # 1.x
    from mcp.server.fastmcp import FastMCP as MCPServer, Image
    from mcp.server.fastmcp.exceptions import ToolError


INSTRUCTIONS = """\
puke is a node-based compositor modeled on Nuke. You edit one project, a
graph of nodes: images flow from a node's inputs to its output.

- Start with get_graph and list_node_types. describe_node_type gives a
  node's inputs and parameters (with hints, defaults, choices, ranges).
- Merge: input 0 is B (background), input 1 is A (foreground): A over B.
- Pixels are float, in the working color space (scene-linear ACEScg with the
  built-in config). Read nodes convert files into it; Write nodes out of it.
- Coordinates are pixels with y pointing down; frames are numbers (often
  1001 onwards). The project's format is its frame size.
- Colors are [r, g, b, a]; vec2 values are [x, y].
- For a known effect (a green screen key, a glow, a retime...), check the
  recipe book first: list_recipes, then read_recipe gives a tested way to
  build it, why each node is there, common mistakes, and numbers to check
  your result against. Adapt it to the shot; explain it to a learning
  artist as you go.
- Look at your work: view renders a node as you'd see it in puke's viewer.
  image_info and pixel_stats give exact numbers.
- Every edit can be undone with undo. Save with save_project.
- get_graph says whether you're working in puke_gui with the user
  ("live": true). Then they see each edit as you make it and can undo it
  themselves; your undo only undoes your own edits. show puts a node in
  their viewer. Don't discard their unsaved changes without asking.
  Otherwise the project is yours alone, and the user opens the saved .puke
  file in puke_gui.
"""


def default_socket() -> str:
    """Where puke_gui listens (AssistantServer::socketPath looks in the same places)."""
    if os.environ.get("PUKE_SOCKET"):
        return os.environ["PUKE_SOCKET"]
    runtime = os.environ.get("XDG_RUNTIME_DIR")
    if runtime and os.path.isdir(runtime):
        return os.path.join(runtime, "puke.sock")
    return f"/tmp/puke-{os.environ.get('USER') or os.getuid()}.sock"


def point_param(node_type: str, i: int) -> str:
    """A Tracker's or PlanarTracker's point i's parameter (TrackingNode::pointParam)."""
    if node_type == "PlanarTracker":
        return f"corner{i + 1}"
    return "track" if i == 0 else f"track{i + 1}"


class LocalBackend:
    """A project of the server's own, in memory: edits with undo history."""

    live = False

    def __init__(self) -> None:
        self.graph = puke.Graph()
        self.path: Path | None = None
        self.history: list[tuple[str, Any]] = []  # project text and folder before each edit

    def project(self) -> Any:
        return self.graph

    def state(self) -> dict[str, Any]:
        return {"project_file": str(self.path) if self.path else None}

    def display(self) -> dict[str, Any]:
        return {"display": "", "view": "", "exposure": 0.0}

    def default_frame(self) -> float:
        return float(self.graph.frame_range[0])

    def node(self, name: str) -> Any:
        n = self.graph.find(name)
        if n is None:
            names = ", ".join(x.name for x in self.graph.nodes) or "none"
            raise ValueError(f"no node called {name!r} (nodes: {names})")
        return n

    def _edit(self, fn, *args):
        """Runs an edit; if it fails part way, the project is as it was."""
        self.history.append((self.graph.to_json(), self.graph.folder))
        del self.history[:-100]
        try:
            return fn(*args)
        except Exception:
            self._restore(self.history.pop())
            raise

    def _restore(self, saved) -> None:
        text, folder = saved
        self.graph = puke.Graph.from_json(text)
        self.graph.folder = folder

    def create_node(self, type, name, inputs, params, position) -> str:
        def go():
            n = self.graph.create(type, name)
            for i, src in enumerate(inputs or []):
                if src is not None:
                    self.graph.connect(self.node(src), n, i)
            for k, v in (params or {}).items():
                n[k] = v
            if position is not None:
                n.position = tuple(position)
            else:  # below its first input, else right of everything
                first = next((i for i in n.inputs if i is not None and i.position is not None), None)
                if first is not None:
                    n.position = (first.position[0], first.position[1] + 80)
                else:
                    placed = [m.position for m in self.graph.nodes if m.position is not None and m is not n]
                    n.position = (max((p[0] for p in placed), default=-150) + 150, 0)
            return n.name

        return self._edit(go)

    def set_params(self, node, params) -> None:
        def go():
            n = self.node(node)
            for k, v in params.items():
                n[k] = v

        self._edit(go)

    def reset_params(self, node, names) -> None:
        self._edit(lambda: [self.node(node).clear(k) for k in names])

    def set_keys(self, node, param, keys, interpolation) -> None:
        self.set_curves(node, {param: keys}, interpolation)

    def set_curves(self, node, curves, interpolation) -> None:
        """Keys several parameters ({param: [[frame, value], ...]}) as one edit."""

        def go():
            n = self.node(node)
            for param, keys in curves.items():
                for frame, value in keys:
                    n.set_key(param, float(frame), value, interpolation)

        self._edit(go)

    def import_camera(self, path, name) -> str:
        def go():
            n = self.graph.import_camera(str(path), name)
            placed = [m.position for m in self.graph.nodes if m.position is not None and m is not n]
            n.position = (max((p[0] for p in placed), default=-150) + 150, 0)
            return n.name

        return self._edit(go)

    def make_corner_pin(self, tracker, name) -> str:
        """A CornerPin following a four-point Tracker or a PlanarTracker, as
        puke_gui's makes it (Document::cornerPinFromTracker): from the tracks
        or corners on its reference frame, to the tracks or corners."""

        def go():
            t = self.node(tracker)
            if t.type not in ("Tracker", "PlanarTracker"):
                raise ValueError(f"{tracker} is a {t.type}, not a Tracker or PlanarTracker")

            def value(key, frame, default):
                try:
                    return t.value_at(key, frame)
                except KeyError:  # unset: the default
                    return default

            ref = round(value("reference_frame", 0, 1))
            points = 4 if t.type == "PlanarTracker" else round(value("points", ref, 1))
            if points != 4:
                raise ValueError(f"{tracker}: a corner pin needs four points (points is {points})")
            pin = self.graph.create("CornerPin", name)
            for i in range(4):
                key = point_param(t.type, i)
                at = value(key, ref, (0.0, 0.0))
                pin[f"from{i + 1}"] = at
                if t.animated(key):
                    for frame, v, _ in t.keys(key):
                        pin.set_key(f"to{i + 1}", frame, v, "linear")
                else:
                    pin[f"to{i + 1}"] = at
            if t.position is not None:
                pin.position = (t.position[0] + 150, t.position[1])
            return pin.name

        return self._edit(go)

    def connect(self, source, target, input) -> None:
        self._edit(lambda: self.graph.connect(self.node(source), self.node(target), input))

    def disconnect(self, target, input) -> None:
        self._edit(lambda: self.graph.disconnect(self.node(target), input))

    def rename_node(self, node, new_name) -> None:
        def go():
            self.node(node).name = new_name

        self._edit(go)

    def delete_node(self, node) -> list[str]:
        def go():
            n = self.node(node)
            users = [u.name for u in self.graph.consumers(n)]
            self.graph.remove(n)
            return users

        return self._edit(go)

    def set_project(self, first_frame, last_frame, fps, width, height, float_colorspace) -> None:
        def go():
            g = self.graph
            first, last = g.frame_range
            first = first if first_frame is None else first_frame
            last = last if last_frame is None else last_frame
            if last < first:
                raise ValueError("the last frame is before the first")
            g.frame_range = (first, last)
            if fps is not None:
                g.fps = fps
            w, h = g.format
            g.format = (w if width is None else width, h if height is None else height)
            if float_colorspace is not None:
                if not puke.ColorConfig.current().has(float_colorspace):
                    raise ValueError(f"no color space '{float_colorspace}' in the OCIO config")
                g.float_colorspace = float_colorspace

        self._edit(go)

    def undo(self) -> str:
        if not self.history:
            raise ValueError("nothing to undo")
        self._restore(self.history.pop())
        return f"undone ({len(self.history)} more can be)"

    def show(self, node, frame) -> str:
        raise ValueError("there's no puke_gui to show it in: this server runs on its own (start it with --gui)")

    def new_project(self, discard_changes) -> None:
        self._edit(lambda: None)  # so undo brings the old one back
        self.graph, self.path = puke.Graph(), None

    def load_project(self, path, discard_changes) -> None:
        g = puke.Graph.load(str(path))
        self._edit(lambda: None)
        self.graph, self.path = g, Path(path)

    def save_project(self, path) -> str:
        p = Path(path) if path else self.path
        if p is None:
            raise ValueError("no file yet: give a path ending in .puke")
        self.graph.save(str(p))
        self.path = p
        return str(p)


class GuiBackend:
    """The project open in puke_gui, over its assistant socket. Edits go to
    puke_gui (undoable there); reading and rendering use a copy of its
    project, fetched again whenever it has changed."""

    live = True

    def __init__(self, path: str):
        self.path = path
        self.sock: socket.socket | None = None
        self.buffer = b""
        self.next_id = 0
        self.lock = threading.Lock()
        self.cache_key: tuple | None = None
        self.mirror: Any = None
        self.last: dict[str, Any] = {}

    def call(self, method: str, **params) -> Any:
        with self.lock:
            for attempt in (1, 2):  # once more on a fresh connection (puke_gui restarted, say)
                try:
                    if self.sock is None:
                        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
                        self.sock.settimeout(60)
                        self.sock.connect(self.path)
                        self.buffer = b""
                    self.next_id += 1
                    msg = {"id": self.next_id, "method": method, "params": params}
                    self.sock.sendall((json.dumps(msg) + "\n").encode())
                    while b"\n" not in self.buffer:
                        chunk = self.sock.recv(1 << 20)
                        if not chunk:
                            raise ConnectionError("puke_gui closed the connection")
                        self.buffer += chunk
                    line, self.buffer = self.buffer.split(b"\n", 1)
                    reply = json.loads(line)
                    break
                except (OSError, ConnectionError) as e:
                    if self.sock is not None:
                        self.sock.close()
                    self.sock = None
                    if attempt == 2 or isinstance(e, (FileNotFoundError, ConnectionRefusedError)):
                        raise ValueError(
                            "can't reach puke_gui: ask the user to open it and turn on "
                            f"Assistant > Listen for AI assistants ({e})"
                        ) from e
        if "error" in reply:
            raise ValueError(reply["error"])
        return reply.get("result")

    def project(self) -> Any:
        r = self.call("project")
        self.last = r
        key = (r["instance"], r["revision"])
        if key != self.cache_key:
            self.mirror = puke.Graph.from_json(r["json"])
            self.mirror.folder = r.get("folder", "")  # relative file paths are taken from it
            self.cache_key = key
        return self.mirror

    def state(self) -> dict[str, Any]:
        self.project()
        r = self.last
        return {"project_file": r["file"], "unsaved_changes": r["unsaved_changes"], "current_frame": r["frame"],
                "viewed": r["viewed"], "selected": r["selected"]}

    def display(self) -> dict[str, Any]:
        self.project()
        return {k: self.last[k] for k in ("display", "view", "exposure")}

    def default_frame(self) -> float:
        self.project()
        return float(self.last["frame"])

    def node(self, name: str) -> Any:
        n = self.project().find(name)
        if n is None:
            names = ", ".join(x.name for x in self.mirror.nodes) or "none"
            raise ValueError(f"no node called {name!r} (nodes: {names})")
        return n

    def create_node(self, type, name, inputs, params, position) -> str:
        return self.call("create_node", type=type, name=name, inputs=inputs, params=params, position=position)["name"]

    def set_params(self, node, params) -> None:
        self.call("set_params", node=node, params=params)

    def reset_params(self, node, names) -> None:
        self.call("reset_params", node=node, names=names)

    def set_keys(self, node, param, keys, interpolation) -> None:
        self.call("set_keys", node=node, param=param, keys=keys, interpolation=interpolation)

    def set_curves(self, node, curves, interpolation) -> None:
        self.call("set_keys", node=node, curves=curves, interpolation=interpolation)

    def make_corner_pin(self, tracker, name) -> str:
        return self.call("make_corner_pin", tracker=tracker, name=name)["name"]

    def import_camera(self, path, name) -> str:
        return self.call("import_camera", path=str(path), name=name)["name"]

    def connect(self, source, target, input) -> None:
        self.call("connect", source=source, target=target, input=input)

    def disconnect(self, target, input) -> None:
        self.call("disconnect", target=target, input=input)

    def rename_node(self, node, new_name) -> None:
        self.call("rename_node", node=node, new_name=new_name)

    def delete_node(self, node) -> list[str]:
        return self.call("delete_node", node=node)["users"]

    def set_project(self, first_frame, last_frame, fps, width, height, float_colorspace) -> None:
        self.call("set_project", first_frame=first_frame, last_frame=last_frame, fps=fps, width=width, height=height,
                  float_colorspace=float_colorspace)

    def undo(self) -> str:
        return "undone: " + self.call("undo")["undone"]

    def show(self, node, frame) -> str:
        self.call("show", node=node, frame=frame)
        return "shown in puke_gui" + (f": {node}" if node else "") + (f" at frame {frame}" if frame is not None else "")

    def new_project(self, discard_changes) -> None:
        self.call("new_project", discard_changes=discard_changes)

    def load_project(self, path, discard_changes) -> None:
        self.call("load_project", path=str(path), discard_changes=discard_changes)

    def save_project(self, path) -> str:
        return self.call("save_project", path=str(path) if path else None)["file"]


class Session:
    """The backend, an engine for previews, and what's allowed."""

    def __init__(self, roots: list[Path], backend: Any = None):
        self.roots = [r.resolve() for r in roots]
        self.backend = backend or LocalBackend()
        self.engine = puke.Engine()

    @property
    def graph(self) -> Any:
        return self.backend.project()

    def node(self, name: str) -> Any:
        return self.backend.node(name)

    def check_path(self, path: str, what: str = "path") -> Path:
        """`path` made absolute, if it's inside a root; ValueError if not."""
        p = Path(os.path.expanduser(path))
        if not p.is_absolute():
            p = self.roots[0] / p
        resolved = Path(os.path.realpath(p))
        if not any(resolved == r or r in resolved.parents for r in self.roots):
            raise ValueError(f"{what} {path!r} is outside the allowed folders: {', '.join(map(str, self.roots))}")
        return resolved

    def checked(self, node_type: str, who: str, params: dict[str, Any] | None) -> dict[str, Any]:
        """`params` with file parameters made absolute and checked against the roots."""
        if not params:
            return {}
        files = {p["name"] for p in puke.Graph().create(node_type).param_specs if p["kind"] == "file"}
        out = dict(params)
        for key, value in params.items():
            if key in files and isinstance(value, str) and value:
                out[key] = str(self.check_path(value, f"{who}.{key}"))
        return out

    def frame(self, frame: float | None) -> float:
        return self.backend.default_frame() if frame is None else float(frame)


def summarize(node: Any) -> dict[str, Any]:
    """What get_graph says about a node."""
    names = list(node.params) + [p["name"] for p in node.param_specs if p["name"] not in node.params]
    animated = {k: [key[0] for key in node.keys(k)] for k in names if node.animated(k)}
    params = {k: v for k, v in node.params.items() if k not in animated}
    d: dict[str, Any] = {"name": node.name, "type": node.type}
    if node.max_inputs:
        d["inputs"] = [i.name if i is not None else None for i in node.inputs]
    if params:
        d["params"] = params
    if animated:
        d["animated"] = {k: f"keys at {frames}" for k, frames in animated.items()}
    if node.position is not None:
        d["position"] = list(node.position)
    return d


def inputs_of(node: Any) -> list[dict[str, Any]]:
    return [
        {"index": i, "label": node.input_label(i) or None, "optional": node.input_optional(i)}
        for i in range(node.max_inputs)
    ]


_FRAME = re.compile(r"^(.*?)(\d+)(\.[^.]+)$")


def collapse_sequences(names: list[str]) -> list[str]:
    """Files like shot.1001.exr ... shot.1100.exr as one line."""
    groups: dict[tuple[str, int, str], list[int]] = defaultdict(list)
    others = []
    for n in names:
        m = _FRAME.match(n)
        if m:
            groups[(m.group(1), len(m.group(2)), m.group(3))].append(int(m.group(2)))
        else:
            others.append(n)
    out = []
    for (prefix, width, ext), frames in groups.items():
        if len(frames) == 1:
            out.append(f"{prefix}{frames[0]:0{width}d}{ext}")
        else:
            frames.sort()
            gaps = (frames[-1] - frames[0] + 1) - len(frames)
            note = f", {gaps} missing" if gaps else ""
            out.append(f"{prefix}{'#' * width}{ext}  (frames {frames[0]}-{frames[-1]}, {len(frames)} files{note})")
    return sorted(out + others)


def build_server(session: Session) -> MCPServer:
    server = MCPServer("puke", instructions=INSTRUCTIONS)
    s = session

    class Tools:
        """server.tool(), with expected failures (a bad name, a refused path, an error from puke)
        passed to the assistant as messages it can act on. The SDK hides other exceptions' text."""

        @staticmethod
        def tool(**options):
            def register(fn):
                @functools.wraps(fn)
                def wrapper(*args, **kwargs):
                    try:
                        return fn(*args, **kwargs)
                    except (ValueError, KeyError, TypeError, OSError, puke.Error) as e:
                        raise ToolError(str(e) or type(e).__name__) from e

                return server.tool(**options)(wrapper)

            return register

    mcp = Tools

    # ------------------------------------------------------------ learning

    @mcp.tool()
    def list_node_types() -> list[dict[str, Any]]:
        """Every node type you can create, with what it does and its inputs."""
        scratch = puke.Graph()
        out = []
        for t in puke.node_types():
            try:
                n = scratch.create(t)
            except puke.Error as e:  # an OFX plugin that won't load
                out.append({"type": t, "error": str(e)})
                continue
            out.append({"type": t, "description": n.description, "inputs": inputs_of(n)})
        return out

    @mcp.tool()
    def describe_node_type(type: str) -> dict[str, Any]:
        """A node type's description, inputs and parameters (kind, default, hint, choices, range)."""
        n = puke.Graph().create(type)
        params = []
        for spec in n.param_specs:
            p = {k: spec[k] for k in ("name", "kind", "default", "hint") if k in spec}
            if "options" in spec:
                p["options"] = spec["options"]
                if spec.get("open_choice"):
                    p["other_values_allowed"] = True
            lo, hi = spec.get("range", (0, 0))
            if lo != hi:
                p["slider_range"] = [lo, hi]
            if spec.get("optional"):
                p["optional"] = True
            params.append(p)
        return {"type": type, "description": n.description, "inputs": inputs_of(n), "params": params}

    @mcp.tool()
    def color_spaces() -> dict[str, Any]:
        """The OCIO config: working space, color spaces (for Read/Write/ColorSpace), displays and views."""
        c = puke.ColorConfig.current()
        return {
            "config": c.source,
            "working_space": c.working_space,
            "color_spaces": c.color_spaces,
            "displays": {d: c.views(d) for d in c.displays},
            "default_display": c.default_display,
        }

    # ------------------------------------------------------------ the project

    @mcp.tool()
    def list_recipes() -> list[dict[str, Any]]:
        """The recipe book: tested ways to make effects (keys, glows, retimes...), with their titles,
        what they do and the nodes they use. read_recipe gives one in full."""
        return [{"name": r.name, "title": r.title, "summary": r.summary, "nodes": r.nodes}
                for r in puke_recipes.load_all()]

    @mcp.tool()
    def read_recipe(name: str, include_example: bool = False) -> str:
        """A recipe in full (Markdown): what the effect is, its node graph and why each node is there,
        step by step, common mistakes, and numbers to check with pixel_stats. include_example adds its
        example comp (.puke JSON) with every parameter value; the artist can open that file in
        puke_gui (its path is given)."""
        recipe = next((r for r in puke_recipes.load_all() if r.name == name), None)
        if recipe is None:
            raise ValueError(f"no recipe {name!r}: list_recipes gives their names")
        text = recipe.text + f"\n\nExample comp: {recipe.example}\n"
        if not recipe.footage.present():
            text += f"(its footage isn't downloaded: {puke_recipes.footage_command(name)})\n"
        if include_example:
            text += "\n```json\n" + recipe.example.read_text(encoding="utf-8") + "\n```\n"
        return text

    @mcp.tool()
    def get_graph() -> dict[str, Any]:
        """The whole project: settings, and every node with its inputs and the parameters set on it
        (anything not listed is at its default). "live": working in puke_gui with the user."""
        g = s.graph
        return {
            "live": s.backend.live,
            **s.backend.state(),
            "frame_range": list(g.frame_range),
            "fps": g.fps,
            "format": list(g.format),
            "float_colorspace": g.float_colorspace,
            "nodes": [summarize(n) for n in g.nodes],
        }

    @mcp.tool()
    def set_project(
        first_frame: int | None = None,
        last_frame: int | None = None,
        fps: float | None = None,
        width: int | None = None,
        height: int | None = None,
        float_colorspace: str | None = None,
    ) -> dict[str, Any]:
        """Changes the project's frame range, fps, format (frame size) and float_colorspace. Leave out
        what stays. float_colorspace is what Read's "auto" takes float files (EXRs) to be in when they
        don't say (no chromaticities), and what Write's "auto" writes them in: "Linear Rec.709 (sRGB)"
        (the default; Blender, Houdini and most footage) or "ACEScg" (files from an ACES pipeline)."""
        s.backend.set_project(first_frame, last_frame, fps, width, height, float_colorspace)
        g = s.graph
        return {"frame_range": list(g.frame_range), "fps": g.fps, "format": list(g.format),
                "float_colorspace": g.float_colorspace}

    @mcp.tool()
    def create_node(
        type: str,
        name: str | None = None,
        inputs: list[str | None] | None = None,
        params: dict[str, Any] | None = None,
        position: list[float] | None = None,
    ) -> dict[str, Any]:
        """Creates a node. inputs: node names for its inputs in order (None leaves one empty; for a
        Merge, [B, A]). params: parameter values. position: [x, y] in the node graph (default: below
        its first input), so the graph stays tidy."""
        made = s.backend.create_node(type, name, inputs, s.checked(type, name or type, params), position)
        return summarize(s.node(made))

    @mcp.tool()
    def set_params(node: str, params: dict[str, Any]) -> dict[str, Any]:
        """Sets parameter values on a node. Setting an animated parameter removes its animation."""
        s.backend.set_params(node, s.checked(s.node(node).type, node, params))
        return summarize(s.node(node))

    @mcp.tool()
    def reset_params(node: str, names: list[str]) -> dict[str, Any]:
        """Puts parameters back to their defaults (removing any animation)."""
        s.backend.reset_params(node, names)
        return summarize(s.node(node))

    @mcp.tool()
    def set_keys(node: str, param: str, keys: list[list[Any]], interpolation: str = "smooth") -> dict[str, Any]:
        """Animates a parameter: keys are [frame, value] pairs (added to any keys already there).
        interpolation: smooth, linear or constant."""
        s.backend.set_keys(node, param, keys, interpolation)
        return {"node": node, "param": param, "keys": s.node(node).keys(param)}

    @mcp.tool()
    def track(node: str, first_frame: int, last_frame: int) -> dict[str, Any]:
        """Tracker and PlanarTracker nodes: follows a Tracker's features (`points` of them: track,
        track2...), or a PlanarTracker's surface (corner1..corner4), from first_frame to last_frame (either
        way), starting from where they are at first_frame, and keys them on every frame tracked. Set them on
        first_frame first. Tracker: corners or spots with detail around them; for a corner pin, four on one
        flat surface, no three in a line: its corners going round, top left, top right, bottom right,
        bottom left, or markers anywhere on it. PlanarTracker: the surface's corners going round, with only
        the surface inside them (they can be inside its edges); it follows every pixel inside, so it copes
        with little detail, turning and corners off the frame. When something passes in front of the
        surface (a person, a hand), connect a matte of it (a Roto, generous rather than tight) to the
        PlanarTracker's input 1: it follows the surface by what can still be seen (where only a strip shows,
        keeping its shape). Says where and why it stopped if it couldn't follow them all the way."""
        n = s.node(node)
        if n.type not in ("Tracker", "PlanarTracker"):
            raise ValueError(f"{node} is a {n.type}; only Tracker and PlanarTracker nodes track")
        r = n.track(first_frame, last_frame, apply=False)  # on this server's copy; keyed through the backend
        points = len(r["params"])
        curves = {key: [[f, list(ps[i])] for f, ps, _ in r["keys"]] for i, key in enumerate(r["params"])}
        if curves:
            s.backend.set_curves(node, curves, "linear")  # one undo step
        scores = [score for _, _, score in r["keys"][1:]]
        out: dict[str, Any] = {"node": node, "points": points, "frames_tracked": len(r["keys"]),
                               "last_frame_tracked": r["keys"][-1][0] if r["keys"] else None}
        if scores:
            out["worst_score"] = round(min(scores), 3)
        if r["stopped"]:
            out["stopped"] = r["stopped"]
        return out

    @mcp.tool()
    def make_corner_pin(tracker: str, name: str | None = None) -> dict[str, Any]:
        """Makes a CornerPin that follows a four-point Tracker's tracks or a PlanarTracker's corners: its from
        corners are the tracks or corners on the tracker's reference_frame, its to corners the tracks or
        corners, keyed on every frame. Connect what it should move (an image placed as it should look on the
        reference frame) to its input, or set its from corners to that image's corners instead. invert on
        the CornerPin stabilizes instead."""
        return summarize(s.node(s.backend.make_corner_pin(tracker, name)))

    @mcp.tool()
    def import_camera(path: str, name: str | None = None) -> dict[str, Any]:
        """Makes a Camera node from a camera exported from Blender with puke's script
        (tools/blender/puke_export_camera.py; in Blender: File > Export > puke Camera): its position,
        rotation and lens, keyed on every frame that moves. Plug it into a Card's camera input (input 1),
        with the image for the card in input 0, and merge the Card over the plate. Blender's
        coordinates carry over: Z up, rotations in degrees as Blender shows them."""
        p = s.check_path(path, "camera file")
        camera = s.node(s.backend.import_camera(p, name))
        out: dict[str, Any] = {"camera": summarize(camera)}
        try:
            doc = json.loads(p.read_text(encoding="utf-8"))
            frames = [f["frame"] for f in doc["frames"]]
            out["frames"] = [min(frames), max(frames)]
            w, h = doc.get("resolution", [0, 0])
        except (OSError, ValueError, KeyError, TypeError):
            return out
        pw, ph = s.graph.format
        if w and h and abs(w / h - pw / ph) > 0.01:
            out["warning"] = (f"exported at {w}x{h}, but the project's format is {pw}x{ph}: the camera sees "
                              "the project's frame, so cards won't line up until set_project matches its shape")
        return out

    @mcp.tool()
    def connect(source: str, target: str, input: int = 0) -> dict[str, Any]:
        """Feeds node `source` into input `input` of node `target` (Merge: 0 is B, 1 is A)."""
        s.backend.connect(source, target, input)
        return summarize(s.node(target))

    @mcp.tool()
    def disconnect(target: str, input: int = 0) -> dict[str, Any]:
        """Leaves input `input` of node `target` empty."""
        s.backend.disconnect(target, input)
        return summarize(s.node(target))

    @mcp.tool()
    def rename_node(node: str, new_name: str) -> dict[str, Any]:
        """Renames a node (names are unique)."""
        s.backend.rename_node(node, new_name)
        return summarize(s.node(new_name))

    @mcp.tool()
    def delete_node(node: str) -> str:
        """Deletes a node. Nodes that used it have that input left empty."""
        users = s.backend.delete_node(node)
        return f"deleted {node}" + (f"; inputs now empty on {', '.join(users)}" if users else "")

    @mcp.tool()
    def undo() -> str:
        """Undoes your last edit. In puke_gui, only your own edits: not the user's."""
        return s.backend.undo()

    @mcp.tool()
    def show(node: str | None = None, frame: int | None = None) -> str:
        """In puke_gui: puts a node in the user's viewer (and selects it), and/or goes to a frame."""
        return s.backend.show(node, frame)

    # ------------------------------------------------------------ looking

    @mcp.tool()
    def image_info(node: str, frame: float | None = None) -> dict[str, Any]:
        """What a node outputs, without rendering: data window (where pixels are), display window
        (the frame), channels. Boxes are [x0, y0, x1, y1], y down, x1/y1 exclusive. For a Read with
        colorspace "auto": auto_colorspace, the color space it chose for the file and why."""
        n, f = s.node(node), s.frame(frame)
        i = s.engine.info(n, frame=f)
        out = {"data_window": list(i.data_window), "display_window": list(i.display_window), "channels": i.channels}
        chosen = n.auto_colorspace(f)
        if chosen:
            out["auto_colorspace"] = chosen
        return out

    @mcp.tool(structured_output=False)  # a picture and a note, not JSON
    def view(
        node: str,
        frame: float | None = None,
        region: list[int] | None = None,
        max_size: int = 768,
        channel: str = "rgb",
        exposure: float | None = None,
    ) -> list[Any]:
        """Renders a node and shows it as puke's viewer would (OCIO display transform), scaled down to
        fit max_size pixels. region: [x0, y0, x1, y1] in full-size pixels to look closer (default: the
        frame). channel: rgb, r, g, b or a (a shows alpha as gray). exposure: stops. In puke_gui the
        frame, display, view and exposure default to the user's viewer's."""
        n = s.node(node)
        f = s.frame(frame)
        shown = s.backend.display()
        if exposure is not None:
            shown["exposure"] = exposure
        full = s.engine.info(n, frame=f)
        box = puke.Box(*region) if region else full.display_window
        if box.empty():
            raise ValueError(f"nothing to show: the region {list(box)} is empty")
        scale = min(1.0, max(16, min(max_size, 2048)) / max(box.width, box.height))
        proxy = puke.Box(  # the region in the proxy's pixels, rounded outward
            math.floor(box.x0 * scale), math.floor(box.y0 * scale), math.ceil(box.x1 * scale), math.ceil(box.y1 * scale)
        )
        img = s.engine.render(n, region=proxy, frame=f, scale=scale)
        png = puke.preview_png(img, shown["display"], shown["view"], shown["exposure"], channel)
        note = (
            f"{node} at frame {f:g}: region {list(box)} shown at {img.width}x{img.height}"
            f" ({scale:.3g} of full size); data window {list(full.data_window)}, channels {full.channels}"
        )
        return [Image(data=png, format="png"), note]

    @mcp.tool()
    def pixel_stats(node: str, frame: float | None = None, region: list[int] | None = None) -> dict[str, Any]:
        """Exact numbers: per channel min, max and mean over a region ([x0, y0, x1, y1]; default the
        frame), and how many values are NaN or infinite. A one-pixel region samples a pixel."""
        n = s.node(node)
        f = s.frame(frame)
        box = puke.Box(*region) if region else s.engine.info(n, frame=f).display_window
        if box.area > 4096 * 4096:
            raise ValueError("region too big: at most 4096x4096 pixels")
        return {"region": list(box), "channels": s.engine.render(n, region=box, frame=f).stats()}

    @mcp.tool()
    def measure_grain(
        node: str, region: list[int], frame: float | None = None, response: float = 0.5
    ) -> dict[str, Any]:
        """The grain in a flat patch of a node's image ([x0, y0, x1, y1], at least 24 pixels each way, with
        no detail of its own: a clean patch of screen, sky or wall), per channel: its mean, the grain's
        standard deviation (noise) and width in pixels (size). Also AddGrain settings that match it, for
        the given response (0.5 suits digital footage, about 1 film; measure two patches of different
        brightness to find it: response = log(noise2 / noise1) / log(mean2 / mean1))."""
        n = s.node(node)
        box = puke.Box(*region)
        if box.area > 4096 * 4096:
            raise ValueError("region too big: at most 4096x4096 pixels")
        measured = puke.measure_grain(s.engine.render(n, region=box, frame=s.frame(frame)))
        if not measured:
            raise ValueError(f"{node} has no R, G or B channel")
        size, intensity = [0.0] * 4, [0.0] * 4
        for i, c in enumerate("RGB"):
            m = measured.get(c)
            if m:
                size[i] = round(m["size"], 2)
                level = (max(m["mean"], 1e-6) / 0.18) ** response
                intensity[i] = round(m["noise"] / level, 5)
        return {
            "region": list(box),
            "channels": {c: {k: round(v, 5) for k, v in m.items()} for c, m in measured.items()},
            "addgrain": {"size": size, "intensity": intensity, "response": response},
        }

    # ------------------------------------------------------------ files

    @mcp.tool()
    def list_files(folder: str = ".") -> list[str]:
        """The files in a folder, with image sequences shown once as name.####.ext with their range:
        that pattern is what a Read node's file takes."""
        p = s.check_path(folder, "folder")
        if not p.is_dir():
            raise ValueError(f"{folder!r} isn't a folder")
        entries = sorted(os.listdir(p))
        dirs = [e + "/" for e in entries if (p / e).is_dir()]
        files = [e for e in entries if (p / e).is_file()]
        return [f"(in {p})"] + dirs + collapse_sequences(files)

    @mcp.tool()
    def new_project(discard_changes: bool = False) -> str:
        """Starts an empty project. In puke_gui, unsaved changes need discard_changes: ask the user
        first (or save_project). On its own, undo brings the old project back."""
        s.backend.new_project(discard_changes)
        return "new, empty project"

    @mcp.tool()
    def load_project(path: str, discard_changes: bool = False) -> dict[str, Any]:
        """Opens a .puke project file. In puke_gui, unsaved changes need discard_changes: ask the user
        first (or save_project)."""
        s.backend.load_project(s.check_path(path, "project"), discard_changes)
        return get_graph()

    @mcp.tool()
    def save_project(path: str | None = None) -> str:
        """Saves the project as a .puke file (default: where it was loaded from or last saved)."""
        return "saved " + s.backend.save_project(s.check_path(path, "project") if path else None)

    @mcp.tool()
    def render_writes(
        first_frame: int | None = None, last_frame: int | None = None, writes: list[str] | None = None
    ) -> str:
        """Renders Write nodes (default: all of them) over the project's frame range, or part of it,
        writing their files."""
        nodes = [s.node(w) for w in writes] if writes else [n for n in s.graph.nodes if n.type == "Write"]
        if not nodes:
            raise ValueError("no Write nodes")
        for w in nodes:  # where they'll write: relative paths are in the project's folder
            s.check_path(os.path.join(s.graph.folder, str(w["file"])), f"{w.name}.file")
        first, last = s.graph.frame_range
        first = first if first_frame is None else first_frame
        last = last if last_frame is None else last_frame
        for f in range(first, last + 1):
            for w in nodes:
                w.execute(s.engine, f)
        return f"rendered {', '.join(w.name for w in nodes)}, frames {first}-{last}"

    return server


def main(argv: list[str] | None = None) -> None:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--root", action="append", type=Path, help="a folder the assistant may use (repeatable)")
    ap.add_argument("--project", type=Path, help="a .puke project to open (on its own, without --gui)")
    ap.add_argument("--gui", action="store_true", help="work on the project open in puke_gui")
    ap.add_argument("--socket", help=f"puke_gui's socket (default: {default_socket()})")
    args = ap.parse_args(argv)
    if args.gui and args.project:
        ap.error("--project is for working on its own: with --gui, open the project in puke_gui")
    backend = GuiBackend(args.socket or default_socket()) if args.gui else LocalBackend()
    session = Session(args.root or [Path.cwd()], backend)
    if args.project:
        backend.load_project(session.check_path(str(args.project), "project"), False)
        backend.history.clear()
    build_server(session).run()


if __name__ == "__main__":
    main()
