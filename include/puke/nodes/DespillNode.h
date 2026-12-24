#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Removes a green or blue screen's color spilled onto the foreground: the
// screen's channel is limited to the average, or the max, of the other two.
//
// Parameters:
//   screen  ("green")     "green" or "blue"
//   limit   ("average")   "average" removes more (greens go grey); "max"
//                         removes less, keeping cyans and yellows
//   mix     (1)           blend between input (0) and result (1)
//   output  ("despilled") "despilled", or "spill": the amount taken out of
//                         the screen's channel, in R, G, B and A, to use as
//                         a matte (for putting light back, say)
//
// Other channels pass through. Limiting is linear in brightness, so
// despilling a premultiplied image is the same as premultiplying a
// despilled one: it can go before or after a Keyer.
class DespillNode : public Node {
public:
    std::string description() const override {
        return "Removes green or blue screen spill: limits the screen's channel to the average or max of the other two.";
    }
    using Node::Node;

    const char* typeName() const override { return "Despill"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
