// Crop, Reformat, Shuffle, Premult/Unpremult, Blur, Keyer, Despill, the
// time nodes (TimeOffset, FrameHold, FrameBlend, TimeBlur), Tracker,
// AddGrain, Denoise and CornerPin.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <vector>
#include <fstream>
#include <string>
#include <tuple>

#include "TestUtil.h"
#include "puke/engine/Engine.h"
#include "puke/graph/Graph.h"
#include "puke/project/CameraFile.h"
#include "puke/core/Homography.h"
#include "puke/nodes/BlurNode.h"
#include "puke/nodes/CameraNodes.h"
#include "puke/nodes/GrainNodes.h"
#include "puke/nodes/LensDistortionNode.h"
#include "puke/nodes/PanoramaNodes.h"
#include "puke/nodes/PlanarTrackerNode.h"
#include "puke/nodes/Registry.h"
#include "puke/nodes/TimeNodes.h"
#include "puke/nodes/TrackerNode.h"
#include "puke/engine/Snapshot.h"

using namespace puke;
using test::SourceNode;

namespace {

Node& add(Graph& g, const char* type, const char* name) { return g.add(createNode(type, name)); }

// Renders `node`'s whole data window in one piece and in odd-sized tiles on
// several threads; the two must match exactly. Returns the first.
Image renderChecked(const Node& node, const RenderContext& ctx = {}) {
    Engine whole({.threads = 0, .tileSize = 1 << 20, .cacheBytes = 0});
    Engine tiled({.threads = 4, .tileSize = 7, .cacheBytes = 0});
    const Box dw = whole.info(node, ctx).dataWindow;
    Image a = whole.render(node, ctx, dw), b = tiled.render(node, ctx, dw);
    bool same = a.region() == b.region() && a.channels() == b.channels();
    for (int y = dw.y0; same && y < dw.y1; ++y)
        for (int x = dw.x0; same && x < dw.x1; ++x)
            for (int c = 0; c < a.numChannels(); ++c) same = same && a.pixel(x, y)[c] == b.pixel(x, y)[c];
    CHECK(same);
    return a;
}

// Every pixel's value encodes where it is: x + 100 y, and channel c adds c/10.
float coord(int x, int y, int c) { return static_cast<float>(x + 100 * y) + c / 10.0f; }

}  // namespace

// The mean and standard deviation of channel c over an image.
std::pair<double, double> meanAndDeviation(const Image& img, int c) {
    double sum = 0, sumSq = 0;
    const Box& r = img.region();
    for (int y = r.y0; y < r.y1; ++y)
        for (int x = r.x0; x < r.x1; ++x) sum += img.pixel(x, y)[c], sumSq += double(img.pixel(x, y)[c]) * img.pixel(x, y)[c];
    const double n = double(r.area()), mean = sum / n;
    return {mean, std::sqrt(std::max(0.0, sumSq / n - mean * mean))};
}

static void testCrop() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 32, 32}, ChannelList{"R", "G", "B", "A"}, coord);
    Node& crop = add(g, "Crop", "Crop1");
    g.connect(src, crop, 0);
    crop.setParam("box_min", Vec2{4, 6});
    crop.setParam("box_max", Vec2{20.4, 26});  // rounded to whole pixels
    Engine e;
    ImageInfo info = e.info(crop, {});
    CHECK((info.dataWindow == Box{4, 6, 20, 26}) && (info.displayWindow == Box{0, 0, 32, 32}));
    Image img = renderChecked(crop);
    CHECK(img.pixel(10, 11)[2] == coord(10, 11, 2) && img.pixel(19, 25)[0] == coord(19, 25, 0));
    src.resetProbe();
    e.render(crop, {}, {0, 0, 32, 32});
    CHECK((src.requested == Box{4, 6, 20, 26}));  // nothing outside the box asked for

    // The box as the new frame.
    crop.setParam("reformat", true);
    info = e.info(crop, {});
    CHECK((info.dataWindow == Box{0, 0, 16, 20}) && (info.displayWindow == Box{0, 0, 16, 20}));
    img = renderChecked(crop);
    CHECK(img.pixel(0, 0)[0] == coord(4, 6, 0) && img.pixel(15, 19)[3] == coord(19, 25, 3));

    // A box past the image: only what's there.
    crop.setParam("reformat", false);
    crop.setParam("box_min", Vec2{-10, 20});
    crop.setParam("box_max", Vec2{50, 50});
    CHECK((e.info(crop, {}).dataWindow == Box{0, 20, 32, 32}));
    crop.setParam("box_max", Vec2{-10, 50});
    CHECK_THROWS(e.info(crop, {}), "Crop1: the box is empty");
}

static void testReformat() {
    Graph g;
    // 40x20, valued by pixel centre x (linear, which Catmull-Rom reproduces).
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 40, 20}, ChannelList{"R", "G", "B", "A"},
                                     [](int x, int, int) { return x + 0.5f; }, Box{0, 0, 40, 20});
    Node& rf = add(g, "Reformat", "Reformat1");
    g.connect(src, rf, 0);
    Engine e;
    const RenderContext hd{1, Format{80, 40}};

    // Width (the default), centred: exactly 2x.
    ImageInfo info = e.info(rf, hd);
    CHECK((info.displayWindow == Box{0, 0, 80, 40}));
    CHECK((info.dataWindow == Box{-4, -4, 84, 44}));  // the filter's reach, scaled
    Image img = renderChecked(rf, hd);
    CHECK_NEAR(img.pixel(40, 20)[0], (40 + 0.5f) / 2);
    CHECK_NEAR(img.pixel(13, 7)[1], (13 + 0.5f) / 2);

    // The project format comes from the render.
    CHECK((e.info(rf, {1, Format{20, 10}}).displayWindow == Box{0, 0, 20, 10}));

    // fit / fill / height / distort into 80x80 (input ratios 2 across, 4 down).
    const RenderContext square{1, Format{80, 80}};
    rf.setParam("resize", std::string("fit"));
    CHECK((e.info(rf, square).dataWindow == Box{-4, 16, 84, 64}));  // 2x, centred vertically
    rf.setParam("resize", std::string("fill"));
    CHECK((e.info(rf, square).dataWindow == Box{-48, -8, 128, 88}));  // 4x
    rf.setParam("resize", std::string("height"));
    CHECK((e.info(rf, square).dataWindow == Box{-48, -8, 128, 88}));
    rf.setParam("resize", std::string("distort"));
    CHECK((e.info(rf, square).dataWindow == Box{-4, -8, 84, 88}));  // 2x across, 4x down
    img = renderChecked(rf, square);
    CHECK_NEAR(img.pixel(40, 40)[0], (40 + 0.5f) / 2);

    // No scaling, corners meeting: the input exactly, in the new frame.
    rf.setParam("resize", std::string("none"));
    rf.setParam("center", false);
    info = e.info(rf, square);
    CHECK((info.dataWindow == Box{0, 0, 40, 20}) && (info.displayWindow == Box{0, 0, 80, 80}));
    img = renderChecked(rf, square);
    CHECK(img.pixel(39, 19)[0] == 39.5f);

    // A size of its own, and errors.
    rf.setParam("format", std::string("custom"));
    rf.setParam("size", Vec2{30, 30});
    CHECK((e.info(rf, square).displayWindow == Box{0, 0, 30, 30}));
    rf.setParam("size", Vec2{0, 30});
    CHECK_THROWS(e.info(rf, square), "Reformat1: size must be whole numbers");
    rf.setParam("format", std::string("project"));
    rf.setParam("resize", std::string("stretch"));
    CHECK_THROWS(e.info(rf, square), "Reformat1: resize must be none, width, height, fit, fill or distort");
    // Input infos are only there during a render.
    CHECK_THROWS(rf.inputInfo(0), "Reformat1: inputInfo() is only available while the engine renders this node");
}

static void testShuffle() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 16, 16}, ChannelList{"R", "G", "B", "A", "Z"}, coord);
    Node& sh = add(g, "Shuffle", "Shuffle1");
    g.connect(src, sh, 0);
    sh.setParam("red", std::string("B"));
    sh.setParam("green", std::string("1"));
    sh.setParam("blue", std::string("0"));
    sh.setParam("alpha", std::string("R"));
    Engine e;
    CHECK((e.info(sh, {}).channels == ChannelList{"R", "G", "B", "A", "Z"}));
    Image img = renderChecked(sh);
    const float* p = img.pixel(3, 5);
    CHECK(p[0] == coord(3, 5, 2) && p[1] == 1.0f && p[2] == 0.0f && p[3] == coord(3, 5, 0));
    CHECK(p[4] == coord(3, 5, 4));  // Z passes through

    // RGB only: A is added (zero unless filled).
    auto& rgb = g.create<SourceNode>("Rgb", Box{0, 0, 8, 8}, ChannelList{"R", "G", "B"}, coord);
    Node& sh2 = add(g, "Shuffle", "Shuffle2");
    g.connect(rgb, sh2, 0);
    CHECK((e.info(sh2, {}).channels == ChannelList{"R", "G", "B", "A"}));
    CHECK(renderChecked(sh2).pixel(2, 2)[3] == 0.0f);

    // Alpha from a second input, whose data window is bigger.
    auto& matte = g.create<SourceNode>("Matte", Box{-4, 0, 20, 16}, ChannelList{"R", "G", "B", "A"},
                                       [](int x, int, int c) { return c == 3 ? x * 0.01f : 9.0f; });
    sh2.setParam("alpha", std::string("2:A"));
    CHECK_THROWS(e.info(sh2, {}), "Shuffle2: takes a channel from input 2, which isn't connected");
    g.connect(matte, sh2, 1);
    CHECK((e.info(sh2, {}).dataWindow == Box{-4, 0, 20, 16}));
    img = renderChecked(sh2);
    CHECK_NEAR(img.pixel(5, 3)[3], 0.05f);
    CHECK(img.pixel(5, 3)[0] == coord(5, 3, 0));
    CHECK(img.pixel(-2, 3)[0] == 0.0f && img.pixel(-2, 3)[3] == -0.02f);
    // Not used: input 2 isn't rendered.
    sh2.setParam("alpha", std::string("A"));
    matte.resetProbe();
    e.render(sh2, {}, {0, 0, 8, 8});
    CHECK(matte.computeCalls == 0);

    sh2.setParam("alpha", std::string("Z"));
    CHECK_THROWS(e.info(sh2, {}), "Shuffle2: alpha can't come from 'Z': input 1 has no such channel");
    sh2.setParam("alpha", std::string("2:Z"));
    CHECK_THROWS(e.info(sh2, {}), "Shuffle2: alpha can't come from 'Z': input 2 has no such channel");

    // Any channel by name (motion vectors, say), into RGBA to view it.
    sh.setParam("red", std::string("Z"));
    CHECK(renderChecked(sh).pixel(3, 5)[0] == coord(3, 5, 4));
}

static void testPremult() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 4, 1}, ChannelList{"R", "G", "B", "A", "Z"},
                                     [](int x, int, int c) {
                                         const float px[4][5] = {{0.5f, 0.4f, 0.2f, 0.5f, 3},
                                                                 {0.3f, 0.3f, 0.3f, 0, 3},
                                                                 {1, 1, 1, 1, 3},
                                                                 {0.8f, 0.6f, 0.4f, 2, 3}};
                                         return px[x][c];
                                     });
    Node& pre = add(g, "Premult", "Premult1");
    Node& un = add(g, "Unpremult", "Unpremult1");
    g.connect(src, pre, 0);
    g.connect(pre, un, 0);
    Image a = renderChecked(pre);
    CHECK_NEAR(a.pixel(0, 0)[0], 0.25f);
    CHECK_NEAR(a.pixel(0, 0)[2], 0.1f);
    CHECK(a.pixel(0, 0)[3] == 0.5f && a.pixel(0, 0)[4] == 3.0f);  // alpha and others untouched
    CHECK(a.pixel(1, 0)[0] == 0.0f);
    CHECK_NEAR(a.pixel(3, 0)[1], 1.2f);
    Image b = renderChecked(un);  // and back, except where alpha is 0
    CHECK_NEAR(b.pixel(0, 0)[1], 0.4f);
    CHECK_NEAR(b.pixel(3, 0)[0], 0.8f);
    CHECK(b.pixel(1, 0)[0] == 0.0f);

    // Without alpha: unchanged.
    auto& rgb = g.create<SourceNode>("Rgb", Box{0, 0, 2, 2}, ChannelList{"R", "G", "B"}, coord);
    Node& un2 = add(g, "Unpremult", "Unpremult2");
    g.connect(rgb, un2, 0);
    CHECK(renderChecked(un2).pixel(1, 1)[2] == coord(1, 1, 2));
}

static void testBlur() {
    Graph g;
    // One bright pixel at (10, 10).
    auto& dot = g.create<SourceNode>("Dot", Box{0, 0, 21, 21}, ChannelList{"R", "G", "B", "A"},
                                     [](int x, int y, int) { return x == 10 && y == 10 ? 1.0f : 0.0f; });
    auto& blur = static_cast<BlurNode&>(add(g, "Blur", "Blur1"));
    g.connect(dot, blur, 0);
    Engine e;

    // Size 0: untouched.
    CHECK((e.info(blur, {}).dataWindow == Box{0, 0, 21, 21}));
    CHECK(renderChecked(blur).pixel(10, 10)[0] == 1.0f);

    // Box kernels: size 2 weights the end pixels by half.
    blur.setParam("filter", std::string("box"));
    CHECK((blur.kernel(2) == std::vector<float>{0.25f, 0.5f, 0.25f}));
    CHECK((blur.kernel(3) == std::vector<float>{1 / 3.0f, 1 / 3.0f, 1 / 3.0f}));
    blur.setParam("size", Vec2{3, 0});  // across only
    CHECK((e.info(blur, {}).dataWindow == Box{-1, 0, 22, 21}));
    Image img = renderChecked(blur);
    CHECK_NEAR(img.pixel(9, 10)[0], 1 / 3.0f);
    CHECK_NEAR(img.pixel(11, 10)[1], 1 / 3.0f);
    CHECK(img.pixel(12, 10)[0] == 0.0f && img.pixel(10, 9)[0] == 0.0f);

    // Gaussian: reaches size/2 each way, symmetric, adds up to what went in.
    blur.setParam("filter", std::string("gaussian"));
    blur.setParam("size", 9.0);  // one number: both directions
    CHECK((e.info(blur, {}).dataWindow == Box{-5, -5, 26, 26}));
    img = renderChecked(blur);
    double sum = 0;
    for (int y = 5; y <= 15; ++y)
        for (int x = 5; x <= 15; ++x) sum += img.pixel(x, y)[0];
    CHECK(std::fabs(sum - 1.0) < 1e-5);
    CHECK(img.pixel(10, 10)[0] > img.pixel(11, 10)[0] && img.pixel(11, 10)[0] > img.pixel(13, 10)[0]);
    CHECK(img.pixel(7, 10)[0] == img.pixel(13, 10)[0] && img.pixel(10, 7)[0] == img.pixel(13, 10)[0]);
    CHECK(img.pixel(15, 10)[0] > 0.0f);

    blur.setParam("size", -1.0);
    CHECK_THROWS(e.info(blur, {}), "Blur1: size must be from 0 to 10000");
    blur.setParam("size", 2.0);
    blur.setParam("filter", std::string("triangle"));
    CHECK_THROWS(e.info(blur, {}), "Blur1: filter must be gaussian or box, not 'triangle'");
}

// Blur against a plain two-pass convolution, written the obvious way:
// every size and filter, both pass orders, an offset data window, and
// (through renderChecked) tiled renders matching untiled ones.
static void testBlurMatchesReference() {
    Graph g;
    auto& src = g.create<SourceNode>("Noise", Box{-3, 2, 37, 27}, ChannelList{"R", "G", "A"}, [](int x, int y, int c) {
        return static_cast<float>(((x * 7919 + y * 104729 + c * 31) % 1000) / 1000.0);
    });
    auto& blur = static_cast<BlurNode&>(add(g, "Blur", "Blur1"));
    g.connect(src, blur, 0);
    const Image in = Engine().render(src, {}, Box{-3, 2, 37, 27});

    auto reference = [&](const Box& box, const std::vector<float>& kx, const std::vector<float>& ky) {
        const int rx = static_cast<int>(kx.size() / 2), ry = static_cast<int>(ky.size() / 2);
        const Box mid{box.x0, box.y0 - ry, box.x1, box.y1 + ry};
        Image across(mid, in.channels()), out(box, in.channels());
        for (int y = mid.y0; y < mid.y1; ++y)
            for (int x = mid.x0; x < mid.x1; ++x)
                for (int c = 0; c < in.numChannels(); ++c)
                    for (int k = -rx; k <= rx; ++k) across.pixel(x, y)[c] += kx[k + rx] * in.at(x + k, y, c);
        for (int y = box.y0; y < box.y1; ++y)
            for (int x = box.x0; x < box.x1; ++x)
                for (int c = 0; c < in.numChannels(); ++c)
                    for (int k = -ry; k <= ry; ++k) out.pixel(x, y)[c] += ky[k + ry] * across.at(x, y + k, c);
        return out;
    };

    for (const char* filter : {"gaussian", "box"}) {
        blur.setParam("filter", std::string(filter));
        for (const Vec2 size : {Vec2{0, 0}, Vec2{3, 0}, Vec2{0, 7.5}, Vec2{9, 2}, Vec2{2, 9}, Vec2{6, 6}, Vec2{41, 60},
                                Vec2{29.5, 3}, Vec2{1.5, 137.3}}) {
            blur.setParam("size", size);
            const Image got = renderChecked(blur);
            const Image want = reference(got.region(), blur.kernel(size[0]), blur.kernel(size[1]));
            float worst = 0;
            for (int y = got.region().y0; y < got.region().y1; ++y)
                for (int x = got.region().x0; x < got.region().x1; ++x)
                    for (int c = 0; c < got.numChannels(); ++c)
                        worst = std::max(worst, std::fabs(got.pixel(x, y)[c] - want.pixel(x, y)[c]));
    CHECK(worst < 1e-5f);
            if (worst >= 1e-5f) std::fprintf(stderr, "  %s %g x %g: off by %g\n", filter, size[0], size[1], worst);
        }
    }
}

