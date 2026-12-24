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
    ImageInfo info = *inputs[0];
    for (double f : inputFrames(ctx, 0)) info.dataWindow = info.dataWindow.unite(infoAt(*this, ctx, inputs, f).dataWindow);
    return info;
}

Image FrameBlendNode::compute(const RenderContext& ctx, const Box& region,
                              std::span<const Image* const> inputs) const {
    const std::vector<double> blended = inputFrames(ctx, 0);
    const ChannelList& channels = inputs[0]->channels();
    const int n = static_cast<int>(channels.size());
    const float weight = 1.0f / static_cast<float>(blended.size());
    Image out(region, channels);
    std::vector<int> from(n);  // each output channel's index in the frame's image; -1 if it has none
    for (double f : blended) {
        const Image& src = imageAt(*this, ctx, inputs, f);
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

}  // namespace puke
