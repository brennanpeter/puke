#include "puke/nodes/KeyerNode.h"

#include <algorithm>
#include <cmath>

#include "Kernel.h"
#include "Specs.h"

namespace puke {

std::vector<ParamSpec> KeyerNode::paramSpecs() const {
    using namespace specs;
    return {
        make("screen_color", Kind::Color, Color{0, 1, 0, 1}, "The screen's color: pick it from the plate", 0, 1),
        choice("others", {"average", "max"}, "average",
               "How the other two channels combine: average (more edge detail) or max (keeps yellows and cyans solid)"),
        make("balance", Kind::Double, 0.5, "For average: the weight of the first other channel (red, unless it's a red screen)"),
        make("gain", Kind::Double, 1.0, "More pulls more of the screen out", 0, 4),
        make("clip_black", Kind::Double, 0.0, "Alpha at or below this becomes 0"),
        make("clip_white", Kind::Double, 1.0, "Alpha at or above this becomes 1"),
        make("softness", Kind::Double, 0.0, "Blurs the matte, in pixels", 0, 20),
        choice("output", {"premultiplied", "unpremultiplied", "matte"}, "premultiplied",
               "premultiplied, the input's color with the matte as alpha, or the matte in every channel"),
    };
}

namespace {

// RGBA first, then the input's other channels (as Shuffle does).
ChannelList outputChannels(const ChannelList& in) {
    ChannelList out{"R", "G", "B", "A"};
    for (const auto& c : in)
        if (std::find(out.begin(), out.end(), c) == out.end()) out.push_back(c);
    return out;
}

}  // namespace

std::vector<float> KeyerNode::softnessKernel(double scale) const {
    const double s = numberParam("softness", 0.0);
    if (!(s >= 0 && s <= 1000)) throw Error(name() + ": softness must be from 0 to 1000");
    return kernels::gaussian(s * scale);
}

ImageInfo KeyerNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    for (const char* c : {"R", "G", "B"})
        if (std::find(info.channels.begin(), info.channels.end(), c) == info.channels.end())
            throw Error(name() + ": needs an image with R, G and B");
    info.channels = outputChannels(info.channels);
    return info;
}

Box KeyerNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    return outputRegion.padded(static_cast<int>(softnessKernel(ctx.scale).size() / 2));
}

Image KeyerNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Color screen = colorParam("screen_color", 0.0);
    const bool useMax = param<std::string>("others", "average") == "max";
    if (!useMax && param<std::string>("others", "average") != "average")
        throw Error(name() + ": others must be average or max");
    const double balance = numberParam("balance", 0.5);
    const double gain = numberParam("gain", 1.0);
    const double clipBlack = numberParam("clip_black", 0.0);
    const double clipWhite = numberParam("clip_white", 1.0);
    const std::string output = param<std::string>("output", "premultiplied");
    if (output != "premultiplied" && output != "unpremultiplied" && output != "matte")
        throw Error(name() + ": output must be premultiplied, unpremultiplied or matte");

    // The screen's channel: screen_color's largest (green, then blue, wins a tie).
    int key = 1;
    for (int c : {2, 0})
        if (screen[c] > screen[key]) key = c;
    const int o1 = key == 0 ? 1 : 0, o2 = key == 2 ? 1 : 2;  // the others, in order
    auto difference = [&](double k, double a, double b) {
        return k - (useMax ? std::max(a, b) : balance * a + (1 - balance) * b);
    };
    const double reference = difference(screen[key], screen[o1], screen[o2]);
    if (!(reference > 1e-6))
        throw Error(name() + ": screen_color must have more of one channel than the other two combine to");
    const double scale = gain / reference;
    double range = clipWhite - clipBlack;
    if (std::fabs(range) < 1e-9) range = range < 0 ? -1e-9 : 1e-9;  // a hard step

    const int ri = src.channelIndex("R"), gi = src.channelIndex("G"), bi = src.channelIndex("B");
    const int idx[3] = {ri, gi, bi};
    auto alphaAt = [&](const float* p) {
        const double a = 1 - scale * difference(p[idx[key]], p[idx[o1]], p[idx[o2]]);
        return static_cast<float>(std::clamp((a - clipBlack) / range, 0.0, 1.0));
    };

    // The matte over what the blur reaches, inside the input's data window
    // (outside it there's no picture: alpha 0).
    const std::vector<float> k = softnessKernel(ctx.scale);
    const int r = static_cast<int>(k.size() / 2);
    const Box area = region.padded(r).intersect(inputInfo(0).dataWindow);
    const int aw = area.width();
    std::vector<float> matte(static_cast<std::size_t>(area.area()), 0.0f);
    for (int y = area.y0; y < area.y1; ++y)
        for (int x = area.x0; x < area.x1; ++x) matte[(y - area.y0) * aw + (x - area.x0)] = alphaAt(src.pixel(x, y));
    auto m = [&](int x, int y) {
        return area.contains(x, y) ? matte[(y - area.y0) * aw + (x - area.x0)] : 0.0f;
    };

    // Softness: the same gaussian across, then down.
    std::vector<float> soft(static_cast<std::size_t>(region.area()));
    if (r == 0) {
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) soft[(y - region.y0) * region.width() + (x - region.x0)] = m(x, y);
    } else {
        const Box mid{region.x0, region.y0 - r, region.x1, region.y1 + r};
        std::vector<float> across(static_cast<std::size_t>(mid.area()), 0.0f);
        for (int y = mid.y0; y < mid.y1; ++y)
            for (int x = mid.x0; x < mid.x1; ++x) {
                float sum = 0;
                for (int j = -r; j <= r; ++j) sum += k[j + r] * m(x + j, y);
                across[(y - mid.y0) * mid.width() + (x - mid.x0)] = sum;
            }
        for (int y = region.y0; y < region.y1; ++y)
            for (int x = region.x0; x < region.x1; ++x) {
                float sum = 0;
                for (int j = -r; j <= r; ++j) sum += k[j + r] * across[(y + j - mid.y0) * mid.width() + (x - mid.x0)];
                soft[(y - region.y0) * region.width() + (x - region.x0)] = sum;
            }
    }

    // The output: the input's channels, with the matte as alpha.
    Image out(region, outputChannels(src.channels()));
    std::vector<int> from;  // for each output channel, the input's (or -1)
    for (const auto& c : out.channels()) from.push_back(c == "A" ? -1 : src.channelIndex(c));
    const bool premult = output == "premultiplied", matteOnly = output == "matte";
    for (int y = region.y0; y < region.y1; ++y) {
        const float* in = src.pixel(region.x0, y);
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, in += src.numChannels(), px += out.numChannels()) {
            const float a = soft[(y - region.y0) * region.width() + (x - region.x0)];
            for (int c = 0; c < out.numChannels(); ++c) px[c] = from[c] >= 0 ? in[from[c]] : 0.0f;
            px[3] = a;
            for (int c = 0; c < 3; ++c) px[c] = matteOnly ? a : premult ? px[c] * a : px[c];
        }
    }
    return out;
}

}  // namespace puke
