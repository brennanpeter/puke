#include "puke/nodes/TimeNodes.h"

#include <algorithm>
#include <cmath>

#include "Specs.h"

namespace puke {

namespace {

// A frame-count parameter as a whole number of frames.
long long frames(const Node& node, const std::string& key, double fallback) {
    return std::llround(std::clamp(node.numberParam(key, fallback), -1e8, 1e8));
}

// Input 0's info and image at `frame`, which the node asked for: the ones
// the engine passed in if it's the frame rendering, else inputInfoAt() and
// inputAt()'s.
const ImageInfo& infoAt(const Node& node, const RenderContext& ctx, std::span<const ImageInfo* const> inputs,
                        double frame) {
    const ImageInfo* info = frame == ctx.frame ? inputs[0] : node.inputInfoAt(0, frame);
    if (!info) throw Error(node.name() + ": no info for frame " + std::to_string(frame) + " of its input");
    return *info;
}

const Image& imageAt(const Node& node, const RenderContext& ctx, std::span<const Image* const> inputs,
                     double frame) {
    const Image* image = frame == ctx.frame ? inputs[0] : node.inputAt(0, frame);
    if (!image) throw Error(node.name() + ": no image for frame " + std::to_string(frame) + " of its input");
    return *image;
}

// The input's info over all of `frames`: the current frame's, with a data
// window covering every frame's.
ImageInfo unitedInfo(const Node& node, const RenderContext& ctx, std::span<const ImageInfo* const> inputs,
                     const std::vector<double>& frames) {
    ImageInfo info = *inputs[0];
    for (double f : frames) info.dataWindow = info.dataWindow.unite(infoAt(node, ctx, inputs, f).dataWindow);
    return info;
}

// The input averaged over `frames`, equally weighted, with the current
// frame's channels; a channel a frame lacks counts as zero there.
Image averageFrames(const Node& node, const RenderContext& ctx, const Box& region,
                    std::span<const Image* const> inputs, const std::vector<double>& frames) {
    const ChannelList& channels = inputs[0]->channels();
    const int n = static_cast<int>(channels.size());
    const float weight = 1.0f / static_cast<float>(frames.size());
    Image out(region, channels);
    std::vector<int> from(n);  // each output channel's index in the frame's image; -1 if it has none
    for (double f : frames) {
        const Image& src = imageAt(node, ctx, inputs, f);
        for (int c = 0; c < n; ++c) from[c] = src.channelIndex(channels[c]);
        const Box overlap = region.intersect(src.region());  // zero outside: adds nothing
        const int sn = src.numChannels();
        for (int y = overlap.y0; y < overlap.y1; ++y) {
            const float* s = src.pixel(overlap.x0, y);
            float* d = out.pixel(overlap.x0, y);
            for (int x = overlap.x0; x < overlap.x1; ++x, s += sn, d += n)
                for (int c = 0; c < n; ++c)
                    if (from[c] >= 0) d[c] += s[from[c]] * weight;
        }
    }
    return out;
}

}  // namespace

// --- TimeOffset

std::vector<ParamSpec> TimeOffsetNode::paramSpecs() const {
    using namespace specs;
    return {make("offset", Kind::Int, 0, "Frames to delay the input by: at frame f it shows frame f - offset", -100,
                 100)};
}

std::vector<double> TimeOffsetNode::inputFrames(const RenderContext& ctx, int) const {
    return {ctx.frame - static_cast<double>(frames(*this, "offset", 0))};
}

ImageInfo TimeOffsetNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    return infoAt(*this, ctx, inputs, inputFrames(ctx, 0)[0]);
}

Image TimeOffsetNode::compute(const RenderContext& ctx, const Box& region,
                              std::span<const Image* const> inputs) const {
    return cropped(imageAt(*this, ctx, inputs, inputFrames(ctx, 0)[0]), region);
}

// --- FrameHold

std::vector<ParamSpec> FrameHoldNode::paramSpecs() const {
    using namespace specs;
    return {make("frame", Kind::Int, 1, "The input's frame to show on every frame", 0, 1000)};
}

