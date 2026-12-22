#!/usr/bin/env python3
"""An MCP server for puke: lets an AI assistant build and inspect comps.

It runs headless on top of the `puke` Python module. It holds one project
(a node graph) in memory, which the assistant edits with tools, looks at
with rendered previews, and saves as a .puke file you can open in puke_gui.

    python3 puke_mcp.py [--root DIR ...] [--project shot.puke]

--root: a folder the assistant may read images from and write files to
(repeatable; default: the current folder). Paths outside every root are
refused: in Read and Write nodes' files, and in loading, saving and
listing.

Claude Code:

    claude mcp add puke -- python3 /path/to/puke/python/puke_mcp.py --root ~/shots

The `puke` module must be importable: set PYTHONPATH to puke's
build/python folder, or leave it, if this file is still in puke's source
tree next to a build/ folder.
"""

from __future__ import annotations

import argparse
import functools
import math
import os
import re
import sys
from collections import defaultdict
from pathlib import Path
from typing import Any

try:
    import puke
except ImportError:  # in the source tree, next to a build
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "build" / "python"))
    import puke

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
- Look at your work: view renders a node as you'd see it in puke's viewer.
  image_info and pixel_stats give exact numbers.
- Every edit can be undone with undo. Save with save_project; the user
  opens the .puke file in puke_gui.
