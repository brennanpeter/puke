#pragma once

#include <vector>

#include "puke/graph/Node.h"

namespace puke {

// Blurs every channel.
//
// Parameters:
//   size    (vec2, 0 0)          how wide the blur is, in pixels, across and
//                                down (one number for both); 0 leaves that
//                                direction alone
//   filter  (choice, "gaussian") "gaussian": the kernel reaches size/2 each
//                                way, 3 standard deviations; "box": an even
//                                average over `size` pixels (partly
//                                weighting the end pixels for fractional
//                                sizes)
//
// Separable (across and down). The data window grows by the reach of the
// kernel; outside it the image is black, so edges darken as in Nuke.
// A box blur is a sliding sum, so it costs about the same at any size.
class BlurNode : public Node {
public:
    std::string description() const override {
        return "Blurs the image (gaussian or box filter), by a size in pixels across and down.";
    }
    using Node::Node;

    const char* typeName() const override { return "Blur"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    // Normalized weights for offsets -r..r along one axis (size 1: no blur).
    std::vector<float> kernel(double size) const;

    // A tile blurs everything its kernel reaches past it on the first pass,
    // so bands of whole rows (blurred down first) waste much less than
    // squares: a few hundred columns of a band, not hundreds of rows.
    bool tilesAreRows() const override { return true; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;

    // How to blur by `size` along one axis: weights for offsets
    // -reach..reach, or (when box > 1) an even average over `box` pixels,
    // the end pixels partly weighted, run as a sliding sum.
    struct Step {
        std::vector<float> taps;
        double box = 0;
        int reach = 0;
    };
    Step step(double size) const;

private:
    Vec2 size(double scale) const;  // checked, in pixels at `scale`
};

}  // namespace puke
