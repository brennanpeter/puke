// Tests for Read and Write. Run from the build directory (ctest does this).

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <optional>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <OpenImageIO/imageio.h>

#include "TestUtil.h"
#include "puke/core/FramePattern.h"
#include "puke/engine/Engine.h"
#include "puke/engine/Snapshot.h"
#include "puke/graph/Graph.h"
#include "puke/color/ColorConfig.h"
#include "puke/nodes/ReadNode.h"
#include "puke/nodes/Registry.h"
#include "puke/nodes/WriteNode.h"

namespace fs = std::filesystem;
using namespace puke;
using test::SourceNode;

static Engine g_engine;
static fs::path g_dir;  // scratch folder for this run

static std::string tmp(const std::string& name) { return (g_dir / name).string(); }

// A recognisable value for every pixel and channel, varying by frame.
static float testValue(int x, int y, int c, int frame) {
    return 0.01f * x + 0.001f * y + 0.1f * c + frame;
}

// Values in [0, 1), for formats that can't store more.
static float unitValue(int x, int y, int c) {
    return std::fmod(0.013f * x + 0.029f * y + 0.21f * c, 1.0f);
}

// Valid premultiplied RGBA in [0, 1] (colour never exceeds alpha). PNG stores
// colour unpremultiplied, so invalid premultiplied data wouldn't round-trip.
static float premultValue(int x, int y, int c) {
    const float a = 0.25f + 0.75f * unitValue(x, y, 3);
    return c < 3 ? unitValue(x, y, c) * a : a;
}

// Overscan-style test frame: data window larger than and offset from the display window.
static void makeTestFrame(const std::string& path, int frame) {
    test::ExrOptions o;
    o.dataWindow = {-4, -2, 20, 10};
    o.displayWindow = {0, 0, 16, 8};
    test::writeImage(path, o, [frame](int x, int y, int c) { return testValue(x, y, c, frame); });
}

static OIIO::ImageSpec fileSpec(const std::string& path) {
    auto in = OIIO::ImageInput::open(path);
    if (!in) return {};
    return in->spec();
}

// ---------------------------------------------------------------- frame patterns

static void testFramePattern() {
    CHECK(expandFramePattern("plate.####.exr", 42) == "plate.0042.exr");
    CHECK(expandFramePattern("plate.%04d.exr", 42) == "plate.0042.exr");
    CHECK(expandFramePattern("plate.%d.exr", 42) == "plate.42.exr");
    CHECK(expandFramePattern("plate.@@@.exr", 7) == "plate.007.exr");
    CHECK(expandFramePattern("plate.####.exr", 12345) == "plate.12345.exr");
    CHECK(expandFramePattern("plate.####.exr", -5) == "plate.-005.exr");
    CHECK(expandFramePattern("still.exr", 5) == "still.exr");
    CHECK(!hasFrameToken("still.exr"));
    CHECK(hasFrameToken("a.%d.exr"));
}

// ---------------------------------------------------------------- Read

// Sequences found on disk: names only, so empty files do.
static void testFileSequences() {
    const fs::path dir = g_dir / "seqs";
    fs::create_directories(dir / "v####");
    for (const char* n : {"shot.1001.exr", "shot.1002.exr", "shot.1003.exr", "shot.1005.exr",  // 1004 missing
                          "shot.042.exr",                                                     // narrower: not ####
                          "shot.10000.exr",                                                   // wider, unpadded: is
                          "shot.01000.exr",                                                   // wider, padded: isn't
                          "shot.1006.exr.partial", "other.1001.exr", "shot_v2.exr", "img.jp2", "plain.exr",
                          "a_1.tif", "a_2.tif", "v####/x.1.exr", "v####/x.2.exr"})
        std::ofstream(dir / n).put('x');
    fs::create_directories(dir / "shot.1004.exr");  // a folder: not a frame
    const std::string base = (dir / "").string();

    auto s = findFrames(base + "shot.####.exr");
    CHECK(s && s->first == 1001 && s->last == 10000 && s->count == 5 && s->pattern == base + "shot.####.exr");
    s = findFrames(base + "shot.%04d.exr");
    CHECK(s && s->first == 1001 && s->last == 10000 && s->count == 5);
    s = findFrames(base + "shot.%d.exr");  // any digits
    CHECK(s && s->first == 42 && s->last == 10000 && s->count == 7);
    s = findFrames(base + "shot.@@@.exr");
    CHECK(s && s->first == 42 && s->last == 10000 && s->count == 6);  // 042, the four-digit ones, 10000
    CHECK(!findFrames(base + "missing.####.exr"));
    CHECK(!findFrames(base + "shot.1001.exr"));      // no token
    CHECK(!findFrames(base + "v####/x.#.exr"));      // the token must be in the file's name
    CHECK(!findFrames((dir / "nowhere" / "shot.####.exr").string()));

    // A frame picks its sequence; the pattern has its number's padding.
    // Frames far off (10000) aren't part of it; a missing one (1004) is.
    s = sequenceOf(base + "shot.1002.exr");
    CHECK(s && s->pattern == base + "shot.####.exr" && s->first == 1001 && s->last == 1005 && s->count == 4);
    s = sequenceOf(base + "shot.10000.exr");  // alone out there
    CHECK(!s);
    s = sequenceOf(base + "a_2.tif");
    CHECK(s && s->pattern == base + "a_#.tif" && s->first == 1 && s->last == 2);
    CHECK(!sequenceOf(base + "other.1001.exr"));  // the only one
    CHECK(!sequenceOf(base + "shot_v2.exr"));     // a version number, alone
    CHECK(!sequenceOf(base + "img.jp2"));         // the extension's digit isn't a frame
    CHECK(!sequenceOf(base + "plain.exr"));
    CHECK(!sequenceOf(base + "shot.####.exr"));   // already a pattern

    // Numbered files far apart aren't frames: icon sizes, picked from a
    // file dialog, stay stills (they were taken as ###.png, 128 to 512).
    const fs::path icons = g_dir / "icons";
    fs::create_directories(icons);
    for (const char* n : {"16.png", "24.png", "32.png", "48.png", "64.png", "128.png", "256.png", "512.png"})
        std::ofstream(icons / n).put('x');
    CHECK(!sequenceOf((icons / "128.png").string()));
    CHECK(!sequenceOf((icons / "24.png").string()));
    // Rendered on twos, or with frames missing, they're still a sequence.
    const fs::path twos = g_dir / "twos";
    fs::create_directories(twos);
    for (int f = 1001; f <= 1009; f += 2) std::ofstream(twos / ("r." + std::to_string(f) + ".exr")).put('x');
    s = sequenceOf((twos / "r.1005.exr").string());
    CHECK(s && s->first == 1001 && s->last == 1009 && s->count == 5);

    // What drag and drop takes: files OpenImageIO reads.
    makeTestFrame(tmp("isimage.exr"), 1);
    std::ofstream(tmp("notes.txt")) << "hello";
    CHECK(isImageFile(tmp("isimage.exr")));
    CHECK(!isImageFile(tmp("notes.txt")) && !isImageFile(tmp("missing.exr")));
}

