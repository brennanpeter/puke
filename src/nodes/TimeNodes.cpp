#include "puke/nodes/TimeNodes.h"

#include <algorithm>
#include <cmath>

#include "Resample.h"
#include "Specs.h"
#include "Vectors.h"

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

// The input over `frames`, weighted by `weights`, with `channels`; a
// channel a frame lacks counts as zero there.
Image weighFrames(const Node& node, const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs,
                  const std::vector<double>& frames, const std::vector<float>& weights, const ChannelList& channels) {
    const int n = static_cast<int>(channels.size());
    Image out(region, channels);
    std::vector<int> from(n);  // each output channel's index in the frame's image; -1 if it has none
    for (std::size_t i = 0; i < frames.size(); ++i) {
        const float weight = weights[i];
        const Image& src = imageAt(node, ctx, inputs, frames[i]);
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

// The input averaged over `frames`, equally weighted, with the current
// frame's channels.
Image averageFrames(const Node& node, const RenderContext& ctx, const Box& region,
                    std::span<const Image* const> inputs, const std::vector<double>& frames) {
    const std::vector<float> weights(frames.size(), 1.0f / static_cast<float>(frames.size()));
    return weighFrames(node, ctx, region, inputs, frames, weights, inputs[0]->channels());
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

// --- Retime

std::vector<ParamSpec> RetimeNode::paramSpecs() const {
    using namespace specs;
    return {
        choice("mode", {"speed", "frame"}, "speed", "Retime by a speed, or by keying the input's frame to show"),
        make("speed", Kind::Double, 1.0,
             "Input frames per frame, from the project's first frame: 0.5 is half speed, negative plays backwards", -4,
             4),
        make("frame", Kind::Double, 1.0, "Frame mode: the input's frame to show (key it to retime)", 0, 1000),
        choice("filter", {"nearest", "blend", "motion"}, "blend",
               "Between the input's frames: the nearest one, the two either side blended, or blended following "
               "their motion (needs a MotionVectors of the input in input 2)"),
    };
}

double RetimeNode::sourceTime(const RenderContext& ctx) const {
    const auto mode = param<std::string>("mode", "speed");
    double t;
    if (mode == "frame") {
        t = numberParam("frame", 1);
    } else if (mode == "speed") {
        // The input's time moves by the integral of speed from the first
        // frame: a frame at a time, each at its middle speed (exact while
        // the speed changes evenly), then what's left of a frame.
        auto speed = [&](double at) {
            const auto v = paramAt("speed", at);
            if (!v) return 1.0;
            if (const auto* d = std::get_if<double>(&*v)) return *d;
            if (const auto* i = std::get_if<int>(&*v)) return static_cast<double>(*i);
            throw Error(name() + ": parameter 'speed' has the wrong type");
        };
        const double first = ctx.firstFrame, to = ctx.frame;
        if (std::abs(to - first) > 1e6) throw Error(name() + ": frame is too far from the project's first frame");
        const double sign = to < first ? -1 : 1;
        double moved = 0, at = first;
        while (sign * (to - at) >= 1) {
            moved += speed(at + sign * 0.5);
            at += sign;
        }
        moved = sign * moved + (to - at) * speed((at + to) / 2);
        t = first + moved;
    } else {
        throw Error(name() + ": mode must be speed or frame, not '" + mode + "'");
    }
    if (!std::isfinite(t) || std::abs(t) > 1e8) throw Error(name() + ": the input's frame is out of range");
    // Adding up speeds leaves rounding: a time this close to a frame is it.
    if (const double whole = std::round(t); std::abs(t - whole) < 1e-6) t = whole;
    return t;
}

RetimeNode::Blend RetimeNode::blend(const RenderContext& ctx) const {
    const double t = sourceTime(ctx);
    const auto filter = param<std::string>("filter", "blend");
    if (filter == "nearest") return {{std::floor(t + 0.5)}, {1.0f}};
    if (filter != "blend" && filter != "motion")
        throw Error(name() + ": filter must be nearest, blend or motion, not '" + filter + "'");
    const double before = std::floor(t);
    if (t == before) return {{t}, {1.0f}};
    const float after = static_cast<float>(t - before);  // how close the next frame is
    return {{before, before + 1}, {1 - after, after}, filter == "motion"};
}

std::vector<double> RetimeNode::inputFrames(const RenderContext& ctx, int index) const {
    const Blend b = blend(ctx);
    if (index == 0) return b.frames;
    // The vectors: forward on the frame before, backward on the one after.
    return b.motion ? b.frames : std::vector<double>{};
}

Box RetimeNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    if (!blend(ctx).motion) return outputRegion;
    return outputRegion.unite(inputInfo(0).displayWindow);  // things move in from anywhere in the frame
}

void RetimeNode::appendHash(Hasher& h, const RenderContext& ctx) const {
    for (float w : blend(ctx).weights) h.add(static_cast<double>(w));
}

ImageInfo RetimeNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    const Blend b = blend(ctx);
    if (param<std::string>("filter", "blend") == "motion" && (inputs.size() < 2 || !inputs[1]))
        throw Error(name() + ": filter motion needs motion vectors: connect a MotionVectors (on the same input) to "
                             "input 2");
    if (b.motion) {
        for (std::size_t i = 0; i < 2; ++i) {
            const ImageInfo* vec = b.frames[i] == ctx.frame ? inputs[1] : inputInfoAt(1, b.frames[i]);
            if (vec) vectors::require(*this, *vec, i == 0);
        }
    }
    const std::vector<double> frames = b.frames;
    ImageInfo info = infoAt(*this, ctx, inputs, frames[0]);
    for (double f : frames) info.dataWindow = info.dataWindow.unite(infoAt(*this, ctx, inputs, f).dataWindow);
    return info;
}

Image RetimeNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Blend b = blend(ctx);
    const Image& first = imageAt(*this, ctx, inputs, b.frames[0]);
    if (b.frames.size() == 1) return cropped(first, region);
    if (!b.motion) return weighFrames(*this, ctx, region, inputs, b.frames, b.weights, first.channels());

    // Following the motion: a point that moves from xa (on the frame
    // before) to xa + F (on the one after) is at xa + w F in between, so
    // the output's pixel p shows the frame before at p - w F and the frame
    // after at p + (1 - w) F, F worked out where the point is on each
    // (forward vectors on the frame before, backward ones on the one after,
    // a few steps to settle).
    const Image& second = imageAt(*this, ctx, inputs, b.frames[1]);
    auto vecAt = [&](double f) {
        const Image* v = f == ctx.frame ? inputs[1] : inputAt(1, f);
        if (!v) throw Error(name() + ": no motion vectors for frame " + std::to_string(f));
        return v;
    };
    const vectors::Field fwd(*vecAt(b.frames[0]), true), bwd(*vecAt(b.frames[1]), false);
    const float w = b.weights[1];
    const ChannelList& channels = first.channels();
    const int n = int(channels.size());
    Image out(region, channels);
    std::vector<int> fromSecond(n);
    for (int c = 0; c < n; ++c) fromSecond[c] = second.channelIndex(channels[c]);
    std::vector<float> a(first.numChannels()), z(second.numChannels());
    for (int y = region.y0; y < region.y1; ++y) {
        if (ctx.cancelled()) throw Cancelled();
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            const double cx = x + 0.5, cy = y + 0.5;
            double ax = cx, ay = cy, zx = cx, zy = cy;
            for (int i = 0; i < 3; ++i) {
                if (fwd.usable()) {
                    const double u = vectors::sampleEdge(*fwd.image, ax, ay, fwd.u);
                    const double v = vectors::sampleEdge(*fwd.image, ax, ay, fwd.v);
                    ax = cx - w * u, ay = cy - w * v;
                }
                if (bwd.usable()) {
                    const double u = vectors::sampleEdge(*bwd.image, zx, zy, bwd.u);
                    const double v = vectors::sampleEdge(*bwd.image, zx, zy, bwd.v);
                    zx = cx - (1 - w) * u, zy = cy - (1 - w) * v;
                }
            }
            resample::sample(first, ax, ay, resample::Filter::Cubic, a);
            resample::sample(second, zx, zy, resample::Filter::Cubic, z);
            for (int c = 0; c < n; ++c)
                px[c] = (1 - w) * a[c] + w * (fromSecond[c] >= 0 ? z[fromSecond[c]] : 0.0f);
        }
    }
    return out;
}

}  // namespace puke
