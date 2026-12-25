#include "puke/nodes/CornerPinNode.h"

#include <string>

#include "Resample.h"
#include "Specs.h"

namespace puke {

namespace {

// A box's corners, in corner-pin order: top left, top right, bottom right, bottom left.
Homography::Quad corners(const Box& b) {
    return {{{double(b.x0), double(b.y0)}, {double(b.x1), double(b.y0)}, {double(b.x1), double(b.y1)},
             {double(b.x0), double(b.y1)}}};
}

// How far beyond the frame an unbounded result (part of it past the horizon) is kept.
Box farLimit(const Box& frame) {
    return frame.padded(std::max(frame.width(), frame.height()) * 2);
}

}  // namespace

std::vector<ParamSpec> CornerPinNode::paramSpecs() const {
    using namespace specs;
    std::vector<ParamSpec> out;
    static const char* where[4] = {"top left", "top right", "bottom right", "bottom left"};
    for (const char* kind : {"to", "from"})
        for (int i = 0; i < 4; ++i)
            out.push_back(optional(make(std::string(kind) + std::to_string(i + 1), Kind::Vec2, Vec2{0, 0},
                                        std::string(kind == std::string("to") ? "Where corner " : "Corner ") +
                                            std::to_string(i + 1) + " (" + where[i] + ")" +
                                            (kind == std::string("to") ? " goes" : " in the input") +
                                            ", in pixels; unset: the input's corner",
                                        0, 2000)));
    out.push_back(choice("filter", {"nearest", "bilinear", "cubic"}, "cubic", "Resampling filter"));
    out.push_back(make("invert", Kind::Bool, false, "Warp from the to corners back to the from corners"));
    return out;
}

std::pair<Homography, Homography> CornerPinNode::maps(double scale, const Box& frame) const {
    Homography::Quad from = corners(frame), to = from;
    for (int i = 0; i < 4; ++i) {
        const std::string n = std::to_string(i + 1);
        for (auto [key, quad] : {std::pair{"from", &from}, std::pair{"to", &to}})
            if (hasParam(key + n)) {
                const Vec2 p = vec2Param(key + n, {0, 0});
                (*quad)[i] = {p[0] * scale, p[1] * scale};
            }
    }
    if (param<bool>("invert", false)) std::swap(from, to);
    const auto forward = Homography::fromQuads(from, to), back = Homography::fromQuads(to, from);
    if (!forward || !back)
        throw Error(name() + ": the corners can't be pinned: no three may be in a line, and the to corners must "
                             "go round in the same order as the from corners, with no sides crossing");
    return {*forward, *back};
}

Homography CornerPinNode::backward(double scale, const Box& frame) const { return maps(scale, frame).second; }

ImageInfo CornerPinNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    const auto [forward, back] = maps(ctx.scale, info.displayWindow);
    if (forward.isIdentity() || info.dataWindow.empty()) return info;
    // The filter spreads each input pixel a little, so grow before mapping.
    const auto r = resample::radius(resample::parseFilter(*this));
    const auto bounds = forward.mapBounds(info.dataWindow.padded(r));
    info.dataWindow = bounds ? bounds->intersect(farLimit(info.displayWindow)) : farLimit(info.displayWindow);
    return info;
}

Box CornerPinNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    const ImageInfo& in = inputInfo(0);
    const Homography back = backward(ctx.scale, in.displayWindow);
    if (back.isIdentity()) return outputRegion;
    const auto bounds = back.mapBounds(outputRegion);
    const Box all = in.dataWindow;
    // +1 guards against rounding at the edges.
    return bounds ? bounds->padded(resample::radius(resample::parseFilter(*this)) + 1).intersect(all) : all;
}

Image CornerPinNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    return resample::apply(*inputs[0], region, backward(ctx.scale, inputInfo(0).displayWindow),
                           resample::parseFilter(*this));
}

}  // namespace puke