static float maxDiff(const Image& a, const Image& b);

static void testRoundTrip() {
    makeTestFrame(tmp("in.0001.exr"), 1);
    makeTestFrame(tmp("in.0002.exr"), 2);

    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("in.####.exr"));
    read.setParam("first", 1);
    read.setParam("last", 2);

    auto& write = g.create<WriteNode>("Write1");
    write.setParam("file", tmp("out/out.####.exr"));
    write.setParam("datatype", std::string("float"));
    write.setParam("compression", std::string("zip"));
    g.connect(read, write, 0);

    for (int f = 1; f <= 2; ++f) write.execute(g_engine, {static_cast<double>(f)});

    // Read's tiles are bands of rows across the whole region (here, rows
    // -2..10 in bands of 2), and match one read of the lot.
    Engine tiny(EngineOptions{4, 2});
    const Image banded = tiny.render(read, {1.0}, {-4, -2, 20, 10});
    CHECK(tiny.lastStats().tilesComputed == 6);
    CHECK(maxDiff(banded, Engine(EngineOptions{1, 1 << 20}).render(read, {1.0}, {-4, -2, 20, 10})) == 0.0f);

    // Re-read what was written and compare every pixel.
    auto& check = g.create<ReadNode>("Check");
    check.setParam("file", tmp("out/out.####.exr"));
    for (int f = 1; f <= 2; ++f) {
        RenderContext ctx{static_cast<double>(f)};
        auto info = g_engine.info(check, ctx);
        CHECK((info.dataWindow == Box{-4, -2, 20, 10}));
        CHECK((info.displayWindow == Box{0, 0, 16, 8}));
        CHECK(info.channels.size() == 4 && info.channels[3] == "A");

        auto img = g_engine.render(check, ctx, info.dataWindow);
        float maxErr = 0;
        for (int y = -2; y < 10; ++y)
            for (int x = -4; x < 20; ++x)
                for (int c = 0; c < 4; ++c)
                    maxErr = std::max(maxErr, std::fabs(img.pixel(x, y)[c] - testValue(x, y, c, f)));
        // Written in linear Rec.709 (auto for float files), read back from it:
        // the same values, to float precision.
        CHECK(maxErr < 1e-5f);
        CHECK(!fs::exists(expandFramePattern(tmp("out/out.####.exr.partial"), f)));
    }
}

static void testRegionsAndRange() {
    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("in.####.exr"));
    read.setParam("first", 1);
    read.setParam("last", 2);

    // A region partly outside the data window: inside matches, outside is zero.
    Box region{15, 5, 30, 20};
    auto img = g_engine.render(read, {1.0}, region);
    CHECK(img.region() == region);
    CHECK(img.pixel(15, 5)[0] == testValue(15, 5, 0, 1));
    CHECK(img.pixel(19, 9)[2] == testValue(19, 9, 2, 1));
    CHECK(img.pixel(20, 9)[0] == 0.0f);
    CHECK(img.pixel(25, 15)[3] == 0.0f);

    // Fractional frames go to the nearest whole frame.
    CHECK(g_engine.render(read, {1.4}, {0, 0, 1, 1}).pixel(0, 0)[0] == testValue(0, 0, 0, 1));
    CHECK(g_engine.render(read, {1.6}, {0, 0, 1, 1}).pixel(0, 0)[0] == testValue(0, 0, 0, 2));

    // "hold": frame 10 shows frame 2, frame -3 shows frame 1.
    CHECK(g_engine.render(read, {10.0}, {0, 0, 1, 1}).pixel(0, 0)[0] == testValue(0, 0, 0, 2));
    CHECK(g_engine.render(read, {-3.0}, {0, 0, 1, 1}).pixel(0, 0)[0] == testValue(0, 0, 0, 1));

    // "black": empty data window, zero pixels, but the format and channels are kept.
    read.setParam("outside", std::string("black"));
    const ImageInfo info = g_engine.info(read, {10.0});
    CHECK(info.dataWindow.empty());
    CHECK((info.displayWindow == Box{0, 0, 16, 8}));
    CHECK(info.channels.size() == 4);
    CHECK(g_engine.render(read, {10.0}, {0, 0, 1, 1}).pixel(0, 0)[0] == 0.0f);

    read.setParam("outside", std::string("error"));
    CHECK_THROWS(g_engine.render(read, {10.0}, {0, 0, 1, 1}), "frame 10 is outside 1-2");

    read.setParam("outside", std::string("blak"));
    CHECK_THROWS(g_engine.info(read, {10.0}), "outside must be hold, black or error");
}

static void testTiledRead() {
    // Tiled files take a separate code path. Use tiles that don't divide the
    // image evenly and an offset data window.
    test::ExrOptions o;
    o.dataWindow = {-5, -3, 45, 37};
    o.displayWindow = {0, 0, 40, 34};
    o.tileSize = 16;
    test::writeImage(tmp("tiled.exr"), o, [](int x, int y, int c) { return testValue(x, y, c, 0); });
    CHECK(fileSpec(tmp("tiled.exr")).tile_width == 16);

    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("tiled.exr"));

    // Bands of 5 and 7 rows cut the file's rows of tiles at odd places;
    // each reads only the rows of tiles it needs.
    Engine bands5(EngineOptions{4, 5}), bands7(EngineOptions{4, 7});
    for (Engine* e : {&g_engine, &bands5, &bands7}) {
        for (Box region : {Box{3, 10, 20, 22}, Box{-5, -3, 45, 37}, Box{40, 30, 60, 50}, Box{-20, 36, 0, 40}}) {
            Image img = e->render(read, {}, region);
            CHECK(img.region() == region);
            float maxErr = 0;
            for (int y = region.y0; y < region.y1; ++y)
                for (int x = region.x0; x < region.x1; ++x)
                    for (int c = 0; c < 4; ++c) {
                        const float want = o.dataWindow.contains(x, y) ? testValue(x, y, c, 0) : 0.0f;
                        maxErr = std::max(maxErr, std::fabs(img.pixel(x, y)[c] - want));
                    }
            CHECK(maxErr == 0.0f);
        }
    }
}

