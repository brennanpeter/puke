#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Motion blur from motion vectors: each pixel becomes the average of the
// image along the path its point travels while the shutter is open, as a
// camera would have blurred it. For CG or comp elements that need to
// match the plate's blur, footage sped up by a Retime (which should blur
// more than it was shot with), or any image that should look like it was
// moving.
//
// Inputs: 0 "src" (the image to blur), 1 "vectors" (motion vectors of
// what's moving: a MotionVectors node, usually on the plate the src is
// laid over or made from).
//
// The shutter is centred on the frame, as in Blender: half of it before
// (along the backward vectors) and half after (the forward ones). Each
// pixel takes the average along its own vectors, so a moving thing blurs
// within itself and into what its vectors spread over; where the vectors
// are 0 (a still background), nothing smears onto it.
//
// Parameters:
//   shutter  (double, 0.5)  how long the shutter is open, in frames: 0.5
//                           is a 180° shutter, 1 is 360°, 0 is no blur
//
// The output has the src's channels, all blurred, over the src's data
// window and the vectors' frame. It reads the whole frame of the src.
class VectorBlurNode : public Node {
public:
    std::string description() const override {
        return "Adds motion blur along motion vectors (from MotionVectors), for a given shutter.";
    }
    using Node::Node;

    const char* typeName() const override { return "VectorBlur"; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    bool inputOptional(int index) const override { return index == 1; }  // so it can say what to connect
    std::string inputLabel(int index) const override { return index == 0 ? "src" : "vectors"; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
