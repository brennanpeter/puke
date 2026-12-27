#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Moves an image with the motion in a shot, as worked out by
// MotionVectors: paint, a texture or a fix made on one frame (the
// reference frame) follows what it's on to every other frame, however it
// bends (skin, cloth, flags), like Nuke's SmartVector.
//
// Inputs: 0 "src" (the image as it should look on the reference frame;
// read on that frame only), 1 "vectors" (motion vectors: a MotionVectors
// node on the plate).
//
// For a later frame, each pixel follows the backward vectors back to the
// reference frame, frame by frame; for an earlier one, the forward
// vectors. It shows the src where that leads. Small errors add up with
// distance from the reference frame (drift), and things that are hidden
// on the way (behind a hand, say) aren't known about: pick a reference
// frame near the middle of the shot, and fix drift with a second warp
// from another frame.
//
// Parameters:
//   reference_frame  (int, 1)          the frame the src is made for
//   filter           (choice, "cubic") "nearest", "bilinear" or "cubic"
//
// The output has the vectors' frame; outside it, and where a pixel's path
// leaves the frame, there's nothing. Whole frames between the reference
// frame and this one (at most 1000) are read.
class VectorWarpNode : public Node {
public:
    std::string description() const override {
        return "Moves an image made on one frame with the shot's motion vectors (from MotionVectors), so paint "
               "or a texture follows skin or cloth.";
    }
    using Node::Node;

    const char* typeName() const override { return "VectorWarp"; }
    bool dependsOnFrame() const override { return true; }  // how far it follows depends on the frame
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    std::string inputLabel(int index) const override { return index == 0 ? "src" : "vectors"; }
    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
