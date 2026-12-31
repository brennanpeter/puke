#include "puke/nodes/EdgeNodes.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "Kernel.h"
#include "Specs.h"

namespace puke {

namespace {

// Where an input's edges are extended outwards from: its frame, or its data
// window where that reaches further (overscan).
Box extendBox(const ImageInfo& info) { return info.displayWindow.unite(info.dataWindow); }

// `src`'s channels `first`..`first + count` over `box`, with samples outside
// `edge` taken from its nearest pixel. Inside `edge`, outside src's pixels,
// they're 0 (Image::at).
Image extended(const Image& src, const Box& box, const Box& edge, int first, int count) {
    ChannelList channels(src.channels().begin() + first, src.channels().begin() + first + count);
    Image out(box, channels);
    for (int y = box.y0; y < box.y1; ++y) {
        const int sy = std::clamp(y, edge.y0, edge.y1 - 1);
        float* o = out.pixel(box.x0, y);
        for (int x = box.x0; x < box.x1; ++x) {
            const int sx = std::clamp(x, edge.x0, edge.x1 - 1);
            for (int c = 0; c < count; ++c) *o++ = src.at(sx, sy, first + c);
        }
    }
    return out;
}

}  // namespace

// --- Erode ---

std::vector<ParamSpec> ErodeNode::paramSpecs() const {
    using namespace specs;
    return {
        make("size", Kind::Double, 1.0, "How far to shrink, in pixels; negative grows", -20, 20),
    };
}

namespace {

double erodeSize(const Node& node, double scale) {
    const double s = node.numberParam("size", 1.0);
    if (!(std::abs(s) <= 1000)) throw Error(node.name() + ": size must be from -1000 to 1000");
    return s * scale;
}

int reachOf(double size) { return static_cast<int>(std::ceil(std::abs(size) - 1e-9)); }

// Half the width of a circle of `radius` pixels, `dy` rows from its middle.
int halfWidth(double radius, int dy) {
    return static_cast<int>(std::floor(std::sqrt(std::max(0.0, radius * radius - dy * dy)) + 1e-6));
}

}  // namespace

ImageInfo ErodeNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    const double s = erodeSize(*this, ctx.scale);
    if (s < 0 && !info.dataWindow.empty()) info.dataWindow = info.dataWindow.padded(reachOf(s));
    return info;
}

Box ErodeNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    return outputRegion.padded(reachOf(erodeSize(*this, ctx.scale)));
}

Image ErodeNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& in = *inputs[0];
    const double s = erodeSize(*this, ctx.scale);
    const int reach = reachOf(s);
    if (reach == 0) return cropped(in, region);

    const bool shrink = s > 0;
    const int n = in.numChannels();
    const Box box = region.padded(reach);
    const Image src = extended(in, box, extendBox(inputInfo(0)), 0, n);
    auto op = [shrink](float a, float b) { return shrink ? std::min(a, b) : std::max(a, b); };

    // The smallest (or largest) value in a circle is the smallest of a
    // row of it, on each row it covers. m holds, for every row, the
    // smallest within h pixels across (growing h by one each step: the
    // last step's, and the pixels h away either side), and each output
    // pixel takes it from the rows of the circle that are h wide.
    // Fractional sizes blend the circles either side.
    const double radii[2] = {std::floor(std::abs(s) + 1e-9), static_cast<double>(reach)};
    const float start = shrink ? std::numeric_limits<float>::infinity() : -std::numeric_limits<float>::infinity();
    Image out[2] = {Image(region, in.channels()), Image(region, in.channels())};
    for (auto& o : out) std::fill(o.data(), o.data() + static_cast<std::size_t>(region.area()) * n, start);

    const int w = region.width();
    Image m = Image(Box{region.x0, box.y0, region.x1, box.y1}, in.channels());
    for (int y = box.y0; y < box.y1; ++y) std::copy_n(src.pixel(region.x0, y), static_cast<std::size_t>(w) * n, m.pixel(region.x0, y));

    for (int h = 0; h <= reach; ++h) {
        if (ctx.cancelled()) throw Cancelled();
        if (h > 0) {
            for (int y = box.y0; y < box.y1; ++y) {
                float* row = m.pixel(region.x0, y);
                const float* left = src.pixel(region.x0 - h, y);
                const float* right = src.pixel(region.x0 + h, y);
                for (int i = 0; i < w * n; ++i) row[i] = op(row[i], op(left[i], right[i]));
            }
        }
        for (int k = 0; k < 2; ++k) {
            const int r = static_cast<int>(radii[k]);
            for (int dy = -r; dy <= r; ++dy) {
                if (halfWidth(radii[k], dy) != h) continue;
                for (int y = region.y0; y < region.y1; ++y) {
                    float* o = out[k].pixel(region.x0, y);
                    const float* from = m.pixel(region.x0, y + dy);
                    for (int i = 0; i < w * n; ++i) o[i] = op(o[i], from[i]);
                }
            }
        }
    }

    const float t = static_cast<float>(std::abs(s) - radii[0]);
    if (t <= 0) return std::move(out[0]);
    float* a = out[0].data();
    const float* b = out[1].data();
    for (std::size_t i = 0, e = static_cast<std::size_t>(region.area()) * n; i < e; ++i) a[i] += t * (b[i] - a[i]);
    return std::move(out[0]);
}