// A green screen plate, one column per kind of pixel (each 4 wide), with
// a Z channel that should pass through.
//   x 0-3    the screen                (0.05, 0.3, 0.05)
//   x 4-7    halfway: half the screen's difference  (0.05, 0.175, 0.05)
//   x 8-11   skin, no greener than its others        (0.4, 0.3, 0.2)
//   x 12-15  yellow: green, but so is red            (0.3, 0.3, 0.0)
float plate(int x, int, int c) {
    static const float px[4][4] = {{0.05f, 0.3f, 0.05f, 7}, {0.05f, 0.175f, 0.05f, 7}, {0.4f, 0.3f, 0.2f, 7},
                                   {0.3f, 0.3f, 0.0f, 7}};
    return px[std::clamp(x / 4, 0, 3)][c];
}

static void testKeyer() {
    Graph g;
    auto& src = g.create<SourceNode>("Plate", Box{0, 0, 16, 4}, ChannelList{"R", "G", "B", "Z"}, plate);
    Node& key = add(g, "Keyer", "Keyer1");
    g.connect(src, key, 0);
    key.setParam("screen_color", Color{0.05, 0.3, 0.05, 1});
    Engine e;
    CHECK((e.info(key, {}).channels == ChannelList{"R", "G", "B", "A", "Z"}));
    CHECK((e.info(key, {}).dataWindow == Box{0, 0, 16, 4}));

    // The screen keys to 0, half its difference to 0.5, skin stays solid;
    // premultiplied by default. Z passes through.
    Image img = renderChecked(key);
    auto alpha = [&](int x) { return img.pixel(x, 1)[3]; };
    CHECK_NEAR(alpha(1), 0.0f);
    CHECK_NEAR(img.pixel(1, 1)[1], 0.0f);
    CHECK_NEAR(alpha(5), 0.5f);
    CHECK_NEAR(img.pixel(5, 1)[1], 0.175f * 0.5f);
    CHECK(alpha(9) == 1.0f && img.pixel(9, 1)[0] == 0.4f);
    CHECK_NEAR(alpha(13), 1 - 0.15 / 0.25);  // yellow: green minus the average of red and blue
    CHECK(img.pixel(13, 1)[4] == 7.0f);

    // Max of the others keeps yellow solid; so does weighting red alone.
    key.setParam("others", std::string("max"));
    CHECK(renderChecked(key).pixel(13, 1)[3] == 1.0f);
    key.setParam("others", std::string("average"));
    key.setParam("balance", 1.0);
    img = renderChecked(key);
    CHECK(alpha(13) == 1.0f);
    CHECK_NEAR(alpha(1), 0.0f);  // (the screen's own reference changes with it)
    key.setParam("balance", 0.5);

    // Gain pulls out more; the clips stretch what's left.
    key.setParam("gain", 2.0);
    CHECK_NEAR(renderChecked(key).pixel(5, 1)[3], 0.0f);
    key.setParam("gain", 1.0);
    key.setParam("clip_white", 0.5);
    CHECK(renderChecked(key).pixel(5, 1)[3] == 1.0f);
    key.setParam("clip_black", 0.25);
    key.setParam("clip_white", 0.75);
    CHECK_NEAR(renderChecked(key).pixel(5, 1)[3], 0.5f);
    key.setParam("clip_black", 0.0);
    key.setParam("clip_white", 1.0);

    // Outputs: the color untouched, or the matte everywhere.
    key.setParam("output", std::string("unpremultiplied"));
    img = renderChecked(key);
    CHECK(img.pixel(5, 1)[1] == 0.175f && img.pixel(1, 1)[1] == 0.3f);
    key.setParam("output", std::string("matte"));
    img = renderChecked(key);
    CHECK_NEAR(img.pixel(5, 1)[0], 0.5f);
    CHECK_NEAR(img.pixel(5, 1)[2], 0.5f);
    CHECK(img.pixel(9, 1)[1] == 1.0f && img.pixel(9, 1)[4] == 7.0f);

    // Softness blurs the matte (the same whole or tiled), not past the
    // input's data window: alpha stays 0 outside it.
    key.setParam("softness", 4.0);
    img = renderChecked(key);
    CHECK(img.pixel(3, 1)[3] > 0.0f && img.pixel(3, 1)[3] < 0.5f);  // the screen, next to the halfway column
    CHECK(img.pixel(15, 1)[3] < 1.0f);  // the edge of the picture: black beyond it
    CHECK((e.info(key, {}).dataWindow == Box{0, 0, 16, 4}));
    key.setParam("softness", 0.0);

    // A blue screen: blue is the screen's channel.
    auto& blue = g.create<SourceNode>("Blue", Box{0, 0, 4, 4}, ChannelList{"R", "G", "B"},
                                      [](int x, int, int c) { return c == 2 ? (x < 2 ? 0.5f : 0.1f) : 0.1f; });
    Node& bkey = add(g, "Keyer", "Keyer2");
    g.connect(blue, bkey, 0);
    bkey.setParam("screen_color", Color{0.1, 0.1, 0.5, 1});
    img = renderChecked(bkey);
    CHECK_NEAR(img.pixel(0, 0)[3], 0.0f);  // (float pixels against a double color: not exactly 0)
    CHECK(img.pixel(3, 0)[3] == 1.0f);

    // Problems, named.
    bkey.setParam("screen_color", Color{0.3, 0.3, 0.3, 1});
    CHECK_THROWS(e.render(bkey, {}, {0, 0, 4, 4}), "Keyer2: screen_color must have more of one channel");
    auto& gray = g.create<SourceNode>("Gray", Box{0, 0, 4, 4}, ChannelList{"Y"}, [](int, int, int) { return 1.0f; });
    g.connect(gray, bkey, 0);
    CHECK_THROWS(e.info(bkey, {}), "Keyer2: needs an image with R, G and B");
}

static void testDespill() {
    Graph g;
    // Green spill (0.2, 0.5, 0.3), and a pixel with none (0.5, 0.2, 0.3).
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 2, 1}, ChannelList{"R", "G", "B", "A"}, [](int x, int, int c) {
        static const float px[2][4] = {{0.2f, 0.5f, 0.3f, 0.8f}, {0.5f, 0.2f, 0.3f, 1}};
        return px[x][c];
    });
    Node& ds = add(g, "Despill", "Despill1");
    g.connect(src, ds, 0);
    Image img = renderChecked(ds);
    CHECK_NEAR(img.pixel(0, 0)[1], 0.25f);  // the average of red and blue
    CHECK(img.pixel(0, 0)[0] == 0.2f && img.pixel(0, 0)[2] == 0.3f && img.pixel(0, 0)[3] == 0.8f);
    CHECK(img.pixel(1, 0)[1] == 0.2f);  // nothing to remove
    ds.setParam("limit", std::string("max"));
    CHECK_NEAR(renderChecked(ds).pixel(0, 0)[1], 0.3f);
    ds.setParam("mix", 0.5);
    CHECK_NEAR(renderChecked(ds).pixel(0, 0)[1], 0.4f);
    ds.setParam("mix", 1.0);
    ds.setParam("limit", std::string("average"));

    // The spill taken out, as a matte in R, G, B and A.
    ds.setParam("output", std::string("spill"));
    img = renderChecked(ds);
    CHECK_NEAR(img.pixel(0, 0)[0], 0.25f);
    CHECK_NEAR(img.pixel(0, 0)[3], 0.25f);
    CHECK(img.pixel(1, 0)[3] == 0.0f);
    ds.setParam("output", std::string("despilled"));

    // Blue: limits blue instead.
    ds.setParam("screen", std::string("blue"));
    img = renderChecked(ds);
    CHECK(img.pixel(0, 0)[1] == 0.5f);
    CHECK_NEAR(img.pixel(1, 0)[2], 0.3f);  // (0.5 + 0.2) / 2 = 0.35: no blue spill
    ds.setParam("screen", std::string("magenta"));
    CHECK_THROWS(Engine().render(ds, {}, {0, 0, 2, 1}), "Despill1: screen must be green or blue");
}

// Despill is linear in brightness, so it commutes with a Keyer's premultiply:
// key (premultiplied) then despill = key (unpremultiplied), despill, premult.
static void testKeyThenDespill() {
    Graph g;
    auto& src = g.create<SourceNode>("Plate", Box{0, 0, 16, 4}, ChannelList{"R", "G", "B"}, plate);
    auto keyer = [&](const char* name, const char* output) -> Node& {
        Node& k = add(g, "Keyer", name);
        k.setParam("screen_color", Color{0.05, 0.3, 0.05, 1});
        k.setParam("output", std::string(output));
        g.connect(src, k, 0);
        return k;
    };
    Node& ds1 = add(g, "Despill", "Despill1");
    g.connect(keyer("Keyer1", "premultiplied"), ds1, 0);
    Node& ds2 = add(g, "Despill", "Despill2");
    g.connect(keyer("Keyer2", "unpremultiplied"), ds2, 0);
    Node& pm = add(g, "Premult", "Premult1");
    g.connect(ds2, pm, 0);
    const Image a = renderChecked(ds1), b = renderChecked(pm);
    for (int x : {1, 5, 9, 13})
        for (int c = 0; c < 4; ++c) CHECK_NEAR(a.pixel(x, 1)[c], b.pixel(x, 1)[c]);
}

namespace {

// A clip whose every frame looks different: frame f is f wide (and 4 high)
// and every pixel is f + c/10 in channel c. Frames from 7 on have no alpha.
class FrameSource : public Node {
public:
    using Node::Node;
    const char* typeName() const override { return "FrameSource"; }
    static ChannelList channelsAt(double f) { return f < 7 ? ChannelList{"R", "G", "B", "A"} : ChannelList{"R", "G", "B"}; }
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, static_cast<int>(ctx.frame), 4}, Box{0, 0, 20, 4}, channelsAt(ctx.frame)};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, channelsAt(ctx.frame));
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x)
                for (int c = 0; c < out.numChannels(); ++c)
                    out.pixel(x, y)[c] = static_cast<float>(ctx.frame) + c / 10.0f;
        return out;
    }
};

RenderContext frameCtx(double frame) {
    RenderContext ctx;
    ctx.frame = frame;
    ctx.format = {20, 4};
    return ctx;
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

}  // namespace

static void testTimeOffset() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    Node& off = add(g, "TimeOffset", "TimeOffset1");
    g.connect(src, off, 0);
    Engine e;

    // No offset: the input as it is.
    CHECK((e.info(off, frameCtx(5)).dataWindow == Box{0, 0, 5, 4}));
    CHECK(near(renderChecked(off, frameCtx(5)).at(2, 1, 0), 5.0f));

    // Delayed by 2: frame 5 is the input's frame 3, data window and all.
    off.setParam("offset", 2);
    ImageInfo info = e.info(off, frameCtx(5));
    CHECK((info.dataWindow == Box{0, 0, 3, 4}) && info.channels.size() == 4);
    Image img = renderChecked(off, frameCtx(5));
    CHECK((img.region() == Box{0, 0, 3, 4}) && near(img.at(2, 3, 0), 3.0f) && near(img.at(1, 0, 3), 3.3f));

    // Earlier: frame 5 shows frame 8, with its channels (no alpha).
    off.setParam("offset", -3);
    info = e.info(off, frameCtx(5));
    CHECK((info.dataWindow == Box{0, 0, 8, 4}) && info.channels.size() == 3);
    CHECK(near(renderChecked(off, frameCtx(5)).at(7, 0, 2), 8.2f));

    // Animated: the offset at the frame rendering.
    Curve c;
    c.setKey(1, 0.0);
    c.setKey(11, 10.0);
    off.setCurve("offset", c);  // 4 at frame 5: shows frame 1
    CHECK(near(renderChecked(off, frameCtx(5)).at(0, 0, 0), 1.0f));

    // Cached like any other node: the same render again is all cache hits.
    off.setParam("offset", 2);
    Engine cached({.cacheBytes = 1 << 20});
    const Image before = cached.render(off, frameCtx(5), {0, 0, 3, 4});
    CHECK(near(cached.render(off, frameCtx(5), {0, 0, 3, 4}).at(0, 0, 0), before.at(0, 0, 0)) &&
          cached.lastStats().tilesFromCache == 1);
}

static void testFrameHold() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    Node& hold = add(g, "FrameHold", "FrameHold1");
    g.connect(src, hold, 0);
    hold.setParam("frame", 4);
    Engine e;
    for (double f : {1.0, 4.0, 9.0, 120.0}) {
        const ImageInfo info = e.info(hold, frameCtx(f));
        const Image img = renderChecked(hold, frameCtx(f));
        CHECK((info.dataWindow == Box{0, 0, 4, 4}) && near(img.at(3, 2, 0), 4.0f) && near(img.at(0, 0, 3), 4.3f));
    }
    // Default: frame 1.
    hold.clearParam("frame");
    CHECK(near(renderChecked(hold, frameCtx(6)).at(0, 0, 1), 1.1f));
}

static void testFrameBlend() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    Node& blend = add(g, "FrameBlend", "FrameBlend1");
    g.connect(src, blend, 0);
    Engine e;

    // Default: frames 4, 5 and 6 averaged. Frame 6 is widest, so the data
    // window covers it; where only some frames have pixels, the others add
    // zero.
    ImageInfo info = e.info(blend, frameCtx(5));
    CHECK((info.dataWindow == Box{0, 0, 6, 4}) && info.channels.size() == 4);
    Image img = renderChecked(blend, frameCtx(5));
    CHECK(near(img.at(0, 0, 0), 5.0f) && near(img.at(0, 0, 3), 5.3f));
    CHECK(near(img.at(4, 0, 0), (5 + 6) / 3.0f));  // frame 4 is only 4 wide
    CHECK(near(img.at(5, 0, 0), 6 / 3.0f));

    // Before only, and a frame without alpha: frame 7 has none, so the
    // blend's alpha (frame 7's channels: none) isn't there either; at frame
    // 6 (frames 5..7, frame 6's channels), frame 7 adds no alpha.
    blend.setParam("after", 0);
    blend.setParam("before", 2);
    info = e.info(blend, frameCtx(7));
    CHECK((info.dataWindow == Box{0, 0, 7, 4}) && info.channels.size() == 3);
    CHECK(near(renderChecked(blend, frameCtx(7)).at(0, 0, 1), (5 + 6 + 7) / 3.0f + 0.1f));
    blend.setParam("before", 1);
    blend.setParam("after", 1);
    img = renderChecked(blend, frameCtx(6));
    CHECK(img.numChannels() == 4 && near(img.at(0, 0, 3), (5.3f + 6.3f) / 3.0f));

    // None either side: the input.
    blend.setParam("before", 0);
    blend.setParam("after", 0);
    CHECK(near(renderChecked(blend, frameCtx(5)).at(1, 1, 2), 5.2f));

    // Bad ranges are refused with a message.
    blend.setParam("before", -1);
    bool threw = false;
    try {
        e.info(blend, frameCtx(5));
    } catch (const Error& ex) {
        threw = std::string(ex.what()).find("negative") != std::string::npos;
    }
    CHECK(threw);
    blend.setParam("before", 600);
    blend.setParam("after", 600);
    threw = false;
    try {
        e.render(blend, frameCtx(5), {0, 0, 4, 4});
    } catch (const Error& ex) {
        threw = std::string(ex.what()).find("at most 1000") != std::string::npos;
    }
    CHECK(threw);
}

namespace {

// Every pixel is the frame up to frame 3, then 3 from there on.
class HeldClip : public Node {
public:
    using Node::Node;
    const char* typeName() const override { return "HeldClip"; }
    bool dependsOnFrame() const override { return false; }
    void appendHash(Hasher& h, const RenderContext& ctx) const override { h.add(std::min(ctx.frame, 3.0)); }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 4, 4}, Box{0, 0, 20, 4}, ChannelList{"R"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R"});
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) out.pixel(x, y)[0] = static_cast<float>(std::min(ctx.frame, 3.0));
        return out;
    }
};

}  // namespace