"""


class Session:
    """The project being edited, and what's allowed."""

    def __init__(self, roots: list[Path]):
        self.roots = [r.resolve() for r in roots]
        self.graph = puke.Graph()
        self.path: Path | None = None
        self.engine = puke.Engine()
        self.history: list[str] = []  # project text before each edit

    # --- paths

    def check_path(self, path: str, what: str = "path") -> Path:
        """`path` made absolute, if it's inside a root; ValueError if not."""
        p = Path(os.path.expanduser(path))
        if not p.is_absolute():
            p = self.roots[0] / p
        resolved = Path(os.path.realpath(p))
        if not any(resolved == r or r in resolved.parents for r in self.roots):
            raise ValueError(f"{what} {path!r} is outside the allowed folders: {', '.join(map(str, self.roots))}")
        return resolved

    # --- edits

    def checkpoint(self) -> None:
        self.history.append(self.graph.to_json())
        del self.history[:-100]

    def node(self, name: str) -> Any:
        n = self.graph.find(name)
        if n is None:
            names = ", ".join(x.name for x in self.graph.nodes) or "none"
            raise ValueError(f"no node called {name!r} (nodes: {names})")
        return n

    def file_params(self, node: Any) -> set[str]:
        return {s["name"] for s in node.param_specs if s["kind"] == "file"}

    def set_params(self, node: Any, params: dict[str, Any]) -> None:
        files = self.file_params(node)
        for key, value in params.items():
            if key in files and isinstance(value, str) and value:
                value = str(self.check_path(value, f"{node.name}.{key}"))
            node[key] = value

    def context(self, frame: float | None) -> float:
        return float(self.graph.frame_range[0] if frame is None else frame)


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
    def get_graph() -> dict[str, Any]:
        """The whole project: settings, and every node with its inputs and the parameters set on it
        (anything not listed is at its default)."""
        g = s.graph
        return {
            "project_file": str(s.path) if s.path else None,
            "frame_range": list(g.frame_range),
            "fps": g.fps,
            "format": list(g.format),
            "nodes": [summarize(n) for n in g.nodes],
        }

    @mcp.tool()
    def set_project(
        first_frame: int | None = None,
        last_frame: int | None = None,
        fps: float | None = None,
        width: int | None = None,
        height: int | None = None,
    ) -> dict[str, Any]:
        """Changes the project's frame range, fps and format (frame size). Leave out what stays."""
        s.checkpoint()
        g = s.graph
        first, last = g.frame_range
        g.frame_range = (first if first_frame is None else first_frame, last if last_frame is None else last_frame)
        if fps is not None:
            g.fps = fps
        w, h = g.format
        g.format = (w if width is None else width, h if height is None else height)
        return {"frame_range": list(g.frame_range), "fps": g.fps, "format": list(g.format)}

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
        its first input), so the graph is tidy when opened in puke_gui."""
        s.checkpoint()
        try:
            n = s.graph.create(type, name)
            for i, src in enumerate(inputs or []):
                if src is not None:
                    s.graph.connect(s.node(src), n, i)
            s.set_params(n, params or {})
            if position is not None:
                n.position = tuple(position)
            else:
                first = next((i for i in n.inputs if i is not None and i.position is not None), None)
                if first is not None:
                    x, y = first.position
                    n.position = (x, y + 80)
                else:
                    placed = [m.position for m in s.graph.nodes if m.position is not None]
                    n.position = (max((p[0] for p in placed), default=-150) + 150, 0)
        except Exception:
            s.graph = puke.Graph.from_json(s.history.pop())
            raise
        return summarize(n)

    @mcp.tool()
    def set_params(node: str, params: dict[str, Any]) -> dict[str, Any]:
        """Sets parameter values on a node. Setting an animated parameter removes its animation."""
        s.checkpoint()
        try:
            s.set_params(s.node(node), params)
        except Exception:
            s.graph = puke.Graph.from_json(s.history.pop())
            raise
        return summarize(s.node(node))

    @mcp.tool()
    def reset_params(node: str, names: list[str]) -> dict[str, Any]:
        """Puts parameters back to their defaults (removing any animation)."""
        s.checkpoint()
        n = s.node(node)
        for k in names:
            n.clear(k)
        return summarize(n)

    @mcp.tool()
    def set_keys(node: str, param: str, keys: list[list[Any]], interpolation: str = "smooth") -> dict[str, Any]:
        """Animates a parameter: keys are [frame, value] pairs (added to any keys already there).
        interpolation: smooth, linear or constant."""
        s.checkpoint()
        try:
            n = s.node(node)
            for frame, value in keys:
                n.set_key(param, float(frame), value, interpolation)
        except Exception:
            s.graph = puke.Graph.from_json(s.history.pop())
            raise
        return {"node": node, "param": param, "keys": n.keys(param)}

    @mcp.tool()
    def connect(source: str, target: str, input: int = 0) -> dict[str, Any]:
        """Feeds node `source` into input `input` of node `target` (Merge: 0 is B, 1 is A)."""
        s.checkpoint()
        try:
            s.graph.connect(s.node(source), s.node(target), input)
        except Exception:
            s.history.pop()
            raise
        return summarize(s.node(target))

    @mcp.tool()
    def disconnect(target: str, input: int = 0) -> dict[str, Any]:
        """Leaves input `input` of node `target` empty."""
        s.checkpoint()
        s.graph.disconnect(s.node(target), input)
        return summarize(s.node(target))

    @mcp.tool()
    def rename_node(node: str, new_name: str) -> dict[str, Any]:
        """Renames a node (names are unique)."""
        s.checkpoint()
        try:
            s.node(node).name = new_name
        except Exception:
            s.history.pop()
            raise
        return summarize(s.node(new_name))

    @mcp.tool()
    def delete_node(node: str) -> str:
        """Deletes a node. Nodes that used it have that input left empty."""
        s.checkpoint()
        n = s.node(node)
        users = [u.name for u in s.graph.consumers(n)]
        s.graph.remove(n)
        return f"deleted {node}" + (f"; inputs now empty on {', '.join(users)}" if users else "")

    @mcp.tool()
    def undo() -> str:
        """Undoes the last edit (up to 100)."""
        if not s.history:
            return "nothing to undo"
        s.graph = puke.Graph.from_json(s.history.pop())
        return f"undone ({len(s.history)} more can be)"

    # ------------------------------------------------------------ looking

    @mcp.tool()
    def image_info(node: str, frame: float | None = None) -> dict[str, Any]:
        """What a node outputs, without rendering: data window (where pixels are), display window
        (the frame), channels. Boxes are [x0, y0, x1, y1], y down, x1/y1 exclusive."""
        i = s.engine.info(s.node(node), frame=s.context(frame))
        return {"data_window": list(i.data_window), "display_window": list(i.display_window), "channels": i.channels}

    @mcp.tool(structured_output=False)  # a picture and a note, not JSON
    def view(
        node: str,
        frame: float | None = None,
        region: list[int] | None = None,
        max_size: int = 768,
        channel: str = "rgb",
        exposure: float = 0.0,
    ) -> list[Any]:
        """Renders a node and shows it as puke's viewer would (OCIO display transform), scaled down to
        fit max_size pixels. region: [x0, y0, x1, y1] in full-size pixels to look closer (default: the
        frame). channel: rgb, r, g, b or a (a shows alpha as gray). exposure: stops."""
        n = s.node(node)
        f = s.context(frame)
        full = s.engine.info(n, frame=f)
        box = puke.Box(*region) if region else full.display_window
        if box.empty():
            raise ValueError(f"nothing to show: the region {list(box)} is empty")
        scale = min(1.0, max(16, min(max_size, 2048)) / max(box.width, box.height))
        proxy = puke.Box(  # the region in the proxy's pixels, rounded outward
            math.floor(box.x0 * scale), math.floor(box.y0 * scale), math.ceil(box.x1 * scale), math.ceil(box.y1 * scale)
        )
        img = s.engine.render(n, region=proxy, frame=f, scale=scale)
        png = puke.preview_png(img, exposure=exposure, channel=channel)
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
        f = s.context(frame)
        box = puke.Box(*region) if region else s.engine.info(n, frame=f).display_window
        if box.area > 4096 * 4096:
            raise ValueError("region too big: at most 4096x4096 pixels")
        return {"region": list(box), "channels": s.engine.render(n, region=box, frame=f).stats()}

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
    def new_project() -> str:
        """Starts an empty project (undo brings the old one back)."""
        s.checkpoint()
        s.graph = puke.Graph()
        s.path = None
        return "new, empty project"

    @mcp.tool()
    def load_project(path: str) -> dict[str, Any]:
        """Opens a .puke project file (undo brings the previous project back)."""
        p = s.check_path(path, "project")
        g = puke.Graph.load(str(p))
        s.checkpoint()
        s.graph, s.path = g, p
        return get_graph()

    @mcp.tool()
    def save_project(path: str | None = None) -> str:
        """Saves the project as a .puke file (default: where it was loaded from or last saved)."""
        if path is None and s.path is None:
            raise ValueError("no file yet: give a path ending in .puke")
        p = s.check_path(path, "project") if path else s.path
        s.graph.save(str(p))
        s.path = p
        return f"saved {p}"

    @mcp.tool()
    def render_writes(
        first_frame: int | None = None, last_frame: int | None = None, writes: list[str] | None = None
    ) -> str:
        """Renders Write nodes (default: all of them) over the project's frame range, or part of it,
        writing their files."""
        nodes = [s.node(w) for w in writes] if writes else [n for n in s.graph.nodes if n.type == "Write"]
        if not nodes:
            raise ValueError("no Write nodes")
        for w in nodes:
            s.check_path(str(w["file"]), f"{w.name}.file")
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
    ap.add_argument("--project", type=Path, help="a .puke project to open")
    args = ap.parse_args(argv)
    session = Session(args.root or [Path.cwd()])
    if args.project:
        p = session.check_path(str(args.project), "project")
        session.graph, session.path = puke.Graph.load(str(p)), p
    build_server(session).run()


if __name__ == "__main__":
    main()
