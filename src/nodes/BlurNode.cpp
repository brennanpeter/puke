#include "puke/nodes/BlurNode.h"

#include <algorithm>
#include <cmath>

#include "Kernel.h"
#include "Specs.h"

namespace puke {

std::vector<ParamSpec> BlurNode::paramSpecs() const {
    using namespace specs;
    return {
        make("size", Kind::Vec2, Vec2{0, 0}, "Width of the blur in pixels, across and down", 0, 100),
        choice("filter", {"gaussian", "box"}, "gaussian", "Shape of the blur"),
    };
}

Vec2 BlurNode::size(double scale) const {
    const Vec2 s = vec2Param("size", {0, 0});
    for (double v : s)
        if (!(v >= 0 && v <= 10000)) throw Error(name() + ": size must be from 0 to 10000");
    return {s[0] * scale, s[1] * scale};
}

std::vector<float> BlurNode::kernel(double size) const {
    const std::string filter = param<std::string>("filter", "gaussian");
    if (filter == "gaussian") return kernels::gaussian(size);
    std::vector<double> w;
    if (filter == "box") {
        if (size <= 1) return {1.0f};
        // How much of pixel k (covering k-0.5..k+0.5) is inside -size/2..size/2.
        const double h = size / 2;
        const int r = static_cast<int>(std::ceil(h - 0.5));
        for (int k = -r; k <= r; ++k) w.push_back(std::max(0.0, std::min(k + 0.5, h) - std::max(k - 0.5, -h)));
    } else {
        throw Error(name() + ": filter must be gaussian or box, not '" + filter + "'");
    }
    double sum = 0;
    for (double v : w) sum += v;
    std::vector<float> out;
    for (double v : w) out.push_back(static_cast<float>(v / sum));
    return out;
}

namespace {
// How much of pixel k (covering k-0.5..k+0.5) is inside -size/2..size/2 is
// a box's weight there; the end pixels, at +-reach, can be partly inside.
int boxReach(double size) { return static_cast<int>(std::ceil(size / 2 - 0.5)); }
double boxEndWeight(double size) { return size / 2 - boxReach(size) + 0.5; }
}  // namespace

BlurNode::Step BlurNode::step(double size) const {
    if (param<std::string>("filter", "gaussian") == "box" && size > 1) return {{}, size, boxReach(size)};
    std::vector<float> taps = kernel(size);
    const int reach = static_cast<int>(taps.size() / 2);
    return {std::move(taps), 0, reach};
}

namespace {
Box grown(const Box& b, int rx, int ry) { return b.empty() ? b : Box{b.x0 - rx, b.y0 - ry, b.x1 + rx, b.y1 + ry}; }

// out[i] += w * in[i] for a row of floats: plain loops the compiler
// vectorizes.
void addScaled(float* out, const float* in, float w, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) out[i] += w * in[i];
}
// out[i] += w * (a[i] + b[i]): two taps of a symmetric kernel at once.
void addScaledPair(float* out, const float* a, const float* b, float w, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) out[i] += w * (a[i] + b[i]);
}

// One pass of a separable blur, across: `box` of `src` blurred by the
// symmetric kernel `k`. Each row is copied into a buffer padded with zeros
// (src may not cover everything the kernel reaches), then every tap is one
// pass over the row.
Image blurAcross(const Image& src, const Box& box, const std::vector<float>& k) {
    const int r = static_cast<int>(k.size() / 2);
    const int n = src.numChannels();
    Image out(box, src.channels());
    const std::size_t width = static_cast<std::size_t>(box.width()) * n;
    std::vector<float> row(static_cast<std::size_t>(box.width() + 2 * r) * n);
    const int x0 = box.x0 - r;  // the buffer's first pixel
    for (int y = box.y0; y < box.y1; ++y) {
        if (y < src.region().y0 || y >= src.region().y1) continue;  // zero
        std::fill(row.begin(), row.end(), 0.0f);
        const int from = std::max(x0, src.region().x0), to = std::min(box.x1 + r, src.region().x1);
        if (from >= to) continue;
        std::copy_n(src.pixel(from, y), static_cast<std::size_t>(to - from) * n,
                    row.data() + static_cast<std::size_t>(from - x0) * n);
        float* o = out.pixel(box.x0, y);
        const float* centre = row.data() + static_cast<std::size_t>(r) * n;
        addScaled(o, centre, k[r], width);
        for (int t = 1; t <= r; ++t)
            addScaledPair(o, centre + static_cast<std::size_t>(t) * n, centre - static_cast<std::size_t>(t) * n,
                          k[r + t], width);
    }
    return out;
}