static void testRetime() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    auto& retime = static_cast<RetimeNode&>(add(g, "Retime", "Retime1"));
    g.connect(src, retime, 0);
    Engine e;
    auto at = [](double frame, double first) {
        RenderContext ctx = frameCtx(frame);
        ctx.firstFrame = first;
        return ctx;
    };

    // Default: speed 1 from the first frame, so the input as it is.
    CHECK(retime.sourceTime(at(5, 1)) == 5);
    CHECK((e.info(retime, at(5, 1)).dataWindow == Box{0, 0, 5, 4}));
    CHECK(near(renderChecked(retime, at(5, 1)).at(2, 1, 0), 5.0f));

    // Half speed: frame 5 is the input's frame 3; frame 6 is halfway to 4,
    // so frames 3 and 4 blended evenly, over both data windows (frame 3's
    // channels). Where only frame 4 has pixels, half of it.
    retime.setParam("speed", 0.5);
    CHECK(near(renderChecked(retime, at(5, 1)).at(0, 0, 3), 3.3f));
    CHECK((e.info(retime, at(6, 1)).dataWindow == Box{0, 0, 4, 4}));
    Image img = renderChecked(retime, at(6, 1));
    CHECK(img.numChannels() == 4 && near(img.at(0, 0, 0), 3.5f) && near(img.at(3, 0, 0), 2.0f));
    // Nearest: frame 4 (halfway rounds up).
    retime.setParam("filter", std::string("nearest"));
    img = renderChecked(retime, at(6, 1));
    CHECK((img.region() == Box{0, 0, 4, 4}) && near(img.at(3, 0, 0), 4.0f));
    retime.setParam("filter", std::string("blend"));

    // From another first frame; double speed reaches frame 7 (no alpha).
    retime.setParam("speed", 2.0);
    CHECK(retime.sourceTime(at(5, 3)) == 7);
    CHECK(e.info(retime, at(5, 3)).channels.size() == 3);
    // Backwards, and before the first frame.
    retime.setParam("speed", -1.0);
    CHECK(retime.sourceTime(at(12, 10)) == 8 && retime.sourceTime(at(8, 10)) == 12);
    // Speeds that add up to a whole frame give that frame alone.
    retime.setParam("speed", 0.1);
    CHECK(retime.sourceTime(at(11, 1)) == 2);
    CHECK((e.info(retime, at(11, 1)).dataWindow == Box{0, 0, 2, 4}));

    // An animated speed adds up as it changes: rising evenly from 0 at
    // frame 1 to 2 at frame 5, it covers 1 frame by frame 3 and 4 by frame 5.
    Curve speed;
    speed.setKey(1, 0.0, Curve::Interp::Linear);
    speed.setKey(5, 2.0, Curve::Interp::Linear);
    retime.setCurve("speed", speed);
    CHECK(near(static_cast<float>(retime.sourceTime(at(3, 1))), 2.0f));
    CHECK(near(static_cast<float>(retime.sourceTime(at(5, 1))), 5.0f));
    CHECK(near(static_cast<float>(retime.sourceTime(at(2, 1))), 1.25f));
    CHECK(near(renderChecked(retime, at(5, 1)).at(0, 0, 0), 5.0f));
    retime.setCurve("speed", {});

    // Frame mode: the frame to show, here a quarter past frame 2.
    retime.setParam("mode", std::string("frame"));
    retime.setParam("frame", 2.25);
    img = renderChecked(retime, at(9, 1));
    CHECK(near(img.at(0, 0, 0), 2.25f) && near(img.at(2, 0, 0), 0.75f));

    // Two frames that blend the same input frames by different amounts
    // aren't mistaken for each other in the cache, even when everything
    // else about them is the same (a clip that holds still from frame 3:
    // frames 3 and 4 differ only in how they weigh frames 1 and 2).
    retime.setParam("mode", std::string("speed"));
    retime.setParam("speed", 0.25);
    auto& held = g.create<HeldClip>("Held");
    g.connect(held, retime, 0);
    Engine cached({.cacheBytes = 1 << 20});
    CHECK(near(cached.render(retime, at(3, 1), {0, 0, 1, 1}).at(0, 0, 0), 1.5f));
    CHECK(near(cached.render(retime, at(4, 1), {0, 0, 1, 1}).at(0, 0, 0), 1.75f));
    CHECK(near(cached.render(retime, at(3, 1), {0, 0, 1, 1}).at(0, 0, 0), 1.5f) &&
          cached.lastStats().tilesFromCache == 1);
    g.connect(src, retime, 0);

    retime.setParam("mode", std::string("fast"));
    CHECK_THROWS(e.info(retime, at(2, 1)), "Retime1: mode must be speed or frame, not 'fast'");
    retime.setParam("mode", std::string("speed"));
    retime.setParam("filter", std::string("optical"));
    CHECK_THROWS(e.info(retime, at(2, 1)), "Retime1: filter must be nearest, blend or motion, not 'optical'");
}

namespace {

// One bright pixel at (10, 2), on every frame.
class Dot : public Node {
public:
    using Node::Node;
    const char* typeName() const override { return "Dot"; }
    bool dependsOnFrame() const override { return false; }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{10, 2, 11, 3}, Box{0, 0, 100, 5}, {"R", "G", "B", "A"}};
    }
    Image compute(const RenderContext&, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R", "G", "B", "A"});
        if (region.contains(10, 2))
            for (int c = 0; c < 4; ++c) out.pixel(10, 2)[c] = 1;
        return out;
    }
};

}  // namespace

static void testTimeBlur() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    Node& blur = add(g, "TimeBlur", "TimeBlur1");
    g.connect(src, blur, 0);
    Engine e;
    auto times = [&](double frame) { return blur.inputFrames(frameCtx(frame), 0); };

    // Default: 10 samples over half a frame, centred: 4.775, 4.825 ... 5.225.
    std::vector<double> t = times(5);
    CHECK(t.size() == 10 && std::fabs(t.front() - 4.775) < 1e-12 && std::fabs(t.back() - 5.225) < 1e-12);
    // The source's value is its time, so the average is the frame. Its data
    // window is the time's whole part wide: 4 before frame 5, 5 from it, so
    // the output covers 5, and its last column only has the later half.
    CHECK((e.info(blur, frameCtx(5)).dataWindow == Box{0, 0, 5, 4}));
    Image img = renderChecked(blur, frameCtx(5));
    CHECK(near(img.at(0, 0, 0), 5.0f) && near(img.at(0, 0, 3), 5.3f));
    CHECK(near(img.at(4, 0, 0), (5.025f + 5.075f + 5.125f + 5.175f + 5.225f) / 10));

    // Starting or ending at the frame.
    blur.setParam("samples", 4);
    blur.setParam("shutter", 1.0);
    blur.setParam("shutter_offset", std::string("start"));
    CHECK((times(5) == std::vector<double>{5.125, 5.375, 5.625, 5.875}));
    CHECK(near(renderChecked(blur, frameCtx(5)).at(0, 0, 0), 5.5f));
    blur.setParam("shutter_offset", std::string("end"));
    CHECK((times(5) == std::vector<double>{4.125, 4.375, 4.625, 4.875}));
    CHECK(near(renderChecked(blur, frameCtx(5)).at(0, 0, 0), 4.5f));
    // Centred, an odd number of samples has one on the frame exactly.
    blur.setParam("shutter_offset", std::string("centred"));
    blur.setParam("samples", 5);
    t = times(5);
    CHECK(t.size() == 5 && t[2] == 5.0);
    // A closed shutter: the frame itself, once.
    blur.setParam("shutter", 0.0);
    CHECK((times(5) == std::vector<double>{5.0}));
    CHECK(near(renderChecked(blur, frameCtx(5)).at(1, 1, 2), 5.2f));

    // Bad parameters are refused with a message.
    auto refuses = [&](const char* key, ParamValue v, const std::string& message) {
        const ParamValue before = blur.params().at(key);
        blur.setParam(key, std::move(v));
        bool threw = false;
        try {
            e.info(blur, frameCtx(5));
        } catch (const Error& ex) {
            threw = std::string(ex.what()).find(message) != std::string::npos;
        }
        blur.setParam(key, before);
        return threw;
    };
    CHECK(refuses("samples", 0, "at least 1"));
    CHECK(refuses("samples", 2000, "at most 1000"));
    CHECK(refuses("shutter", -1.0, "can't be negative"));
    CHECK(refuses("shutter_offset", std::string("middle"), "centred, start or end"));

    // Motion blur: a dot moved 10 pixels a frame by an animated Transform
    // smears across the 5 pixels it moves while the shutter's open, keeping
    // its brightness.
    auto& dot = g.create<Dot>("Dot");
    Node& move = add(g, "Transform", "Move");
    g.connect(dot, move, 0);
    Curve slide;
    slide.setKey(1, Vec2{0, 0}, Curve::Interp::Linear);
    slide.setKey(11, Vec2{100, 0}, Curve::Interp::Linear);
    move.setCurve("translate", slide);
    Node& mb = add(g, "TimeBlur", "TimeBlur2");
    g.connect(move, mb, 0);
    mb.setParam("samples", 20);
    RenderContext ctx = frameCtx(5);
    ctx.format = {100, 5};
    const Image sharp = e.render(move, ctx, {0, 0, 100, 5});
    const Image smeared = e.render(mb, ctx, {0, 0, 100, 5});
    double sum = 0, peak = 0;
    int lit = 0;
    for (int x = 0; x < 100; ++x) {
        const double v = smeared.at(x, 2, 0);
        sum += v;
        peak = std::max(peak, v);
        if (v > 0.05) ++lit;
    }
    CHECK(near(sharp.at(50, 2, 0), 1.0f));  // at frame 5, the dot is at 10 + 40
    // Open from 4.75 to 5.25: the dot's centre goes from 48.25 to 52.75, so
    // pixels 48 to 52 get about a fifth each.
    CHECK(std::fabs(sum - 1) < 1e-3 && peak < 0.25 && lit == 5);
    bool even = true;
    for (int x = 48; x <= 52; ++x) even = even && std::fabs(smeared.at(x, 2, 0) - 0.2f) < 0.02f;
    CHECK(even && smeared.at(56, 2, 0) == 0.0f && smeared.at(44, 2, 0) == 0.0f);
}

// Time nodes downstream of each other: a hold of a blend of an offset.
static void testTimeNodesChained() {
    Graph g;
    auto& src = g.create<FrameSource>("Src");
    Node& off = add(g, "TimeOffset", "TimeOffset1");
    Node& blend = add(g, "FrameBlend", "FrameBlend1");
    Node& hold = add(g, "FrameHold", "FrameHold1");
    g.connect(src, off, 0);
    g.connect(off, blend, 0);
    g.connect(blend, hold, 0);
    off.setParam("offset", -1);  // blend at 4: offset at 3, 4, 5 = source 4, 5, 6
    hold.setParam("frame", 4);
    const Image img = renderChecked(hold, frameCtx(10));
    CHECK((img.region() == Box{0, 0, 6, 4}) && near(img.at(0, 0, 0), 5.0f) && near(img.at(5, 0, 0), 2.0f));
}

namespace {

// A feature to track: a few blobs of different sizes around `centre`,
// worked out at each pixel's centre, so it moves by fractions of a pixel
// exactly.
float feature(double x, double y, Vec2 centre) {
    const double dx = x - centre[0], dy = y - centre[1];
    auto blob = [&](double ox, double oy, double size) {
        return std::exp(-((dx - ox) * (dx - ox) + (dy - oy) * (dy - oy)) / size);
    };
    return static_cast<float>(blob(0, 0, 30) + 0.6 * blob(6, -4, 6) + 0.4 * blob(-5, 5, 10));
}

// The feature's path: frame f at pathAt(f). Frames from `hiddenFrom` on
// show nothing (the feature's covered).
Vec2 pathAt(double f) { return {40 + 2.5 * f, 30 + 6 * std::sin(f / 3)}; }

class MovingFeature : public Node {
public:
    using Node::Node;
    double hiddenFrom = 1e9;
    const char* typeName() const override { return "MovingFeature"; }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 120, 60}, Box{0, 0, 120, 60}, ChannelList{"R", "G", "B"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R", "G", "B"});
        if (ctx.frame >= hiddenFrom) return out;
        const Vec2 c = pathAt(ctx.frame);
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) {
                const float v = feature(x + 0.5, y + 0.5, c);
                for (int k = 0; k < 3; ++k) out.pixel(x, y)[k] = v * (1 + 0.2f * k);
            }
        return out;
    }
};

Image featureImage(Vec2 centre, float gain = 1, float lift = 0) {
    Image img(Box{0, 0, 80, 60}, {"R", "G", "B"});
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 80; ++x)
            for (int k = 0; k < 3; ++k) img.pixel(x, y)[k] = feature(x + 0.5, y + 0.5, centre) * gain + lift;
    return img;
}

bool close(Vec2 a, Vec2 b, double tolerance) {
    return std::fabs(a[0] - b[0]) < tolerance && std::fabs(a[1] - b[1]) < tolerance;
}

}  // namespace

static void testFindPattern() {
    const Image a = featureImage({30, 25});
    // Moved by a fraction of a pixel, found from a guess a few pixels off.
    const Image b = featureImage({33.3, 22.4});
    auto m = findPattern(a, {30, 25}, b, {31, 24}, 21, 41);
    CHECK(m && close(m->position, {33.3, 22.4}, 0.02) && m->score > 0.99);

    // Brighter and lifted: still found (zero-mean, normalized).
    m = findPattern(a, {30, 25}, featureImage({33.3, 22.4}, 3, 0.5), {31, 24}, 21, 41);
    CHECK(m && close(m->position, {33.3, 22.4}, 0.02) && m->score > 0.99);

    // Nothing to follow.
    std::string why;
    const Image flat(Box{0, 0, 80, 60}, {"R", "G", "B"});
    CHECK(!findPattern(flat, {30, 25}, b, {31, 24}, 21, 41, &why) && why.find("flat") != std::string::npos);

    // Moved further than the search area: the best match is on its edge.
    why.clear();
    CHECK(!findPattern(a, {30, 25}, featureImage({48, 25}), {30, 25}, 21, 31, &why) &&
          why.find("edge") != std::string::npos);
}

static void testTrackFrames() {
    Graph g;
    auto& src = g.create<MovingFeature>("Src");
    auto& tracker = static_cast<TrackerNode&>(add(g, "Tracker", "Tracker1"));
    g.connect(src, tracker, 0);
    tracker.setParam("track", pathAt(1));

    // Forwards: the path, to well under a pixel, with good scores.
    TrackResult r = trackFrames(tracker, g.settings(), 1, 12);
    CHECK(r.stopped.empty() && r.keys.size() == 12);
    bool onPath = true;
    for (const TrackKey& k : r.keys) onPath = onPath && close(k.positions[0], pathAt(k.frame), 0.05) && k.score > 0.95;
    CHECK(onPath);
    CHECK(r.keys.front().frame == 1 && r.keys.back().frame == 12);

    // Backwards, from where the track is at frame 12.
    tracker.setParam("track", pathAt(12));
    r = trackFrames(tracker, g.settings(), 12, 3);
    CHECK(r.stopped.empty() && r.keys.size() == 10 && r.keys.back().frame == 3 && close(r.keys.back().positions[0], pathAt(3), 0.05));

    // From the track's value at `first` when it's animated.
    Curve c;
    c.setKey(5, pathAt(5));
    tracker.setCurve("track", c);
    r = trackFrames(tracker, g.settings(), 5, 7);
    CHECK(r.keys.size() == 3 && close(r.keys.back().positions[0], pathAt(7), 0.05));

    // The feature covered from frame 8: stops there, keeping the frames before.
    src.hiddenFrom = 8;
    tracker.setParam("track", pathAt(1));
    r = trackFrames(tracker, g.settings(), 1, 12);
    CHECK(r.keys.size() == 7 && r.keys.back().frame == 7 && r.stopped.find("frame 8") == 0);
    src.hiddenFrom = 1e9;

    // Cancelled: only the start.
    std::atomic<bool> cancel{true};
    int told = 0;
    r = trackFrames(tracker, g.settings(), 1, 12, &cancel, [&](const TrackKey&) { ++told; });
    CHECK(r.keys.size() == 1 && r.stopped == "cancelled" && told == 1);

    // Errors.
    tracker.setParam("search_size", 25);
    CHECK_THROWS(trackFrames(tracker, g.settings(), 1, 3), "search_size must be bigger than pattern_size");
    tracker.clearParam("search_size");
    g.disconnect(tracker, 0);
    CHECK_THROWS(trackFrames(tracker, g.settings(), 1, 3), "its input isn't connected");
}

static void testTrackerMoves() {
    Graph g;
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 32, 32}, ChannelList{"R", "G", "B", "A"}, coord);
    Node& tracker = add(g, "Tracker", "Tracker1");
    g.connect(src, tracker, 0);
    Curve c;
    c.setKey(1, Vec2{10, 10});
    c.setKey(5, Vec2{13, 8});
    tracker.setCurve("track", c);
    tracker.setParam("reference_frame", 1);
    RenderContext at5;
    at5.frame = 5;

    // None: the input as it is.
    CHECK(renderChecked(tracker, at5).pixel(4, 4)[0] == coord(4, 4, 0));

    // Stabilize: moved back by (3, -2), so the feature stays where it was on
    // frame 1. (The data window grows by the cubic filter's reach, 2.)
    tracker.setParam("mode", std::string("stabilize"));
    Engine e;
    CHECK((e.info(tracker, at5).dataWindow == Box{-5, 0, 31, 36}));
    Image img = renderChecked(tracker, at5);
    CHECK(near(img.pixel(4, 4)[1], coord(7, 2, 1)));
    // On the reference frame itself, nothing moves.
    CHECK(renderChecked(tracker, {}).pixel(4, 4)[0] == coord(4, 4, 0));

    // Match-move: moved with the feature.
    tracker.setParam("mode", std::string("match-move"));
    img = renderChecked(tracker, at5);
    CHECK((img.region() == Box{1, -4, 37, 32}) && near(img.pixel(10, 10)[2], coord(7, 12, 2)));

    // Half size: half as far, as a Transform by the same amount is.
    RenderContext half = at5;
    half.scale = 0.5;
    Node& xf = add(g, "Transform", "Transform1");
    g.connect(src, xf, 0);
    xf.setParam("translate", Vec2{3, -2});
    const Image a = renderChecked(tracker, half), b = renderChecked(xf, half);
    bool same = a.region() == b.region();
    for (int y = a.region().y0; same && y < a.region().y1; ++y)
        for (int x = a.region().x0; x < a.region().x1; ++x) same = same && a.pixel(x, y)[0] == b.pixel(x, y)[0];
    CHECK(same && !a.region().empty());

    // Editing the track at the reference frame alone changes frame 5's
    // image, and its cache key.
    const auto key = Engine::renderKey(Snapshot::of(tracker), at5);
    c.setKey(1, Vec2{11, 10});
    tracker.setCurve("track", c);
    CHECK(Engine::renderKey(Snapshot::of(tracker), at5) != key);
    CHECK(near(renderChecked(tracker, at5).pixel(10, 10)[0], coord(8, 12, 0)));

    tracker.setParam("mode", std::string("sideways"));
    CHECK_THROWS(e.info(tracker, at5), "mode must be none, stabilize or match-move");
}