std::vector<double> FrameHoldNode::inputFrames(const RenderContext&, int) const {
    return {static_cast<double>(frames(*this, "frame", 1))};
}

ImageInfo FrameHoldNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    return infoAt(*this, ctx, inputs, inputFrames(ctx, 0)[0]);
}

Image FrameHoldNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    return cropped(imageAt(*this, ctx, inputs, inputFrames(ctx, 0)[0]), region);
}

// --- FrameBlend

std::vector<ParamSpec> FrameBlendNode::paramSpecs() const {
    using namespace specs;
    return {
        make("before", Kind::Int, 1, "Frames before the current one to average in", 0, 10),
        make("after", Kind::Int, 1, "Frames after the current one to average in", 0, 10),
    };
}

std::vector<double> FrameBlendNode::inputFrames(const RenderContext& ctx, int) const {
    const long long before = frames(*this, "before", 1), after = frames(*this, "after", 1);
    if (before < 0 || after < 0) throw Error(name() + ": before and after can't be negative");
    if (before + after + 1 > static_cast<long long>(kMaxInputFrames))
        throw Error(name() + ": blends " + std::to_string(before + after + 1) + " frames; at most " +
                    std::to_string(kMaxInputFrames));
    std::vector<double> out;
    for (long long k = -before; k <= after; ++k) out.push_back(ctx.frame + static_cast<double>(k));
    return out;
}

ImageInfo FrameBlendNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    return unitedInfo(*this, ctx, inputs, inputFrames(ctx, 0));
}

Image FrameBlendNode::compute(const RenderContext& ctx, const Box& region,
                              std::span<const Image* const> inputs) const {
    return averageFrames(*this, ctx, region, inputs, inputFrames(ctx, 0));
}

// --- TimeBlur

std::vector<ParamSpec> TimeBlurNode::paramSpecs() const {
    using namespace specs;
    return {
        make("samples", Kind::Int, 10, "Times averaged across the shutter; more is smoother and slower", 1, 50),
        make("shutter", Kind::Double, 0.5, "How long the shutter is open, in frames", 0, 2),
        choice("shutter_offset", {"centred", "start", "end"}, "centred",
               "Where the shutter is open: centred on the frame, starting at it, or ending at it"),
    };
}

std::vector<double> TimeBlurNode::inputFrames(const RenderContext& ctx, int) const {
    const long long samples = frames(*this, "samples", 10);
    if (samples < 1) throw Error(name() + ": samples must be at least 1");
    if (samples > static_cast<long long>(kMaxInputFrames))
        throw Error(name() + ": " + std::to_string(samples) + " samples; at most " + std::to_string(kMaxInputFrames));
    const double shutter = numberParam("shutter", 0.5);
    if (!(shutter >= 0)) throw Error(name() + ": shutter can't be negative");
    const auto offset = param<std::string>("shutter_offset", "centred");
    // Where the frame is in the shutter: 0 at its start, 1 at its end.
    double at = 0.5;
    if (offset == "start") at = 0;
    else if (offset == "end") at = 1;
    else if (offset != "centred")
        throw Error(name() + ": shutter_offset must be centred, start or end, not '" + offset + "'");
    // The middle of each of `samples` equal slices. Centred, an odd number
    // of samples has one exactly on the frame.
    std::vector<double> out;
    for (long long i = 0; i < samples; ++i) {
        const double t = ctx.frame + shutter * ((static_cast<double>(i) + 0.5) / static_cast<double>(samples) - at);
        if (out.empty() || t != out.back()) out.push_back(t);  // a closed shutter: the frame, once
    }
    return out;
}

ImageInfo TimeBlurNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    return unitedInfo(*this, ctx, inputs, inputFrames(ctx, 0));
}

Image TimeBlurNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    return averageFrames(*this, ctx, region, inputs, inputFrames(ctx, 0));
}

}  // namespace puke
