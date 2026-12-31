"""Tests for the puke Python module.

Run by ctest with PYTHONPATH pointing at the built module, or by hand:
    PYTHONPATH=build/python python3 tests/test_python.py
numpy is optional; the tests that need it are skipped without it.
"""

import gc
import os
import json
import shutil
import struct
import tempfile
import unittest
import zlib

import puke

try:
    import numpy as np
except ImportError:
    np = None


def write_png(path, width, height, pixel):
    """Writes an 8-bit RGBA PNG; pixel(x, y) returns 4 ints in 0..255."""
    rows = b"".join(
        b"\x00" + bytes(v for x in range(width) for v in pixel(x, y)) for y in range(height)
    )

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n")
        f.write(chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)))
        f.write(chunk(b"IDAT", zlib.compress(rows)))
        f.write(chunk(b"IEND", b""))


def test_pixel(x, y):
    return (x * 10 % 256, y * 20 % 256, 128, 255)


class TempDirTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="puke_python_test_")
        self.png = os.path.join(self.dir, "in.png")
        write_png(self.png, 16, 8, test_pixel)

    def tearDown(self):
        shutil.rmtree(self.dir, ignore_errors=True)

    def path(self, name):
        return os.path.join(self.dir, name)


class GraphTests(unittest.TestCase):
    def test_node_types(self):
        types = puke.node_types()
        builtin = ["AddGrain", "Backdrop", "Blur", "Camera", "Card", "ColorSpace", "Constant", "CornerPin", "Crop", "Denoise", "Despill", "Erode", "FrameBlend", "FrameHold", "Grade", "HDRMerge", "Keyer", "LensDistortion", "LightWrap", "Merge", "MotionVectors", "PlanarTracker", "Premult", "Read", "Reformat", "Retime", "Roto", "STMap", "Shuffle", "Stitch360", "TimeBlur", "TimeOffset", "Tracker", "Transform", "Unpremult", "VectorBlur", "VectorWarp", "Write"]
        self.assertEqual(types[:len(builtin)], builtin)
        self.assertTrue(all(t.startswith("ofx:") for t in types[len(builtin):]))

    def test_create_names_and_params(self):
        g = puke.Graph()
        a = g.create("Grade")
        b = g.create("Grade", gain=1.5, channels="rgba")
        c = g.create("Grade", "Hero")
        self.assertEqual([a.name, b.name, c.name], ["Grade1", "Grade2", "Hero"])
        self.assertEqual(a.type, "Grade")
        self.assertEqual(b.params, {"gain": 1.5, "channels": "rgba"})
        self.assertEqual(len(g), 3)
        self.assertIn("Hero", g)
        self.assertEqual(g["Hero"], c)
        self.assertEqual(g.find("Nope"), None)
        with self.assertRaises(KeyError):
            g["Nope"]
        with self.assertRaisesRegex(puke.Error, "a node named 'Hero' already exists"):
            g.create("Grade", "Hero")
        with self.assertRaisesRegex(puke.Error, "unknown node type 'Defocus'"):
            g.create("Defocus")
        # A failed create adds nothing.
        self.assertEqual(len(g), 3)

    def test_param_types(self):
        n = puke.Graph().create("Transform")
        n["flag"] = True
        n["count"] = 3
        n["amount"] = 0.5
        n["filter"] = "cubic"
        n["translate"] = [10, -2]
        n["tint"] = (0.1, 0.2, 0.3, 1)
        self.assertIs(n["flag"], True)
        self.assertEqual(type(n["count"]), int)
        self.assertEqual(type(n["amount"]), float)
        self.assertEqual(n["translate"], (10.0, -2.0))
        self.assertEqual(n["tint"], (0.1, 0.2, 0.3, 1.0))
        self.assertTrue("filter" in n and "nope" not in n)
        self.assertEqual(n.get("nope", 7), 7)
        with self.assertRaises(KeyError):
            n["nope"]

        with self.assertRaisesRegex(TypeError, "must be a bool, int, float, str"):
            n["bad"] = None
        with self.assertRaisesRegex(TypeError, "got 3 numbers"):
            n["bad"] = (1, 2, 3)
        with self.assertRaisesRegex(ValueError, "32-bit"):
            n["bad"] = 2**40
        self.assertNotIn("bad", n)

        # set() is all or nothing.
        self.assertEqual(n.set(rotate=45.0, scale=2), n)  # handles compare with ==, not "is"
        with self.assertRaises(TypeError):
            n.set(rotate=10.0, scale=object())
        self.assertEqual(n["rotate"], 45.0)

    def test_specs_and_positions(self):
        g = puke.Graph()
        grade = g.create("Grade")
        specs = {s["name"]: s for s in grade.param_specs}
        self.assertEqual(specs["gain"]["kind"], "color")
        self.assertEqual(specs["gain"]["default"], (1.0, 1.0, 1.0, 1.0))
        self.assertEqual(specs["channels"]["options"], ["rgb", "rgba"])
        grade["mix"] = 0.5
        grade.clear("mix")
        self.assertNotIn("mix", grade)
        self.assertIsNone(grade.position)
        grade.position = (10, 20)
        self.assertEqual(grade.position, (10.0, 20.0))
        self.assertIn('"position"', g.to_json())

    @unittest.skipUnless(np, "needs numpy")
    def test_numpy_params(self):
        n = puke.Graph().create("Transform")
        n.set(count=np.int64(4), amount=np.float32(0.25), translate=np.array([1.5, 2.5]))
        self.assertEqual((n["count"], n["amount"], n["translate"]), (4, 0.25, (1.5, 2.5)))

    def test_connections(self):
        g = puke.Graph()
        read = g.create("Read")
        grade = g.create("Grade")
        merge = g.create("Merge")
        g.connect(read, grade)
        g.connect(grade, merge, 0)
        g.connect(read, merge, 1)
        self.assertEqual(merge.inputs, [grade, read])
        self.assertEqual(grade.input(0), read)
        self.assertEqual(set(g.consumers(read)), {grade, merge})
        self.assertTrue(merge.input_optional(1) and not merge.input_optional(0))

        with self.assertRaisesRegex(puke.Error, "would create a cycle"):
            g.connect(merge, grade)
        with self.assertRaisesRegex(puke.Error, "out of range"):
            g.connect(read, grade, 3)
        other = puke.Graph().create("Grade")
        with self.assertRaisesRegex(puke.Error, "does not belong to this graph"):
            g.connect(other, merge, 1)

        g.disconnect(merge, 1)
        self.assertEqual(merge.input(1), None)

    def test_removed_nodes(self):
        g = puke.Graph()
        read = g.create("Read")
        grade = g.create("Grade")
        g.connect(read, grade)
        g.remove(read)
        self.assertEqual(grade.input(0), None)
        self.assertEqual(repr(read), "<removed node>")
        with self.assertRaisesRegex(puke.Error, "removed from its graph"):
            read.name
        with self.assertRaisesRegex(puke.Error, "removed from its graph"):
            read["file"] = "x.exr"
        # A new node with the same name is a different node.
        again = g.create("Read", "Read1")
        self.assertNotEqual(again, read)

    def test_nodes_keep_their_graph_alive(self):
        g = puke.Graph()
        node = g.create("Grade", gain=2.0)
        del g
        gc.collect()
        self.assertEqual(node["gain"], 2.0)
        self.assertEqual(len(node.graph), 1)