namespace {

// Four soft spots (the corners of a square, 40 pixels apart round
// (48, 48)), turning 2 degrees and growing 2% a frame round the middle
// from frame 1. With `growing`, each spot also widens a lot over the frames.
class Spots : public Node {
public:
    Spots(std::string name, bool growing) : Node(std::move(name)), growing_(growing) {}
    const char* typeName() const override { return "Spots"; }
    static Vec2 at(int i, double frame) {
        const double corners[4][2] = {{-20, -20}, {20, -20}, {20, 20}, {-20, 20}};
        const double a = (frame - 1) * 2 * 3.14159265358979 / 180, k = 1 + 0.02 * (frame - 1);
        const double x = corners[i][0], y = corners[i][1];
        return {48 + k * (std::cos(a) * x - std::sin(a) * y), 48 + k * (std::sin(a) * x + std::cos(a) * y)};
    }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 96, 96}, Box{0, 0, 96, 96}, ChannelList{"R", "G", "B", "A"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R", "G", "B", "A"});
        const double sigma = growing_ ? 1.5 + 0.5 * (ctx.frame - 1) : 2.5;
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) {
                double v = 0;
                for (int i = 0; i < 4; ++i) {
                    const Vec2 p = at(i, ctx.frame);
                    const double dx = x + 0.5 - p[0], dy = y + 0.5 - p[1];
                    v += std::exp(-(dx * dx + dy * dy) / (2 * sigma * sigma));
                }
                for (int c = 0; c < 3; ++c) out.pixel(x, y)[c] = float(v);
                out.pixel(x, y)[3] = 1;
            }
        return out;
    }

private:
    bool growing_;
};

bool closeTo(Vec2 a, Vec2 b, double tolerance) { return std::hypot(a[0] - b[0], a[1] - b[1]) < tolerance; }

// A textured square (40..120 by 30..90 on frame 1) seen in perspective as
// the camera moves: its corners drift by different amounts each frame.
// Behind it, a background of its own moves the other way. `fading`: the
// light on it dims 4% a frame. `occluded`: a textured disc of radius 24
// crosses in front of it, left to right, 7 pixels a frame. `curtain`: a
// curtain hides all but its top strip (12 of its 60 pixels), and the
// picture has grain (see Curtain).
enum class Curtain {
    none,
    staying,  // from frame 3 on, and the square keeps its shape (corners from `steadyCorner`)
    lifting,  // on frames 3 to 8, and the square turns as usual
};
class Panel : public Node {
public:
    Panel(std::string name, bool fading, bool occluded = false, Curtain curtain = Curtain::none)
        : Node(std::move(name)), fading_(fading), occluded_(occluded), curtain_(curtain) {}
    static Vec2 cornerOf(Curtain curtain, int i, double frame) {
        return curtain == Curtain::staying ? steadyCorner(i, frame) : corner(i, frame);
    }
    // From the picture on `frame` to the square's own coordinates.
    static Homography toSquare(Curtain curtain, double frame) {
        Homography::Quad at;
        for (int i = 0; i < 4; ++i) at[i] = {cornerOf(curtain, i, frame)[0], cornerOf(curtain, i, frame)[1]};
        return *Homography::fromQuads(at, square());
    }
    static bool curtainDrawn(Curtain curtain, double frame) {
        return curtain != Curtain::none && frame >= 3 && (curtain == Curtain::staying || frame <= 8);
    }
    // Whether a point (in the square's coordinates) is behind the curtain,
    // or within `grow` of its edge: the line 12 pixels down the square.
    static bool behindCurtain(Vec2 onSquare, double grow = 0) { return onSquare[1] > 42 - grow; }
    static double discCentre(double frame) { return 50 + 7 * (frame - 1); }
    // Whether (x, y) is on the disc, or within `grow` pixels of it.
    static bool onDisc(double frame, double x, double y, double grow = 0) {
        return std::hypot(x - discCentre(frame), y - 62) < 24 + grow;
    }
    const char* typeName() const override { return "Panel"; }
    static Homography::Quad square() { return {{{40, 30}, {120, 30}, {120, 90}, {40, 90}}}; }
    // The curtained one's corners: the square moving right and down, and
    // growing 1% a frame.
    static Vec2 steadyCorner(int i, double frame) {
        const double a = frame - 1, grow = 1 + 0.01 * a;
        return {80 + (square()[i][0] - 80) * grow + 2.0 * a, 60 + (square()[i][1] - 60) * grow + 0.8 * a};
    }
    static Vec2 corner(int i, double frame) {
        const double a = frame - 1;
        const double drift[4][2] = {{2.0, 0.8}, {0.6, 1.6}, {1.4, -0.4}, {2.4, 0.2}};
        return {square()[i][0] + drift[i][0] * a, square()[i][1] + drift[i][1] * a};
    }
    static Homography view(double frame) {
        Homography::Quad to;
        for (int i = 0; i < 4; ++i) to[i] = {corner(i, frame)[0], corner(i, frame)[1]};
        return *Homography::fromQuads(square(), to);
    }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 160, 120}, Box{0, 0, 160, 120}, ChannelList{"R", "G", "B", "A"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R", "G", "B", "A"});
        const Homography back = toSquare(curtain_, ctx.frame);
        const bool curtained = curtainDrawn(curtain_, ctx.frame);
        const double light = fading_ ? 1 - 0.04 * (ctx.frame - 1) : 1;
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) {
                const auto p = back.apply(x + 0.5, y + 0.5);
                const double u = (*p)[0], v = (*p)[1];
                double value;
                if (u >= 40 && u <= 120 && v >= 30 && v <= 90)
                    value = light * (0.5 + 0.2 * std::sin(u / 4) * std::cos(v / 5) + 0.15 * std::sin((u + 2 * v) / 7));
                else {  // the background, moving left
                    const double bx = x + 0.5 + 3 * (ctx.frame - 1), by = y + 0.5;
                    value = 0.3 + 0.2 * std::sin(bx / 3) * std::sin(by / 4);
                }
                if (occluded_ && onDisc(ctx.frame, x + 0.5, y + 0.5))  // its texture moves with it
                    value = 0.5 + 0.45 * std::sin((x + 0.5 - discCentre(ctx.frame)) / 2.5) * std::cos(y / 3.0);
                if (curtain_ != Curtain::none) {
                    if (curtained && behindCurtain({u, v}))  // folds, swaying
                        value = 0.4 + 0.3 * std::sin((x + 0.5) / 3 + ctx.frame);
                    // Grain: a fixed scramble of the pixel and frame.
                    const unsigned h = (unsigned(x) * 73856093u) ^ (unsigned(y) * 19349663u) ^
                                       (unsigned(ctx.frame) * 83492791u);
                    value += 0.04 * (double((h * 2654435761u) >> 8 & 0xffff) / 0xffff - 0.5);
                }
                for (int c = 0; c < 3; ++c) out.pixel(x, y)[c] = float(value);
                out.pixel(x, y)[3] = 1;
            }
        return out;
    }

private:
    bool fading_, occluded_;
    Curtain curtain_;
};

// Panel's curtain as a matte (A): 1 on it, and 2 pixels above its edge.
class CurtainMatte : public Node {
public:
    CurtainMatte(std::string name, Curtain curtain) : Node(std::move(name)), curtain_(curtain) {}
    const char* typeName() const override { return "CurtainMatte"; }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 160, 120}, Box{0, 0, 160, 120}, ChannelList{"A"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"A"});
        const Homography toSquare = Panel::toSquare(curtain_, ctx.frame);
        const bool drawn = Panel::curtainDrawn(curtain_, ctx.frame);
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) {
                const auto p = toSquare.apply(x + 0.5, y + 0.5);
                out.pixel(x, y)[0] = drawn && Panel::behindCurtain({(*p)[0], (*p)[1]}, 2) ? 1.f : 0.f;
            }
        return out;
    }

private:
    Curtain curtain_;
};

// Panel's disc as a matte: 1 on it, and 2 pixels around it, in `channel`.
class Disc : public Node {
public:
    explicit Disc(std::string name, std::string channel = "A") : Node(std::move(name)), channel_(std::move(channel)) {}
    const char* typeName() const override { return "Disc"; }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 160, 120}, Box{0, 0, 160, 120}, ChannelList{channel_}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {channel_});
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x)
                out.pixel(x, y)[0] = Panel::onDisc(ctx.frame, x + 0.5, y + 0.5, 2) ? 1.f : 0.f;
        return out;
    }

private:
    std::string channel_;
};

}  // namespace

static void testPlanarTracker() {
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    auto& tracker = static_cast<PlanarTrackerNode&>(add(g, "PlanarTracker", "PlanarTracker1"));
    g.connect(panel, tracker, 0);
    for (int i = 0; i < 4; ++i) tracker.setParam(PlanarTrackerNode::cornerParam(i), Panel::corner(i, 1));
    CHECK(tracker.points(1) == 4 && tracker.pointParam(3) == "corner4");

    // It passes its input through.
    const Image through = renderChecked(tracker);
    CHECK(through.region() == (Box{0, 0, 160, 120}) && through.pixel(80, 60)[0] == renderChecked(panel).pixel(80, 60)[0]);

    // The corners followed in perspective, though the background moves another way.
    const TrackResult r = trackFrames(tracker, g.settings(), 1, 10);
    CHECK(r.stopped.empty() && r.keys.size() == 10 && r.keys.back().positions.size() == 4);
    bool onPath = true;
    double worst = 1;
    for (const TrackKey& k : r.keys) {
        for (int i = 0; i < 4; ++i) onPath = onPath && closeTo(k.positions[i], Panel::corner(i, k.frame), 0.05);
        worst = std::min(worst, k.score);
    }
    CHECK(onPath && worst > 0.99);
    // Backwards too, from the last frame.
    for (int i = 0; i < 4; ++i) tracker.setParam(PlanarTrackerNode::cornerParam(i), Panel::corner(i, 10));
    const TrackResult back = trackFrames(tracker, g.settings(), 10, 1);
    CHECK(back.stopped.empty() && back.keys.size() == 10 && closeTo(back.keys.back().positions[2], Panel::corner(2, 1), 0.05));

    // Keyed as corner1 .. corner4, and a CornerPin following them.
    for (auto& [key, curve] : trackedCurves(tracker, r)) tracker.setCurve(key, std::move(curve));
    CHECK(tracker.curve("corner2") && tracker.curve("corner2")->keys().size() == 10);
    tracker.setParam("reference_frame", 1);
    const CornerPinKeys pin = cornerPinFromTracker(tracker);
    CHECK(closeTo(pin.from[1], Panel::corner(1, 1), 1e-9) && pin.to[3] == *tracker.curve("corner4"));

    // A surface whose light changes: matched with its brightness, so still followed.
    auto& fading = g.create<Panel>("Fading", true);
    auto& t2 = static_cast<PlanarTrackerNode&>(add(g, "PlanarTracker", "PlanarTracker2"));
    g.connect(fading, t2, 0);
    for (int i = 0; i < 4; ++i) t2.setParam(PlanarTrackerNode::cornerParam(i), Panel::corner(i, 1));
    const TrackResult dim = trackFrames(t2, g.settings(), 1, 10);
    CHECK(dim.stopped.empty() && closeTo(dim.keys.back().positions[0], Panel::corner(0, 10), 0.05));
    // The frame before's surface: follows too, drifting a little.
    t2.setParam("pattern", std::string("every frame"));
    const TrackResult each = trackFrames(t2, g.settings(), 1, 10);
    CHECK(each.stopped.empty() && closeTo(each.keys.back().positions[0], Panel::corner(0, 10), 0.2));

    // What it can't do.
    t2.setParam("corner2", Vec2{40, 90});  // sides crossing
    CHECK_THROWS(trackFrames(t2, g.settings(), 1, 10), "PlanarTracker2: the corners must go round a four-sided shape");
    t2.setParam("corner2", Panel::corner(1, 1));
    t2.setParam("min_score", 1.0);  // nothing real matches perfectly
    const TrackResult strict = trackFrames(t2, g.settings(), 1, 10);
    CHECK(strict.keys.size() == 1 && strict.stopped.rfind("frame 2: the surface matched with a score of", 0) == 0 &&
          strict.stopped.find("below min_score") != std::string::npos);
    t2.setParam("min_score", 0.8);
    Node& flat = add(g, "Constant", "Flat");
    g.connect(flat, t2, 0);
    CHECK_THROWS(trackFrames(t2, g.settings(), 1, 10), "PlanarTracker2: the surface is flat");
    g.disconnect(t2, 0);
    CHECK_THROWS(trackFrames(t2, g.settings(), 1, 10), "PlanarTracker2: nothing to track");

    // Something passing in front: a textured disc covering up to a third of
    // the panel. On its own it pulls the corners off; with a matte of it the
    // surface is followed by what can be seen.
    auto& occluded = g.create<Panel>("Occluded", false, true);
    auto& disc = g.create<Disc>("Disc");
    auto& t3 = static_cast<PlanarTrackerNode&>(add(g, "PlanarTracker", "PlanarTracker3"));
    CHECK(t3.maxInputs() == 2 && t3.inputOptional(1) && t3.inputLabel(1) == "matte");
    g.connect(occluded, t3, 0);
    for (int i = 0; i < 4; ++i) t3.setParam(PlanarTrackerNode::cornerParam(i), Panel::corner(i, 1));
    auto worstError = [](const TrackResult& result) {
        double worst = 0;
        for (const TrackKey& k : result.keys)
            for (int i = 0; i < 4; ++i)
                worst = std::max(worst, std::hypot(k.positions[i][0] - Panel::corner(i, k.frame)[0],
                                                   k.positions[i][1] - Panel::corner(i, k.frame)[1]));
        return worst;
    };
    const TrackResult unmatted = trackFrames(t3, g.settings(), 1, 10);
    CHECK(unmatted.keys.size() < 10 || worstError(unmatted) > 0.5);
    g.connect(disc, t3, 1);
    const TrackResult matted = trackFrames(t3, g.settings(), 1, 10);
    CHECK(matted.stopped.empty() && matted.keys.size() == 10 && worstError(matted) < 0.05);
    for (int i = 0; i < 4; ++i) t3.setParam(PlanarTrackerNode::cornerParam(i), Panel::corner(i, 10));
    const TrackResult mattedBack = trackFrames(t3, g.settings(), 10, 1);
    // Backwards, the disc hides another side on the first frame, so fewer
    // pixels are seen on both (down to a fifth): still well within a pixel.
    CHECK(mattedBack.stopped.empty() && mattedBack.keys.size() == 10 && worstError(mattedBack) < 0.1);
    // With a matte, it still passes its input through.
    const Image passed = renderChecked(t3);
    CHECK(passed.pixel(80, 60)[0] == renderChecked(occluded).pixel(80, 60)[0]);
    // It needs an alpha.
    auto& noAlpha = g.create<Disc>("NoAlpha", "R");
    g.connect(noAlpha, t3, 1);
    CHECK_THROWS(trackFrames(t3, g.settings(), 10, 1), "PlanarTracker3: its matte has no alpha (A) channel");

    // Only a strip along the top seen for most of the way: too little to
    // tell the surface's shape from, so it's kept, and the bottom corners
    // aren't pulled off by the grain (as a full fit's are, by 6 pixels).
    auto curtainedTrack = [&](Curtain curtain, const std::string& name, const std::string& pattern = "first frame") {
        auto& curtained = g.create<Panel>(name, false, false, curtain);
        auto& matte = g.create<CurtainMatte>(name + "Matte", curtain);
        auto& t = static_cast<PlanarTrackerNode&>(add(g, "PlanarTracker", (name + "Tracker").c_str()));
        g.connect(curtained, t, 0);
        g.connect(matte, t, 1);
        for (int i = 0; i < 4; ++i) t.setParam(PlanarTrackerNode::cornerParam(i), Panel::cornerOf(curtain, i, 1));
        t.setParam("pattern", pattern);
        const TrackResult result = trackFrames(t, g.settings(), 1, 10);
        double worst = 0;
        for (const TrackKey& k : result.keys)
            for (int i = 0; i < 4; ++i)
                worst = std::max(worst, std::hypot(k.positions[i][0] - Panel::cornerOf(curtain, i, k.frame)[0],
                                                   k.positions[i][1] - Panel::cornerOf(curtain, i, k.frame)[1]));
        return std::pair{result.stopped.empty() && result.keys.size() == 10, worst};
    };
    const auto [stayingTracked, stayingWorst] = curtainedTrack(Curtain::staying, "Staying");
    CHECK(stayingTracked && stayingWorst < 0.3);
    // A surface turning behind the curtain: the shape kept drifts from its
    // real one, unseen. Once it's seen whole again, that drift is spread
    // back over the frames it was kept, so they don't jump to it.
    const auto [liftingTracked, liftingWorst] = curtainedTrack(Curtain::lifting, "Lifting");
    CHECK(liftingTracked && liftingWorst < 1);
    // Matching the frame before's surface (just the strip, while it's
    // curtained), its shape is only kept when a full fit loses it: it drifts
    // a little, as before, rather than holding a shape it never gets back from.
    const auto [eachTracked, eachWorst] = curtainedTrack(Curtain::lifting, "LiftingEach", "every frame");
    CHECK(eachTracked && eachWorst < 5);
}

