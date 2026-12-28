#include "puke/nodes/VectorBlurNode.h"

#include <algorithm>
#include <cmath>

#include "Resample.h"
#include "Specs.h"
#include "Vectors.h"

namespace puke {

namespace {

constexpr int kMaxSamples = 64;  // per path, per pixel
constexpr double kMaxBlur = 128;  // the longest half-shutter blur, in pixels
constexpr int kTile = 16;         // tiles the strongest nearby motion is found over

double shutterOf(const Node& node) {
    const double s = node.numberParam("shutter", 0.5);
    if (!(s >= 0) || s > 4) throw Error(node.name() + ": shutter must be between 0 and 4 frames");
    return s;
}

struct V2 {
    double x = 0, y = 0;
    double length2() const { return x * x + y * y; }
    double length() const { return std::sqrt(length2()); }
};

V2 capped(V2 v) {
    const double l2 = v.length2();
    if (l2 > kMaxBlur * kMaxBlur) {
        const double k = kMaxBlur / std::sqrt(l2);
        v.x *= k, v.y *= k;
    }
    return v;
}

// Distance from p to the segment from a to a + d.
double toSegment(double px, double py, double ax, double ay, V2 d) {
    const double l2 = d.x * d.x + d.y * d.y;
    double t = l2 > 0 ? ((px - ax) * d.x + (py - ay) * d.y) / l2 : 0;
    t = std::clamp(t, 0.0, 1.0);
    const double dx = px - (ax + t * d.x), dy = py - (ay + t * d.y);
    return std::sqrt(dx * dx + dy * dy);
}

}  // namespace

std::vector<ParamSpec> VectorBlurNode::paramSpecs() const {
    using namespace specs;
    return {
        make("shutter", Kind::Double, 0.5,
             "How long the shutter is open, in frames (0.5 is a 180-degree shutter, 1 is 360), centred on the frame",
             0, 2),
    };
}

ImageInfo VectorBlurNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    shutterOf(*this);
    if (inputs.size() < 2 || !inputs[1])
        throw Error(name() + ": connect motion vectors (a MotionVectors) to input 2");
    vectors::require(*this, *inputs[1], true);
    vectors::require(*this, *inputs[1], false);
    ImageInfo info = *inputs[0];
    // Blur carries the src's picture out past its edges, as far as the
    // longest blur, within the vectors' frame.
    const Box reach = info.dataWindow.padded(int(kMaxBlur) + 1);
    info.dataWindow = info.dataWindow.unite(reach.intersect(inputs[1]->dataWindow));
    return info;
}

Box VectorBlurNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    // Paths reach kMaxBlur either way; the strongest nearby motion is found
    // over tiles around that far.
    return outputRegion.padded(int(kMaxBlur) + (index == 1 ? 2 * kTile : 2));
}

