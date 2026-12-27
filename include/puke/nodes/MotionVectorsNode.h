#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Works out how every pixel moves between frames (optical flow, with
// OpenCV's DIS method) and adds it to the image as four channels, named as
// in Nuke:
//   forward.u, forward.v    where the pixel is on the next frame, from here
//   backward.u, backward.v  where it was on the previous frame, from here
// in pixels, y down (as everywhere in puke): a pixel at (x, y) is at
// (x + forward.u, y + forward.v) on the next frame. At proxy scale, in the
// proxy image's pixels. Where there's no frame before or after (the data
// window there is empty), those vectors are 0.
//
// The flow follows brightness, encoded like a viewer's sRGB so dark areas
// keep their detail. It needs whole frames: each render works out the
// whole frame's flow (inside the display window; vectors are 0 outside).
//
// Parameters:
//   quality  (choice, "medium")  "fast", "medium" or "fine": DIS's fast and
//                                medium presets, and medium at full
//                                resolution (slowest, follows small details
//                                best)
//
// The vectors are for other nodes to use (warping, retiming, motion blur);
// view them with a Shuffle.
class MotionVectorsNode : public Node {
public:
    std::string description() const override {
        return "Works out how every pixel moves to the next and from the previous frame (optical flow), as "
               "forward.u/v and backward.u/v channels in pixels.";
    }
    using Node::Node;

    const char* typeName() const override { return "MotionVectors"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }
    bool supportsTiles() const override { return false; }  // the flow is worked out for the whole frame
    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
