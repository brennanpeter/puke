#pragma once

#include <array>

#include "puke/graph/Node.h"

namespace puke {

// Adds film or digital grain: noise of a size and strength per channel,
// stronger or weaker with brightness, new on every frame.
//
// Parameters:
//   size       (Color, kSize)       grain width in pixels, per channel (R, G, B;
//                                   alpha unused): white noise blurred by a
//                                   gaussian of standard deviation size / 2.
//                                   0 is per-pixel noise
//   intensity  (Color, kIntensity)  the grain's standard deviation where the
//                                   image is mid-gray (0.18), per channel
//   response   (0.5)                how the grain scales with brightness:
//                                   intensity * (value / 0.18) ^ response.
//                                   0: the same everywhere; 0.5: like a
//                                   digital sensor's noise; about 1: like film
//   seed       (0)                  another seed gives different grain
//
// The grain is the same however the image is tiled: each pixel's noise
// comes from a hash of its position, the frame (rounded) and the seed.
// With an alpha channel the image is taken as premultiplied: the grain's
// strength follows the unpremultiplied color, and is scaled by alpha, so a
// CG element can be grained before it's merged.
class AddGrainNode : public Node {
public:
    static constexpr Color kSize{1.0, 1.0, 1.0, 0.0};
    static constexpr Color kIntensity{0.01, 0.01, 0.01, 0.0};

    std::string description() const override {
        return "Adds film or digital grain: a size and strength per channel, scaling with brightness by a response.";
    }
    using Node::Node;

    const char* typeName() const override { return "AddGrain"; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// What grain a flat patch of an image has, per channel (R, G, B), in
// AddGrain's terms. Measured on what's left after taking away the local
// average (a 17-pixel box), so a gentle gradient doesn't count as grain;
// the patch should have no detail of its own.
struct GrainMeasure {
    struct Channel {
        double mean = 0;   // the patch's average value
        double noise = 0;  // the grain's standard deviation
        double size = 0;   // grain width in pixels, as AddGrain's size
    };
    std::array<Channel, 3> channels{};  // R, G, B; zero for a channel the image lacks
    long long pixels = 0;               // how many pixels were measured
};

// Measures `region` of `image` (which must cover it). Throws Error if the
// region is smaller than 24 pixels either way.
GrainMeasure measureGrain(const Image& image, const Box& region);

}  // namespace puke