Image VectorBlurNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const double shutter = shutterOf(*this);
    const vectors::Field fwd(*inputs[1], true), bwd(*inputs[1], false);
    const int n = src.numChannels();
    Image out(region, src.channels());

    // Each pixel's movement over each half of the shutter (forward: after
    // the frame; backward: before it), read where it's needed. The vectors
    // may cover the whole frame: only what's within reach of this region
    // matters.
    const Box vr = inputs[1]->region().intersect(region.padded(int(kMaxBlur) + 2 * kTile));
    const bool usable = fwd.usable() && bwd.usable() && !vr.empty();
    struct Motion {
        V2 after, before;
        double speed = 0;
    };
    auto motionAt = [&](int x, int y) {
        Motion m;
        V2 f, b;
        fwd.atPixel(x, y, f.x, f.y);
        bwd.atPixel(x, y, b.x, b.y);
        m.after = capped({f.x * shutter / 2, f.y * shutter / 2});
        m.before = capped({b.x * shutter / 2, b.y * shutter / 2});
        m.speed = (m.after.length() + m.before.length()) / 2;
        return m;
    };
    auto inside = [&](int x, int y) { return usable && x >= vr.x0 && y >= vr.y0 && x < vr.x1 && y < vr.y1; };

    // The strongest motion in each tile (as a line: the average of the two
    // halves' directions), and how far the strongest reaches.
    const int tx0 = vr.x0, ty0 = vr.y0;
    const int tw = usable ? (vr.width() + kTile - 1) / kTile : 0, th = usable ? (vr.height() + kTile - 1) / kTile : 0;
    std::vector<V2> tileMax(std::size_t(tw) * th);
    std::vector<double> tileMax2(tileMax.size(), 0.0);
    double strongest2 = 0;
    if (usable)
        for (int y = vr.y0; y < vr.y1; ++y)
            for (int x = vr.x0; x < vr.x1; ++x) {
                V2 f, b;
                fwd.atPixel(x, y, f.x, f.y);
                bwd.atPixel(x, y, b.x, b.y);
                const V2 line = capped({(f.x - b.x) * shutter / 4, (f.y - b.y) * shutter / 4});
                const double l2 = line.length2();
                const std::size_t t = std::size_t((y - ty0) / kTile) * tw + (x - tx0) / kTile;
                if (l2 > tileMax2[t]) tileMax2[t] = l2, tileMax[t] = line;
                strongest2 = std::max(strongest2, l2);
            }
    const int reachTiles = int(std::ceil(std::sqrt(strongest2) / kTile));

    std::vector<float> acc(n), self(n), front(n);
    for (int y = region.y0; y < region.y1; ++y) {
        if (ctx.cancelled()) throw Cancelled();
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            const double cx = x + 0.5, cy = y + 0.5;
            const Motion me = inside(x, y) ? motionAt(x, y) : Motion{};
            const V2 a = me.after, b = me.before;
            const double sx = me.speed;

            // Its own surface, along its own path: the point here was at
            // here + t * backward before the frame and gets to here + t *
            // forward after it, so the pixel sees what passes through it,
            // looking the other way along each half.
            std::fill(self.begin(), self.end(), 0.0f);
            for (const V2& e : {a, b}) {
                const int steps = std::clamp(int(std::ceil(2 * e.length())), 1, kMaxSamples);
                for (int i = 0; i < steps; ++i) {
                    const double t = (i + 0.5) / steps;
                    resample::sample(src, cx - e.x * t, cy - e.y * t, resample::Filter::Bilinear, acc);
                    for (int c = 0; c < n; ++c) self[c] += acc[c] / float(2 * steps);
                }
            }

            // Faster things passing in front: along the strongest motion in
            // the tiles around, every point whose path crosses this pixel
            // covers it for the time it takes to cross it. Without depth,
            // the faster of two things is taken to be in front.
            V2 line;
            double line2 = 0;
            if (usable) {
                const int tcx = (x - tx0) / kTile, tcy = (y - ty0) / kTile;
                for (int j = std::max(0, tcy - reachTiles); j <= std::min(th - 1, tcy + reachTiles); ++j)
                    for (int i = std::max(0, tcx - reachTiles); i <= std::min(tw - 1, tcx + reachTiles); ++i)
                        if (tileMax2[std::size_t(j) * tw + i] > line2)
                            line2 = tileMax2[std::size_t(j) * tw + i], line = tileMax[std::size_t(j) * tw + i];
            }
            double cover = 0;
            std::fill(front.begin(), front.end(), 0.0f);
            const double reach = line.length();
            if (reach > sx + 0.5) {
                const int samples = std::clamp(int(std::ceil(2 * reach)), 2, kMaxSamples);
                const double ds = 2 * reach / samples;  // pixels of the line each sample stands for
                for (int i = 0; i < samples; ++i) {
                    const double t = -1 + 2 * (i + 0.5) / samples;
                    const double yx = cx + line.x * t, yy = cy + line.y * t;
                    const int ix = int(std::floor(yx)), iy = int(std::floor(yy));
                    if (!inside(ix, iy)) continue;
                    const Motion them = motionAt(ix, iy);
                    const double inFront = std::clamp(them.speed - sx - 0.5, 0.0, 1.0);
                    if (inFront <= 0) continue;
                    const double ox = yx, oy = yy;  // that point, now
                    double w = 0;
                    for (const V2& e : {them.after, them.before}) {
                        const double near = std::max(0.0, 1 - toSegment(cx, cy, ox, oy, e));
                        w += near * 0.5 / std::max(e.length(), 0.5);  // half the shutter, spread along its path
                    }
                    w *= inFront * ds;
                    if (w <= 0) continue;
                    resample::sample(src, ox, oy, resample::Filter::Bilinear, acc);
                    for (int c = 0; c < n; ++c) front[c] += float(w) * acc[c];
                    cover += w;
                }
            }
            if (cover > 1) {
                for (int c = 0; c < n; ++c) front[c] /= float(cover);
                cover = 1;
            }
            for (int c = 0; c < n; ++c) px[c] = self[c] * float(1 - cover) + front[c];
        }
    }
    return out;
}

}  // namespace puke
