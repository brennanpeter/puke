#include "puke/nodes/VectorWarpNode.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "Resample.h"
#include "Specs.h"
#include "Vectors.h"

namespace puke {

namespace {

// The frames to follow the vectors through, from this one towards the
// reference frame (each frame's vectors take a pixel one frame nearer).
struct Path {
    double ref = 1;
    std::vector<double> frames;  // in the order they're followed
    bool backward = true;        // later than the reference frame: backward vectors
};

Path pathOf(const Node& node, const RenderContext& ctx) {
    Path p;
    p.ref = std::round(node.numberParam("reference_frame", 1));
    const double here = std::round(ctx.frame);
    p.backward = here > p.ref;
    const double steps = std::fabs(here - p.ref);
    if (steps > double(Node::kMaxInputFrames))
        throw Error(node.name() + ": frame " + std::to_string(int(here)) + " is more than " +
                    std::to_string(Node::kMaxInputFrames) + " frames from the reference frame");
    for (double f = here; f != p.ref; f += p.backward ? -1 : 1) p.frames.push_back(f);
    return p;
}

}  // namespace

std::vector<ParamSpec> VectorWarpNode::paramSpecs() const {
    using namespace specs;
    return {
        make("reference_frame", Kind::Int, 1, "The frame the src image is made for", 0, 1000),
        choice("filter", {"nearest", "bilinear", "cubic"}, "cubic", "Resampling filter"),
    };
}

std::vector<double> VectorWarpNode::inputFrames(const RenderContext& ctx, int index) const {
    if (index == 0) return {std::round(numberParam("reference_frame", 1))};
    return pathOf(*this, ctx).frames;
}

ImageInfo VectorWarpNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    resample::parseFilter(*this);
    const Path path = pathOf(*this, ctx);
    const ImageInfo* src = inputInfoAt(0, path.ref);
    if (!src) src = inputs[0];  // the reference frame is this one
    const Box frame = inputs[1]->displayWindow;
    // Check the vectors it needs are there.
    for (double f : path.frames) {
        const ImageInfo* vec = f == ctx.frame ? inputs[1] : inputInfoAt(1, f);
        if (vec) vectors::require(*this, *vec, !path.backward);
    }
    ImageInfo info;
    info.displayWindow = frame;
    info.channels = src->channels;
    // Where the src's picture can end up: anywhere in the frame (on the
    // reference frame, just where it is).
    info.dataWindow = path.frames.empty() ? src->dataWindow : frame;
    return info;
}

Box VectorWarpNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    if (index == 0) return Box{-(1 << 28), -(1 << 28), 1 << 28, 1 << 28};  // its data window, wherever paths lead
    // The vectors: whole frames, as paths wander.
    return outputRegion.unite(inputInfo(1).displayWindow);
}

Image VectorWarpNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Path path = pathOf(*this, ctx);
    const Image* src = inputAt(0, path.ref);
    if (!src) src = inputs[0];
    const resample::Filter filter = resample::parseFilter(*this);
    Image out(region, src->channels());
    if (path.frames.empty()) return cropped(*src, region);  // the reference frame: as it is

    const Box frame = inputInfo(1).displayWindow;
    std::vector<vectors::Field> steps;
    for (double f : path.frames) {
        const Image* vec = f == ctx.frame ? inputs[1] : inputAt(1, f);
        if (!vec || vec->region().empty()) return out;  // no vectors there: nothing to follow
        steps.emplace_back(*vec, !path.backward);
    }

    const int n = src->numChannels();
    std::vector<float> acc(n);
    for (int y = region.y0; y < region.y1; ++y) {
        if (ctx.cancelled()) throw Cancelled();
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            // Follow this pixel back to the reference frame.
            double px_ = x + 0.5, py_ = y + 0.5;
            bool lost = !(frame.contains(x, y));
            for (const vectors::Field& s : steps) {
                if (lost) break;
                s.step(px_, py_);
                lost = !(px_ >= frame.x0 && px_ <= frame.x1 && py_ >= frame.y0 && py_ <= frame.y1);
            }
            if (lost) continue;
            resample::sample(*src, px_, py_, filter, acc);
            std::copy(acc.begin(), acc.end(), px);
        }
    }
    return out;
}

}  // namespace puke
