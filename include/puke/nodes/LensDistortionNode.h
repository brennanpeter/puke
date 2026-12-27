#pragma once

#include <optional>

#include "puke/graph/Node.h"

namespace puke {

// Removes a lens's distortion from an image, or puts it back: the bending
// of straight lines (barrel or pincushion) that real lenses add and CG
// doesn't have. The usual way round: undistort the plate, comp (track,
// add CG, paint) on the straight version, then distort the result back so
// it matches the original shot.
//
// The lens is described by Blender's camera solve models, with Blender's
// numbers, so the values from Blender's movie clip editor (Track > Camera
// and Lens) are typed in as they are:
//   polynomial  distorted = undistorted * (1 + k1 r^2 + k2 r^4 + k3 r^6)
//   divisions   distorted = undistorted / (1 + k1 r^2 + k2 r^4)
// where positions are measured from the optical centre in units of the
// focal length (focal_length / sensor_width of the frame's width), and r is
// their distance from it. With polynomial, negative k1 is barrel distortion
// (lines bow outwards), positive k1 pincushion.
//
// Parameters:
//   mode            (choice, "undistort")  "undistort" or "distort"
//   model           (choice, "polynomial") "polynomial" or "divisions"
//   k1, k2, k3      (number, 0)            the model's coefficients (k3:
//                                          polynomial only)
//   focal_length    (number, 24)           in millimetres (defaults:
//   sensor_width    (number, 35)           in millimetres  Blender's)
//   optical_center  (vec2, 0 0)            where the lens's axis is, as
//                                          Blender gives it: -1 to 1 across
//                                          the frame, 0 the middle, y up
//   filter          (choice, "cubic")      "nearest", "bilinear" or "cubic"
//
// The output keeps the input's frame, and its data window grows or shrinks
// to hold all of the picture (undistorting barrel distortion spreads the
// corners outside the frame: overscan), so distorting it back loses
// nothing. Where a lens folds back on itself (strong distortion, far from
// the middle), there's no picture.
class LensDistortionNode : public Node {
public:
    std::string description() const override {
        return "Removes or adds lens distortion (barrel or pincushion), with Blender's polynomial or divisions "
               "model and its camera solve's numbers.";
    }
    using Node::Node;

    const char* typeName() const override { return "LensDistortion"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// The lens, in pixels of a frame: where an undistorted position is seen
// through it, and the other way. Exposed for tests.
class Lens {
public:
    enum class Model { Polynomial, Divisions };
    // `frame`: the display window the focal length and optical centre are relative to.
    Lens(Model model, double k1, double k2, double k3, double focalLength, double sensorWidth, Vec2 opticalCenter,
         const Box& frame);

    bool identity() const { return k1_ == 0 && k2_ == 0 && k3_ == 0; }
    // nullopt where the lens has folded back on itself (no picture there).
    std::optional<Vec2> distort(Vec2 undistorted) const;
    std::optional<Vec2> undistort(Vec2 distorted) const;
    // The box holding all there is of the picture, on the distorted side or
    // the undistorted one, if the lens folds back (empty otherwise: no limit).
    std::optional<Box> reach(bool distorted) const;

private:
    double radius(double r) const;  // undistorted to distorted, in focal lengths
    double slope(double r) const;   // its derivative

    Model model_;
    double k1_, k2_, k3_;
    double focal_;  // in pixels
    Vec2 centre_;   // in pixels (y down)
    double fold_;   // the undistorted radius where it folds back (infinite if never)
};

}  // namespace puke