// --- LightWrap ---

std::vector<ParamSpec> LightWrapNode::paramSpecs() const {
    using namespace specs;
    return {
        make("size", Kind::Double, 20.0, "How far the background's light reaches in from the edge, in pixels", 0, 100),
        make("intensity", Kind::Double, 1.0, "How strong the wrap is", 0, 4),
    };
}

namespace {

double wrapSize(const Node& node, double scale) {
    const double s = node.numberParam("size", 20.0);
    if (!(s >= 0 && s <= 10000)) throw Error(node.name() + ": size must be from 0 to 10000");
    return s * scale;
}

// `img` (covering `region` padded by the kernel's reach) blurred by `k`
// across and down, for `region`.
Image gaussianBlur(const Image& img, const Box& region, const std::vector<float>& k) {
    const int r = static_cast<int>(k.size() / 2);
    const int n = img.numChannels();
    const Box& box = img.region();
    Image across(Box{region.x0, box.y0, region.x1, box.y1}, img.channels());
    for (int y = box.y0; y < box.y1; ++y) {
        float* o = across.pixel(region.x0, y);
        for (int j = -r; j <= r; ++j) {
            const float wgt = k[j + r];
            const float* from = img.pixel(region.x0 + j, y);
            for (int i = 0; i < region.width() * n; ++i) o[i] += wgt * from[i];
        }
    }
    Image out(region, img.channels());
    for (int y = region.y0; y < region.y1; ++y) {
        float* o = out.pixel(region.x0, y);
        for (int j = -r; j <= r; ++j) {
            const float wgt = k[j + r];
            const float* from = across.pixel(region.x0, y + j);
            for (int i = 0; i < region.width() * n; ++i) o[i] += wgt * from[i];
        }
    }
    return out;
}

}  // namespace

ImageInfo LightWrapNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    wrapSize(*this, ctx.scale);  // report a bad size early
    return *inputs[0];
}

Box LightWrapNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    return outputRegion.padded(static_cast<int>(kernels::gaussian(wrapSize(*this, ctx.scale)).size() / 2));
}

Image LightWrapNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& fg = *inputs[0];
    Image out = cropped(fg, region);
    const int alpha = fg.channelIndex("A");
    if (inputs.size() < 2 || !inputs[1] || alpha < 0) return out;
    const Image& bg = *inputs[1];
    const double intensity = numberParam("intensity", 1.0);

    const std::vector<float> k = kernels::gaussian(wrapSize(*this, ctx.scale));
    const Box box = region.padded(static_cast<int>(k.size() / 2));
    const Image blurredAlpha = gaussianBlur(extended(fg, box, extendBox(inputInfo(0)), alpha, 1), region, k);

    const char* names[3] = {"R", "G", "B"};
    for (const char* name : names) {
        const int c = out.channelIndex(name), b = bg.channelIndex(name);
        if (c < 0 || b < 0) continue;
        const Image light = gaussianBlur(extended(bg, box, extendBox(inputInfo(1)), b, 1), region, k);
        const int n = out.numChannels();
        for (int y = region.y0; y < region.y1; ++y) {
            float* o = out.pixel(region.x0, y);
            const float* l = light.pixel(region.x0, y);
            const float* ba = blurredAlpha.pixel(region.x0, y);
            for (int x = 0; x < region.width(); ++x) {
                const float a = o[x * n + alpha];
                o[x * n + c] += static_cast<float>(intensity) * l[x] * a * std::max(0.0f, 1 - ba[x]);
            }
        }
    }
    return out;
}

}  // namespace puke
