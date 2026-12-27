#pragma once

#include <filesystem>
#include <string>

#include "puke/graph/Curve.h"
#include "puke/graph/Param.h"

namespace puke {

// A camera exported from Blender by puke's script
// (tools/blender/puke_export_camera.py): a JSON file with the camera's
// position, rotation and lens on every frame.
//
//   {"puke_camera": 1, "name": "Camera", "resolution": [1920, 1080],
//    "frames": [{"frame": 1, "translate": [x, y, z], "rotate": [x, y, z],
//                "focal_length": 35, "sensor_width": 36}, ...]}
//
// Rotations are degrees, Blender's XYZ Euler; the sensor width is across
// the frame's width (the script works it out from Blender's sensor fit).
struct CameraFile {
    std::string name;       // the camera's name in Blender
    int width = 0, height = 0;  // the render resolution it was exported at
    ParamMap values;        // Camera parameters that hold still
    CurveMap curves;        // and those that move, keyed on every frame
    double firstFrame = 0, lastFrame = 0;
};

// Throws Error with a plain message if the file can't be read or isn't one.
CameraFile readCameraFile(const std::filesystem::path& path);
CameraFile parseCameraFile(const std::string& text);

}  // namespace puke
