#include "puke/nodes/VectorWarpNode.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "Resample.h"
#include "Specs.h"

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

int channelIndex(const Image& img, const std::string& name) {
    const auto& ch = img.channels();
    auto it = std::find(ch.begin(), ch.end(), name);
    return it == ch.end() ? -1 : int(it - ch.begin());
}

// Bilinear, holding the edge pixels beyond the image's region.
double sampleEdge(const Image& img, double x, double y, int c) {
    const Box& r = img.region();
    const double sx = std::clamp(x - 0.5, double(r.x0), double(r.x1 - 1));
    const double sy = std::clamp(y - 0.5, double(r.y0), double(r.y1 - 1));
    const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
    const int x1 = std::min(x0 + 1, r.x1 - 1), y1 = std::min(y0 + 1, r.y1 - 1);
    const double fx = sx - x0, fy = sy - y0;
    const double a = img.pixel(x0, y0)[c], b = img.pixel(x1, y0)[c];
    const double d = img.pixel(x0, y1)[c], e = img.pixel(x1, y1)[c];
    return (a * (1 - fx) + b * fx) * (1 - fy) + (d * (1 - fx) + e * fx) * fy;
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
    const std::string u = path.backward ? "backward.u" : "forward.u", v = path.backward ? "backward.v" : "forward.v";
    for (double f : path.frames) {
        const ImageInfo* vec = f == ctx.frame ? inputs[1] : inputInfoAt(1, f);
        if (!vec) continue;
        for (const auto& c : {u, v})
            if (std::find(vec->channels.begin(), vec->channels.end(), c) == vec->channels.end())
                throw Error(name() + ": the vectors input has no " + c + " channel (connect a MotionVectors to it)");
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
    struct Step {
        const Image* vectors;
        int u, v;
    };
    std::vector<Step> steps;
    for (double f : path.frames) {
        const Image* vec = f == ctx.frame ? inputs[1] : inputAt(1, f);
        if (!vec || vec->region().empty()) return out;  // no vectors there: nothing to follow
        const std::string prefix = path.backward ? "backward." : "forward.";
        steps.push_back({vec, channelIndex(*vec, prefix + "u"), channelIndex(*vec, prefix + "v")});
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
            for (const Step& s : steps) {
                if (lost) break;
                const double du = sampleEdge(*s.vectors, px_, py_, s.u), dv = sampleEdge(*s.vectors, px_, py_, s.v);
                px_ += du, py_ += dv;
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
