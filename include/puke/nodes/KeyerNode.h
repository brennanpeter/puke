#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Pulls a matte from a green or blue screen by color difference, like
// Nuke's IBK or Keylight.
//
// The screen's channel is screen_color's largest (green for a green
// screen); the other two are "the others". For each pixel,
//
//   difference = screen channel - others   (others: their weighted
//                                           average, or their max)
//   screen     = gain * difference / the same difference for screen_color
//   alpha      = 1 - screen, then clipped: clip_black and below -> 0,
//                clip_white and above -> 1, linear between
//
// so the screen itself keys to 0 and anything no greener than its other
// channels stays opaque. softness then blurs the matte.
//
// Parameters:
//   screen_color (color, 0 1 0)  the screen, picked from the plate
//   others       ("average")     "average" (weighted by balance) or "max":
//                                max keeps yellows and cyans solid, average
//                                keeps more edge detail
//   balance      (0.5)           for "average": the weight of the first
//                                other channel (red, unless it's a red
//                                screen); the second gets the rest
//   gain         (1)             more pulls more of the screen out
//   clip_black   (0)
//   clip_white   (1)
//   softness     (0)             gaussian blur of the matte, in pixels
//   output       ("premultiplied")  "premultiplied", "unpremultiplied"
//                                (the input's color with the matte as
//                                alpha), or "matte" (the matte in every
//                                channel, to look at)
//
// The output has the input's channels plus A (replacing any alpha it had).
// The data window is the input's; outside it alpha is 0. Colors are left
// as they are: Despill removes the screen's color from edges.
class KeyerNode : public Node {
public:
    std::string description() const override {
        return "Pulls a matte from a green or blue screen by color difference (IBK/Keylight style): screen color, "
               "gain, balance, clip black/white and softness.";
    }
    using Node::Node;

    const char* typeName() const override { return "Keyer"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;

private:
    std::vector<float> softnessKernel(double scale) const;
};

}  // namespace puke