// The same, down: each output row adds whole rows of src, weighted. Rows
// src doesn't have are zero, and are skipped.
Image blurDown(const Image& src, const Box& box, const std::vector<float>& k) {
    const int r = static_cast<int>(k.size() / 2);
    const int n = src.numChannels();
    Image out(box, src.channels());
    const Box& sr = src.region();
    const int from = std::max(box.x0, sr.x0), to = std::min(box.x1, sr.x1);  // columns src has
    if (from >= to) return out;
    const std::size_t width = static_cast<std::size_t>(to - from) * n;
    auto rowAt = [&](int y) -> const float* { return y >= sr.y0 && y < sr.y1 ? src.pixel(from, y) : nullptr; };
    for (int y = box.y0; y < box.y1; ++y) {
        float* o = out.pixel(from, y);
        if (const float* c = rowAt(y)) addScaled(o, c, k[r], width);
        for (int t = 1; t <= r; ++t) {
            const float *below = rowAt(y + t), *above = rowAt(y - t);
            if (below && above) addScaledPair(o, below, above, k[r + t], width);
            else if (below || above) addScaled(o, below ? below : above, k[r + t], width);
        }
    }
    return out;
}

// Sliding sums give slightly different roundings depending on where they
// start, but tiles must match a whole-frame render exactly. So a sum always
// starts afresh at a multiple of kBlock pixels (from 0, not from the
// region), however the region is tiled, and the input is asked for from
// there (stepInput): each pixel's value then depends only on where it is.
// 64, the engine's tile size, so a tile's own sums start where it does.
constexpr int kBlock = 64;
int blockStart(int x) { return (x >= 0 ? x : x - kBlock + 1) / kBlock * kBlock; }

// A box blur across, of `size` pixels: a sliding sum over each row (in
// double, so it doesn't drift), padded with zeros as in blurAcross.
Image boxAcross(const Image& src, const Box& box, double size) {
    const int r = boxReach(size);
    const float inner = static_cast<float>(1 / size), end = static_cast<float>(boxEndWeight(size) / size);
    const int n = src.numChannels();
    Image out(box, src.channels());
    const int x0 = blockStart(box.x0) - r;  // the buffer's first pixel
    std::vector<float> row(static_cast<std::size_t>(box.x1 + r - x0) * n);
    std::vector<double> sum(n);
    auto at = [&](int x, int c) { return row[static_cast<std::size_t>(x - x0) * n + c]; };
    for (int y = box.y0; y < box.y1; ++y) {
        if (y < src.region().y0 || y >= src.region().y1) continue;  // zero
        std::fill(row.begin(), row.end(), 0.0f);
        const int from = std::max(x0, src.region().x0), to = std::min(box.x1 + r, src.region().x1);
        if (from >= to) continue;
        std::copy_n(src.pixel(from, y), static_cast<std::size_t>(to - from) * n,
                    row.data() + static_cast<std::size_t>(from - x0) * n);
        for (int b = blockStart(box.x0); b < box.x1; b += kBlock) {
            // `sum` holds the inner pixels (all but the two ends) around x.
            std::fill(sum.begin(), sum.end(), 0.0);
            for (int x = b - r + 1; x < b + r; ++x)
                for (int c = 0; c < n; ++c) sum[c] += at(x, c);
            for (int x = b; x < std::min(b + kBlock, box.x1); ++x) {
                if (x >= box.x0) {
                    float* o = out.pixel(x, y);
                    for (int c = 0; c < n; ++c)
                        o[c] = inner * static_cast<float>(sum[c]) + end * (at(x - r, c) + at(x + r, c));
                }
                for (int c = 0; c < n; ++c) sum[c] += at(x + r, c) - at(x - r + 1, c);
            }
        }
    }
    return out;
}

