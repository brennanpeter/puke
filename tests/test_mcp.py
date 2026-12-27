"""The MCP server, through a real MCP client over stdio (as an assistant uses it).

Run by ctest: test_mcp.py <puke_mcp.py> <build/python folder>. Skips (exit
77) if the MCP Python SDK isn't installed.
"""

import asyncio
import base64
import json
import os
import re
import struct
import sys
import tempfile
import zlib
from pathlib import Path

try:
    from mcp import ClientSession, StdioServerParameters
    from mcp.client.stdio import stdio_client
except ImportError:
    print("the MCP Python SDK isn't installed (pip install mcp): skipping")
    sys.exit(77)

SERVER, PUKE_PATH = (str(Path(a).resolve()) for a in sys.argv[1:3])
sys.path.insert(0, PUKE_PATH)
import puke  # noqa: E402

failures = 0


def field(obj, snake):
    """A result field: SDK 2.x names them in snake_case, 1.x in camelCase."""
    camel = re.sub(r"_(\w)", lambda m: m.group(1).upper(), snake)
    return getattr(obj, snake, getattr(obj, camel, None))


def check(ok, what):
    global failures
    if not ok:
        failures += 1
        print(f"CHECK failed: {what}", file=sys.stderr)


def png_size(data):
    check(data[:8] == b"\x89PNG\r\n\x1a\n", "a PNG")
    return struct.unpack(">II", data[16:24])