static void testExtraChannels() {
    // Depth and render passes must survive Read -> Write, names and order intact.
    test::ExrOptions o;
    o.channels = {"R", "G", "B", "A", "Z", "diffuse.R", "diffuse.G", "diffuse.B"};
    test::writeImage(tmp("aovs.exr"), o, [](int x, int y, int c) { return testValue(x, y, c, 3); });

    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("aovs.exr"));
    auto& write = g.create<WriteNode>("Write1");
    write.setParam("file", tmp("aovs_out.exr"));
    write.setParam("datatype", std::string("float"));
    g.connect(read, write, 0);
    write.execute(g_engine, {});

    auto& check = g.create<ReadNode>("Check");
    check.setParam("file", tmp("aovs_out.exr"));
    const ImageInfo info = g_engine.info(check, {});
    CHECK(info.channels == o.channels);
    Image img = g_engine.render(check, {}, info.dataWindow);
    CHECK(img.pixel(7, 9)[img.channelIndex("Z")] == testValue(7, 9, 4, 3));
    CHECK(img.pixel(7, 9)[img.channelIndex("diffuse.B")] == testValue(7, 9, 7, 3));
}

static void testBlenderMultilayer() {
    // Blender's multilayer EXRs name channels "<view layer>.<pass>.<channel>":
    // the Combined pass reads as R, G, B and A, other passes by name (without
    // the view layer, when there's only one).
    auto channelsOf = [](const std::string& file, const std::vector<std::string>& names) {
        test::ExrOptions o;
        o.channels = names;
        test::writeImage(tmp(file), o, [](int x, int y, int c) { return testValue(x, y, c, 5); });
        Graph g;
        auto& read = g.create<ReadNode>("Read1");
        read.setParam("file", tmp(file));
        read.setParam("colorspace", std::string("scene_linear"));
        const ImageInfo info = g_engine.info(read, {});
        const Image img = g_engine.render(read, {}, info.dataWindow);
        return std::make_pair(info.channels, img);
    };

    const std::vector<std::string> one{"ViewLayer.Combined.R", "ViewLayer.Combined.G", "ViewLayer.Combined.B",
                                       "ViewLayer.Combined.A", "ViewLayer.Shadow Catcher.R",
                                       "ViewLayer.Shadow Catcher.G", "ViewLayer.Shadow Catcher.B"};
    auto [names, img] = channelsOf("blender.exr", one);
    for (const char* c : {"R", "G", "B", "A", "Shadow Catcher.R", "Shadow Catcher.G", "Shadow Catcher.B"})
        CHECK(std::find(names.begin(), names.end(), c) != names.end());
    CHECK(names.size() == 7);
    // Each channel keeps its pixels: the file's k-th channel holds testValue(.., k, ..).
    CHECK(img.pixel(3, 4)[img.channelIndex("A")] == testValue(3, 4, 3, 5));
    CHECK(img.pixel(3, 4)[img.channelIndex("Shadow Catcher.G")] == testValue(3, 4, 5, 5));

    // Two view layers: the first one's Combined (EXRs keep channels in
    // alphabetical order, so Bg's) is RGBA; the rest keep their full names.
    auto [two, img2] = channelsOf("blender2.exr", {"Fg.Combined.R", "Fg.Combined.G", "Fg.Combined.B", "Fg.Combined.A",
                                                   "Bg.Combined.R", "Bg.Combined.G", "Bg.Combined.B", "Bg.Combined.A"});
    for (const char* c : {"R", "G", "B", "A", "Fg.Combined.R", "Fg.Combined.A"})
        CHECK(std::find(two.begin(), two.end(), c) != two.end());
    (void)img2;

    // Blender 5 writes each pass as a part of a multi-part EXR: parts the
    // size of the first read as one image (a smaller one is left out).
    {
        const std::string path = tmp("blender5.exr");
        auto spec = [](int w, int h, std::vector<std::string> names, const char* part) {
            OIIO::ImageSpec sp(w, h, int(names.size()), OIIO::TypeDesc::FLOAT);
            sp.channelnames = names;
            sp.full_width = 16, sp.full_height = 12;  // every part has the same frame
            sp.attribute("oiio:subimagename", part);
            return sp;
        };
        const OIIO::ImageSpec parts[3] = {
            spec(16, 12, {"ViewLayer.Combined.R", "ViewLayer.Combined.G", "ViewLayer.Combined.B", "ViewLayer.Combined.A"},
                 "ViewLayer.Combined"),
            spec(16, 12, {"ViewLayer.Shadow Catcher.R", "ViewLayer.Shadow Catcher.G", "ViewLayer.Shadow Catcher.B"},
                 "ViewLayer.Shadow Catcher"),
            spec(8, 6, {"ViewLayer.Small.R"}, "ViewLayer.Small")};
        auto out = OIIO::ImageOutput::create(path);
        CHECK(out && out->supports("multiimage"));
        const bool opened = out->open(path, 3, parts);
        if (!opened) std::fprintf(stderr, "multi-part open: %s\n", out->geterror().c_str());
        CHECK(opened);
        for (int p = 0; p < 3; ++p) {
            if (p > 0) CHECK(out->open(path, parts[p], OIIO::ImageOutput::AppendSubimage));
            const int n = parts[p].nchannels;
            std::vector<float> px(std::size_t(parts[p].width) * parts[p].height * n);
            for (int y = 0; y < parts[p].height; ++y)
                for (int x = 0; x < parts[p].width; ++x)
                    for (int c = 0; c < n; ++c) px[(std::size_t(y) * parts[p].width + x) * n + c] = float(100 * p + 10 * c) + x + 0.01f * y;
            CHECK(out->write_image(OIIO::TypeDesc::FLOAT, px.data()));
        }
        out->close();

        Graph g;
        auto& read = g.create<ReadNode>("Read1");
        read.setParam("file", path);
        read.setParam("colorspace", std::string("scene_linear"));
        const ImageInfo info = g_engine.info(read, {});
        CHECK((info.channels == ChannelList{"R", "G", "B", "A", "Shadow Catcher.R", "Shadow Catcher.G",
                                            "Shadow Catcher.B"}));
        // The whole width (read straight in) and part of it (read through a buffer).
        for (const Box box : {Box{0, 0, 16, 12}, Box{3, 2, 9, 7}}) {
            const Image img = g_engine.render(read, {}, box);
            CHECK(img.pixel(5, 4)[img.channelIndex("A")] == 30 + 5 + 0.04f);
            CHECK(img.pixel(5, 4)[img.channelIndex("Shadow Catcher.B")] == 120 + 5 + 0.04f);
        }
    }

    // Files with plain R, G and B keep their names.
    auto [plain, img3] = channelsOf("plain.exr", {"R", "G", "B", "ViewLayer.Combined.R"});
    CHECK(std::find(plain.begin(), plain.end(), "ViewLayer.Combined.R") != plain.end());
    (void)img3;
}

