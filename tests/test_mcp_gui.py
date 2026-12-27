"""The MCP server working on the project open in puke_gui (--gui): a real
puke_gui (offscreen), a real MCP client, and the socket between them.

Run by ctest: test_mcp_gui.py <puke_mcp.py> <build/python folder> <puke_gui>.
Skips (exit 77) without the MCP Python SDK.
"""

import asyncio
import base64
import json
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

try:
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
except ImportError:
    print("the MCP Python SDK isn't installed (pip install mcp): skipping")
    sys.exit(77)

SERVER, PUKE_PATH, GUI = (str(Path(a).resolve()) for a in sys.argv[1:4])
sys.path.insert(0, PUKE_PATH)
import puke  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print(f"CHECK failed: {what}", file=sys.stderr)


def field(obj, snake):
    camel = re.sub(r"_(\w)", lambda m: m.group(1).upper(), snake)
    return getattr(obj, snake, getattr(obj, camel, None))


async def main():
    root = Path(tempfile.mkdtemp(prefix="puke_mcp_gui_"))
    sock = root / "puke.sock"
    env = dict(os.environ, PYTHONPATH=PUKE_PATH, OCIO="", PUKE_SOCKET=str(sock), QT_QPA_PLATFORM="offscreen")
    params = StdioServerParameters(command=sys.executable, args=[SERVER, "--gui", "--root", str(root)], env=env,
                                   cwd=str(root))
    gui = None
    try:
        async with stdio_client(params) as (read, write), ClientSession(read, write) as session:
            await session.initialize()

            async def call(tool_, **args):
                return await session.call_tool(tool_, args)

            def text(r):
                return "".join(getattr(c, "text", "") for c in r.content)

            def data(r):
                sc = field(r, "structured_content")
                if sc is not None:
                    return sc.get("result", sc) if isinstance(sc, dict) and set(sc) == {"result"} else sc
                return json.loads(text(r))

            # puke_gui isn't running yet: the assistant is told what to ask for.
            r = await call("get_graph")
            check(field(r, "is_error") and "Listen for AI assistants" in text(r), f"not running: {text(r)}")

            gui = subprocess.Popen([GUI, "--listen"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            for _ in range(200):
                if sock.exists():
                    break
                time.sleep(0.05)
            check(sock.exists(), "puke_gui --listen made its socket")

            g = data(await call("get_graph"))
            check(g["live"] is True and g["nodes"] == [] and g["unsaved_changes"] is False, f"live: {g}")

            data(await call("set_project", first_frame=1, last_frame=10, width=64, height=36))
            r = data(await call("set_project", float_colorspace="ACEScg"))
            check(r["float_colorspace"] == "ACEScg", f"float_colorspace set in puke_gui: {r}")
            r = await call("set_project", float_colorspace="Not A Space")
            check(field(r, "is_error") and "no color space" in text(r), "an unknown float_colorspace is refused")
            c = data(await call("create_node", type="Constant", name="BG", params={"color": [0.2, 0.3, 0.4, 1]}))
            check(c["name"] == "BG" and c["params"]["color"] == [0.2, 0.3, 0.4, 1], f"created: {c}")
            gr = data(await call("create_node", type="Grade", inputs=["BG"], params={"multiply": 2.0}))
            check(gr["name"] == "Grade1" and gr["inputs"] == ["BG"], f"named by puke_gui: {gr}")
            r = await call("create_node", type="Read", params={"file": "/etc/passwd"})
            check(field(r, "is_error") and "outside" in text(r), "paths are still checked")

            # What the user is looking at.
            text(await call("show", node="Grade1", frame=3))
            g = data(await call("get_graph"))
            check(g["viewed"] == "Grade1" and g["selected"] == "Grade1" and g["current_frame"] == 3, f"shown: {g}")
            check(g["unsaved_changes"] is True, "edits are unsaved changes in puke_gui")
            r = await call("view", node="Grade1")
            check("frame 3" in text(r), f"view defaults to the user's frame: {text(r)}")
            imgs = [x for x in r.content if x.type == "image"]
            check(imgs and base64.b64decode(imgs[0].data)[:4] == b"\x89PNG", "a preview")
            st = data(await call("pixel_stats", node="Grade1", region=[1, 1, 2, 2]))["channels"]
            check(abs(st["R"]["mean"] - 0.4) < 1e-5, f"rendered from puke_gui's project: {st['R']}")

            # Undo goes through puke_gui's undo stack.
            k = data(await call("set_keys", node="Grade1", param="mix", keys=[[1, 0], [10, 1]]))
            check(len(k["keys"]) == 2, f"keys {k}")
            msg = text(await call("undo"))
            check("Assistant: animate" in msg, f"undo: {msg}")
            check("mix" not in data(await call("get_graph"))["nodes"][1].get("animated", {}), "keys undone")

            # Tracking: worked out on the server's copy, keyed in puke_gui as one undo step.
            data(await call("create_node", type="Roto", name="Dot", inputs=["BG"], params={
                "output": "rgba", "feather": 3,
                "shape": "M 22 18 C 22 21.3 19.3 24 16 24 C 12.7 24 10 21.3 10 18 C 10 14.7 12.7 12 16 12 C 19.3 12 22 14.7 22 18 Z"}))
            data(await call("create_node", type="Transform", name="Slide", inputs=["Dot"]))
            data(await call("set_keys", node="Slide", param="translate", keys=[[1, [0, 0]], [4, [6, 3]]],
                            interpolation="linear"))
            data(await call("create_node", type="Tracker", name="Track", inputs=["Slide"],
                            params={"track": [16, 18], "pattern_size": 15, "search_size": 31}))
            t = data(await call("track", node="Track", first_frame=1, last_frame=4))
            check(t["frames_tracked"] == 4 and "stopped" not in t, f"tracked in puke_gui: {t}")
            track = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track")
            check("track" in track.get("animated", {}), f"keyed in puke_gui: {track}")
            msg = text(await call("undo"))
            check("Assistant: animate Track.track" in msg, f"one undo step: {msg}")
            # Four points, keyed as one undo step; a CornerPin from them, as another.
            data(await call("set_params", node="Track", params={
                "points": 4, "track": [10, 18], "track2": [16, 12], "track3": [22, 18], "track4": [16, 24]}))
            t = data(await call("track", node="Track", first_frame=1, last_frame=4))
            check(t["points"] == 4 and t["frames_tracked"] == 4 and "stopped" not in t, f"four points: {t}")
            track = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track")
            check(set(track.get("animated", {})) == {"track", "track2", "track3", "track4"}, f"all keyed: {track}")
            data(await call("set_params", node="Track", params={"reference_frame": 1}))
            pin = data(await call("make_corner_pin", tracker="Track", name="Pin"))
            check(pin["name"] == "Pin" and set(pin.get("animated", {})) == {"to1", "to2", "to3", "to4"}, f"pin: {pin}")
            check(pin["params"]["from2"] == [16, 12], f"from the reference frame: {pin}")
            msg = text(await call("undo"))
            check("make a CornerPin from Track" in msg and "Pin" not in
                  [n["name"] for n in data(await call("get_graph"))["nodes"]], f"one undo step: {msg}")
            text(await call("undo"))  # the reference frame
            msg = text(await call("undo"))
            check("Assistant: animate Track" in msg and "track4" not in next(
                n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track").get("animated", {}),
                f"tracking four points is one undo step: {msg}")
            for n in ("Track", "Slide", "Dot"):
                text(await call("delete_node", node=n))
            # A planar track, keyed in puke_gui as one undo step, and a CornerPin from it.
            data(await call("create_node", type="AddGrain", name="Grain", inputs=["BG"],
                            params={"size": [5, 5, 5, 0], "intensity": [0.3, 0.3, 0.3, 0]}))
            data(await call("create_node", type="FrameHold", name="Still", inputs=["Grain"], params={"frame": 1}))
            data(await call("create_node", type="Transform", name="Drift", inputs=["Still"]))
            data(await call("set_keys", node="Drift", param="translate", keys=[[1, [0, 0]], [4, [3, 1.5]]],
                            interpolation="linear"))
            data(await call("create_node", type="PlanarTracker", name="Surface", inputs=["Drift"], params={
                "corner1": [12, 8], "corner2": [52, 8], "corner3": [52, 28], "corner4": [12, 28],
                "reference_frame": 1}))
            t = data(await call("track", node="Surface", first_frame=1, last_frame=4))
            check(t["frames_tracked"] == 4 and "stopped" not in t, f"planar track in puke_gui: {t}")
            pin = data(await call("make_corner_pin", tracker="Surface", name="SurfacePin"))
            check(set(pin.get("animated", {})) == {"to1", "to2", "to3", "to4"}, f"pin from the corners: {pin}")
            text(await call("undo"))
            msg = text(await call("undo"))
            check("Assistant: animate Surface" in msg and not next(
                n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Surface").get("animated"),
                f"a planar track is one undo step: {msg}")
            for n in ("Surface", "Drift", "Still", "Grain"):
                text(await call("delete_node", node=n))

            (root / "cam.json").write_text(json.dumps({"puke_camera": 1, "name": "Cam", "resolution": [1920, 1080],
                "frames": [{"frame": f, "translate": [0.1 * (f - 1), -5, 0], "rotate": [90, 0, 0], "focal_length": 50,
                            "sensor_width": 36} for f in (1, 1 + 1)]}))
            # A camera from Blender, imported in puke_gui as one undo step.
            r = data(await call("import_camera", path="cam.json"))
            check(r["camera"]["type"] == "Camera" and set(r["camera"].get("animated", {})) == {"translate_x"},
                  f"camera imported in puke_gui: {r}")
            msg = text(await call("undo"))
            check("Assistant: import a camera" in msg and r["camera"]["name"] not in
                  [n["name"] for n in data(await call("get_graph"))["nodes"]], f"one undo step: {msg}")

            # Saving; unsaved work isn't discarded unasked.
            msg = text(await call("save_project", path="live.puke"))
            check((root / "live.puke").is_file() and "live.puke" in msg, f"saved: {msg}")
            data(await call("rename_node", node="Grade1", new_name="Lift"))
            r = await call("new_project")
            check(field(r, "is_error") and "unsaved" in text(r), "unsaved changes protected")
            text(await call("new_project", discard_changes=True))
            check(data(await call("get_graph"))["nodes"] == [], "discarded when asked")
            g = data(await call("load_project", path="live.puke"))
            check([n["name"] for n in g["nodes"]] == ["BG", "Grade1"] and g["project_file"].endswith("live.puke"),
                  f"loaded in puke_gui: {g}")

            # A project with a relative Read: the server renders its copy of
            # puke_gui's project from the same folder puke_gui does.
            (root / "sub").mkdir()
            flat = puke.Graph()
            flat.connect(flat.create("Constant", color=(0.25, 0.25, 0.25, 1)),
                         w := flat.create("Write", file=str(root / "sub" / "flat.exr"), datatype="float"))
            w.execute(puke.Engine(), 1)
            rel = puke.Graph()
            rel.create("Read", "Flat", file="flat.exr")
            (root / "sub" / "rel.puke").write_text(rel.to_json())
            data(await call("load_project", path="sub/rel.puke"))
            st = data(await call("pixel_stats", node="Flat", region=[1, 1, 2, 2]))["channels"]
            check(abs(st["R"]["mean"] - 0.25) < 1e-3, f"relative Read in puke_gui's project: {st['R']}")
            data(await call("load_project", path="live.puke"))

            # puke_gui restarts: the server reconnects by itself.
            gui.terminate()
            gui.wait(10)
            gui = subprocess.Popen([GUI, "--listen", str(root / "live.puke")], env=env, stdout=subprocess.DEVNULL,
                                   stderr=subprocess.DEVNULL)
            for _ in range(200):
                if sock.exists():
                    try:
                        g = data(await call("get_graph"))
                        if g.get("nodes"):
                            break
                    except Exception:
                        pass
                time.sleep(0.05)
            g = data(await call("get_graph"))
            check([n["name"] for n in g["nodes"]] == ["BG", "Grade1"], f"after a restart: {g}")
    finally:
        if gui is not None and gui.poll() is None:
            gui.terminate()
            try:
                gui.wait(10)
            except subprocess.TimeoutExpired:
                gui.kill()

    print("MCP with puke_gui: " + ("all passed" if not failures else f"{failures} check(s) failed"))
    return failures


if __name__ == "__main__":
    sys.exit(1 if asyncio.run(main()) else 0)
