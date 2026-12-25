#pragma once

#include "puke/core/Homography.h"
#include "puke/graph/Node.h"

namespace puke {

// Warps the image in perspective so that four points (`from`) land on four
// others (`to`): a flat image pinned onto a surface the camera sees at an
// angle (a sign, a screen, a poster), or the other way, a surface in the
// shot flattened out.
//
// Corners go round in order: 1 top left, 2 top right, 3 bottom right, 4
// bottom left (of the shape as you'd see it face on).
//
// Parameters:
//   to1 .. to4      (Vec2)            where the corners go, in pixels
//   from1 .. from4  (Vec2)            the corners in the input, in pixels
//   invert          (bool, false)     warp from `to` back to `from` instead
//   filter          (string, "cubic") "nearest", "bilinear" or "cubic"
//
// A corner left unset is the input's display window's corner, so with
// nothing set the image is untouched, and setting only `to` pins the
// whole input frame. puke_gui sets `to` and `from` to the input's corners
// when it creates the node, so they can be dragged in the viewer.
//
// The corners needn't be corners: any four points on a flat surface (such
// as tracking markers) pin it, as long as no three are in a line and the
// `to` points keep the `from` points' arrangement (the same order round,
// no sides crossing). Parts of the image that would go beyond the horizon
// (a very steep angle) are left out.
class CornerPinNode : public Node {
public:
    std::string description() const override {
        return "Warps the image in perspective so its four corners (or any four points) land on four others: "
               "pinning an image onto a sign or screen.";
    }
    using Node::Node;

    const char* typeName() const override { return "CornerPin"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    // Output pixels to input pixels, at `scale`; `frame` is the input's
    // display window, for corners left unset (in pixels at `scale`).
    Homography backward(double scale, const Box& frame) const;

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;

private:
    // Both ways: {forward (input to output), backward}.
    std::pair<Homography, Homography> maps(double scale, const Box& frame) const;
};

}  // namespace puke
