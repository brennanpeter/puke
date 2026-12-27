#pragma once

#include <array>
#include <optional>

#include "puke/graph/Node.h"

namespace puke {

// 3D, as Blender has it: Z up, distances in metres (or whatever the scene
// uses), rotations in degrees, applied X then Y then Z (Blender's default
// XYZ Euler), so values copy across from Blender's sidebar unchanged.
using Vec3 = std::array<double, 3>;

// A camera: where it is, which way it looks, and its lens. It makes no
// image (its output is empty); nodes that render 3D (Card) take it as an
// input and see through it. Usually its values come from Blender, by
// importing a camera exported with puke's script (tools/blender), which
// keys every frame.
//
// Like Blender's camera, it looks down its own -Z axis with +Y up, so with
// no rotation it looks straight down.
//
// Parameters:
//   translate_x, _y, _z  (number, 0)   position (Blender's Location)
//   rotate_x, _y, _z     (number, 0)   rotation in degrees (Blender's Rotation)
//   focal_length         (number, 50)  in millimetres
//   sensor_width         (number, 36)  in millimetres: the sensor's width
//                                      across the frame's width
//
// It sees the project's format: the focal length and sensor width give its
// field of view across the frame's width.
class CameraNode : public Node {
public:
    std::string description() const override {
        return "A 3D camera (position, rotation, lens), usually imported from Blender; plug it into a Card to see "
               "through it.";
    }
    using Node::Node;

    const char* typeName() const override { return "Camera"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// A camera's values at one frame, and the maths of seeing through it.
struct Camera {
    Vec3 translate{0, 0, 0};
    Vec3 rotate{0, 0, 0};  // degrees
    double focalLength = 50, sensorWidth = 36;

    // From a Camera node's parameters (as Node::inputParams() gives them).
    static Camera from(const std::string& nodeName, const ParamMap& params);

    // Where world point `p` lands in `frame` (pixels, y down); nullopt if
    // it's behind the camera (or level with it).
    std::optional<std::array<double, 2>> project(const Vec3& p, const Box& frame) const;
    // The ray through pixel position (x, y) of `frame`: from the camera's
    // position, in the world direction returned.
    Vec3 ray(double x, double y, const Box& frame) const;
};

// Blender's XYZ Euler rotation (degrees) as a matrix, row-major: R = Rz Ry Rx.
std::array<double, 9> rotationMatrix(const Vec3& degrees);

// An image on a flat card in 3D, seen through a camera: for set
// extensions, sky replacement and signs on walls that the camera moves
// past. Merge the result over the plate.
//
// With no rotation the card lies flat like Blender's plane (facing +Z, the
// image's top towards +Y), centred on its position. It's `width` wide and
// as tall as the image's shape makes it. Outside the card (and where it's
// behind the camera), the output is empty.
//
// Inputs: 0 "img" (the image on the card), 1 "camera" (a Camera node).
//
// Parameters:
//   translate_x, _y, _z  (number, 0)  the card's centre
//   rotate_x, _y, _z     (number, 0)  rotation in degrees, as Blender's
//   width                (number, 2)  its width (2: Blender's plane)
//   filter               (choice, "cubic")
//
// The output has the project's format.
class CardNode : public Node {
public:
    std::string description() const override {
        return "Puts an image on a flat card in 3D and renders it through a Camera (signs, set extensions, skies); "
               "merge it over the plate.";
    }
    using Node::Node;

    const char* typeName() const override { return "Card"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    std::string inputLabel(int index) const override { return index == 0 ? "img" : "camera"; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
