#pragma once

#include <array>
#include <optional>
#include <string>

#include "puke/graph/Node.h"

namespace puke {

// Merges bracketed exposures of the same view into one high dynamic range
// image: each pixel from the longest exposures that aren't clipped there.
// For HDRIs (a 360 camera's brackets, to light CG with), and any shot taken
// at several exposures.
//
// Inputs: 0 to 7, the exposures, in any order. They should be linear (a
// Read of camera raw files, DNG, is; JPEGs are only roughly, after Read's
// sRGB decoding) and line up (a tripod).
//
// How bright each exposure is relative to the others comes from the
// images, not from metadata: on pixels well exposed in both, the median
// ratio between each and the next brighter one. That also takes out what
// the camera changed between shots that it shouldn't have (white balance,
// lights flickering faster than a short exposure). The result is as bright
// as the middle exposure.
//
// Parameters:
//   clip  (double, 0.9)  values at or above this, in any channel, are
//                        taken to be clipped (1 is a raw file's white)
//
// It reads every input's whole frame, as the ratios are measured over it.
class HDRMergeNode : public Node {
public:
    std::string description() const override {
        return "Merges bracketed exposures (up to 8, any order, linear) into one high dynamic range image, "
               "measuring how bright each is from the images themselves.";
    }
    using Node::Node;

    static constexpr int kInputs = 8;
    const char* typeName() const override { return "HDRMerge"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return kInputs; }
    bool inputOptional(int index) const override { return index > 0; }
    std::string inputLabel(int index) const override { return std::to_string(index + 1); }
    // Each call measures the exposures over the whole frame: once, not per tile.
    bool supportsTiles() const override { return false; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// A dual fisheye 360 camera's image (both lenses in one frame) as an
// equirectangular (latitude/longitude) panorama, the kind Blender's World
// and other renderers take as an HDRI. The front lens looks at the middle
// of the panorama.
//
// Each lens is modelled as Insta360's cameras calibrate them (a "unified"
// fisheye: xi, focal lengths, centre and five distortion terms), read from
// the camera's own file (.insp or .dng, which store their calibration). The
// lenses side by side (an .insp) or one above the other (an X3's .dng) are
// both understood, by the image's shape.
//
// Input 0 "src": the dual fisheye image (often an HDRMerge of brackets).
//
// Parameters:
//   calibration      (file, "")    the camera's .insp or .dng; empty: a
//                                  typical Insta360 X3's
//   width            (int, 4096)   the panorama's width (height is half)
//   yaw/pitch/roll   (double, 0)   turn the back lens's view by this many
//                                  degrees, to line up the seams
//   blend            (double, 4)   how wide the seams' blend is, in degrees
//   vignetting       (bool, false) brighten the lenses' edges as an X3's
//                                  JPEGs are: for its raw (DNG) files
class Stitch360Node : public Node {
public:
    std::string description() const override {
        return "Stitches a dual fisheye 360 camera image (Insta360, with its own calibration from the .insp or "
               ".dng) into an equirectangular panorama for lighting CG.";
    }
    using Node::Node;

    // One lens: Insta360's unified fisheye model.
    struct Lens {
        double xi = 0, fx = 0, fy = 0, cx = 0, cy = 0;
        std::array<double, 5> distortion{};  // k1, k2, k3, p1, p2
    };
    // Both lenses, in pixels of an image `width` across with the lenses side by side.
    struct Calibration {
        std::array<Lens, 2> lenses;
        double width = 0;
    };
    // The calibration stored in an Insta360 file's bytes; nullopt if there's none.
    static std::optional<Calibration> parseCalibration(std::string_view bytes);
    // An Insta360 X3's, for when there's no file.
    static Calibration typicalX3();

    const char* typeName() const override { return "Stitch360"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }
    std::string inputLabel(int) const override { return "src"; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
    void appendHash(Hasher& h, const RenderContext& ctx) const override;

private:
    Calibration calibration(const RenderContext& ctx) const;
    Box panorama(const RenderContext& ctx) const;  // the output's frame
};

}  // namespace puke