static void testTrackerPoints() {
    Graph g;
    auto& spots = g.create<Spots>("Spots", false);
    auto& tracker = static_cast<TrackerNode&>(add(g, "Tracker", "Tracker1"));
    g.connect(spots, tracker, 0);
    tracker.setParam("points", 4);
    for (int i = 0; i < 4; ++i) tracker.setParam(TrackerNode::trackParam(i), Spots::at(i, 1));
    tracker.setParam("pattern_size", 15);
    tracker.setParam("search_size", 31);

    // All four tracked, keyed as track .. track4.
    const TrackResult r = trackFrames(tracker, g.settings(), 1, 8);
    CHECK(r.stopped.empty() && r.keys.size() == 8 && r.keys.back().positions.size() == 4);
    bool onPath = true;
    for (const TrackKey& k : r.keys)
        for (int i = 0; i < 4; ++i) onPath = onPath && closeTo(k.positions[i], Spots::at(i, k.frame), 0.1);
    CHECK(onPath);
    for (auto& [key, curve] : trackedCurves(tracker, r)) tracker.setCurve(key, std::move(curve));
    CHECK(tracker.curve("track4") && tracker.curve("track4")->keys().size() == 8);

    // Match-move, rotate and scale: the input turned and grown as the spots
    // are, so on frame 8 the frame-1 spot positions land on frame 8's.
    tracker.setParam("reference_frame", 1);
    tracker.setParam("mode", std::string("match-move"));
    tracker.setParam("transform", std::string("rotate and scale"));
    const Affine m = tracker.motion(8);
    bool fits = true;
    for (int i = 0; i < 4; ++i) {
        const auto [x, y] = m.apply(Spots::at(i, 1)[0], Spots::at(i, 1)[1]);
        fits = fits && closeTo({x, y}, Spots::at(i, 8), 0.1);
    }
    CHECK(fits && std::fabs(std::sqrt(m.determinant()) - 1.14) < 0.005);  // grown 14%
    // Stabilize: the other way, so frame 8's spots go back to frame 1's.
    tracker.setParam("mode", std::string("stabilize"));
    const auto [sx, sy] = tracker.motion(8).apply(Spots::at(2, 8)[0], Spots::at(2, 8)[1]);
    CHECK(closeTo({sx, sy}, Spots::at(2, 1), 0.1));
    RenderContext at8;
    at8.frame = 8;
    const Vec2 home = Spots::at(0, 1);
    CHECK(renderChecked(tracker, at8).pixel(int(home[0]), int(home[1]))[0] > 0.8);  // a spot back where it was
    // Translate only: the spots' average movement (here none: they turn round their middle).
    tracker.setParam("transform", std::string("translate"));
    CHECK(std::fabs(tracker.motion(8).c) < 0.1 && std::fabs(tracker.motion(8).f) < 0.1 && tracker.motion(8).a == 1);

    // A CornerPin from the four tracks: from the reference frame's, to the curves.
    const CornerPinKeys pin = cornerPinFromTracker(tracker);
    CHECK(closeTo(pin.from[1], Spots::at(1, 1), 0.01) && pin.to[3] == *tracker.curve("track4"));
    tracker.setParam("points", 2);
    CHECK_THROWS(cornerPinFromTracker(tracker), "Tracker1: a corner pin needs four points (points is 2)");
    tracker.setParam("points", 1);
    tracker.setParam("transform", std::string("rotate and scale"));
    CHECK_THROWS(tracker.motion(8), "Tracker1: rotate and scale needs two or more points");
    tracker.setParam("points", 5);
    CHECK_THROWS(tracker.motion(8), "Tracker1: points must be 1, 2, 3 or 4");

    // A feature that changes: the first frame's pattern loses it; the frame before's follows it.
    auto& growing = g.create<Spots>("Growing", true);
    auto& t2 = static_cast<TrackerNode&>(add(g, "Tracker", "Tracker2"));
    g.connect(growing, t2, 0);
    t2.setParam("track", Spots::at(0, 1));
    t2.setParam("pattern_size", 15);
    t2.setParam("search_size", 31);
    t2.setParam("min_score", 0.9);
    const TrackResult lost = trackFrames(t2, g.settings(), 1, 12);
    CHECK(!lost.stopped.empty() && lost.stopped.find("below min_score") != std::string::npos);
    t2.setParam("pattern", std::string("every frame"));
    const TrackResult kept = trackFrames(t2, g.settings(), 1, 12);
    CHECK(kept.stopped.empty() && closeTo(kept.keys.back().positions[0], Spots::at(0, 12), 0.5));
    t2.setParam("pattern", std::string("sometimes"));
    CHECK_THROWS(trackFrames(t2, g.settings(), 1, 12), "Tracker2: pattern must be first frame or every frame");
}

static void testAddGrain() {
    Graph g;
    const Box box{0, 0, 96, 96};
    // Mid-gray (0.18), four times brighter in G, with an alpha of 1.
    auto& src = g.create<SourceNode>("Src", box, ChannelList{"R", "G", "B", "A"},
                                     [](int, int, int c) { return c == 1 ? 0.72f : c == 3 ? 1.0f : 0.18f; }, box);
    Node& grain = add(g, "AddGrain", "AddGrain1");
    g.connect(src, grain, 0);
    grain.setParam("size", Color{0, 2, 0, 0});
    grain.setParam("intensity", Color{0.02, 0.02, 0, 0});
    RenderContext ctx;
    ctx.frame = 10;
    const Image img = renderChecked(grain, ctx);  // the same however it's tiled
    auto [meanR, devR] = meanAndDeviation(img, 0);
    CHECK(std::fabs(meanR - 0.18) < 0.001 && std::fabs(devR - 0.02) < 0.001);  // intensity at mid-gray
    auto [meanG, devG] = meanAndDeviation(img, 1);
    CHECK(std::fabs(meanG - 0.72) < 0.002 && std::fabs(devG - 0.04) < 0.003);  // (0.72 / 0.18) ^ 0.5 = 2 times
    CHECK(meanAndDeviation(img, 2).second < 1e-6 && meanAndDeviation(img, 3).second < 1e-6);  // no intensity; alpha
    // The sizes asked for, measured back.
    const GrainMeasure m = measureGrain(img, box);
    CHECK(m.channels[0].size < 0.3 && std::fabs(m.channels[1].size - 2) < 0.2);
    CHECK(std::fabs(m.channels[1].noise - 0.04) < 0.003 && std::fabs(m.channels[1].mean - 0.72) < 0.002);

    // At a proxy scale the grain is scaled down with the picture.
    RenderContext proxy = ctx;
    proxy.scale = 0.5;
    CHECK(std::fabs(measureGrain(Engine().render(grain, proxy, box), box).channels[1].size - 1) < 0.15);

    // Response 0: the same grain at any brightness.
    grain.setParam("response", 0.0);
    CHECK(std::fabs(meanAndDeviation(renderChecked(grain, ctx), 1).second - 0.02) < 0.002);
    grain.setParam("response", 0.5);

    // New grain on every frame, the same on a frame's fractions, another with another seed.
    auto pixel = [&](double frame) {
        RenderContext c;
        c.frame = frame;
        return Engine().render(grain, c, {5, 5, 6, 6}).pixel(5, 5)[0];
    };
    CHECK(pixel(10) == img.pixel(5, 5)[0] && pixel(10.2) == pixel(10) && pixel(11) != pixel(10));
    grain.setParam("seed", 3);
    CHECK(pixel(10) != img.pixel(5, 5)[0]);
    grain.setParam("seed", 0);

    // Premultiplied: half covered, its color half of mid-gray, gets half the grain; uncovered, none.
    auto& half = g.create<SourceNode>("Half", box, ChannelList{"R", "G", "B", "A"},
                                      [](int x, int, int c) { return x < 48 ? (c == 3 ? 0.5f : 0.09f) : 0.0f; }, box);
    g.connect(half, grain, 0);
    const Image premult = renderChecked(grain, ctx);
    Image left({0, 0, 48, 96}, premult.channels()), right({48, 0, 96, 96}, premult.channels());
    for (int y = 0; y < 96; ++y)
        for (int x = 0; x < 96; ++x)
            for (int c = 0; c < 4; ++c) (x < 48 ? left : right).pixel(x, y)[c] = premult.pixel(x, y)[c];
    CHECK(std::fabs(meanAndDeviation(left, 0).second - 0.01) < 0.001);
    CHECK(meanAndDeviation(right, 0).second == 0 && meanAndDeviation(right, 0).first == 0);

    grain.setParam("intensity", Color{-1, 0, 0, 0});
    CHECK_THROWS(Engine().render(grain, ctx, box), "AddGrain1: intensity can't be negative");
    CHECK_THROWS(measureGrain(img, {0, 0, 20, 96}), "at least 24 pixels each way, not 20x96");
}

namespace {

// R, G and B are a value per frame (5 on frame 10: a flash), everywhere; A is 1.
class Flash : public Node {
public:
    using Node::Node;
    const char* typeName() const override { return "Flash"; }
    static float valueAt(double f) { return f == 10 ? 5.0f : float(f) / 100; }
    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override {
        return {Box{0, 0, 8, 8}, Box{0, 0, 8, 8}, ChannelList{"R", "G", "B", "A"}};
    }
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const>) const override {
        Image out(region, {"R", "G", "B", "A"});
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x)
                for (int c = 0; c < 4; ++c) out.pixel(x, y)[c] = c == 3 ? 1.0f : valueAt(ctx.frame);
        return out;
    }
};

}  // namespace

static void testDenoise() {
    Graph g;
    const Box box{0, 0, 96, 96};
    // A step edge (0.1 left, 0.9 right) with grain of strength 0.02 at mid-gray.
    auto& src = g.create<SourceNode>("Src", box, ChannelList{"R", "G", "B", "A"},
                                     [](int x, int, int c) { return c == 3 ? 1.0f : x < 48 ? 0.1f : 0.9f; }, box);
    Node& grain = add(g, "AddGrain", "AddGrain1");
    grain.setParam("size", Color{0, 0, 0, 0});
    grain.setParam("intensity", Color{0.02, 0.02, 0.02, 0});
    g.connect(src, grain, 0);
    Node& dn = add(g, "Denoise", "Denoise1");
    g.connect(grain, dn, 0);
    dn.setParam("noise", Color{0.02, 0.02, 0.02, 0});
    RenderContext ctx;
    ctx.frame = 5;
    const Image noisy = Engine().render(grain, ctx, box);
    const Image clean = renderChecked(dn, ctx);  // the same however it's tiled
    auto part = [](const Image& img, Box b) {
        Image out(b, img.channels());
        for (int y = b.y0; y < b.y1; ++y)
            for (int x = b.x0; x < b.x1; ++x)
                for (int c = 0; c < img.numChannels(); ++c) out.pixel(x, y)[c] = img.pixel(x, y)[c];
        return out;
    };
    const Box left{4, 4, 44, 92}, right{52, 4, 92, 92};
    auto [noisyMean, noisyDev] = meanAndDeviation(part(noisy, right), 0);
    auto [cleanMean, cleanDev] = meanAndDeviation(part(clean, right), 0);
    CHECK(cleanDev < noisyDev / 2.5 && std::fabs(cleanMean - noisyMean) < 0.002);  // less grain, same color
    CHECK(meanAndDeviation(part(clean, left), 0).second < meanAndDeviation(part(noisy, left), 0).second / 2.5);
    // The edge stays sharp: the pixels either side keep to their own side.
    double worst = 0;
    for (int y = 0; y < 96; ++y)
        worst = std::max({worst, std::fabs(clean.pixel(47, y)[0] - 0.1), std::fabs(clean.pixel(48, y)[0] - 0.9)});
    CHECK(worst < 0.1);
    CHECK(meanAndDeviation(clean, 3).second < 1e-6 && clean.pixel(3, 3)[3] == 1.0f);  // alpha passes through

    // No noise in a channel, or a mix of 0: left alone.
    dn.setParam("noise", Color{0, 0.02, 0.02, 0});
    CHECK(renderChecked(dn, ctx).pixel(10, 10)[0] == noisy.pixel(10, 10)[0]);
    dn.setParam("noise", Color{0.02, 0.02, 0.02, 0});
    dn.setParam("mix", 0.0);
    CHECK(renderChecked(dn, ctx).pixel(10, 10)[1] == noisy.pixel(10, 10)[1]);
    dn.setParam("mix", 1.0);

    // Spatial needs its neighbours: size pixels around, fewer at a proxy scale.
    CHECK((dn.inputRegion(ctx, 0, Box{10, 10, 20, 20}) == Box{7, 7, 23, 23}));
    RenderContext half = ctx;
    half.scale = 0.5;
    CHECK((dn.inputRegion(half, 0, Box{10, 10, 20, 20}) == Box{8, 8, 22, 22}));

    // Temporal: a median over frames either side takes out a one-frame flash.
    auto& flash = g.create<Flash>("Flash");
    g.connect(flash, dn, 0);
    dn.setParam("method", std::string("temporal"));
    CHECK((dn.inputFrames(ctx, 0) == std::vector<double>{3, 4, 5, 6, 7}));
    CHECK((dn.inputRegion(ctx, 0, Box{10, 10, 20, 20}) == Box{10, 10, 20, 20}));
    RenderContext f10;
    f10.frame = 10;
    Image t = renderChecked(dn, f10);
    CHECK_NEAR(t.pixel(2, 2)[0], 0.11f);  // the median of 0.08, 0.09, 5, 0.11, 0.12
    CHECK(t.pixel(2, 2)[3] == 1.0f);
    dn.setParam("frames", 1);
    CHECK_NEAR(renderChecked(dn, f10).pixel(2, 2)[0], 0.11f);  // of 0.09, 5, 0.11

    dn.setParam("method", std::string("both"));
    CHECK_THROWS(Engine().render(dn, ctx, box), "Denoise1: method must be spatial, temporal or motion, not 'both'");
    dn.setParam("method", std::string("spatial"));
    g.connect(grain, dn, 0);
    dn.setParam("noise", Color{-1, 0, 0, 0});
    CHECK_THROWS(Engine().render(dn, ctx, box), "Denoise1: noise can't be negative");
}

static void testHomography() {
    const Homography::Quad square{{{0, 0}, {100, 0}, {100, 100}, {0, 100}}};
    const Homography::Quad seen{{{10, 20}, {90, 10}, {120, 110}, {-5, 80}}};
    const auto H = Homography::fromQuads(square, seen);
    CHECK(H.has_value());
    for (int i = 0; i < 4; ++i) {  // each corner where it was asked to go
        const auto p = H->apply(square[i][0], square[i][1]);
        CHECK(p && std::fabs((*p)[0] - seen[i][0]) < 1e-9 && std::fabs((*p)[1] - seen[i][1]) < 1e-9);
    }
    const auto back = Homography::fromQuads(seen, square);  // and back again
    const auto mid = H->apply(30, 60);
    const auto round = back->apply((*mid)[0], (*mid)[1]);
    CHECK(round && std::fabs((*round)[0] - 30) < 1e-9 && std::fabs((*round)[1] - 60) < 1e-9);
    CHECK(Homography::fromQuads(square, square)->isIdentity());
    // Not four-sided shapes: three corners in a line, sides crossing.
    CHECK(!Homography::fromQuads(square, {{{0, 0}, {50, 0}, {100, 0}, {0, 100}}}));
    CHECK(!Homography::fromQuads(square, {{{0, 0}, {100, 100}, {100, 0}, {0, 100}}}));
    // Points that aren't a shape's corners (markers on a surface, one
    // inside the triangle of the others) map as well...
    const Homography::Quad markers{{{0, 0}, {100, 0}, {100, 100}, {60, 30}}};
    const auto mk = Homography::fromQuads(markers, {{{10, 20}, {90, 10}, {120, 110}, {68, 42}}});
    CHECK(mk.has_value());
    const auto inside = mk->apply(60, 30);
    CHECK(inside && std::fabs((*inside)[0] - 68) < 1e-9 && std::fabs((*inside)[1] - 42) < 1e-9);
    // ... but not when the inside point is moved outside: no camera sees that.
    CHECK(!Homography::fromQuads(markers, {{{10, 20}, {90, 10}, {120, 110}, {130, 20}}}));
    // A steep view: points beyond its horizon have no place, nor bounds.
    const auto steep = Homography::fromQuads(square, {{{40, 0}, {60, 0}, {100, 100}, {0, 100}}});
    // (Its width shrinks towards the top, so beyond y = 125 the square's plane would be behind the camera.)
    CHECK(steep && steep->apply(50, 50) && steep->apply(50, -1000) && !steep->apply(50, 200));
    CHECK(!steep->mapBounds(Box{0, 0, 100, 200}) && steep->mapBounds(Box{0, 0, 100, 100}));
}

static void testSTMap() {
    Graph g;
    // A gradient (value x + 100 y), which bilinear sampling reproduces exactly anywhere inside it.
    const Box frame{0, 0, 64, 48};
    auto& src = g.create<SourceNode>("Src", frame, ChannelList{"R", "A"},
                                     [](int x, int y, int c) { return c == 1 ? 1.0f : float(x + 100 * y); }, frame);
    auto gradientAt = [](double u, double v) { return (u - 0.5) + 100 * (v - 0.5); };
    // A map of `box`, pointing each pixel at `at(x, y)` in the source's pixels.
    auto mapOf = [&](const std::string& name, Box box, std::function<Vec2(int, int)> at) -> Node& {
        return g.create<SourceNode>(name, box, ChannelList{"R", "G", "B"}, [at, box](int x, int y, int c) {
            const Vec2 p = at(x, y);
            return c == 0 ? float(p[0] / 64) : c == 1 ? float(1 - p[1] / 48) : 0.0f;
        }, box);
    };
    Node& st = add(g, "STMap", "STMap1");
    g.connect(src, st, 0);
    CHECK_THROWS(Engine().info(st, {}), "STMap1: input 1 is not connected");

    // A map that changes nothing: v goes up, so its top row is near 1.
    Node& same = mapOf("Same", frame, [](int x, int y) { return Vec2{x + 0.5, y + 0.5}; });
    g.connect(same, st, 1);
    const Image out = renderChecked(st);
    CHECK(out.region() == frame && std::fabs(out.pixel(10, 20)[0] - 2010) < 0.01 && std::fabs(out.pixel(63, 0)[1] - 1) < 1e-4);
    CHECK(Engine().render(same, {}, frame).pixel(0, 0)[1] > 0.98f);

    // Moved by a fraction of a pixel, and down.
    Node& moved = mapOf("Moved", frame, [](int x, int y) { return Vec2{x + 0.5 + 3.25, y + 0.5 + 2}; });
    g.connect(moved, st, 1);
    st.setParam("filter", std::string("bilinear"));
    CHECK_NEAR(renderChecked(st).pixel(10, 20)[0], gradientAt(10.5 + 3.25, 20.5 + 2));

    // The output has the map's frame: a half-size map gives a half-size picture of the whole source.
    const Box small{0, 0, 32, 24};
    Node& half = mapOf("Half", small, [](int x, int y) { return Vec2{2 * (x + 0.5), 2 * (y + 0.5)}; });
    g.connect(half, st, 1);
    const Image h = renderChecked(st);
    CHECK(h.region() == small && (Engine().info(st, {}).displayWindow == small));
    CHECK_NEAR(h.pixel(5, 7)[0], gradientAt(11, 15));

    // Pointing outside the source, or nowhere (not a number): nothing.
    Node& off = mapOf("Off", frame, [](int x, int y) {
        return x < 32 ? Vec2{200, 200} : Vec2{std::nan(""), y + 0.5};
    });
    g.connect(off, st, 1);
    const Image empty = renderChecked(st);
    CHECK(empty.pixel(5, 5)[1] == 0.0f && empty.pixel(40, 5)[1] == 0.0f && empty.pixel(40, 5)[0] == 0.0f);

    // The channels to read u and v from.
    g.connect(moved, st, 1);
    st.setParam("u", std::string("G"));
    st.setParam("v", std::string("R"));
    CHECK(renderChecked(st).pixel(10, 20)[0] != renderChecked(src).pixel(13, 22)[0]);
    st.setParam("u", std::string("forward.u"));
    CHECK_THROWS(Engine().info(st, {}), "STMap1: the ST map has no channel 'forward.u' for u");
}