static void testReadErrors() {
    Graph g;
    auto& missing = g.create<ReadNode>("Missing");
    missing.setParam("file", tmp("nope.exr"));
    CHECK_THROWS(g_engine.info(missing, {}), "Missing: cannot open");

    auto& noFile = g.create<ReadNode>("NoFile");
    CHECK_THROWS(g_engine.info(noFile, {}), "missing parameter 'file'");

    std::ofstream(tmp("garbage.exr")) << "this is not an image";
    auto& garbage = g.create<ReadNode>("Garbage");
    garbage.setParam("file", tmp("garbage.exr"));
    CHECK_THROWS(g_engine.info(garbage, {}), "Garbage: cannot open");
}

// ---------------------------------------------------------------- Write

static void testDatatypes() {
    struct Case {
        const char* datatype;  // nullptr = leave the parameter unset
        const char* file;
        OIIO::TypeDesc expected;
        float tolerance;
    } cases[] = {
        {"float", "dt_float.exr", OIIO::TypeDesc::FLOAT, 0.0f},
        {"half", "dt_half.exr", OIIO::TypeDesc::HALF, 1e-3f},
        {nullptr, "dt_default.exr", OIIO::TypeDesc::HALF, 1e-3f},  // default is half
        {"uint16", "dt_uint16.tif", OIIO::TypeDesc::UINT16, 1.0f / 65535},
        {"uint8", "dt_uint8.png", OIIO::TypeDesc::UINT8, 2.0f / 255},  // unpremultiply + requantise
    };

    for (const Case& c : cases) {
        Graph g;
        auto& src = g.create<SourceNode>("Src", Box{0, 0, 32, 32}, ChannelList{"R", "G", "B", "A"}, premultValue);
        auto& write = g.create<WriteNode>("Write1");
        write.setParam("file", tmp(c.file));
        if (c.datatype) write.setParam("datatype", std::string(c.datatype));
        write.setParam("colorspace", std::string("Raw"));  // this checks quantisation, not color
        g.connect(src, write, 0);
        write.execute(g_engine, {});

        CHECK(fileSpec(tmp(c.file)).format == c.expected);

        auto& read = g.create<ReadNode>("Read1");
        read.setParam("file", tmp(c.file));
        read.setParam("colorspace", std::string("Raw"));
        Image img = g_engine.render(read, {}, {0, 0, 32, 32});
        float maxErr = 0;
        for (int y = 0; y < 32; ++y)
            for (int x = 0; x < 32; ++x)
                for (int ch = 0; ch < 4; ++ch)
                    maxErr = std::max(maxErr, std::fabs(img.pixel(x, y)[ch] - premultValue(x, y, ch)));
        // Quantisation error is at most half a step; allow a full step (two for PNG).
        if (maxErr > c.tolerance) {
            std::fprintf(stderr, "datatype %s: max error %g > %g\n", c.file, maxErr, c.tolerance);
            ++test::failures;
        }
    }

    // Integer formats clamp to [0, 1]. (Raw: this checks clamping, not color.)
    Graph g;
    auto& bright = g.create<SourceNode>("Bright", Box{0, 0, 4, 4}, ChannelList{"R", "G", "B"},
                                        [](int, int, int c) { return c == 0 ? 1.5f : -0.5f; });
    auto& write = g.create<WriteNode>("Write1");
    write.setParam("file", tmp("clamp.png"));
    write.setParam("datatype", std::string("uint8"));
    write.setParam("colorspace", std::string("Raw"));
    g.connect(bright, write, 0);
    write.execute(g_engine, {});
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("clamp.png"));
    read.setParam("colorspace", std::string("Raw"));
    Image img = g_engine.render(read, {}, {0, 0, 1, 1});
    CHECK(img.pixel(0, 0)[0] == 1.0f);
    CHECK(img.pixel(0, 0)[1] == 0.0f);

    write.setParam("datatype", std::string("int7"));
    CHECK_THROWS(write.execute(g_engine, {}), "unknown datatype 'int7'");
}

static void testEmptyImage() {
    // Nothing to write (e.g. a Read past its range set to black): a single
    // black pixel at the display window's origin, so the frame still exists.
    Graph g;
    auto& empty = g.create<SourceNode>("Empty", Box{}, ChannelList{"R", "G", "B", "A"},
                                       [](int, int, int) { return 1.0f; }, Box{0, 0, 64, 48});
    auto& write = g.create<WriteNode>("Write1");
    write.setParam("file", tmp("empty.exr"));
    g.connect(empty, write, 0);
    write.execute(g_engine, {});

    const OIIO::ImageSpec spec = fileSpec(tmp("empty.exr"));
    CHECK(spec.width == 1 && spec.height == 1);
    CHECK(spec.full_width == 64 && spec.full_height == 48);
    CHECK(empty.computeCalls == 0);  // nothing was asked of the source

    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", tmp("empty.exr"));
    CHECK(g_engine.render(read, {}, {0, 0, 1, 1}).pixel(0, 0)[0] == 0.0f);
}

