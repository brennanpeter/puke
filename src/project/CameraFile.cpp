#include "puke/project/CameraFile.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <sstream>
#include <vector>

#include <nlohmann/json.hpp>

namespace puke {

namespace {

using json = nlohmann::json;

double finite(const json& v, const std::string& what) {
    if (!v.is_number()) throw Error("camera file: " + what + " must be a number");
    const double d = v.get<double>();
    if (!std::isfinite(d)) throw Error("camera file: " + what + " must be a number");
    return d;
}

}  // namespace

CameraFile parseCameraFile(const std::string& text) {
    json doc;
    try {
        doc = json::parse(text);
    } catch (const json::exception&) {
        throw Error("camera file: not JSON (export it with puke's Blender script, tools/blender)");
    }
    if (!doc.is_object() || !doc.contains("puke_camera"))
        throw Error("camera file: not a puke camera (export it with puke's Blender script, tools/blender)");
    if (!doc["puke_camera"].is_number_integer() || doc["puke_camera"].get<int>() != 1)
        throw Error("camera file: made by a newer puke script than this puke reads");
    CameraFile out;
    if (doc.contains("name") && doc["name"].is_string()) out.name = doc["name"].get<std::string>();
    if (doc.contains("resolution")) {
        const json& r = doc["resolution"];
        if (!r.is_array() || r.size() != 2) throw Error("camera file: resolution must be [width, height]");
        out.width = static_cast<int>(finite(r[0], "resolution"));
        out.height = static_cast<int>(finite(r[1], "resolution"));
    }
    const json& frames = doc.value("frames", json());
    if (!frames.is_array() || frames.empty()) throw Error("camera file: no frames");

    // Each parameter's value on each frame.
    const std::vector<std::string> names{"translate_x", "translate_y", "translate_z", "rotate_x",
                                         "rotate_y",    "rotate_z",    "focal_length", "sensor_width"};
    std::vector<std::vector<std::pair<double, double>>> values(names.size());
    std::vector<double> seen;
    for (const json& f : frames) {
        if (!f.is_object() || !f.contains("frame")) throw Error("camera file: each frame needs a frame number");
        const double frame = finite(f["frame"], "frame");
        for (double s : seen)
            if (s == frame) throw Error("camera file: frame " + std::to_string(int(frame)) + " is there twice");
        seen.push_back(frame);
        auto three = [&](const char* key) {
            const json& v = f.value(key, json());
            if (!v.is_array() || v.size() != 3) throw Error(std::string("camera file: ") + key + " must be [x, y, z]");
            return std::array<double, 3>{finite(v[0], key), finite(v[1], key), finite(v[2], key)};
        };
        const auto t = three("translate"), r = three("rotate");
        const double focal = finite(f.value("focal_length", json()), "focal_length");
        const double sensor = finite(f.value("sensor_width", json()), "sensor_width");
        if (focal <= 0 || sensor <= 0) throw Error("camera file: focal_length and sensor_width must be more than 0");
        const double v[] = {t[0], t[1], t[2], r[0], r[1], r[2], focal, sensor};
        for (std::size_t i = 0; i < names.size(); ++i) values[i].emplace_back(frame, v[i]);
    }
    out.firstFrame = *std::min_element(seen.begin(), seen.end());
    out.lastFrame = *std::max_element(seen.begin(), seen.end());

    // What holds still is a plain value; the rest is keyed.
    for (std::size_t i = 0; i < names.size(); ++i) {
        const auto& keys = values[i];
        bool still = true;
        for (const auto& [frame, v] : keys) still = still && v == keys.front().second;
        if (still) {
            out.values[names[i]] = keys.front().second;
            continue;
        }
        Curve c;
        for (const auto& [frame, v] : keys) c.setKey(frame, v);
        out.curves[names[i]] = std::move(c);
    }
    return out;
}

CameraFile readCameraFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw Error("can't open the camera file " + path.string());
    std::ostringstream text;
    text << in.rdbuf();
    try {
        return parseCameraFile(text.str());
    } catch (const Error& e) {
        throw Error(path.filename().string() + ": " + std::string(e.what()).substr(std::string("camera file: ").size()));
    }
}

}  // namespace puke