class BoxTests(unittest.TestCase):
    def test_box(self):
        b = puke.Box(1, 2, 5, 10)
        self.assertEqual((b.width, b.height, b.area), (4, 8, 32))
        self.assertEqual(b, (1, 2, 5, 10))
        self.assertEqual(tuple(b), (1, 2, 5, 10))
        self.assertEqual(b.intersect((3, 0, 20, 4)), (3, 2, 5, 4))
        self.assertEqual(b.unite((0, 0, 1, 1)), (0, 0, 5, 10))
        self.assertEqual(b.padded(1), (0, 1, 6, 11))
        self.assertTrue(puke.Box().empty() and b.contains(1, 2) and not b.contains(5, 2))
        self.assertEqual(repr(b), "Box(1, 2, 5, 10)")
        self.assertEqual(len({puke.Box(0, 0, 1, 1), puke.Box(0, 0, 1, 1)}), 1)


class RenderTests(TempDirTest):
    def test_info_and_render(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png, colorspace="Raw")  # raw values: no sRGB decode
        e = puke.Engine(threads=2, tile_size=4)
        info = e.info(read)
        self.assertEqual(info.data_window, (0, 0, 16, 8))
        self.assertEqual(info.channels, ["R", "G", "B", "A"])

        img = e.render(read)  # default region: the data window
        self.assertEqual((img.region, img.width, img.height), ((0, 0, 16, 8), 16, 8))
        r, gch, b, a = img.pixel(3, 2)
        self.assertAlmostEqual(r, 30 / 255, places=5)
        self.assertAlmostEqual(gch, 40 / 255, places=5)
        self.assertEqual(img.pixel(100, 100), (0.0, 0.0, 0.0, 0.0))
        self.assertEqual(img.channel_index("A"), 3)

        # Any region, zero outside the data window.
        part = e.render(read, region=(-2, -2, 2, 2))
        self.assertEqual(part.region, (-2, -2, 2, 2))
        self.assertEqual(part.pixel(-1, -1), (0.0, 0.0, 0.0, 0.0))
        self.assertEqual(part.pixel(1, 1), img.pixel(1, 1))

    def test_memoryview_without_numpy(self):
        read = puke.Graph().create("Read", file=self.png, colorspace="Raw")
        mv = memoryview(puke.Engine().render(read))
        self.assertEqual((mv.shape, mv.format, mv.readonly), ((8, 16, 4), "f", True))
        self.assertAlmostEqual(mv[2, 3, 0], 30 / 255, places=5)

    @unittest.skipUnless(np, "needs numpy")
    def test_numpy_view(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png, colorspace="Raw")
        xf = g.create("Transform", translate=(5, 3), filter="nearest")
        g.connect(read, xf)
        img = puke.Engine().render(xf)
        a = np.asarray(img)
        self.assertEqual((a.shape, a.dtype), ((8, 16, 4), np.float32))
        self.assertFalse(a.flags.writeable)
        # Index [row, col] is pixel (x0 + col, y0 + row): the data window moved by (5, 3).
        self.assertEqual(img.region, (5, 3, 21, 11))
        self.assertAlmostEqual(float(a[2 - 0, 3 - 0, 0]), 30 / 255, places=5)
        self.assertEqual(tuple(float(v) for v in a[2, 3]), img.pixel(5 + 3, 3 + 2))
        # A view, not a copy, and it keeps the image alive.
        self.assertTrue(np.shares_memory(a, np.asarray(img)))
        del img
        gc.collect()
        self.assertAlmostEqual(float(a[2, 3, 0]), 30 / 255, places=5)

    def test_cache_and_stats(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png)
        grade = g.create("Grade", gain=2.0)
        g.connect(read, grade)
        e = puke.Engine(tile_size=4, cache_bytes=16 << 20)
        self.assertEqual(e.cache_bytes, 16 << 20)
        e.render(grade)
        self.assertEqual(e.last_stats.tiles_from_cache, 0)
        self.assertGreater(e.cache_bytes_used, 0)
        e.render(grade)
        self.assertEqual(e.last_stats.tiles_computed, 0)
        self.assertEqual(e.last_stats.tiles_from_cache, (16 // 4) * (8 // 4))
        grade["gain"] = 3.0
        e.render(grade)
        self.assertEqual(e.last_stats.nodes_computed, 1)  # only the Grade
        e.cache_bytes = 0
        self.assertEqual(e.cache_bytes_used, 0)

    def test_render_in_threads_while_editing(self):
        # Renders release the GIL and work from a snapshot: other threads can
        # keep editing the graph, and several engines can render at once.
        import threading
        g = puke.Graph()
        read = g.create("Read", file=self.png, colorspace="Raw")
        grade = g.create("Grade", multiply=1.0)
        g.connect(read, grade)
        errors, results = [], []

        def worker():
            e = puke.Engine(threads=2, tile_size=4)
            try:
                for _ in range(20):
                    results.append(e.render(grade).pixel(3, 2)[0])
            except Exception as ex:  # pragma: no cover
                errors.append(ex)

        threads = [threading.Thread(target=worker) for _ in range(3)]
        for t in threads:
            t.start()
        for i in range(200):
            grade["multiply"] = 1.0 + (i % 2)  # flips between 1 and 2
        for t in threads:
            t.join()
        self.assertEqual(errors, [])
        base = 30 / 255
        self.assertTrue(all(abs(v - base) < 1e-5 or abs(v - 2 * base) < 1e-5 for v in results))

    def test_write_and_read_back(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png, colorspace="Raw")
        grade = g.create("Grade", multiply=0.5)
        write = g.create("Write", file=self.path("out/out.####.exr"), datatype="float")
        g.connect(read, grade)
        g.connect(grade, write)
        e = puke.Engine()
        written = write.execute(e, frame=7)
        self.assertEqual(written, self.path("out/out.0007.exr"))
        self.assertTrue(os.path.exists(written))

        check = g.create("Read", file=self.path("out/out.####.exr"))
        back = e.render(check, frame=7)
        self.assertAlmostEqual(back.pixel(3, 2)[0], 0.5 * 30 / 255, places=5)
        self.assertAlmostEqual(back.pixel(3, 2)[3], 1.0, places=5)  # Grade leaves alpha by default

        with self.assertRaisesRegex(TypeError, "only Write nodes can be executed"):
            grade.execute(e)

    def test_errors(self):
        g = puke.Graph()
        grade = g.create("Grade")
        e = puke.Engine()
        with self.assertRaisesRegex(puke.Error, "Grade1: input 0 is not connected"):
            e.render(grade)
        read = g.create("Read", file=self.path("missing.exr"))
        g.connect(read, grade)
        with self.assertRaisesRegex(puke.Error, "Read1: cannot open"):
            e.render(grade)
        self.assertTrue(issubclass(puke.Error, Exception))
        with self.assertRaises(ValueError):
            puke.Engine(threads=-1)
        with self.assertRaisesRegex(puke.Error, "tile size"):
            puke.Engine(tile_size=0)


class ColorTests(TempDirTest):
    def test_config(self):
        c = puke.ColorConfig.current()
        self.assertEqual(c.source, "built-in")  # ctest clears $OCIO
        self.assertEqual(c.working_space, "ACEScg")
        self.assertIn("sRGB - Texture", c.color_spaces)
        self.assertTrue(c.has("matte_paint") and not c.has("nope"))
        self.assertEqual(c.resolve("matte_paint"), "sRGB - Texture")
        with self.assertRaisesRegex(puke.Error, "unknown color space 'nope'"):
            c.resolve("nope")
        with self.assertRaisesRegex(puke.Error, "OCIO config"):
            puke.ColorConfig.from_file(self.path("missing.ocio"))

    def test_png_is_srgb_by_default(self):
        # Reading an 8-bit file decodes sRGB into the working space: the same
        # as reading it raw and converting with a ColorSpace node.
        g = puke.Graph()
        auto = g.create("Read", file=self.png)
        raw = g.create("Read", file=self.png, colorspace="Raw")
        cs = g.create("ColorSpace", **{"in": "sRGB - Texture", "out": "ACEScg"})
        g.connect(raw, cs)
        e = puke.Engine()
        a, b = e.render(auto), e.render(cs)
        for x, y in [(0, 0), (3, 2), (15, 7)]:
            for va, vb in zip(a.pixel(x, y), b.pixel(x, y)):
                self.assertAlmostEqual(va, vb, places=6)
        self.assertNotAlmostEqual(a.pixel(3, 2)[1], raw_value := 40 / 255, places=3)
        self.assertAlmostEqual(e.render(raw).pixel(3, 2)[1], raw_value, places=5)

    def test_round_trip_through_png(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png)
        write = g.create("Write", file=self.path("rt.png"), datatype="uint8")
        g.connect(read, write)
        e = puke.Engine()
        write.execute(e)
        back = g.create("Read", file=self.path("rt.png"))
        raw = g.create("Read", file=self.path("rt.png"), colorspace="Raw")
        # The file holds the original 8-bit values again...
        self.assertAlmostEqual(e.render(raw).pixel(3, 2)[0], 30 / 255, places=5)
        # ...and reads back to the same working-space pixels.
        for va, vb in zip(e.render(back).pixel(3, 2), e.render(read).pixel(3, 2)):
            self.assertAlmostEqual(va, vb, places=3)


class OfxTests(TempDirTest):
    """Uses the test plugins in tests/ofx (ctest sets $OFX_PLUGIN_PATH)."""

    def test_plugin_node(self):
        self.assertIn("ofx:org.puke.test.Gain", puke.node_types())
        g = puke.Graph()
        read = g.create("Read", file=self.png, colorspace="Raw")
        gain = g.create("ofx:org.puke.test.Gain", gain=2.0)
        self.assertEqual(gain.name, "Gain1")
        self.assertEqual(gain.type, "ofx:org.puke.test.Gain")
        g.connect(read, gain)
        e = puke.Engine(tile_size=4)
        self.assertAlmostEqual(e.render(gain).pixel(3, 2)[0], 2 * 30 / 255, places=5)
        gain["mode"] = "add"
        self.assertAlmostEqual(e.render(gain).pixel(3, 2)[0], 30 / 255 + 2, places=5)

        gain["fail"] = True
        with self.assertRaisesRegex(puke.Error, "gain plugin asked to fail"):
            e.render(gain)
        # A generator makes the graph's project format.
        g.format = (16, 8)
        gen = g.create("ofx:org.puke.test.Generator")
        img = e.render(gen)
        self.assertEqual(img.region, puke.Box(0, 0, 16, 8))
        self.assertEqual(img.pixel(0, 0)[3], 8.0)


class ProjectTests(TempDirTest):
    def test_save_and_load(self):
        g = puke.Graph()
        read = g.create("Read", file=self.png)
        grade = g.create("Grade", gain=(2.0, 1.0, 0.5, 1.0), multiply=2.0, gamma=1)
        g.connect(read, grade)
        path = self.path("shot.puke")
        g.save(path)
        self.assertFalse(os.path.exists(path + ".partial"))

        back = puke.Graph.load(path)
        self.assertEqual([n.name for n in back.nodes], ["Read1", "Grade1"])
        self.assertEqual(back["Grade1"].params, grade.params)
        self.assertEqual(type(back["Grade1"]["gamma"]), int)  # types survive
        self.assertEqual(back["Grade1"].input(0), back["Read1"])
        self.assertEqual(back.to_json(), g.to_json())

        # Relative paths are taken from the project's folder: loading or
        # saving sets it.
        self.assertEqual(str(back.folder), os.path.dirname(os.path.abspath(path)))
        self.assertEqual(str(g.folder), str(back.folder))
        fresh = puke.Graph()
        self.assertEqual(str(fresh.folder), ".")  # empty: the working directory
        rel = fresh.create("Read", file=os.path.basename(self.png))
        fresh.folder = os.path.dirname(self.png)
        self.assertEqual(bytes(memoryview(puke.Engine().render(rel))), bytes(memoryview(puke.Engine().render(read))))

        # Same pixels from the loaded graph.
        e = puke.Engine()
        a, b = e.render(grade), e.render(back["Grade1"])
        self.assertEqual(bytes(memoryview(a)), bytes(memoryview(b)))

    def test_frame_range_and_fps(self):
        g = puke.Graph()
        self.assertEqual((g.frame_range, g.fps), ((1, 1), 24.0))
        g.frame_range = (1001, 1100)
        g.fps = 25
        back = puke.Graph.from_json(g.to_json())
        self.assertEqual((back.frame_range, back.fps), ((1001, 1100), 25.0))
        with self.assertRaisesRegex(puke.Error, "before the first"):
            g.frame_range = (10, 5)
        self.assertEqual(g.frame_range, (1001, 1100))

    def test_float_colorspace(self):
        g = puke.Graph()
        self.assertEqual(g.float_colorspace, "Linear Rec.709 (sRGB)")
        g.float_colorspace = "ACEScg"
        self.assertEqual(puke.Graph.from_json(g.to_json()).float_colorspace, "ACEScg")
        with self.assertRaisesRegex(puke.Error, "can't be empty"):
            g.float_colorspace = ""
        self.assertEqual(g.float_colorspace, "ACEScg")

    def test_auto_colorspace(self):
        # Write tags EXRs with the project's float color space; Read's auto finds it.
        g = puke.Graph()
        g.float_colorspace = "ACEScg"
        c = g.create("Constant", format="custom", size=(4, 4))
        w = g.create("Write", file=os.path.join(self.dir, "tagged.exr"))
        g.connect(c, w)
        w.execute(puke.Engine())
        r = puke.Graph().create("Read", file=os.path.join(self.dir, "tagged.exr"))
        self.assertEqual(r.auto_colorspace(), {"colorspace": "ACEScg", "reason": "the file's chromaticities"})
        r["colorspace"] = "ACEScg"
        self.assertIsNone(r.auto_colorspace())
        self.assertIsNone(c.auto_colorspace())

    def test_reload(self):
        # A file replaced keeping its size and time looks unchanged (its open
        # file is used again) until the Read is reloaded.
        path = os.path.join(self.dir, "reloaded.exr")

        def write(value, name):
            c = puke.Graph().create("Constant", format="custom", size=(4, 4), color=(value, value, value, 1))
            w = c.graph.create("Write", file=os.path.join(self.dir, name), compression="none")
            c.graph.connect(c, w)
            w.execute(puke.Engine())
            return os.path.join(self.dir, name)

        write(0.25, "reloaded.exr")
        stamp = os.stat(path).st_mtime_ns
        r = puke.Graph().create("Read", file=path)
        e = puke.Engine()
        self.assertAlmostEqual(e.render(r).pixel(1, 1)[0], 0.25, places=5)
        fresh = write(0.75, "reloaded.new.exr")
        os.utime(fresh, ns=(stamp, stamp))
        os.replace(fresh, path)
        self.assertAlmostEqual(e.render(r).pixel(1, 1)[0], 0.25, places=5)
        r.reload()
        self.assertAlmostEqual(e.render(r).pixel(1, 1)[0], 0.75, places=5)
        with self.assertRaisesRegex(TypeError, "only Read nodes can be reloaded"):
            puke.Graph().create("Grade").reload()

    def test_ctrl_c(self):
        # Ctrl+C stops a long render or Write within about a tile's work and
        # raises KeyboardInterrupt; the engine renders on afterwards.
        import _thread
        import threading
        import time

        g = puke.Graph()
        c = g.create("Constant", format="custom", size=(2048, 1024), color=(0.5, 0.5, 0.5, 1))
        slow = g.create("Erode", size=1000)  # minutes on one thread
        g.connect(c, slow)
        w = g.create("Write", file=os.path.join(self.dir, "out.exr"))
        g.connect(slow, w)
        e = puke.Engine(threads=1)
        for run in (lambda: e.render(slow), lambda: w.execute(e)):
            timer = threading.Timer(0.3, _thread.interrupt_main)
            start = time.monotonic()
            timer.start()
            try:
                with self.assertRaises(KeyboardInterrupt):
                    run()
            finally:
                timer.cancel()
                timer.join()
            self.assertLess(time.monotonic() - start, 10)
        self.assertEqual(os.listdir(self.dir), ["in.png"])  # nothing written, nor left part way
        self.assertAlmostEqual(e.render(c, region=puke.Box(0, 0, 2, 2)).pixel(1, 1)[0], 0.5, places=5)

    def test_format(self):
        # Renders use the node's graph's project format.
        g = puke.Graph()
        self.assertEqual(g.format, (1920, 1080))
        c = g.create("Constant", "C")
        c["color"] = (0.5, 0.5, 0.5, 1)
        g.format = (64, 32)
        e = puke.Engine()
        self.assertEqual(e.info(c).display_window, puke.Box(0, 0, 64, 32))
        img = e.render(c)
        self.assertEqual(img.region, puke.Box(0, 0, 64, 32))
        self.assertEqual(puke.Graph.from_json(g.to_json()).format, (64, 32))
        with self.assertRaisesRegex(puke.Error, "the format \\(0x32\\) must be"):
            g.format = (0, 32)

    def test_animation(self):
        g = puke.Graph()
        n = g.create("Grade", "G")
        n["multiply"] = 2.0
        self.assertFalse(n.animated("multiply"))
        n.set_key("multiply", 1, 1.0, "linear")
        n.set_key("multiply", 11, 3.0)
        self.assertTrue(n.animated("multiply") and "multiply" in n)
        self.assertEqual(n.keys("multiply"), [(1.0, 1.0, "linear"), (11.0, 3.0, "smooth")])
        self.assertAlmostEqual(n.value_at("multiply", 6), 2.0)
        with self.assertRaisesRegex(puke.Error, "'multiply' is animated; read it with value_at"):
            n["multiply"]
        with self.assertRaisesRegex(puke.Error, "is animated"):
            n.get("multiply")
        with self.assertRaisesRegex(puke.Error, "unknown interpolation 'cubic'"):
            n.set_key("multiply", 5, 1.0, "cubic")
        # Tangents.
        self.assertIsNone(n.slope("multiply", 11))
        n.set_slope("multiply", 11, 0.5)
        self.assertEqual(n.slope("multiply", 11), 0.5)
        with self.assertRaisesRegex(puke.Error, "a slope needs 1 number"):
            n.set_slope("multiply", 11, (1, 2))
        # Saved and loaded.
        back = puke.Graph.from_json(g.to_json())
        self.assertEqual(back["G"].slope("multiply", 11), 0.5)
        self.assertEqual(back["G"].keys("multiply"), n.keys("multiply"))
        # Removing keys; the last one gone leaves it unset.
        self.assertTrue(n.remove_key("multiply", 1))
        self.assertFalse(n.remove_key("multiply", 1))
        self.assertTrue(n.remove_key("multiply", 11))
        self.assertFalse(n.animated("multiply") or "multiply" in n)
        with self.assertRaises(KeyError):
            n.value_at("multiply", 1)
        # Setting a plain value replaces animation.
        n.set_key("gamma", 1, 1.0)
        n["gamma"] = 2.0
        self.assertFalse(n.animated("gamma"))
        self.assertEqual(n["gamma"], 2.0)
        self.assertEqual(n.keys("gamma"), [])
        # Whole numbers for a float parameter interpolate between them.
        r = g.create("Retime", mode="frame")
        r.set_key("frame", 300, 300, "linear")
        r.set_key("frame", 302, 301)
        self.assertEqual(r.value_at("frame", 301), 300.5)

    def test_track(self):
        # A soft disc moving 2 pixels right and 1 down a frame.
        g = puke.Graph()
        g.format = (96, 64)
        bg = g.create("Constant", "BG")
        disc = g.create("Roto", "Disc", output="rgba", feather=4,
                        shape="M 50 30 C 50 35.5 45.5 40 40 40 C 34.5 40 30 35.5 30 30 "
                              "C 30 24.5 34.5 20 40 20 C 45.5 20 50 24.5 50 30 Z")
        g.connect(bg, disc)
        move = g.create("Transform", "Move")
        g.connect(disc, move)
        move.set_key("translate", 1, (0, 0), "linear")
        move.set_key("translate", 9, (16, 8), "linear")
        t = g.create("Tracker", "T")
        g.connect(move, t)
        t["track"] = (40, 30)
        r = t.track(1, 9)
        self.assertEqual(r["stopped"], "")
        self.assertEqual([k[0] for k in r["keys"]], [float(f) for f in range(1, 10)])
        for frame, [(x, y)], score in r["keys"]:
            self.assertAlmostEqual(x, 40 + 2 * (frame - 1), delta=0.05)
            self.assertAlmostEqual(y, 30 + (frame - 1), delta=0.05)
            self.assertGreater(score, 0.95)
        # Keyed on every frame, linear; the Tracker can then stabilize.
        keys = t.keys("track")
        self.assertEqual(len(keys), 9)
        self.assertTrue(all(k[2] == "linear" for k in keys))
        t["mode"] = "stabilize"
        t["reference_frame"] = 1
        e = puke.Engine()
        held = e.render(t, frame=9, region=puke.Box(38, 28, 42, 32)).stats()
        self.assertGreater(held["R"]["min"], 0.9)  # the disc's middle, back where it started
        # Without apply, nothing's keyed.
        t2 = g.create("Tracker", "T2")
        g.connect(move, t2)
        t2["track"] = (40, 30)
        self.assertEqual(len(t2.track(1, 3, apply=False)["keys"]), 3)
        self.assertFalse(t2.animated("track"))
        # Two points: both keyed, each moving with the disc.
        t2["points"] = 2
        t2["track2"] = (48, 30)  # on its edge
        r = t2.track(1, 5)
        self.assertEqual(r["stopped"], "")
        frame, (p1, p2), score = r["keys"][-1]
        self.assertAlmostEqual(p2[0], 48 + 8, delta=0.1)
        self.assertAlmostEqual(p2[1], 30 + 4, delta=0.1)
        self.assertTrue(t2.animated("track") and t2.animated("track2"))
        with self.assertRaisesRegex(puke.Error, "only Tracker and PlanarTracker nodes track"):
            move.track(1, 3)

    def test_motion_vectors(self):
        # A textured image sliding 2 pixels right a frame.
        g = puke.Graph()
        g.format = (128, 96)
        bg = g.create("Constant", color=(0.3, 0.3, 0.3, 1))
        grain = g.create("AddGrain", size=(3, 3, 3, 0), intensity=(0.4, 0.4, 0.4, 0))
        g.connect(bg, grain)
        hold = g.create("FrameHold", frame=1)
        g.connect(grain, hold)
        slide = g.create("Transform")
        g.connect(hold, slide)
        slide.set_key("translate", 1, (0, 0), "linear")
        slide.set_key("translate", 3, (4, 0), "linear")
        mv = g.create("MotionVectors")
        g.connect(slide, mv)
        img = puke.Engine().render(mv, frame=2, region=puke.Box(32, 24, 96, 72))
        stats = img.stats()
        self.assertAlmostEqual(stats["forward.u"]["mean"], 2, delta=0.2)
        self.assertAlmostEqual(stats["backward.u"]["mean"], -2, delta=0.2)
        self.assertAlmostEqual(stats["forward.v"]["mean"], 0, delta=0.2)

    def test_import_camera(self):
        # A camera exported from Blender, keyed where it moves, seeing a card.
        folder = tempfile.mkdtemp()
        with open(os.path.join(folder, "cam.json"), "w") as f:
            json.dump({"puke_camera": 1, "name": "Cam", "resolution": [160, 120], "frames": [
                {"frame": 1, "translate": [0, -5, 0], "rotate": [90, 0, 0], "focal_length": 50, "sensor_width": 36},
                {"frame": 2, "translate": [0, -4, 0], "rotate": [90, 0, 0], "focal_length": 50, "sensor_width": 36}]}, f)
        g = puke.Graph()
        g.format = (160, 120)
        g.folder = folder
        cam = g.import_camera("cam.json")  # from the project's folder
        self.assertEqual((cam.name, cam.type), ("Camera1", "Camera"))
        self.assertEqual(cam["focal_length"], 50)
        self.assertEqual(cam.value_at("translate_y", 2), -4)
        img = g.create("Constant", color=(1, 1, 1, 1))
        card = g.create("Card", rotate_x=90)
        g.connect(img, card, 0)
        g.connect(cam, card, 1)
        e = puke.Engine()
        near, far = e.info(card, frame=2).data_window, e.info(card, frame=1).data_window
        self.assertGreater(near.x1 - near.x0, far.x1 - far.x0)  # closer, bigger
        with self.assertRaises(puke.Error):
            g.import_camera(os.path.join(folder, "missing.json"))

    def test_lens_distortion(self):
        # Undistorting barrel distortion widens the picture past the frame;
        # distorting it again gives it back.
        g = puke.Graph()
        g.format = (160, 120)
        bg = g.create("Constant", "BG", color=(0.2, 0.2, 0.2, 1))
        disc = g.create("Roto", "Disc", output="rgba", feather=6,
                        shape="M 150 20 L 158 20 L 158 30 L 150 30 Z")
        g.connect(bg, disc)
        straight = g.create("LensDistortion", "Straight", k1=-0.2, focal_length=24)
        g.connect(disc, straight)
        bent = g.create("LensDistortion", "Bent", k1=-0.2, focal_length=24, mode="distort")
        g.connect(straight, bent)
        e = puke.Engine()
        window = e.info(straight).data_window
        self.assertTrue(window.x0 < -1 and window.x1 > 161)
        box = puke.Box(140, 10, 160, 40)
        a, b = e.render(disc, region=box).stats()["R"], e.render(bent, region=box).stats()["R"]
        self.assertAlmostEqual(a["mean"], b["mean"], delta=0.01)

    def test_planar_track(self):
        # A grainy (textured) frame, moving 1 pixel right and half down and
        # growing 1.25% a frame.
        g = puke.Graph()
        g.format = (160, 120)
        flat = g.create("Constant", "Flat", color=(0.5, 0.5, 0.5, 1))
        grain = g.create("AddGrain", "Grain", size=(3, 3, 3, 0), intensity=(0.3, 0.3, 0.3, 0))
        g.connect(flat, grain)
        hold = g.create("FrameHold", "Hold", frame=1)
        g.connect(grain, hold)
        move = g.create("Transform", "Move", center=(80, 60))
        g.connect(hold, move)
        move.set_key("translate", 1, (0, 0), "linear")
        move.set_key("translate", 9, (8, 4), "linear")
        move.set_key("scale", 1, (1, 1), "linear")
        move.set_key("scale", 9, (1.1, 1.1), "linear")
        t = g.create("PlanarTracker", "Surface")
        g.connect(move, t)
        corners = [(50, 40), (110, 40), (110, 80), (50, 80)]
        for i, c in enumerate(corners):
            t[f"corner{i + 1}"] = c
        r = t.track(1, 9)
        self.assertEqual(r["stopped"], "")
        self.assertEqual(r["params"], ["corner1", "corner2", "corner3", "corner4"])
        for frame, positions, score in r["keys"]:
            k, d = 1 + 0.0125 * (frame - 1), (frame - 1) / 8
            for (x, y), (cx, cy) in zip(positions, corners):
                self.assertAlmostEqual(x, 80 + k * (cx - 80) + 8 * d, delta=0.1)
                self.assertAlmostEqual(y, 60 + k * (cy - 60) + 4 * d, delta=0.1)
            self.assertGreater(score, 0.95)
        self.assertEqual(len(t.keys("corner3")), 9)
        # It passes the picture through.
        e = puke.Engine()
        self.assertEqual(e.render(t, frame=5, region=puke.Box(60, 50, 61, 51)).pixel(60, 50),
                         e.render(move, frame=5, region=puke.Box(60, 50, 61, 51)).pixel(60, 50))

    def test_proxy(self):
        g = puke.Graph()
        g.format = (64, 32)
        c = g.create("Constant", "C")
        e = puke.Engine()
        self.assertEqual(e.info(c, scale=0.5).display_window, puke.Box(0, 0, 32, 16))
        self.assertEqual(e.render(c, scale=0.25).region, puke.Box(0, 0, 16, 8))
        with self.assertRaisesRegex(puke.Error, "render scale must be more than 0"):
            e.render(c, scale=0)

    def test_json_text(self):
        g = puke.Graph.from_json('{"format": "puke", "version": 1, "nodes": ['
                                 '{"name": "G", "type": "Grade", "params": {"mix": 0.5}}]}')
        self.assertEqual(g["G"]["mix"], 0.5)
        self.assertIn('"mix": 0.5', g.to_json())
        with self.assertRaisesRegex(puke.Error, "unknown node type 'Defocus'"):
            puke.Graph.from_json('{"format": "puke", "version": 1, "nodes": [{"name": "B", "type": "Defocus"}]}')
        with self.assertRaisesRegex(puke.Error, "cannot open project"):
            puke.Graph.load(self.path("missing.puke"))


class ForAssistantsTest(unittest.TestCase):
    """What the MCP server relies on: descriptions, input labels, renaming,
    previews and statistics."""

    def test_descriptions_and_labels(self):
        g = puke.Graph()
        for t in puke.node_types():
            try:
                n = g.create(t)
            except puke.Error:  # the OFX test plugins that are broken on purpose
                continue
            self.assertTrue(n.description, f"{t} has no description")
        m = g.create("Merge")
        self.assertEqual([m.input_label(0), m.input_label(1)], ["B", "A"])
        self.assertEqual(g.create("Grade").input_label(0), "")

    def test_rename(self):
        g = puke.Graph()
        a, b = g.create("Grade", "A"), g.create("Grade", "B")
        g.connect(a, b)
        a.name = "Lift"
        self.assertIs(g.find("A"), None)
        self.assertEqual(b.input(0).name, "Lift")
        with self.assertRaises(puke.Error):
            a.name = "B"

    def test_preview_and_stats(self):
        g = puke.Graph()
        c = g.create("Constant", color=(0.18, 0.18, 0.18, 0.5), format="custom", size=(20, 10))
        img = puke.Engine().render(c)
        png = puke.preview_png(img)
        self.assertEqual(png[:8], b"\x89PNG\r\n\x1a\n")
        self.assertEqual(struct.unpack(">II", png[16:24]), (20, 10))
        self.assertNotEqual(puke.preview_png(img, exposure=2), png)
        self.assertNotEqual(puke.preview_png(img, channel="a"), png)
        with self.assertRaisesRegex(puke.Error, "channel must be"):
            puke.preview_png(img, channel="z")
        config = puke.ColorConfig.current()
        self.assertIn(config.default_display, config.displays)
        with self.assertRaises(puke.Error):
            puke.preview_png(img, display="No such display")
        st = img.stats()
        self.assertAlmostEqual(st["R"]["mean"], 0.18, places=6)
        self.assertEqual((st["A"]["min"], st["A"]["max"], st["A"]["nonfinite"]), (0.5, 0.5, 0))


if __name__ == "__main__":
    unittest.main()