static void testWriteErrors() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{-2, -2, 10, 10}, ChannelList{"R", "G", "B"},
                                     [](int, int, int) { return 0.5f; });
    auto& write = g.create<WriteNode>("Write1");
    g.connect(src, write, 0);

    write.setParam("file", tmp("file.notaformat"));
    CHECK_THROWS(write.execute(g_engine, {}), "no writer");

    // The output folder can't be created because a file is in the way.
    std::ofstream(tmp("blocker")) << "x";
    write.setParam("file", tmp("blocker/out.exr"));
    CHECK_THROWS(write.execute(g_engine, {}), "cannot create directory");

    // Opening the temporary file fails: a non-empty folder sits at its path.
    fs::create_directories(tmp("busy.exr.partial"));
    std::ofstream(tmp("busy.exr.partial/keep")) << "x";
    write.setParam("file", tmp("busy.exr"));
    CHECK_THROWS(write.execute(g_engine, {}), "failed writing");
    CHECK(!fs::exists(tmp("busy.exr")));
    CHECK(fs::exists(tmp("busy.exr.partial/keep")));  // other people's files are left alone

    // Writing works but the final rename fails: a non-empty folder has the
    // output's name. The temporary file must not be left behind.
    fs::create_directories(tmp("taken.exr"));
    std::ofstream(tmp("taken.exr/keep")) << "x";
    write.setParam("file", tmp("taken.exr"));
    CHECK_THROWS(write.execute(g_engine, {}), "cannot move finished file into place");
    CHECK(!fs::exists(tmp("taken.exr.partial")));

    // Unconnected input is reported by the Write node's name.
    auto& lonely = g.create<WriteNode>("Lonely");
    lonely.setParam("file", tmp("x.exr"));
    CHECK_THROWS(lonely.execute(g_engine, {}), "Lonely: input 0 is not connected");
}

static void testWriteDisplayWindow() {
    // PNG and JPEG have no data windows, so they get the display window as
    // a frame at 0,0: overscan cropped, the rest black.
    auto pixels = [](const std::string& path) {
        auto in = OIIO::ImageInput::open(path);
        const OIIO::ImageSpec spec = in->spec();
        std::vector<float> v(static_cast<std::size_t>(spec.width) * spec.height * spec.nchannels);
        in->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, v.data());
        return std::pair{spec, v};
    };
    const float step = 1 / 255.0f;
    for (const char* ext : {"png", "jpg"}) {
        const float tolerance = ext == std::string("png") ? step : 0.05f;  // JPEG is lossy
        Graph g;
        // Data window: overscan left and above, short on the right and below.
        auto& src = g.create<SourceNode>("Src", Box{-3, -2, 12, 6}, ChannelList{"R", "G", "B"},
                                         [](int x, int y, int) { return 0.03f * x + 0.05f * y; }, Box{2, 1, 18, 9});
        auto& write = g.create<WriteNode>("Write1");
        g.connect(src, write, 0);
        write.setParam("datatype", std::string("uint8"));
        write.setParam("colorspace", std::string("scene_linear"));  // no conversion: values as they are
        const std::string path = tmp(std::string("frame.") + ext);
        write.setParam("file", path);
        write.execute(g_engine, {});
        const auto [spec, v] = pixels(path);
        CHECK(spec.x == 0 && spec.y == 0 && spec.width == 16 && spec.height == 8);
        auto at = [&](int x, int y) { return v[(static_cast<std::size_t>(y) * spec.width + x) * spec.nchannels]; };
        CHECK(std::fabs(at(0, 0) - (0.03f * 2 + 0.05f * 1)) <= tolerance);  // the display window's corner
        CHECK(std::fabs(at(9, 4) - (0.03f * 11 + 0.05f * 5)) <= tolerance);  // the data window's last pixel
        if (ext == std::string("png")) CHECK(at(10, 4) == 0 && at(0, 5) == 0 && at(15, 7) == 0);
    }
}

static void testWriteIsPassThrough() {
    // A Write in the middle of a graph passes its input through unchanged.
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 8, 8}, ChannelList{"R"},
                                     [](int x, int y, int) { return float(x + 10 * y); });
    auto& write = g.create<WriteNode>("Write1");
    g.connect(src, write, 0);
    CHECK(g_engine.info(write, {}).dataWindow == (Box{0, 0, 8, 8}));
    Image img = g_engine.render(write, {}, {-1, -1, 9, 9});
    CHECK(img.pixel(3, 5)[0] == 53.0f);
    CHECK(img.pixel(-1, -1)[0] == 0.0f);
}

static std::string frameName(const std::string& base, int frame) {
    char buf[16];
    std::snprintf(buf, sizeof buf, ".%04d.exr", frame);
    return base + buf;
}

static void testCacheSeesFileChanges() {
    // Overwriting a file invalidates its cached pixels, even at the same path.
    const std::string path = tmp("cached.exr");
    makeTestFrame(path, 1);
    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", path);

    Engine e(EngineOptions{.cacheBytes = 64 << 20});
    const Box region{-4, -2, 20, 10};
    CHECK_NEAR(e.render(read, {}, region).pixel(3, 2)[1], testValue(3, 2, 1, 1));
    e.render(read, {}, region);  // two bands: rows -2..0 and 0..10
    CHECK(e.lastStats().tilesFromCache == 2 && e.lastStats().tilesComputed == 0);

    makeTestFrame(path, 7);
    // Make sure the timestamp moves even on filesystems with coarse mtimes.
    fs::last_write_time(path, fs::last_write_time(path) + std::chrono::seconds(2));
    CHECK_NEAR(e.render(read, {}, region).pixel(3, 2)[1], testValue(3, 2, 1, 7));
    CHECK(e.lastStats().tilesComputed == 2);

    // A sequence's frames are different files, so each frame reads its own,
    // even though Read leaves the frame itself out of its cache key; held
    // frames (past the last) read the last file, so they share its tiles.
    // The files are the same size, uncompressed, and given the same time, so
    // only the path tells them apart.
    test::ExrOptions o;
    o.compression = "none";
    for (int f : {1, 2}) test::writeImage(tmp(frameName("flat", f)), o, [f](int, int, int) { return float(f); });
    fs::last_write_time(tmp(frameName("flat", 2)), fs::last_write_time(tmp(frameName("flat", 1))));
    CHECK(fs::file_size(tmp(frameName("flat", 1))) == fs::file_size(tmp(frameName("flat", 2))));
    auto& seq = g.create<ReadNode>("Seq");
    seq.setParam("file", tmp("flat.####.exr"));
    seq.setParam("first", 1);
    seq.setParam("last", 2);
    const Box px{0, 0, 1, 1};
    CHECK(e.render(seq, {1.0}, px).pixel(0, 0)[0] == 1.0f);
    CHECK(e.render(seq, {2.0}, px).pixel(0, 0)[0] == 2.0f);
    CHECK(e.lastStats().tilesComputed == 1);
    CHECK(e.render(seq, {1.0}, px).pixel(0, 0)[0] == 1.0f);
    CHECK(e.lastStats().tilesComputed == 0);
    CHECK(e.render(seq, {5.0}, px).pixel(0, 0)[0] == 2.0f);
    CHECK(e.lastStats().tilesComputed == 0);
}