static void testLensDistortion() {
    // Blender's formulas, worked out here by hand: a 200 x 100 frame, a 35 mm
    // lens on a 36 mm sensor (so the focal length is 194.4 pixels), the
    // optical centre a little right of and above the middle.
    const Box frame{0, 0, 200, 100};
    const double f = 35.0 * 200 / 36, cx = 100 + 100 * 0.1, cy = 50 - 50 * 0.2;
    const Lens poly(Lens::Model::Polynomial, -0.2, 0.05, 0.01, 35, 36, {0.1, 0.2}, frame);
    const Vec2 p{180, 20};
    const double x = (p[0] - cx) / f, y = (p[1] - cy) / f, r2 = x * x + y * y;
    const double scale = 1 - 0.2 * r2 + 0.05 * r2 * r2 + 0.01 * r2 * r2 * r2;
    const auto d = poly.distort(p);
    CHECK(d && closeTo(*d, {cx + x * scale * f, cy + y * scale * f}, 1e-9));
    CHECK(closeTo(*poly.undistort(*d), p, 1e-6));  // and back
    CHECK(closeTo(*poly.distort({cx, cy}), {cx, cy}, 1e-12));  // the centre stays put
    const Lens div(Lens::Model::Divisions, -0.2, 0.05, 0.5, 35, 36, {0.1, 0.2}, frame);  // (k3 isn't used)
    const double h = 1 - 0.2 * r2 + 0.05 * r2 * r2;
    CHECK(closeTo(*div.distort(p), {cx + x / h * f, cy + y / h * f}, 1e-9));
    CHECK(closeTo(*div.undistort(*div.distort(p)), p, 1e-6));
    // Strong barrel distortion folds back on itself: nothing out there.
    const Lens strong(Lens::Model::Polynomial, -1, 0, 0, 35, 36, {0, 0}, frame);  // folds at r = 1/sqrt(3)
    CHECK(strong.distort({100 + 0.5 * f, 50}) && !strong.distort({100 + 0.6 * f, 50}));
    CHECK(!strong.undistort({100 + 0.4 * f, 50}));  // further out than the fold reaches (0.385 f)
    CHECK(strong.reach(true) && !poly.reach(true));

    Graph g;
    // A gradient (value x + 100 y), which bilinear sampling reproduces exactly anywhere inside it.
    auto& src = g.create<SourceNode>("Src", frame, ChannelList{"R", "A"},
                                     [](int x, int y, int c) { return c == 1 ? 1.0f : float(x + 100 * y); }, frame);
    auto gradientAt = [](Vec2 q) { return (q[0] - 0.5) + 100 * (q[1] - 0.5); };
    Node& lens = add(g, "LensDistortion", "LensDistortion1");
    g.connect(src, lens, 0);
    lens.setParam("filter", std::string("bilinear"));
    CHECK(renderChecked(lens).region() == frame);  // no distortion: as it is

    // Undistorting barrel distortion: each pixel shows the input where the
    // lens puts it, and the picture spreads out past the frame (overscan).
    lens.setParam("k1", -0.1);
    lens.setParam("optical_center", Vec2{0.1, 0.2});
    const Lens barrel(Lens::Model::Polynomial, -0.1, 0, 0, 24, 35, {0.1, 0.2}, frame);  // the defaults
    const Image straight = renderChecked(lens);
    CHECK(std::fabs(straight.pixel(150, 30)[0] - gradientAt(*barrel.distort({150.5, 30.5}))) < 0.01);
    const ImageInfo wide = Engine().info(lens, {});
    CHECK(wide.displayWindow == frame && wide.dataWindow.x0 < -2 && wide.dataWindow.x1 > 202 &&
          wide.dataWindow.y0 < -1 && wide.dataWindow.y1 > 101);

    // Distorting it back gives the input again, overscan and all.
    Node& back = add(g, "LensDistortion", "Back");
    g.connect(lens, back, 0);
    back.setParam("mode", std::string("distort"));
    back.setParam("filter", std::string("bilinear"));
    back.setParam("k1", -0.1);
    back.setParam("optical_center", Vec2{0.1, 0.2});
    const Image again = renderChecked(back);
    // (Its data window holds the frame, and a little more: the box round a bent picture.)
    CHECK(again.region().intersect(frame) == frame && again.region().padded(-10).intersect(frame) != frame);
    bool same = true;
    for (auto [x, y] : {std::pair{5, 5}, std::pair{100, 50}, std::pair{194, 94}, std::pair{3, 90}})
        same = same && std::fabs(again.pixel(x, y)[0] - (x + 100 * y)) < 0.05;
    CHECK(same);

    // Folded back: past the fold, nothing (not a mirror image).
    lens.setParam("k1", -1.0);
    lens.setParam("optical_center", Vec2{0, 0});
    lens.setParam("mode", std::string("distort"));
    const Image folded = renderChecked(lens);
    CHECK(folded.pixel(100, 50)[1] == 1.0f && Engine().render(lens, {}, Box{0, 0, 1, 1}).pixel(0, 0)[1] == 0.0f);

    // At a proxy scale, the same lens on the smaller frame: half the overscan.
    Node& flat = add(g, "Constant", "Flat");
    flat.setParam("format", std::string("custom"));
    flat.setParam("size", Vec2{200, 100});
    Node& lens2 = add(g, "LensDistortion", "LensDistortion2");
    g.connect(flat, lens2, 0);
    lens2.setParam("k1", -0.1);
    RenderContext half;
    half.scale = 0.5;
    const Box full = Engine().info(lens2, {}).dataWindow, small = Engine().info(lens2, half).dataWindow;
    CHECK(std::abs(small.x0 - full.x0 / 2) <= 2 && std::abs(small.x1 - full.x1 / 2) <= 2);

    lens2.setParam("model", std::string("brown"));
    CHECK_THROWS(Engine().info(lens2, {}), "LensDistortion2: model must be polynomial or divisions, not 'brown'");
    lens2.setParam("model", std::string("polynomial"));
    lens2.setParam("focal_length", 0.0);
    CHECK_THROWS(Engine().info(lens2, {}), "LensDistortion2: focal_length must be more than 0");
}

static void testCameraAndCard() {
    // A camera 5 units back along -Y, turned 90 degrees about X so it looks
    // along +Y with Z up (Blender's front view), on a 200 x 100 frame: a
    // 50 mm lens on a 36 mm sensor is 277.8 pixels of focal length.
    const Box frame{0, 0, 200, 100};
    const double f = 50.0 / 36 * 200;
    Camera cam;
    cam.translate = {0, -5, 0};
    cam.rotate = {90, 0, 0};
    CHECK(closeTo(*cam.project({0, 0, 0}, frame), {100, 50}, 1e-9));
    CHECK(closeTo(*cam.project({1, 0, 0}, frame), {100 + f / 5, 50}, 1e-9));   // right is right
    CHECK(closeTo(*cam.project({0, 0, 1}, frame), {100, 50 - f / 5}, 1e-9));   // up is up (y down in pixels)
    CHECK(!cam.project({0, -6, 0}, frame));                                      // behind it
    const Vec3 d = cam.ray(100 + f / 5, 50, frame);                              // and the ray back
    CHECK(std::fabs(d[0] / d[1] - 0.2) < 1e-12 && std::fabs(d[2]) < 1e-12);
    // Blender's XYZ order: X first, then Y, then Z (R = Rz Ry Rx).
    const auto r = rotationMatrix({90, 0, 90});
    // Local Z: X's turn takes it to -Y, then Z's to +X (the other order would leave it at -Y).
    CHECK(std::fabs(r[0 * 3 + 2] - 1) < 1e-12 && std::fabs(r[1 * 3 + 2]) < 1e-12 && std::fabs(r[2 * 3 + 2]) < 1e-12);

    Graph g;
    RenderContext ctx;
    ctx.format = {200, 100};
    // The card's image: 100 x 50, a gradient (x + 100 y) that bilinear sampling reproduces exactly.
    auto& src = g.create<SourceNode>("Src", Box{0, 0, 100, 50}, ChannelList{"R", "A"},
                                     [](int x, int y, int c) { return c == 1 ? 1.0f : float(x + 100 * y); },
                                     Box{0, 0, 100, 50});
    Node& camera = add(g, "Camera", "Camera1");
    camera.setParam("translate_y", -5.0);
    camera.setParam("rotate_x", 90.0);
    Node& card = add(g, "Card", "Card1");
    g.connect(src, card, 0);
    g.connect(camera, card, 1);
    card.setParam("rotate_x", 90.0);  // stood up, facing the camera, 2 wide and 1 tall
    card.setParam("filter", std::string("bilinear"));

    // It covers the card's corners as the camera sees them: 100 +- f/5, 50 +- f/10.
    const ImageInfo info = Engine().info(card, ctx);
    CHECK(info.displayWindow == frame);
    const Box& dw = info.dataWindow;
    CHECK(dw.x0 <= 44 && dw.x0 >= 40 && dw.x1 >= 156 && dw.x1 <= 160 && dw.y0 <= 22 && dw.y0 >= 18 && dw.y1 >= 78 &&
          dw.y1 <= 82);
    // Each pixel shows the image where its ray meets the card.
    const Image img = renderChecked(card, ctx);
    auto expected = [&](int px, int py) {
        const double X = (px + 0.5 - 100) / f * 5, Z = -(py + 0.5 - 50) / f * 5;
        const double ix = (X / 2 + 0.5) * 100, iy = (0.5 - Z) * 50;
        return (ix - 0.5) + 100 * (iy - 0.5);
    };
    bool right = true;
    for (auto [x, y] : {std::pair{100, 50}, std::pair{60, 30}, std::pair{140, 70}, std::pair{70, 65}})
        right = right && std::fabs(img.pixel(x, y)[0] - expected(x, y)) < 0.05 && img.pixel(x, y)[1] == 1.0f;
    CHECK(right);
    CHECK(img.pixel(dw.x0, dw.y0)[1] == 0.0f);  // outside the card: nothing

    // The camera moving (keyed) moves the card the other way, frame by frame,
    // with the cache on: the Card's tiles depend on its camera's values.
    Curve slide;
    slide.setKey(1, 0.0);
    slide.setKey(2, 0.4);
    camera.setCurve("translate_x", slide);
    Engine cached({.cacheBytes = 1 << 24});
    RenderContext at1 = ctx, at2 = ctx;
    at1.frame = 1, at2.frame = 2;
    const double a1 = cached.render(card, at1, Box{100, 50, 101, 51}).pixel(100, 50)[0];
    const double a2 = cached.render(card, at2, Box{100, 50, 101, 51}).pixel(100, 50)[0];
    CHECK(std::fabs(a1 - expected(100, 50)) < 0.05 && std::fabs(a2 - (a1 + 20)) < 0.05);  // 0.4 = a fifth of the card
    camera.setCurve("translate_x", Curve());

    // At half size, the same picture at half the size.
    RenderContext half = ctx;
    half.scale = 0.5;
    const Box small = Engine().info(card, half).dataWindow;
    CHECK(std::abs(small.x0 - dw.x0 / 2) <= 2 && std::abs(small.x1 - dw.x1 / 2) <= 2);

    // Turned away: the card is behind the camera, and there's nothing.
    camera.setParam("rotate_z", 180.0);
    CHECK(Engine().info(card, ctx).dataWindow.empty());
    camera.setParam("rotate_z", 0.0);

    // Errors.
    Node& flat = add(g, "Constant", "Flat");
    g.connect(flat, card, 1);
    CHECK_THROWS(Engine().info(card, ctx), "Card1: the camera input must be a Camera node, not a Constant");
    g.disconnect(card, 1);
    CHECK_THROWS(Engine().info(card, ctx), "Card1: input 1 is not connected");
    g.connect(camera, card, 1);
    camera.setParam("focal_length", 0.0);
    CHECK_THROWS(Engine().info(card, ctx), "Camera1: focal_length must be more than 0");
    camera.setParam("focal_length", 50.0);
    // inputParams() is only for renders.
    CHECK_THROWS(card.inputParams(1), "only available while the engine renders");
}

static void testCameraFile() {
    const CameraFile file = parseCameraFile(R"({"puke_camera": 1, "name": "Cam", "resolution": [1920, 1080],
        "frames": [{"frame": 1, "translate": [1, 2, 3], "rotate": [90, 0, 10], "focal_length": 35, "sensor_width": 36},
                   {"frame": 2, "translate": [1.5, 2, 3], "rotate": [90, 0, 12], "focal_length": 35, "sensor_width": 36}]})");
    CHECK(file.name == "Cam" && file.width == 1920 && file.height == 1080);
    CHECK(file.firstFrame == 1 && file.lastFrame == 2);
    // What holds still is a value; what moves, keys.
    CHECK(std::get<double>(file.values.at("translate_y")) == 2 && std::get<double>(file.values.at("focal_length")) == 35);
    CHECK(file.curves.count("translate_x") && file.curves.count("rotate_z") && !file.curves.count("translate_y"));
    CHECK(file.curves.at("translate_x").keys().size() == 2 &&
          std::get<double>(file.curves.at("translate_x").keys()[1].value) == 1.5);

    CHECK_THROWS(parseCameraFile("not json"), "camera file: not JSON");
    CHECK_THROWS(parseCameraFile(R"({"frames": []})"), "camera file: not a puke camera");
    CHECK_THROWS(parseCameraFile(R"({"puke_camera": 2})"), "made by a newer puke script");
    CHECK_THROWS(parseCameraFile(R"({"puke_camera": 1, "frames": []})"), "camera file: no frames");
    CHECK_THROWS(parseCameraFile(R"({"puke_camera": 1, "frames": [{"frame": 1, "translate": [1, 2],
        "rotate": [0, 0, 0], "focal_length": 35, "sensor_width": 36}]})"), "translate must be [x, y, z]");
    const std::string one = R"({"frame": 1, "translate": [0, 0, 0], "rotate": [0, 0, 0], "focal_length": 35, "sensor_width": 36})";
    CHECK_THROWS(parseCameraFile(R"({"puke_camera": 1, "frames": [)" + one + "," + one + "]}"), "frame 1 is there twice");
    CHECK_THROWS(readCameraFile("/nonexistent/cam.json"), "can't open the camera file");
}

// A Panel that stops after frame `last` (its data window is empty after).
class PanelUntil : public Panel {
public:
    PanelUntil(std::string name, double last) : Panel(std::move(name), false), last_(last) {}
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> in) const override {
        ImageInfo info = Panel::computeInfo(ctx, in);
        if (ctx.frame > last_) info.dataWindow = {};
        return info;
    }

private:
    double last_;
};

static void testMotionVectors() {
    // The Panel: a textured square in perspective whose every pixel's motion
    // is known (Panel::view), over a background sliding 3 pixels left a frame.
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    Node& mv = add(g, "MotionVectors", "MotionVectors1");  // medium quality
    g.connect(panel, mv, 0);
    RenderContext ctx;
    ctx.frame = 3;
    const Image img = renderChecked(mv, ctx);
    CHECK((img.channels() == ChannelList{"R", "G", "B", "A", "forward.u", "forward.v", "backward.u", "backward.v"}));
    // The mean of channel c over the 5 x 5 pixels round (x, y).
    auto mean = [](const Image& im, int x, int y, int c) {
        double sum = 0;
        for (int j = -2; j <= 2; ++j)
            for (int i = -2; i <= 2; ++i) sum += im.pixel(x + i, y + j)[c];
        return sum / 25;
    };
    // The background: 3 left to the next frame, 3 right from the last.
    CHECK(std::fabs(mean(img, 15, 108, 4) + 3) < 0.25 && std::fabs(mean(img, 15, 108, 5)) < 0.25);
    CHECK(std::fabs(mean(img, 15, 108, 6) - 3) < 0.25 && std::fabs(mean(img, 15, 108, 7)) < 0.25);
    // On the panel: where its own motion takes the pixel (within 0.3 pixels;
    // medium is within 0.2 here, fast only within 0.8, fine 0.05).
    bool follows = true;
    for (auto [x, y] : {std::pair{80, 60}, std::pair{60, 45}, std::pair{105, 75}}) {
        const auto at = [&](double frame) {
            const auto onSquare = *Panel::view(3).inverse().apply(x + 0.5, y + 0.5);
            return *Panel::view(frame).apply(onSquare[0], onSquare[1]);
        };
        const auto next = at(4), prev = at(2);
        follows = follows && std::fabs(mean(img, x, y, 4) - (next[0] - x - 0.5)) < 0.3 &&
                  std::fabs(mean(img, x, y, 5) - (next[1] - y - 0.5)) < 0.3 &&
                  std::fabs(mean(img, x, y, 6) - (prev[0] - x - 0.5)) < 0.3 &&
                  std::fabs(mean(img, x, y, 7) - (prev[1] - y - 0.5)) < 0.3;
    }
    CHECK(follows);
    CHECK(img.pixel(15, 108)[0] == Engine().render(panel, ctx, Box{15, 108, 16, 109}).pixel(15, 108)[0]);  // as it was

    // Vectors made again replace the old ones rather than adding more.
    Node& again = add(g, "MotionVectors", "MotionVectors2");
    g.connect(mv, again, 0);
    CHECK(Engine().info(again, ctx).channels.size() == 8);

    // No next frame: the forward vectors are 0, the backward ones still there.
    auto& ending = g.create<PanelUntil>("Ending", 3.0);
    Node& mv3 = add(g, "MotionVectors", "MotionVectors3");
    g.connect(ending, mv3, 0);
    const Image last = Engine().render(mv3, ctx, Box{10, 100, 20, 115});
    CHECK(last.pixel(15, 108)[4] == 0.0f && last.pixel(15, 108)[5] == 0.0f && std::fabs(mean(last, 15, 108, 6) - 3) < 0.25);

    mv.setParam("quality", std::string("best"));
    CHECK_THROWS(Engine().info(mv, ctx), "MotionVectors1: quality must be fast, medium or fine, not 'best'");
}

