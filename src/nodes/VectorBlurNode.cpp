#include "puke/nodes/VectorBlurNode.h"

#include <algorithm>
#include <cmath>

#include "Resample.h"
#include "Specs.h"
#include "Vectors.h"

namespace puke {

namespace {

constexpr int kMaxSamples = 64;  // per half of the shutter, per pixel

double shutterOf(const Node& node) {
    const double s = node.numberParam("shutter", 0.5);
    if (!(s >= 0) || s > 4) throw Error(node.name() + ": shutter must be between 0 and 4 frames");
    return s;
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
    // Blur can carry the src's picture anywhere in the frame.
    info.dataWindow = info.dataWindow.unite(inputs[1]->displayWindow.intersect(inputs[1]->dataWindow));
    return info;
}

Box VectorBlurNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    if (index == 1) return outputRegion;  // each pixel's own vectors
    return outputRegion.unite(inputInfo(1).displayWindow);  // a path can reach anywhere in the frame
}

Image VectorBlurNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const double shutter = shutterOf(*this);
    const vectors::Field fwd(*inputs[1], true), bwd(*inputs[1], false);
    const int n = src.numChannels();
    Image out(region, src.channels());
    std::vector<float> acc(n), sum(n);
    for (int y = region.y0; y < region.y1; ++y) {
        if (ctx.cancelled()) throw Cancelled();
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            const double cx = x + 0.5, cy = y + 0.5;
            // Half the shutter each way: the point here moves to here +
            // t * forward after the frame, and was at here + t * backward
            // before it (t from 0 to shutter / 2). The pixel sees what
            // passes through it, so it looks the other way along each.
            double ends[2][2] = {{0, 0}, {0, 0}};
            if (fwd.usable())
                ends[0][0] = vectors::sampleEdge(*fwd.image, cx, cy, fwd.u),
                ends[0][1] = vectors::sampleEdge(*fwd.image, cx, cy, fwd.v);
            if (bwd.usable())
                ends[1][0] = vectors::sampleEdge(*bwd.image, cx, cy, bwd.u),
                ends[1][1] = vectors::sampleEdge(*bwd.image, cx, cy, bwd.v);
            std::fill(sum.begin(), sum.end(), 0.0f);
            double total = 0;
            for (const auto& e : ends) {
                const double dx = -e[0] * shutter / 2, dy = -e[1] * shutter / 2;
                // About two samples a pixel along the path.
                const int steps = std::clamp(int(std::ceil(2 * std::hypot(dx, dy))), 1, kMaxSamples);
                for (int i = 0; i < steps; ++i) {
                    const double t = (i + 0.5) / steps;
                    resample::sample(src, cx + dx * t, cy + dy * t, resample::Filter::Bilinear, acc);
                    const double w = 1.0 / steps;  // each half of the shutter counts the same
                    for (int c = 0; c < n; ++c) sum[c] += float(acc[c] * w);
                }
                total += 1;
            }
            for (int c = 0; c < n; ++c) px[c] = float(sum[c] / total);
        }
    }
    return out;
}

}  // namespace puke