static void testOpenFilesSeeChanges() {
    // Read keeps files open between reads, but a file replaced on disk (as
    // Write does, renaming over it) is read afresh, with no tile cache.
    const std::string path = tmp("replaced.exr");
    test::ExrOptions o;
    o.compression = "none";
    test::writeImage(path, o, [](int, int, int) { return 1.0f; });
    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", path);
    const Box px{0, 0, 1, 1};
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 1.0f);
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 1.0f);  // the open file again

    const std::string fresh = tmp("replaced.new.exr");
    test::writeImage(fresh, o, [](int, int, int) { return 2.0f; });
    fs::last_write_time(fresh, fs::last_write_time(path) + std::chrono::seconds(2));
    fs::rename(fresh, path);
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 2.0f);

    // A file that's gone is an error, not its old pixels.
    fs::remove(path);
    CHECK_THROWS(g_engine.render(read, {}, px), "Read1: cannot open");
}

static void testReload() {
    // A file replaced with the same size and time (a network drive's coarse
    // times, a copy keeping the old ones) looks unchanged: its cached tiles
    // and open file are used again, until the Read is reloaded.
    const std::string path = tmp("reloaded.exr");
    test::ExrOptions o;
    o.compression = "none";
    test::writeImage(path, o, [](int, int, int) { return 1.0f; });
    const auto stamp = fs::last_write_time(path);
    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    read.setParam("file", path);
    Engine cached(EngineOptions{.cacheBytes = 16 << 20});
    const Box px{0, 0, 1, 1};
    CHECK(cached.render(read, {}, px).pixel(0, 0)[0] == 1.0f);
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 1.0f);  // and keeps the file open

    auto replace = [&](float value) {  // as a copy keeping the old time
        const std::string fresh = tmp("reloaded.new.exr");
        test::writeImage(fresh, o, [value](int, int, int) { return value; });
        fs::last_write_time(fresh, stamp);
        fs::rename(fresh, path);
        CHECK(fs::last_write_time(path) == stamp);
    };
    replace(3.0f);
    CHECK(cached.render(read, {}, px).pixel(0, 0)[0] == 1.0f);    // the cached tile
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 1.0f);  // the file still open
    read.reload();
    CHECK(cached.render(read, {}, px).pixel(0, 0)[0] == 3.0f);
    CHECK(cached.lastStats().tilesComputed == 1);
    CHECK(g_engine.render(read, {}, px).pixel(0, 0)[0] == 3.0f);
    // Reloaded once, it goes on using its tiles and open file as usual.
    CHECK(cached.render(read, {}, px).pixel(0, 0)[0] == 3.0f);
    CHECK(cached.lastStats().tilesComputed == 0);
}

// ---------------------------------------------------------------- color

// Opaque colors inside the sRGB gamut, in the working space (ACEScg): made
// in linear Rec.709 and converted, so they survive an sRGB file unclipped.
static Image inGamutImage(const Box& box) {
    Image img(box, {"R", "G", "B", "A"});
    for (int y = box.y0; y < box.y1; ++y)
        for (int x = box.x0; x < box.x1; ++x) {
            float* p = img.pixel(x, y);
            p[0] = 0.02f + 0.03f * (x - box.x0);
            p[1] = 0.05f + 0.04f * (y - box.y0);
            p[2] = 0.5f;
            p[3] = 1.0f;
        }
    ColorConfig::builtin()->convert(img, "Linear Rec.709 (sRGB)", "ACEScg");
    return img;
}

static float maxDiff(const Image& a, const Image& b) {
    float m = 0;
    for (int y = a.region().y0; y < a.region().y1; ++y)
        for (int x = a.region().x0; x < a.region().x1; ++x)
            for (int c = 0; c < a.numChannels(); ++c) m = std::max(m, std::fabs(a.pixel(x, y)[c] - b.at(x, y, c)));
    return m;
}

