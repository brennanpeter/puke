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
}  // namespace

ImageInfo BlurNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    const Vec2 s = size(ctx.scale);
    const int rx = static_cast<int>(kernel(s[0]).size() / 2), ry = static_cast<int>(kernel(s[1]).size() / 2);
    info.dataWindow = grown(info.dataWindow, rx, ry);
    return info;
}

Box BlurNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    const Vec2 s = size(ctx.scale);
    return grown(outputRegion, static_cast<int>(kernel(s[0]).size() / 2), static_cast<int>(kernel(s[1]).size() / 2));
}

Image BlurNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Vec2 s = size(ctx.scale);
    const std::vector<float> kx = kernel(s[0]), ky = kernel(s[1]);
    const int rx = static_cast<int>(kx.size() / 2), ry = static_cast<int>(ky.size() / 2);

    // Blurring one way only (or not at all) is one pass, straight from the
    // input.
    if (rx == 0) return blurDown(src, region, ky);
    if (ry == 0) return blurAcross(src, region, kx);
    // The first pass covers the rows (or columns) the second pass reaches
    // past the region, so run the narrower kernel first: the extra work then
    // goes through the cheaper pass.
    if (rx <= ry) {
        const Image across = blurAcross(src, {region.x0, region.y0 - ry, region.x1, region.y1 + ry}, kx);
        return blurDown(across, region, ky);
    }
    const Image down = blurDown(src, {region.x0 - rx, region.y0, region.x1 + rx, region.y1}, ky);
    return blurAcross(down, region, kx);
}

}  // namespace puke