static void testVectorWarp() {
    // A dot made on frame 3 of the Panel (whose every pixel's motion is
    // known) follows the panel to frames 1 and 5 through MotionVectors.
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    Node& mv = add(g, "MotionVectors", "MotionVectors1");
    g.connect(panel, mv, 0);
    const Vec2 at3{80, 60};
    auto& dot = g.create<SourceNode>("Dot", Box{76, 56, 84, 64}, ChannelList{"A"},
                                     [&](int x, int y, int) { return std::hypot(x + 0.5 - at3[0], y + 0.5 - at3[1]) < 3 ? 1.0f : 0.0f; },
                                     Box{0, 0, 160, 120});
    Node& warp = add(g, "VectorWarp", "VectorWarp1");
    g.connect(dot, warp, 0);
    g.connect(mv, warp, 1);
    warp.setParam("reference_frame", 3);
    // Where the dot's centre is, by the panel's own motion, and in the output.
    auto truth = [&](double frame) {
        const auto onSquare = *Panel::view(3).inverse().apply(at3[0], at3[1]);
        const auto p = *Panel::view(frame).apply(onSquare[0], onSquare[1]);
        return Vec2{p[0], p[1]};
    };
    auto centre = [&](double frame) {
        RenderContext ctx;
        ctx.frame = frame;
        const Image img = renderChecked(warp, ctx);
        double sx = 0, sy = 0, sw = 0;
        for (int y = img.region().y0; y < img.region().y1; ++y)
            for (int x = img.region().x0; x < img.region().x1; ++x) {
                const double w = img.pixel(x, y)[0];
                sx += w * (x + 0.5), sy += w * (y + 0.5), sw += w;
            }
        return Vec2{sx / sw, sy / sw};
    };
    CHECK(closeTo(centre(3), at3, 0.01));            // the reference frame: as it is
    CHECK(closeTo(centre(5), truth(5), 0.4));        // later: backward vectors
    CHECK(closeTo(centre(1), truth(1), 0.4));        // earlier: forward vectors
    CHECK(!closeTo(truth(5), at3, 3));               // (and it did move)
    RenderContext at5;
    at5.frame = 5;
    CHECK(Engine().info(warp, at5).dataWindow == (Box{0, 0, 160, 120}));

    // The src is read on the reference frame only: here it's white there
    // and black everywhere else, and the warp shows white.
    Node& keyed = add(g, "Constant", "Keyed");
    Curve light;
    light.setKey(2, Color{0, 0, 0, 0}, Curve::Interp::Constant);
    light.setKey(3, Color{1, 1, 1, 1}, Curve::Interp::Constant);
    light.setKey(4, Color{0, 0, 0, 0}, Curve::Interp::Constant);
    keyed.setCurve("color", light);
    g.connect(keyed, warp, 0);
    CHECK(Engine().render(warp, at5, Box{80, 60, 81, 61}).pixel(80, 60)[3] > 0.999f);

    // A path leaving the frame finds nothing: a point near the left edge,
    // where the background slides 3 pixels left a frame, has come from
    // outside the frame by frame 1 (seen from frame 5, forward).
    Node& white = add(g, "Constant", "White");
    white.setParam("color", Color{1, 1, 1, 1});
    g.connect(white, warp, 0);
    warp.setParam("reference_frame", 5);
    RenderContext at1;
    at1.frame = 1;
    CHECK(Engine().render(warp, at1, Box{1, 100, 2, 101}).pixel(1, 100)[3] == 0.0f);
    CHECK(Engine().render(warp, at1, Box{30, 100, 31, 101}).pixel(30, 100)[3] > 0.999f);

    // Errors: vectors without vector channels, and too far to follow.
    Node& plain = add(g, "Constant", "Plain");
    g.connect(plain, warp, 1);
    CHECK_THROWS(Engine().info(warp, at1), "VectorWarp1: the vectors input has no forward.u channel");
    g.connect(mv, warp, 1);
    warp.setParam("reference_frame", 2000);
    CHECK_THROWS(Engine().info(warp, at1), "VectorWarp1: frame 1 is more than 1000 frames from the reference frame");
}

// The mean absolute difference of channel 0 between two renders over `box`.
static double meanDifference(const Image& a, const Image& b, const Box& box) {
    double sum = 0;
    for (int y = box.y0; y < box.y1; ++y)
        for (int x = box.x0; x < box.x1; ++x) sum += std::fabs(a.pixel(x, y)[0] - b.pixel(x, y)[0]);
    return sum / box.area();
}

static void testMotionRetime() {
    // The Panel draws itself at any time, so frame 3.5 can be compared with
    // a Retime showing its 3.5 from frames 3 and 4.
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    Node& mv = add(g, "MotionVectors", "MotionVectors1");
    g.connect(panel, mv, 0);
    Node& retime = add(g, "Retime", "Retime1");
    g.connect(panel, retime, 0);
    retime.setParam("mode", std::string("frame"));
    retime.setParam("frame", 3.5);
    RenderContext ctx;
    ctx.frame = 1;
    RenderContext half;
    half.frame = 3.5;
    const Box box{20, 20, 140, 100};  // the panel and some background
    const Image truth = Engine().render(panel, half, box);

    const double dissolve = meanDifference(Engine().render(retime, ctx, box), truth, box);
    retime.setParam("filter", std::string("motion"));
    CHECK_THROWS(Engine().info(retime, ctx), "Retime1: filter motion needs motion vectors: connect a MotionVectors");
    g.connect(mv, retime, 1);
    const Image followed = renderChecked(retime, ctx);
    const double motion = meanDifference(followed, truth, box);
    // Inside the panel it's ten times closer than a dissolve; round its
    // edges, where the background comes out from behind it (which no
    // vectors know), less so.
    const Box inside{60, 45, 105, 75};
    retime.setParam("filter", std::string("blend"));
    const Image blended = Engine().render(retime, ctx, box);
    retime.setParam("filter", std::string("motion"));
    CHECK(meanDifference(followed, truth, inside) < meanDifference(blended, truth, inside) / 5);
    CHECK(motion < dissolve / 2);

    // On a whole frame, it's that frame (no vectors needed).
    retime.setParam("frame", 3.0);
    RenderContext at3;
    at3.frame = 3;
    CHECK(meanDifference(Engine().render(retime, ctx, box), Engine().render(panel, at3, box), box) == 0);

    // Vectors without vector channels.
    Node& plain = add(g, "Constant", "Plain");
    g.connect(plain, retime, 1);
    retime.setParam("frame", 3.5);
    CHECK_THROWS(Engine().info(retime, ctx), "Retime1: the vectors input has no forward.u channel");
}

static void testMotionDenoise() {
    // The Panel moving, with new grain on every frame: a median over frames
    // lined up by their motion takes the grain out; one over frames as they
    // are smears the moving panel.
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    Node& grain = add(g, "AddGrain", "Grain");
    g.connect(panel, grain, 0);
    grain.setParam("size", Color{0, 0, 0, 0});
    grain.setParam("intensity", Color{0.04, 0.04, 0.04, 0});
    grain.setParam("response", 0.0);
    Node& mv = add(g, "MotionVectors", "MotionVectors1");
    g.connect(grain, mv, 0);
    Node& dn = add(g, "Denoise", "Denoise1");
    g.connect(grain, dn, 0);
    dn.setParam("method", std::string("temporal"));
    RenderContext ctx;
    ctx.frame = 4;
    const Box inside{55, 40, 110, 80};
    const Image clean = Engine().render(panel, ctx, inside);
    const double noisy = meanDifference(Engine().render(grain, ctx, inside), clean, inside);
    const double asTheyAre = meanDifference(Engine().render(dn, ctx, inside), clean, inside);
    dn.setParam("method", std::string("motion"));
    CHECK_THROWS(Engine().info(dn, ctx), "Denoise1: method motion needs motion vectors: connect a MotionVectors");
    g.connect(mv, dn, 1);
    const Image lined = renderChecked(dn, ctx);
    const double lineUp = meanDifference(lined, clean, inside);
    CHECK(lineUp < noisy / 2 && lineUp < asTheyAre / 2);
    CHECK(lined.channels() == Engine().info(grain, ctx).channels);
}

static void testVectorBlur() {
    // The Panel draws itself at any time, so a real shutter is the average
    // of many renders across it: VectorBlur should get close to that.
    Graph g;
    auto& panel = g.create<Panel>("Panel", false);
    Node& mv = add(g, "MotionVectors", "MotionVectors1");
    g.connect(panel, mv, 0);
    Node& blur = add(g, "VectorBlur", "VectorBlur1");
    g.connect(panel, blur, 0);
    RenderContext ctx;
    ctx.frame = 4;
    CHECK_THROWS(Engine().info(blur, ctx), "VectorBlur1: connect motion vectors (a MotionVectors) to input 2");
    g.connect(mv, blur, 1);
    blur.setParam("shutter", 1.0);

    const Box box{10, 10, 150, 110};
    Image truth(box, {"R", "G", "B", "A"});
    const int n = 41;
    for (int i = 0; i < n; ++i) {
        RenderContext at;
        at.frame = 4 - 0.5 + (i + 0.5) / n;
        const Image f = Engine().render(panel, at, box);
        for (int y = box.y0; y < box.y1; ++y)
            for (int x = box.x0; x < box.x1; ++x) truth.pixel(x, y)[0] += f.pixel(x, y)[0] / n;
    }
    const Image sharp = Engine().render(panel, ctx, box);
    const Image blurred = renderChecked(blur, ctx);
    const double before = meanDifference(sharp, truth, box), after = meanDifference(blurred, truth, box);
    // On the moving background it's close to the real thing; round the
    // panel's edges less so (a pixel follows only its own motion, so the
    // panel doesn't smear over the background behind it).
    const Box background{10, 95, 150, 110};
    CHECK(meanDifference(blurred, truth, background) < meanDifference(sharp, truth, background) / 3);
    CHECK(after < before / 1.5);
    CHECK(blurred.channels() == sharp.channels());

    // No shutter, no blur.
    blur.setParam("shutter", 0.0);
    CHECK(meanDifference(Engine().render(blur, ctx, box), sharp, box) < 1e-6);
    blur.setParam("shutter", -1.0);
    CHECK_THROWS(Engine().info(blur, ctx), "VectorBlur1: shutter must be between 0 and 4 frames");

    // Vectors without vector channels.
    blur.setParam("shutter", 0.5);
    Node& plain = add(g, "Constant", "Plain");
    g.connect(plain, blur, 1);
    CHECK_THROWS(Engine().info(blur, ctx), "VectorBlur1: the vectors input has no forward.u channel");
}

static void testHDRMerge() {
    // A scene from 0.001 to 50 across (a log ramp), shot at four exposures
    // 2 stops apart, clipped at 1, connected in no particular order; one
    // shot's red is 10% off (white balance drifting between shots).
    const Box box{0, 0, 256, 32};
    auto scene = [](int x) { return std::pow(10.0, -3 + 4.7 * (x + 0.5) / 256); };
    const double exposures[] = {0.16, 0.01, 0.64, 0.04};
    Graph g;
    Node& merge = add(g, "HDRMerge", "Merge");
    std::vector<Node*> shots;
    for (int i = 0; i < 4; ++i) {
        const double e = exposures[i], red = i == 3 ? 1.1 : 1.0;
        shots.push_back(&g.add(std::make_unique<SourceNode>(
            "Shot" + std::to_string(i), box, ChannelList{"R", "G", "B"},
            [=](int x, int, int c) { return float(std::min(1.0, scene(x) * e * (c == 0 ? red : 1.0) * (1 + 0.1 * c))); },
            box)));
        g.connect(*shots.back(), merge, i);
    }
    // As bright as the middle exposure (the third darkest, 0.16), everywhere:
    // the brightest parts from the darkest shot, which alone isn't clipped there.
    const Image out = renderChecked(merge);
    double worst = 0;
    for (int x = 0; x < 256; ++x)
        for (int c = 0; c < 3; ++c)
            worst = std::max(worst, std::fabs(out.pixel(x, 5)[c] / (scene(x) * 0.16 * (1 + 0.1 * c)) - 1));
    CHECK(worst < 2e-3);
    CHECK(out.pixel(255, 0)[1] > 7);  // 50 x 0.16, far past all but the darkest shot's clipping

    // Exposures too far apart to compare: said so.
    Graph far;
    Node& m2 = far.add(createNode("HDRMerge", "Merge"));
    for (int i = 0; i < 2; ++i) {
        const double e = i == 0 ? 1e-4 : 10;
        Node& shot = far.add(std::make_unique<SourceNode>("Shot" + std::to_string(i), box, ChannelList{"R", "G", "B"},
                                                          [=](int x, int, int) { return float(std::min(1.0, scene(x) * e)); }, box));
        far.connect(shot, m2, i);
    }
    CHECK(test::errorFrom([&] { Engine().render(m2, {}, box); }).find("too far apart") != std::string::npos);
}

static void testStitch360() {
    using Calibration = Stitch360Node::Calibration;
    // An .insp holds its calibration with the lenses side by side; a DNG
    // with them one above the other. Both read as side by side, and the
    // simpler calibration string the files also hold is passed over.
    const std::string insp =
        "junk 2_2907.540_2982.300_3006.810_0.326_-0.274_90.259_2919.860_8925.000_3000.550_-0.077_-0.159_88.707_11904_5952_2887 "
        "\x01\x02" "2_1.948170_4622.460_4621.700_2986.200_2995.900_0.109_-0.306_90.288_0.000000_0.000000_0.000000_0.39759511_"
        "1.30118394_-4.02869940_0.00145809_-0.00081110_11904_5952_71_1.948170_4635.210_4635.300_8927.420_2993.930_-0.198_"
        "-0.184_88.684_-0.000723_-0.000006_-0.027008_0.41994950_1.15664542_-3.77357745_-0.00002612_-0.00034401_11904_5952_71_"
        "199424";
    const std::string dng = std::string("15:46\0", 6) +
        "2_1.948170_4622.460_4621.700_2986.200_2995.900_0.109_-0.306_90.288_0.000000_0.000000_0.000000_0.39759511_"
        "1.30118394_-4.02869940_0.00145809_-0.00081110_5952_11904_71_1.948170_4635.210_4635.300_2975.420_8945.930_-0.198_"
        "-0.184_88.684_-0.000723_-0.000006_-0.027008_0.41994950_1.15664542_-3.77357745_-0.00002612_-0.00034401_5952_11904_71_"
        "199424 -0.0";
    const auto a = Stitch360Node::parseCalibration(insp), b = Stitch360Node::parseCalibration(dng);
    CHECK(a && b && !Stitch360Node::parseCalibration("2_1_2_3 nothing here"));
    if (a && b) {
        CHECK(a->width == 11904 && b->width == 11904);
        CHECK_NEAR(a->lenses[0].xi, 1.94817);
        CHECK_NEAR(a->lenses[1].cx, 8927.42);
        CHECK_NEAR(b->lenses[1].cx, 8927.42);
        CHECK_NEAR(b->lenses[1].cy, 2993.93);
        CHECK_NEAR(a->lenses[1].distortion[4], -0.00034401);
        const Calibration x3 = Stitch360Node::typicalX3();
        CHECK_NEAR(x3.lenses[1].fx, a->lenses[1].fx);
    }

    // Which way is which: a small dual fisheye image (the typical X3's
    // calibration, scaled) whose front lens is red and back lens green;
    // blue where its image is above the lens's centre, alpha where right
    // of it. Side by side, and one above the other as in a DNG.
    const Calibration cal = Stitch360Node::typicalX3();
    const double k = 400.0 / cal.width;
    for (const bool stacked : {false, true}) {
        const Box frame = stacked ? Box{0, 0, 200, 400} : Box{0, 0, 400, 200};
        Graph g;
        Node& src = g.add(std::make_unique<SourceNode>(
            "Fisheye", frame, ChannelList{"R", "G", "B", "A"},
            [&, stacked](int x, int y, int c) {
                const bool back = stacked ? y >= 200 : x >= 200;
                const double sx = stacked && back ? x + 200 : x, sy = stacked && back ? y - 200 : y;
                const auto& lens = cal.lenses[back];
                if (c == 0) return back ? 0.f : 1.f;
                if (c == 1) return back ? 1.f : 0.f;
                if (c == 2) return sy + 0.5 < lens.cy * k ? 1.f : 0.f;
                return sx + 0.5 > lens.cx * k ? 1.f : 0.f;
            },
            frame));
        Node& stitch = add(g, "Stitch360", "Stitch");
        g.connect(src, stitch, 0);
        stitch.setParam("width", 256);
        const Image pano = renderChecked(stitch);
        CHECK((pano.region() == Box{0, 0, 256, 128}));
        const float* front = pano.pixel(128 + 20, 40);  // ahead, a little right and up
        const float* behind = pano.pixel(10, 90);       // behind, below
        CHECK(front[0] == 1 && front[1] == 0 && front[2] == 1 && front[3] == 1);
        // Behind, the back lens's right is the panorama's left: x 10 is right of its centre.
        CHECK(behind[0] == 0 && behind[1] == 1 && behind[2] == 0 && behind[3] == 1);
        CHECK(pano.pixel(128 - 20, 90)[3] == 0);  // ahead, left and down
        // Across the seams (90 degrees either side), the two blend.
        CHECK(pano.pixel(64, 64)[0] > 0.1 && pano.pixel(64, 64)[1] > 0.1);
        CHECK(pano.pixel(191, 64)[0] > 0.1 && pano.pixel(191, 64)[1] > 0.1);
    }

    // Vignetting: a flat grey image comes out flat, or brighter towards the
    // lenses' edges (the seams) with it on.
    Graph g;
    const Box frame{0, 0, 400, 200};
    Node& flat = g.add(std::make_unique<SourceNode>("Flat", frame, ChannelList{"R", "G", "B"},
                                                    [](int, int, int) { return 0.5f; }, frame));
    Node& stitch = add(g, "Stitch360", "Stitch");
    g.connect(flat, stitch, 0);
    stitch.setParam("width", 256);
    Image pano = renderChecked(stitch);
    CHECK_NEAR(pano.pixel(64, 64)[1], 0.5);
    CHECK_NEAR(pano.pixel(128, 64)[1], 0.5);
    stitch.setParam("vignetting", true);
    pano = renderChecked(stitch);
    CHECK(std::fabs(pano.pixel(128, 64)[1] - 0.5) < 0.01 && pano.pixel(64, 64)[1] > 0.75);

    // Not a dual fisheye image; a calibration file without one.
    Graph bad;
    Node& square = bad.add(std::make_unique<SourceNode>("Square", Box{0, 0, 32, 32}, ChannelList{"R"},
                                                        [](int, int, int) { return 1.f; }));
    Node& s2 = add(bad, "Stitch360", "Stitch");
    bad.connect(square, s2, 0);
    CHECK(test::errorFrom([&] { Engine().info(s2, {}); }).find("dual fisheye") != std::string::npos);
    const std::string file = "stitch360_no_calibration.txt";
    std::ofstream(file) << "nothing";
    s2.setParam("calibration", file);
    CHECK(test::errorFrom([&] { Engine().info(s2, {}); }).find("no Insta360 lens calibration") != std::string::npos);
    std::remove(file.c_str());
}

