#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Moves pixels by a map: each output pixel takes the source image from
// where the map says. The map's two channels (u and v, normally red and
// green) are positions in the source, 0 to 1 across its frame, so the same
// map works at any resolution and proxy scale. This is how lens distortion
// from other programs (Blender's movie clip distortion, 3DEqualizer, Nuke)
// is used here as it is: they bake their lens model into such a map (an
// "ST map"), and STMap applies it.
//
// v goes up, as in Blender and Nuke (0 at the bottom of the frame, 1 at the
// top), so their maps work unchanged. A map that changes nothing has, at
// pixel (x, y) of a w by h frame, u = (x + 0.5) / w, v = 1 - (y + 0.5) / h.
//
// Inputs:
//   0  src    the image to move
//   1  stmap  the map; the output has its frame and size
//
// Parameters:
//   u, v    (choice, "R", "G")   the map's channels holding u and v
//   filter  (choice, "cubic")    "nearest", "bilinear" or "cubic"
//
// Where the map points outside the source's pixels, the output is empty.
class STMapNode : public Node {
public:
    std::string description() const override {
        return "Moves the source image's pixels by an ST map (u and v positions in the source, 0 to 1), as baked "
               "by Blender, 3DEqualizer or Nuke for lens distortion.";
    }
    using Node::Node;

    const char* typeName() const override { return "STMap"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    std::string inputLabel(int index) const override { return index == 0 ? "src" : "stmap"; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