static void testColorSpaces() {
    const Box box{0, 0, 8, 8};
    const Image working = inGamutImage(box);
    Image asSrgb = working;
    ColorConfig::builtin()->convert(asSrgb, "ACEScg", "sRGB - Texture");

    Graph g;
    auto& src = g.create<SourceNode>("Src", box, ChannelList{"R", "G", "B", "A"},
                                     [&](int x, int y, int c) { return working.pixel(x, y)[c]; });
    auto& write = g.create<WriteNode>("Write1");
    g.connect(src, write, 0);
    auto& read = g.create<ReadNode>("Read1");
    auto& raw = g.create<ReadNode>("Raw1");
    raw.setParam("colorspace", std::string("Raw"));

    auto useFile = [&](const std::string& file) {
        write.setParam("file", tmp(file));
        read.setParam("file", tmp(file));
        raw.setParam("file", tmp(file));
        write.execute(g_engine, {});
    };

    // Integer files are sRGB by default, both ways: the file holds sRGB
    // values, and reading it gives back the working-space pixels.
    write.setParam("datatype", std::string("uint16"));
    useFile("color16.tif");
    CHECK(maxDiff(g_engine.render(raw, {}, box), asSrgb) < 2.0f / 65535);
    CHECK(maxDiff(g_engine.render(read, {}, box), working) < 1e-3f);

    // "auto" goes by what the format stores: PNG asked for half writes
    // integers, so it's sRGB too.
    write.setParam("datatype", std::string("half"));
    useFile("color_half.png");
    CHECK(maxDiff(g_engine.render(raw, {}, box), asSrgb) < 1.0f / 255);
    CHECK(maxDiff(g_engine.render(read, {}, box), working) < 0.02f);

    // Float files are stored in the project's float color space, linear
    // Rec.709 unless changed, and read back from it (as half floats).
    Image asRec709 = working;
    ColorConfig::builtin()->convert(asRec709, "ACEScg", "Linear Rec.709 (sRGB)");
    useFile("color.exr");
    CHECK(maxDiff(g_engine.render(raw, {}, box), asRec709) < 1e-3f);
    CHECK(maxDiff(g_engine.render(read, {}, box), working) < 1e-3f);
    // Or ACEScg, when the project says so.
    RenderContext acescg;
    acescg.floatColorSpace = "ACEScg";
    for (Node* n : std::initializer_list<Node*>{&write, &read, &raw}) n->setParam("file", tmp("color_acescg.exr"));
    write.execute(g_engine, acescg);
    CHECK(maxDiff(g_engine.render(raw, {}, box), working) < 1e-3f);
    CHECK(maxDiff(g_engine.render(read, acescg, box), working) < 1e-3f);

    // An explicit color space: write ACEScct, read it back as ACEScct.
    write.setParam("colorspace", std::string("ACEScct"));
    read.setParam("colorspace", std::string("ACEScct"));
    useFile("color_cct.exr");
    Image asCct = working;
    ColorConfig::builtin()->convert(asCct, "ACEScg", "ACEScct");
    CHECK(maxDiff(g_engine.render(raw, {}, box), asCct) < 1e-3f);
    CHECK(maxDiff(g_engine.render(read, {}, box), working) < 2e-3f);

    // Converting only inside the data window: ACEScct maps 0 to a negative
    // value, but the padding around the image stays 0.
    const Image padded = g_engine.render(read, {}, {-4, -4, 12, 12});
    CHECK(padded.pixel(-2, -2)[0] == 0.0f && padded.pixel(10, 3)[1] == 0.0f);

    // Unknown color spaces fail, naming the node and listing what exists.
    read.setParam("colorspace", std::string("Rec.709ish"));
    CHECK_THROWS(g_engine.render(read, {}, box), "Read1: unknown color space 'Rec.709ish'");
    CHECK_THROWS(g_engine.render(read, {}, box), "ACEScg");
    write.setParam("colorspace", std::string("nope"));
    CHECK_THROWS(write.execute(g_engine, {}), "Write1: unknown color space 'nope'");
    CHECK(!fs::exists(tmp("color_cct.exr.partial")));
}

// A Write run from a snapshot writes the graph as it was when the snapshot
// was taken, its own parameters (the file name) included.
// Read's "auto" for float files: by their chromaticities when known,
// otherwise the project's float color space; autoColorSpace() says which
// and why.
static void testAutoColorSpace() {
    const Box box{0, 0, 4, 4};
    auto value = [](int x, int y, int c) { return c == 3 ? 1.0f : 0.1f * x + 0.05f * y + 0.2f * c + 0.1f; };
    auto file = [&](const std::string& name, std::optional<std::array<float, 8>> chroma) {
        test::ExrOptions o;
        o.dataWindow = o.displayWindow = box;
        o.chromaticities = chroma;
        test::writeImage(tmp(name), o, value);
    };
    file("untagged.exr", std::nullopt);
    file("rec709.exr", test::kRec709Chromaticities);
    file("acescg.exr", test::kAcesCgChromaticities);
    file("ap0.exr", std::array<float, 8>{0.7347f, 0.2653f, 0.0f, 1.0f, 0.0001f, -0.077f, 0.32168f, 0.33767f});
    file("p3.exr", std::array<float, 8>{0.68f, 0.32f, 0.265f, 0.69f, 0.15f, 0.06f, 0.3127f, 0.3290f});

    Image stored(box, {"R", "G", "B", "A"});
    for (int y = 0; y < 4; ++y)
        for (int x = 0; x < 4; ++x)
            for (int c = 0; c < 4; ++c) stored.pixel(x, y)[c] = value(x, y, c);
    auto from = [&](const std::string& cs) {
        Image img = stored;
        ColorConfig::builtin()->convert(img, cs, "ACEScg");
        return img;
    };

    Graph g;
    auto& read = g.create<ReadNode>("Read1");
    Engine e(EngineOptions{.cacheBytes = 1 << 24});  // cached: the setting must be part of the key
    RenderContext acescgDefault;
    acescgDefault.floatColorSpace = "ACEScg";
    auto check = [&](const std::string& name, const RenderContext& ctx, const std::string& cs, const std::string& reason) {
        read.setParam("file", tmp(name));
        CHECK(maxDiff(e.render(read, ctx, box), from(cs)) < 1e-4f);
        const auto chosen = read.autoColorSpace(ctx);
        CHECK(chosen && chosen->colorspace == cs);
        CHECK(chosen && chosen->reason.find(reason) != std::string::npos);
        if (chosen && chosen->reason.find(reason) == std::string::npos)
            std::fprintf(stderr, "  %s: %s\n", name.c_str(), chosen->reason.c_str());
    };
    // Untagged: the project's default, linear Rec.709 unless changed.
    check("untagged.exr", {}, "Linear Rec.709 (sRGB)", "doesn't say");
    check("untagged.exr", acescgDefault, "ACEScg", "doesn't say");
    // Tagged: what the file says, whatever the default.
    check("rec709.exr", acescgDefault, "Linear Rec.709 (sRGB)", "chromaticities");
    check("acescg.exr", {}, "ACEScg", "chromaticities");
    check("ap0.exr", {}, "ACES2065-1", "chromaticities");
    // Primaries the config has no color space for (the built-in one has no
    // P3): the default, saying so.
    check("p3.exr", {}, "Linear Rec.709 (sRGB)", "no color space for");

    // Not auto, or nothing read: nothing to say.
    read.setParam("file", tmp("untagged.exr"));
    read.setParam("colorspace", std::string("ACEScg"));
    CHECK(!read.autoColorSpace({}));
    CHECK(maxDiff(e.render(read, {}, box), stored) < 1e-6f);
    read.clearParam("colorspace");
    read.setParam("file", tmp("untagged.####.exr"));
    read.setParam("first", 5);
    read.setParam("last", 5);
    read.setParam("outside", std::string("black"));
    CHECK(!read.autoColorSpace({1.0}));

    // Integer files: sRGB, through the matte_paint role.
    read.clearParam("first");
    read.clearParam("last");
    test::ExrOptions o;
    o.dataWindow = o.displayWindow = box;
    o.type = OIIO::TypeDesc::UINT16;
    o.chromaticities.reset();
    test::writeImage(tmp("int.tif"), o, value);
    read.setParam("file", tmp("int.tif"));
    const auto chosen = read.autoColorSpace({});
    CHECK(chosen && chosen->colorspace == "matte_paint");
}