def png_pixel(data, x, y):
    """RGB of a pixel in an 8-bit RGB PNG (as puke writes them: no interlace)."""
    w, h = png_size(data)
    pos, idat = 8, b""
    while pos < len(data):
        n, kind = struct.unpack(">I4s", data[pos : pos + 8])
        if kind == b"IDAT":
            idat += data[pos + 8 : pos + 8 + n]
        pos += 12 + n
    raw, stride, rows, prev = zlib.decompress(idat), w * 3, [], bytearray(w * 3)
    for r in range(h):
        f, line = raw[r * (stride + 1)], bytearray(raw[r * (stride + 1) + 1 : (r + 1) * (stride + 1)])
        for i in range(stride):
            a = line[i - 3] if i >= 3 else 0
            b, c = prev[i], prev[i - 3] if i >= 3 else 0
            if f == 1:
                line[i] = (line[i] + a) & 255
            elif f == 2:
                line[i] = (line[i] + b) & 255
            elif f == 3:
                line[i] = (line[i] + (a + b) // 2) & 255
            elif f == 4:
                p = a + b - c
                pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                line[i] = (line[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
        rows.append(line)
        prev = line
    return tuple(rows[y][x * 3 : x * 3 + 3])


async def main():
    root = Path(tempfile.mkdtemp(prefix="puke_mcp_test_"))
    outside = Path(tempfile.mkdtemp(prefix="puke_mcp_outside_"))
    # A short plate sequence on disk: frame f is flat 0.1 * (f - 1000).
    g = puke.Graph()
    c = g.create("Constant", color=(0.1, 0.1, 0.1, 1.0), format="custom", size=(64, 36))
    w = g.create("Write", file=str(root / "plates" / "plate.####.exr"))
    g.connect(c, w)
    e = puke.Engine()
    (root / "plates").mkdir()
    for f in (1001, 1002, 1003):
        c["color"] = (0.1 * (f - 1000),) * 3 + (1.0,)
        w.execute(e, f)
    (root / "notes.txt").write_text("not an image")

    env = dict(os.environ, PYTHONPATH=PUKE_PATH, OCIO="")
    params = StdioServerParameters(command=sys.executable, args=[SERVER, "--root", str(root)], env=env, cwd=str(root))
    async with stdio_client(params) as (read, write), ClientSession(read, write) as session:
        init = await session.initialize()
        check(field(init, "server_info").name == "puke" and "Merge" in (init.instructions or ""), "server info and instructions")

        async def call(tool_, **args):
            return await session.call_tool(tool_, args)

        def text(r):
            return "".join(getattr(c, "text", "") for c in r.content)

        def data(r):
            if field(r, "structured_content") is not None:
                sc = field(r, "structured_content")
                return sc.get("result", sc) if isinstance(sc, dict) and set(sc) == {"result"} else sc
            return json.loads(text(r))

        tools = {t.name for t in (await session.list_tools()).tools}
        expected = {"list_node_types", "describe_node_type", "color_spaces", "get_graph", "set_project", "create_node",
                    "set_params", "reset_params", "set_keys", "track", "connect", "disconnect", "rename_node", "delete_node",
                    "undo", "image_info", "view", "pixel_stats", "list_files", "new_project", "load_project",
                    "save_project", "render_writes", "list_recipes", "read_recipe", "measure_grain", "make_corner_pin"}
        check(expected <= tools, f"tools: missing {expected - tools}")

        # Learning what there is.
        types = data(await call("list_node_types"))
        merge = next((t for t in types if t["type"] == "Merge"), None)
        check(merge and "background" in merge["description"], "Merge described")
        check(merge and [i["label"] for i in merge["inputs"]] == ["B", "A"], "Merge's inputs labelled B, A")
        grade = data(await call("describe_node_type", type="Grade"))
        gain = next((p for p in grade["params"] if p["name"] == "gain"), {})
        check(gain.get("kind") == "color" and gain.get("hint"), "Grade's gain described")
        r = await call("describe_node_type", type="NoSuchNode")
        check(field(r, "is_error") and "NoSuchNode" in text(r), "an unknown type is an error")
        check("ACEScg" in data(await call("color_spaces"))["working_space"], "working space")

        # The recipe book.
        recipes = data(await call("list_recipes"))
        key = next((r for r in recipes if r["name"] == "green-screen-key"), None)
        check(key and "Keyer" in key["nodes"] and key["summary"], f"recipes listed: {recipes}")
        recipe = text(await call("read_recipe", name="green-screen-key"))
        check("## Common mistakes" in recipe and "example.puke" in recipe and '"nodes"' not in recipe,
              "a recipe read in full, without its example")
        recipe = text(await call("read_recipe", name="green-screen-key", include_example=True))
        check('"type": "Keyer"' in recipe, "a recipe read with its example comp")
        r = await call("read_recipe", name="no-such-recipe")
        check(field(r, "is_error") and "list_recipes" in text(r), "an unknown recipe is an error")

        # Finding the plates, and building a comp.
        listing = data(await call("list_files", folder="plates"))
        check(any("plate.####.exr" in l and "1001-1003" in l for l in listing), f"sequence collapsed: {listing}")
        r = await call("list_files", folder=str(outside))
        check(field(r, "is_error") and "outside" in text(r), "listing outside the roots is refused")

        data(await call("set_project", first_frame=1001, last_frame=1003, width=64, height=36))
        check(data(await call("get_graph"))["float_colorspace"] == "Linear Rec.709 (sRGB)", "float files: Rec.709")
        r = data(await call("set_project", float_colorspace="ACEScg"))
        check(r["float_colorspace"] == "ACEScg" and r["frame_range"] == [1001, 1003], f"float_colorspace set: {r}")
        r = await call("set_project", float_colorspace="Not A Space")
        check(field(r, "is_error") and "no color space" in text(r), "an unknown float_colorspace is refused")
        data(await call("set_project", float_colorspace="Linear Rec.709 (sRGB)"))
        read = data(await call("create_node", type="Read", name="Plate",
                               params={"file": "plates/plate.####.exr", "first": 1001, "last": 1003}))
        check(read["params"]["file"] == str((root / "plates" / "plate.####.exr").resolve()), "relative file made absolute")
        bg = data(await call("create_node", type="Constant", name="BG", params={"color": [0, 0, 0.5, 1]}))
        data(await call("create_node", type="Grade", name="Brighter", inputs=["Plate"], params={"multiply": 2.0}))
        comp = data(await call("create_node", type="Merge", name="Comp", inputs=["BG", "Brighter"]))
        check(comp["inputs"] == ["BG", "Brighter"], "Merge connected B, A")
        check(comp["position"][1] > bg.get("position", [0, 0])[1], "placed below its first input")
        r = await call("create_node", type="Read", name="Sneaky", params={"file": str(outside / "x.exr")})
        check(field(r, "is_error") and "outside" in text(r), "a Read outside the roots is refused")
        names = [n["name"] for n in data(await call("get_graph"))["nodes"]]
        check(names == ["Plate", "BG", "Brighter", "Comp"], f"failed create left nothing behind: {names}")

        # Looking: numbers, then a picture.
        info = data(await call("image_info", node="Comp", frame=1002))
        check(info["display_window"] == [0, 0, 64, 36] and info["channels"][:3] == ["R", "G", "B"], f"info {info}")
        check("auto_colorspace" not in info, "only Reads say what auto chose")
        info = data(await call("image_info", node="Plate", frame=1002))
        check(info.get("auto_colorspace") == {"colorspace": "Linear Rec.709 (sRGB)", "reason": "the file's chromaticities"},
              f"what a Read's auto chose: {info}")
        stats = data(await call("pixel_stats", node="Brighter", frame=1002))["channels"]
        check(abs(stats["R"]["mean"] - 0.4) < 1e-4 and stats["R"]["nonfinite"] == 0, f"stats {stats['R']}")
        one = data(await call("pixel_stats", node="Comp", frame=1003, region=[5, 5, 6, 6]))["channels"]
        check(abs(one["G"]["max"] - 0.6) < 1e-4, "one pixel sampled")
        r = await call("view", node="Comp", frame=1002)
        imgs = [c for c in r.content if c.type == "image"]
        check(len(imgs) == 1 and field(imgs[0], "mime_type") == "image/png", "view returns a PNG")
        if imgs:
            png = base64.b64decode(imgs[0].data)
            check(png_size(png) == (64, 36), f"full size when small: {png_size(png)}")
            gray = png_pixel(png, 10, 10)
            check(gray[0] == gray[1] == gray[2] and 100 < gray[0] < 255, f"a display-referred gray: {gray}")
        check("frame 1002" in text(r), "view says what it shows")
        r = await call("view", node="Comp", max_size=16, channel="a")
        png = base64.b64decode([c for c in r.content if c.type == "image"][0].data)
        check(png_size(png) == (16, 9) and png_pixel(png, 3, 3) == (255, 255, 255), "scaled down; alpha as gray")
        r = await call("view", node="Comp", region=[0, 0, 8, 8])
        png = base64.b64decode([c for c in r.content if c.type == "image"][0].data)
        check(png_size(png) == (8, 8), "a region at full size")

        # Animation, renaming, undo.
        k = data(await call("set_keys", node="Brighter", param="mix", keys=[[1001, 0.0], [1003, 1.0]]))
        check([key[0] for key in k["keys"]] == [1001.0, 1003.0], f"keys {k}")
        g2 = data(await call("get_graph"))
        brighter = next(n for n in g2["nodes"] if n["name"] == "Brighter")
        check("mix" in brighter.get("animated", {}), "animation listed")
        data(await call("rename_node", node="Brighter", new_name="Lift"))
        check(data(await call("get_graph"))["nodes"][3]["inputs"] == ["BG", "Lift"], "rename keeps connections")
        r = await call("rename_node", node="Lift", new_name="BG")
        check(field(r, "is_error"), "renaming onto a taken name is an error")
        text(await call("undo"))  # the rename
        check([n["name"] for n in data(await call("get_graph"))["nodes"]][2] == "Brighter", "undo")
        msg = text(await call("delete_node", node="Brighter"))
        check("Comp" in msg, f"delete says who lost an input: {msg}")
        await call("undo")
        check(len(data(await call("get_graph"))["nodes"]) == 4, "delete undone")

        # Tracking: a soft dot moving 2 pixels right a frame.
        data(await call("create_node", type="Roto", name="Dot", inputs=["BG"], params={
            "output": "rgba", "feather": 3,
            "shape": "M 22 18 C 22 21.3 19.3 24 16 24 C 12.7 24 10 21.3 10 18 C 10 14.7 12.7 12 16 12 C 19.3 12 22 14.7 22 18 Z"}))
        data(await call("create_node", type="Transform", name="Slide", inputs=["Dot"]))
        data(await call("set_keys", node="Slide", param="translate", keys=[[1001, [0, 0]], [1005, [8, 0]]],
                        interpolation="linear"))
        data(await call("create_node", type="Tracker", name="Track", inputs=["Slide"],
                        params={"track": [16, 18], "pattern_size": 15, "search_size": 31}))
        t = data(await call("track", node="Track", first_frame=1001, last_frame=1005))
        check(t["frames_tracked"] == 5 and t["last_frame_tracked"] == 1005 and "stopped" not in t
              and t["worst_score"] > 0.95, f"tracked: {t}")
        keys = data(await call("get_graph"))["nodes"]
        track = next(n for n in keys if n["name"] == "Track")
        check("track" in track.get("animated", {}), f"track keyed: {track}")
        r = await call("track", node="Slide", first_frame=1001, last_frame=1002)
        check(field(r, "is_error") and "only Tracker and PlanarTracker nodes track" in text(r), "only trackers track")
        msg = text(await call("undo"))
        check("track" not in next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track").get("animated", {}),
              f"tracking is one undo step: {msg}")
        # Four points (round the dot's edge), keyed as one undo step; a CornerPin from them.
        data(await call("set_params", node="Track", params={
            "points": 4, "track": [10, 18], "track2": [16, 12], "track3": [22, 18], "track4": [16, 24]}))
        t = data(await call("track", node="Track", first_frame=1001, last_frame=1005))
        check(t["points"] == 4 and t["frames_tracked"] == 5 and "stopped" not in t, f"four points: {t}")
        tr = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track")
        check(set(tr.get("animated", {})) == {"track", "track2", "track3", "track4"}, f"all keyed: {tr}")
        data(await call("set_params", node="Track", params={"reference_frame": 1001}))
        pin = data(await call("make_corner_pin", tracker="Track"))
        check(pin["type"] == "CornerPin" and set(pin.get("animated", {})) == {"to1", "to2", "to3", "to4"}
              and pin["params"]["from3"] == [22, 18], f"a CornerPin from the tracks: {pin}")
        text(await call("undo"))
        check(not any(n["type"] == "CornerPin" for n in data(await call("get_graph"))["nodes"]), "one undo step")
        text(await call("undo"))  # the reference frame
        text(await call("undo"))  # the tracking
        tr = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Track")
        check(not tr.get("animated"), f"tracking four points is one undo step: {tr}")
        data(await call("set_params", node="Track", params={"points": 2}))
        r = await call("make_corner_pin", tracker="Track")
        check(field(r, "is_error") and "four points" in text(r), "a corner pin needs four points")
        for n in ("Track", "Slide", "Dot"):
            text(await call("delete_node", node=n))

        # A planar track: a grainy (textured) frame drifting 1 pixel right and half down a frame.
        data(await call("create_node", type="AddGrain", name="Grain", inputs=["BG"],
                        params={"size": [5, 5, 5, 0], "intensity": [0.3, 0.3, 0.3, 0]}))
        data(await call("create_node", type="FrameHold", name="Still", inputs=["Grain"], params={"frame": 1001}))
        data(await call("create_node", type="Transform", name="Drift", inputs=["Still"]))
        data(await call("set_keys", node="Drift", param="translate", keys=[[1001, [0, 0]], [1005, [4, 2]]],
                        interpolation="linear"))
        data(await call("create_node", type="PlanarTracker", name="Surface", inputs=["Drift"], params={
            "corner1": [12, 8], "corner2": [52, 8], "corner3": [52, 28], "corner4": [12, 28],
            "reference_frame": 1001}))
        t = data(await call("track", node="Surface", first_frame=1001, last_frame=1005))
        check(t["points"] == 4 and t["frames_tracked"] == 5 and "stopped" not in t and t["worst_score"] > 0.95,
              f"planar track: {t}")
        sf = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Surface")
        check(set(sf.get("animated", {})) == {"corner1", "corner2", "corner3", "corner4"}, f"corners keyed: {sf}")
        pin = data(await call("make_corner_pin", tracker="Surface"))
        check(pin["type"] == "CornerPin" and set(pin.get("animated", {})) == {"to1", "to2", "to3", "to4"}
              and pin["params"]["from3"] == [52, 28], f"a CornerPin from the corners: {pin}")
        text(await call("undo"))
        text(await call("undo"))  # the tracking
        sf = next(n for n in data(await call("get_graph"))["nodes"] if n["name"] == "Surface")
        check(not sf.get("animated"), f"a planar track is one undo step: {sf}")
        for n in ("Surface", "Drift", "Still", "Grain"):
            text(await call("delete_node", node=n))

        (root / "cam.json").write_text(json.dumps({"puke_camera": 1, "name": "Cam", "resolution": [1080, 1080],
            "frames": [{"frame": f, "translate": [0.1 * (f - 1001), -5, 0], "rotate": [90, 0, 0], "focal_length": 50,
                        "sensor_width": 36} for f in (1001, 1001 + 1)]}))
        # A camera from Blender, and a card seen through it.
        r = data(await call("import_camera", path="cam.json", name="Shot"))
        check(r["camera"]["type"] == "Camera" and r["frames"] == [1001, 1002]
              and set(r["camera"].get("animated", {})) == {"translate_x"} and "warning" in r
              and "64x36" in r["warning"], f"camera imported: {r}")
        data(await call("create_node", type="Card", name="Sign", inputs=["BG", "Shot"], params={"rotate_x": 90}))
        info = data(await call("image_info", node="Sign", frame=1001))
        check(0 < info["data_window"][0] < 32 < info["data_window"][2] < 64, f"the card, in the middle: {info}")
        r = await call("import_camera", path=str(outside / "cam.json"))
        check(field(r, "is_error") and "outside" in text(r), "a camera file outside the roots is refused")
        text(await call("undo"))
        text(await call("undo"))
        check("Shot" not in [n["name"] for n in data(await call("get_graph"))["nodes"]], "importing is one undo step")

        # Saving, loading, rendering.
        r = await call("save_project")
        check(field(r, "is_error") and "path" in text(r), "saving needs a path first")
        text(await call("save_project", path="shot.puke"))
        check((root / "shot.puke").is_file() and puke.Graph.load(str(root / "shot.puke")).find("Comp"), "saved")
        r = await call("save_project", path=str(outside / "x.puke"))
        check(field(r, "is_error") and not (outside / "x.puke").exists(), "saving outside the roots is refused")
        data(await call("create_node", type="Write", name="Out", inputs=["Comp"], params={"file": "out/comp.####.exr"}))
        (root / "out").mkdir()
        msg = text(await call("render_writes", first_frame=1001, last_frame=1002))
        check("Out" in msg and (root / "out" / "comp.1002.exr").is_file() and not (root / "out" / "comp.1003.exr").exists(),
              f"rendered: {msg}")
        text(await call("new_project"))
        check(data(await call("get_graph"))["nodes"] == [], "new project")
        g3 = data(await call("load_project", path="shot.puke"))
        check(len(g3["nodes"]) == 4 and g3["project_file"].endswith("shot.puke"), "loaded")

        # A project's relative paths are taken from its own folder, through
        # undo too, and Writes are checked where they'll write.
        (root / "sub").mkdir()
        rel = puke.Graph()
        rel.frame_range = (1001, 1003)
        rp = rel.create("Read", "Plate", file="../plates/plate.####.exr", first=1001, last=1003)
        rel.connect(rp, rel.create("Write", "Out", file="out/rel.####.exr"))
        (root / "sub" / "rel.puke").write_text(rel.to_json())
        data(await call("load_project", path="sub/rel.puke"))
        st = data(await call("pixel_stats", node="Plate", frame=1002))["channels"]
        check(abs(st["R"]["mean"] - 0.2) < 1e-3, f"relative Read from the project's folder: {st['R']}")
        data(await call("rename_node", node="Plate", new_name="Plate2"))
        text(await call("undo"))
        st = data(await call("pixel_stats", node="Plate", frame=1003))["channels"]
        check(abs(st["R"]["mean"] - 0.3) < 1e-3, f"and after an undo: {st['R']}")
        text(await call("render_writes", first_frame=1002, last_frame=1002))
        check((root / "sub" / "out" / "rel.1002.exr").is_file() and not (root / "out" / "rel.1002.exr").exists(),
              "a relative Write writes into the project's folder")

        # Measuring grain, and AddGrain settings that match it.
        data(await call("create_node", type="Constant", name="Gray",
                        params={"color": [0.72, 0.72, 0.72, 1], "format": "custom", "size": [128, 128]}))
        data(await call("create_node", type="AddGrain", name="Grain", inputs=["Gray"],
                        params={"size": [2, 2, 2, 0], "intensity": [0.01, 0.01, 0.01, 0], "response": 1}))
        g = data(await call("measure_grain", node="Grain", region=[0, 0, 128, 128], response=1))
        noise, match = g["channels"]["G"]["noise"], g["addgrain"]
        check(abs(noise - 0.04) < 0.004, f"grain measured: {g['channels']['G']}")  # 0.01 * (0.72 / 0.18)
        check(abs(match["intensity"][1] - 0.01) < 0.001 and abs(match["size"][1] - 2) < 0.3 and match["response"] == 1,
              f"matching AddGrain settings: {match}")
        r = await call("measure_grain", node="Grain", region=[0, 0, 20, 128])
        check(field(r, "is_error") and "24 pixels" in text(r), "too small a patch is refused")

    print("MCP: " + ("all passed" if not failures else f"{failures} check(s) failed"))
    return failures


if __name__ == "__main__":
    sys.exit(1 if asyncio.run(main()) else 0)