// Reads one of the Blender renders in tests/blender.
static Node& readBlender(Graph& g, const std::string& name, const std::string& file) {
    Node& read = add(g, "Read", name.c_str());
    read.setParam("file", std::string(PUKE_BLENDER_DIR) + "/" + file);
    read.setParam("colorspace", std::string("scene_linear"));
    return read;
}

// The middle of channel `c`'s mass over `box`.
static Vec2 centroid(const Image& img, int c, const Box& box) {
    double sx = 0, sy = 0, total = 0;
    for (int y = box.y0; y < box.y1; ++y)
        for (int x = box.x0; x < box.x1; ++x) {
            const double v = img.pixel(x, y)[c];
            sx += v * (x + 0.5), sy += v * (y + 0.5), total += v;
        }
    return {sx / total, sy / total};
}

static void testBlenderVectors() {
    // A square moving 10 pixels right and 5 up a frame, rendered in
    // Blender with its Vector pass: following it forward and back moves the
    // square that way (Blender's vectors point the other way to puke's in
    // places, with y up). The render has vectors only where the square is
    // now, so it moves part of the way: the direction is what's checked.
    Graph g;
    Node& square = readBlender(g, "Square", "square.exr");
    Node& warp = add(g, "VectorWarp", "Warp");
    g.connect(square, warp, 0);
    g.connect(square, warp, 1);
    warp.setParam("reference_frame", 1);
    const Box box{0, 0, 160, 100};
    RenderContext at1;
    at1.frame = 1;
    const Image still = Engine().render(square, at1, box);
    const Vec2 from = centroid(still, still.channelIndex("A"), box);
    for (const auto& [frame, sign] : {std::tuple{2.0, 1.0}, std::tuple{0.0, -1.0}}) {
        RenderContext ctx;
        ctx.frame = frame;
        const Image moved = renderChecked(warp, ctx);
        const Vec2 to = centroid(moved, moved.channelIndex("A"), box);
        const double dx = (to[0] - from[0]) * sign, dy = (to[1] - from[1]) * sign;
        CHECK(dx > 4 && dy < -2 && std::fabs(dx - 2 * -dy) < 1);  // right and up (y down), twice as far across
    }

    // Moving fast, 40 right and 20 up a frame: VectorBlur with its Vector
    // pass gets close to Blender's own motion blur (a 0.5 frame shutter),
    // smearing it past its edges over the empty background.
    Node& fast = readBlender(g, "Fast", "square_fast.exr");
    Node& real = readBlender(g, "Real", "square_fast_blur.exr");
    Node& blur = add(g, "VectorBlur", "Blur");
    g.connect(fast, blur, 0);
    g.connect(fast, blur, 1);
    blur.setParam("shutter", 0.5);
    const Image truth = Engine().render(real, at1, box);
    const Image sharp = Engine().render(fast, at1, box);
    const Image blurred = renderChecked(blur, at1);
    auto alphaError = [&](const Image& img) {
        const int c = img.channelIndex("A"), t = truth.channelIndex("A");
        double sum = 0;
        for (int y = box.y0; y < box.y1; ++y)
            for (int x = box.x0; x < box.x1; ++x) sum += std::fabs(img.pixel(x, y)[c] - truth.pixel(x, y)[t]);
        return sum / box.area();
    };
    CHECK(alphaError(blurred) < alphaError(sharp) / 8);
    // 6 pixels left of the square's edge, where only the smear reaches.
    CHECK(sharp.pixel(64, 50)[sharp.channelIndex("A")] == 0);
    const float smear = blurred.pixel(64, 50)[blurred.channelIndex("A")];
    CHECK(smear > 0.15f && std::fabs(smear - truth.pixel(64, 50)[truth.channelIndex("A")]) < 0.05f);
}

static void testCornerPin() {
    Graph g;
    // A gradient (value x + 100 y), which bilinear sampling reproduces exactly anywhere inside it.
    const Box frame{0, 0, 64, 48};
    auto& src = g.create<SourceNode>("Src", frame, ChannelList{"R", "A"},
                                     [](int x, int y, int c) { return c == 1 ? 1.0f : float(x + 100 * y); }, frame);
    Node& pin = add(g, "CornerPin", "CornerPin1");
    g.connect(src, pin, 0);
    pin.setParam("filter", std::string("bilinear"));

    // Nothing set: the input as it is.
    Image same = renderChecked(pin);
    CHECK(same.region() == frame && same.pixel(10, 20)[0] == 2010.0f);

    // Corners moved by a whole number of pixels: a translation.
    const Vec2 corners[4] = {{0, 0}, {64, 0}, {64, 48}, {0, 48}};
    for (int i = 0; i < 4; ++i) pin.setParam("to" + std::to_string(i + 1), Vec2{corners[i][0] + 5, corners[i][1] + 3});
    Image moved = renderChecked(pin);
    CHECK((moved.region() == Box{4, 2, 70, 52}));  // grown a pixel for the filter
    CHECK_NEAR(moved.pixel(15, 23)[0], 2010.0);

    // In perspective: each output pixel shows the input where the map takes it back to.
    const Homography::Quad to{{{6, 4}, {58, 9}, {50, 44}, {12, 40}}};
    for (int i = 0; i < 4; ++i) pin.setParam("to" + std::to_string(i + 1), Vec2{to[i][0], to[i][1]});
    const Image warped = renderChecked(pin);
    const auto back = Homography::fromQuads(to, {{{0, 0}, {64, 0}, {64, 48}, {0, 48}}});
    bool exact = true;
    for (auto [x, y] : {std::pair{20, 15}, std::pair{40, 30}, std::pair{15, 35}, std::pair{50, 12}}) {
        const auto p = back->apply(x + 0.5, y + 0.5);
        const double want = ((*p)[0] - 0.5) + 100 * ((*p)[1] - 0.5);
        exact = exact && std::fabs(warped.pixel(x, y)[0] - want) < 0.05 && std::fabs(warped.pixel(x, y)[1] - 1) < 1e-5;
    }
    CHECK(exact);
    CHECK(warped.region().x0 >= 4 && warped.region().x1 <= 60 && warped.region().y1 <= 46);
    CHECK(Engine().render(pin, {}, Box{1, 46, 2, 47}).pixel(1, 46)[1] == 0.0f);  // outside the shape: nothing

    // from set too: those input points go to the to points. Here the
    // square 10..30 is stretched over the whole frame.
    auto gradientAt = [](double u, double v) { return (u - 0.5) + 100 * (v - 0.5); };
    pin.setParam("from1", Vec2{10, 10});
    pin.setParam("from2", Vec2{30, 10});
    pin.setParam("from3", Vec2{30, 30});
    pin.setParam("from4", Vec2{10, 30});
    for (int i = 0; i < 4; ++i) pin.setParam("to" + std::to_string(i + 1), Vec2{corners[i][0], corners[i][1]});
    CHECK_NEAR(renderChecked(pin).pixel(32, 24)[0], gradientAt(10 + 32.5 / 64 * 20, 10 + 24.5 / 48 * 20));
    // invert: the other way round, the whole frame squeezed into the square.
    pin.setParam("invert", true);
    CHECK_NEAR(renderChecked(pin).pixel(20, 20)[0], gradientAt((20.5 - 10) / 20 * 64, (20.5 - 10) / 20 * 48));
    pin.setParam("invert", false);
    for (int i = 0; i < 4; ++i) pin.clearParam("from" + std::to_string(i + 1));

    // At a proxy scale, the corners are in full-size pixels.
    Node& flat = add(g, "Constant", "Flat");
    flat.setParam("color", Color{1, 1, 1, 1});
    flat.setParam("format", std::string("custom"));
    flat.setParam("size", Vec2{64, 48});
    g.connect(flat, pin, 0);
    for (int i = 0; i < 4; ++i) pin.setParam("to" + std::to_string(i + 1), Vec2{corners[i][0] + 10, corners[i][1] + 6});
    RenderContext half;
    half.scale = 0.5;
    CHECK((Engine().info(pin, half).dataWindow == Box{4, 2, 38, 28}));  // 5..37 by 3..27, and a pixel for the filter
    g.connect(src, pin, 0);

    pin.setParam("to2", Vec2{0, 48});  // crossing sides
    CHECK_THROWS(Engine().render(pin, {}, frame), "CornerPin1: the corners can't be pinned");
}

static void testErode() {
    // Noise filling a 40 x 30 frame, against the smallest (or largest)
    // value in a circle worked out the slow way, with the frame's edges
    // extended outwards.
    const Box frame{0, 0, 40, 30};
    auto noise = [](int x, int y, int c) {
        unsigned h = unsigned(x) * 73856093u ^ unsigned(y) * 19349663u ^ unsigned(c) * 83492791u;
        h ^= h >> 13;
        h *= 0x5bd1e995u;
        return float((h ^ (h >> 15)) % 1000) / 1000.0f;
    };
    auto circle = [&](int x, int y, int c, int r, bool shrink) {
        float v = shrink ? 1e9f : -1e9f;
        for (int dy = -r; dy <= r; ++dy)
            for (int dx = -r; dx <= r; ++dx) {
                if (dx * dx + dy * dy > r * r) continue;
                const float s = noise(std::clamp(x + dx, 0, 39), std::clamp(y + dy, 0, 29), c);
                v = shrink ? std::min(v, s) : std::max(v, s);
            }
        return v;
    };
    Graph g;
    Node& src = g.add(std::make_unique<SourceNode>("Noise", frame, ChannelList{"R", "A"}, noise, frame));
    Node& erode = add(g, "Erode", "Erode");
    g.connect(src, erode, 0);
    for (double size : {1.0, 3.0, 2.5, -2.0, -1.25}) {
        erode.setParam("size", size);
        const bool shrink = size > 0;
        const int lo = int(std::floor(std::abs(size))), hi = int(std::ceil(std::abs(size)));
        const float t = float(std::abs(size) - lo);
        const Image out = renderChecked(erode);
        CHECK((out.region() == (shrink ? frame : frame.padded(hi))));
        double worst = 0;
        for (int y = out.region().y0; y < out.region().y1; ++y)
            for (int x = out.region().x0; x < out.region().x1; ++x)
                for (int c = 0; c < 2; ++c) {
                    const float a = circle(x, y, c, lo, shrink), b = circle(x, y, c, hi, shrink);
                    worst = std::max(worst, double(std::fabs(out.pixel(x, y)[c] - (a + t * (b - a)))));
                }
        CHECK(worst < 1e-6);
    }

    // A matte smaller than the frame shrinks from all its sides, but one
    // filling the frame isn't eaten in from the frame's edges.
    Graph g2;
    Node& box = g2.add(std::make_unique<SourceNode>("Box", Box{10, 10, 30, 20}, ChannelList{"A"},
                                                    [](int, int, int) { return 1.0f; }, frame));
    Node& e2 = add(g2, "Erode", "Erode");
    g2.connect(box, e2, 0);
    e2.setParam("size", 2.0);
    Image out = renderChecked(e2);
    CHECK(out.pixel(12, 12)[0] == 1 && out.pixel(11, 15)[0] == 0 && out.pixel(27, 17)[0] == 1 && out.pixel(28, 15)[0] == 0);
    Graph g3;
    Node& full = g3.add(std::make_unique<SourceNode>("Full", frame, ChannelList{"A"},
                                                     [](int, int, int) { return 1.0f; }, frame));
    Node& e3 = add(g3, "Erode", "Erode");
    g3.connect(full, e3, 0);
    e3.setParam("size", 5.0);
    out = renderChecked(e3);
    CHECK(out.pixel(0, 0)[0] == 1 && out.pixel(39, 29)[0] == 1);
}

static void testLightWrap() {
    // An element filling the left half of a 40 x 20 frame (premultiplied,
    // 0.2), over a background of 2.
    const Box frame{0, 0, 40, 20};
    Graph g;
    Node& fg = g.add(std::make_unique<SourceNode>("Fg", frame, ChannelList{"R", "G", "B", "A"},
                                                  [](int x, int, int c) { return x < 20 ? (c == 3 ? 1.0f : 0.2f) : 0.0f; },
                                                  frame));
    Node& bg = g.add(std::make_unique<SourceNode>("Bg", frame, ChannelList{"R", "G", "B", "A"},
                                                  [](int, int, int c) { return c == 1 ? 1.0f : 2.0f; }, frame));
    Node& wrap = add(g, "LightWrap", "Wrap");
    g.connect(fg, wrap, 0);

    // No background: the element untouched.
    Image out = renderChecked(wrap);
    CHECK(out.pixel(19, 10)[0] == 0.2f);

    g.connect(bg, wrap, 1);
    wrap.setParam("size", 10.0);
    out = renderChecked(wrap);
    // The gaussian's weights, 10 pixels across.
    std::vector<double> k;
    double sum = 0;
    for (int j = -5; j <= 5; ++j) sum += k.emplace_back(std::exp(-j * j / (2 * (10.0 / 6) * (10.0 / 6))));
    double inside = 0;  // the blurred alpha at x = 19, its last column
    for (int j = -5; j <= 5; ++j) inside += (19 + j < 20 ? k[j + 5] : 0) / sum;
    // At the edge, the background's light (2 in red, 1 in green) times how
    // far out of the element the blurred alpha reaches.
    CHECK(std::fabs(out.pixel(19, 10)[0] - (0.2 + 2 * (1 - inside))) < 1e-5);
    CHECK(std::fabs(out.pixel(19, 10)[1] - (0.2 + 1 * (1 - inside))) < 1e-5);
    CHECK(out.pixel(19, 10)[3] == 1);                                     // alpha untouched
    CHECK(out.pixel(5, 10)[0] == 0.2f);                                   // nothing deep inside
    CHECK(out.pixel(2, 0)[0] == 0.2f && out.pixel(2, 19)[0] == 0.2f);    // nor along the frame's edges
    CHECK(out.pixel(25, 10)[0] == 0);                                     // nor outside it
    wrap.setParam("intensity", 0.5);
    CHECK(std::fabs(renderChecked(wrap).pixel(19, 10)[0] - (0.2 + 1 * (1 - inside))) < 1e-5);
}

int main() {
    try {
        testCrop();
        testReformat();
        testShuffle();
        testPremult();
        testBlur();
        testBlurMatchesReference();
        testKeyer();
        testDespill();
        testKeyThenDespill();
        testTimeOffset();
        testFrameHold();
        testFrameBlend();
        testTimeBlur();
        testRetime();
        testTimeNodesChained();
        testFindPattern();
        testTrackFrames();
        testTrackerMoves();
        testTrackerPoints();
        testPlanarTracker();
        testAddGrain();
        testDenoise();
        testHomography();
        testCornerPin();
        testSTMap();
        testLensDistortion();
        testCameraAndCard();
        testCameraFile();
        testMotionVectors();
        testVectorWarp();
        testMotionRetime();
        testMotionDenoise();
        testVectorBlur();
        testBlenderVectors();
        testHDRMerge();
        testStitch360();
        testErode();
        testLightWrap();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "unexpected exception: %s\n", e.what());
        return 1;
    }
    return test::finish("more nodes");
}