// The same, down: a running sum of whole rows. Rows src doesn't have are
// zero, and are skipped.
Image boxDown(const Image& src, const Box& box, double size) {
    const int r = boxReach(size);
    const float inner = static_cast<float>(1 / size), end = static_cast<float>(boxEndWeight(size) / size);
    const int n = src.numChannels();
    Image out(box, src.channels());
    const Box& sr = src.region();
    const int from = std::max(box.x0, sr.x0), to = std::min(box.x1, sr.x1);  // columns src has
    if (from >= to) return out;
    const std::size_t width = static_cast<std::size_t>(to - from) * n;
    auto rowAt = [&](int y) -> const float* { return y >= sr.y0 && y < sr.y1 ? src.pixel(from, y) : nullptr; };
    std::vector<double> sum(width);  // the inner rows around row y
    for (int b = blockStart(box.y0); b < box.y1; b += kBlock) {
        std::fill(sum.begin(), sum.end(), 0.0);
        for (int y = b - r + 1; y < b + r; ++y)
            if (const float* in = rowAt(y))
                for (std::size_t i = 0; i < width; ++i) sum[i] += in[i];
        for (int y = b; y < std::min(b + kBlock, box.y1); ++y) {
            const float *above = rowAt(y - r), *below = rowAt(y + r);
            if (y >= box.y0) {
                float* o = out.pixel(from, y);
                for (std::size_t i = 0; i < width; ++i) o[i] = inner * static_cast<float>(sum[i]);
                if (above) addScaled(o, above, end, width);
                if (below) addScaled(o, below, end, width);
            }
            if (below)
                for (std::size_t i = 0; i < width; ++i) sum[i] += below[i];
            if (const float* leaving = rowAt(y - r + 1))
                for (std::size_t i = 0; i < width; ++i) sum[i] -= leaving[i];
        }
    }
    return out;
}

// What a step needs of its input to give `out` along its axis: its reach
// either side, and for a box, from where its first sum starts.
Box stepInput(const Box& out, const BlurNode::Step& step, bool across) {
    if (out.empty()) return out;
    const int r = step.reach;
    auto first = [&](int v) { return step.box > 1 ? blockStart(v) : v; };
    if (across) return {first(out.x0) - r, out.y0, out.x1 + r, out.y1};
    return {out.x0, first(out.y0) - r, out.x1, out.y1 + r};
}

Image blurAlong(const Image& src, const Box& box, const BlurNode::Step& step, bool across) {
    if (step.box > 1) return across ? boxAcross(src, box, step.box) : boxDown(src, box, step.box);
    return across ? blurAcross(src, box, step.taps) : blurDown(src, box, step.taps);
}
}  // namespace

ImageInfo BlurNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    const Vec2 s = size(ctx.scale);
    info.dataWindow = grown(info.dataWindow, step(s[0]).reach, step(s[1]).reach);
    return info;
}

Box BlurNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    const Vec2 s = size(ctx.scale);
    return stepInput(stepInput(outputRegion, step(s[0]), true), step(s[1]), false);
}

Image BlurNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Vec2 s = size(ctx.scale);
    const Step sx = step(s[0]), sy = step(s[1]);

    // Blurring one way only (or not at all) is one pass, straight from the
    // input. Otherwise down first: tiles are bands of whole rows, and the
    // first pass covers what the second reaches past the band, which is
    // some columns rather than many rows.
    if (sx.reach == 0) return blurAlong(src, region, sy, false);
    if (sy.reach == 0) return blurAlong(src, region, sx, true);
    return blurAlong(blurAlong(src, stepInput(region, sx, true), sy, false), region, sx, true);
}

}  // namespace puke
