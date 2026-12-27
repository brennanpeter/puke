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
// At a proxy scale the grain is scaled down with the picture.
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

// Takes grain out of an image, one of two ways (`method`):
//
//   spatial   each pixel becomes an average of its neighbours within `size`
//             pixels, weighted by how close they are in color compared to
//             the grain: neighbours that differ by much more than the grain
//             (across an edge, a strand of hair) barely count, so edges stay
//             sharp while the grain is smoothed away
//   temporal  each pixel becomes the median of itself over `frames` frames
//             either side: for locked-off shots, where only grain changes
//             from frame to frame; anything moving smears or ghosts
//   motion    the same, but each frame either side is first lined up with
//             this one by following motion vectors (a MotionVectors of the
//             input in input 2), so moving shots work too. Where a frame
//             can't be lined up (something comes out from behind another,
//             or leaves the frame), the median leans on the others
//
// Parameters:
//   method    ("spatial")         "spatial" or "temporal"
//   noise     (Color, kNoise)     spatial: the grain's strength at mid-gray
//                                 (0.18), per channel R, G, B: AddGrain's
//                                 intensity, as measure_grain suggests it.
//                                 More smooths more; 0 leaves a channel alone
//   response  (0.5)               spatial: how the grain scales with
//                                 brightness, as AddGrain's response
//   size      (3)                 spatial: how far to look, in pixels
//   frames    (2)                 temporal: frames either side
//   mix       (1)                 blend between input (0) and result (1)
//
// Only R, G and B are denoised; other channels pass through.
class DenoiseNode : public Node {
public:
    static constexpr Color kNoise{0.01, 0.01, 0.01, 0.0};

    std::string description() const override {
        return "Takes grain out: spatially (edge-aware, set by the grain's strength) or temporally (a median over "
               "frames: as they are for locked-off shots, or lined up by motion vectors for moving ones).";
    }
    using Node::Node;

    const char* typeName() const override { return "Denoise"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    bool inputOptional(int index) const override { return index == 1; }
    std::string inputLabel(int index) const override { return index == 1 ? "vectors" : ""; }

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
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