// The chromaticities attribute of a file, if it has one.
static std::optional<std::array<float, 8>> fileChromaticities(const std::string& path) {
    auto in = OIIO::ImageInput::open(path);
    if (!in) return std::nullopt;
    const auto* attr = in->spec().find_attribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8));
    if (!attr) return std::nullopt;
    std::array<float, 8> xy;
    std::memcpy(xy.data(), attr->data(), sizeof(xy));
    return xy;
}

static void testWriteChromaticities() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 4, 4}, ChannelList{"R", "G", "B", "A"},
                                     [](int x, int, int c) { return c == 3 ? 1.0f : 0.2f * x + 0.1f * c; });
    auto& write = g.create<WriteNode>("Write1");
    g.connect(src, write, 0);
    auto& read = g.create<ReadNode>("Read1");
    const Box box{0, 0, 4, 4};
    const Image original = g_engine.render(src, {}, box);
    RenderContext acescgDefault;
    acescgDefault.floatColorSpace = "ACEScg";

    // Written with the project's float color space, and tagged with it.
    auto written = [&](const std::string& name, const RenderContext& ctx) {
        write.setParam("file", tmp("tags/" + name));
        write.execute(g_engine, ctx);
        return fileChromaticities(tmp("tags/" + name));
    };
    CHECK(written("rec709.exr", {}) == test::kRec709Chromaticities);
    CHECK(written("acescg.exr", acescgDefault) == test::kAcesCgChromaticities);
    // Read's auto goes by the tag, whatever its own project's default.
    read.setParam("file", tmp("tags/acescg.exr"));
    CHECK(read.autoColorSpace({}) && read.autoColorSpace({})->colorspace == "ACEScg");
    CHECK(maxDiff(g_engine.render(read, {}, box), original) < 1e-3f);  // half

    // A chosen color space, or a role, tags with its primaries.
    write.setParam("colorspace", std::string("ACES2065-1"));
    CHECK(written("ap0.exr", {}) ==
          (std::array<float, 8>{0.7347f, 0.2653f, 0.0f, 1.0f, 0.0001f, -0.077f, 0.32168f, 0.33767f}));
    write.setParam("colorspace", std::string("scene_linear"));
    CHECK(written("role.exr", {}) == test::kAcesCgChromaticities);
    // Not linear (log, display, raw data): no tag, as primaries alone would
    // tell a reader the wrong thing.
    for (const char* cs : {"ACEScct", "sRGB - Texture", "Raw"}) {
        write.setParam("colorspace", std::string(cs));
        CHECK(!written("untagged.exr", {}));
    }
    // Not EXR: no tag.
    write.clearParam("colorspace");
    write.setParam("datatype", std::string("float"));
    CHECK(!written("float.tif", {}));
}

static void testWriteFromSnapshot() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 8, 4}, ChannelList{"R", "G", "B", "A"},
                                     [](int, int, int c) { return c == 3 ? 1.0f : 0.25f; });
    auto& grade = g.add(createNode("Grade", "Grade1"));
    auto& write = g.create<WriteNode>("Write1");
    g.connect(src, grade, 0);
    g.connect(grade, write, 0);
    grade.setParam("multiply", 2.0);
    write.setParam("file", tmp("snap/before.exr"));
    write.setParam("datatype", std::string("float"));

    const Snapshot snap = Snapshot::of(write);
    grade.setParam("multiply", 3.0);  // edits after the snapshot...
    write.setParam("file", tmp("snap/after.exr"));
    g.disconnect(grade, 0);
    CHECK(write.execute(g_engine, snap, {}) == tmp("snap/before.exr"));  // ...don't show
    CHECK(!fs::exists(tmp("snap/after.exr")));
    auto& check = g.create<ReadNode>("Check");
    check.setParam("file", tmp("snap/before.exr"));
    CHECK(g_engine.render(check, {}, {0, 0, 8, 4}).pixel(3, 2)[0] == 0.5f);

    CHECK_THROWS(write.execute(g_engine, Snapshot::of(check), {}), "Write1: the snapshot is of another node");
    // upstream() is the part feeding an input.
    const Snapshot up = snap.upstream(0);
    CHECK(up.output().node == &grade && up.entries().size() == 2 && up.entries()[0].node == &src);
    CHECK(up.output().inputs == std::vector<int>{0});
    CHECK_THROWS(up.upstream(0).upstream(0), "Src: input 0 is not connected");
}

int main() {
    g_dir = fs::current_path() / "test_read_write_tmp";
    fs::remove_all(g_dir);
    fs::create_directories(g_dir);

    try {
        testFramePattern();
        testFileSequences();
        testRoundTrip();
        testRegionsAndRange();
        testTiledRead();
        testExtraChannels();
        testBlenderMultilayer();
        testReadErrors();
        testDatatypes();
        testEmptyImage();
        testWriteErrors();
        testWriteDisplayWindow();
        testWriteIsPassThrough();
        testCacheSeesFileChanges();
        testOpenFilesSeeChanges();
    testReload();
        testColorSpaces();
        testAutoColorSpace();
        testWriteChromaticities();
        testWriteFromSnapshot();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "unexpected exception: %s\n", e.what());
        ++test::failures;
    }

    if (test::failures == 0) fs::remove_all(g_dir);
    else std::fprintf(stderr, "test files kept in %s\n", g_dir.c_str());
    return test::finish("read/write");
}
