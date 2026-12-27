#include "puke/nodes/CameraNodes.h"

#include <cmath>
#include <numbers>
#include <string>

#include "Resample.h"
#include "Specs.h"

namespace puke {

namespace {

double number(const ParamMap& params, const std::string& key, double fallback) {
    auto it = params.find(key);
    if (it == params.end()) return fallback;
    if (const double* d = std::get_if<double>(&it->second)) return *d;
    if (const int* i = std::get_if<int>(&it->second)) return *i;
    return fallback;
}

Vec3 add(const Vec3& a, const Vec3& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
Vec3 sub(const Vec3& a, const Vec3& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
Vec3 mul(const Vec3& a, double s) { return {a[0] * s, a[1] * s, a[2] * s}; }
double dot(const Vec3& a, const Vec3& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// Column `c` of a row-major 3x3 matrix.
Vec3 column(const std::array<double, 9>& m, int c) { return {m[c], m[3 + c], m[6 + c]}; }

std::vector<ParamSpec> placement(const char* what) {
    using namespace specs;
    const std::string w = what;
    return {
        make("translate_x", Kind::Double, 0.0, w + " position along X (Blender's Location)", -10, 10),
        make("translate_y", Kind::Double, 0.0, w + " position along Y", -10, 10),
        make("translate_z", Kind::Double, 0.0, w + " position along Z (up)", -10, 10),
        make("rotate_x", Kind::Double, 0.0, w + " rotation about X, in degrees (Blender's Rotation, XYZ order)", -180,
             180),
        make("rotate_y", Kind::Double, 0.0, w + " rotation about Y, in degrees", -180, 180),
        make("rotate_z", Kind::Double, 0.0, w + " rotation about Z, in degrees", -180, 180),
    };
}

Vec3 vec(const ParamMap& params, const char* prefix) {
    const std::string p = prefix;
    return {number(params, p + "_x", 0), number(params, p + "_y", 0), number(params, p + "_z", 0)};
}

}  // namespace

std::array<double, 9> rotationMatrix(const Vec3& degrees) {
    const double k = std::numbers::pi / 180;
    const double cx = std::cos(degrees[0] * k), sx = std::sin(degrees[0] * k);
    const double cy = std::cos(degrees[1] * k), sy = std::sin(degrees[1] * k);
    const double cz = std::cos(degrees[2] * k), sz = std::sin(degrees[2] * k);
    // Rz * Ry * Rx
    return {cz * cy, cz * sy * sx - sz * cx, cz * sy * cx + sz * sx,  //
            sz * cy, sz * sy * sx + cz * cx, sz * sy * cx - cz * sx,  //
            -sy,     cy * sx,                cy * cx};
}

// --- Camera ---------------------------------------------------------------

Camera Camera::from(const std::string& nodeName, const ParamMap& params) {
    Camera c;
    c.translate = vec(params, "translate");
    c.rotate = vec(params, "rotate");
    c.focalLength = number(params, "focal_length", 50);
    c.sensorWidth = number(params, "sensor_width", 36);
    if (!(c.focalLength > 0)) throw Error(nodeName + ": focal_length must be more than 0");
    if (!(c.sensorWidth > 0)) throw Error(nodeName + ": sensor_width must be more than 0");
    return c;
}

std::optional<std::array<double, 2>> Camera::project(const Vec3& p, const Box& frame) const {
    const auto r = rotationMatrix(rotate);
    const Vec3 d = sub(p, translate);
    // Into the camera's own axes (the rotation's transpose).
    const Vec3 c{dot(column(r, 0), d), dot(column(r, 1), d), dot(column(r, 2), d)};
    if (c[2] > -1e-9) return std::nullopt;
    const double f = focalLength / sensorWidth * frame.width();
    return std::array<double, 2>{frame.x0 + frame.width() / 2.0 + f * c[0] / -c[2],
                                 frame.y0 + frame.height() / 2.0 - f * c[1] / -c[2]};
}

Vec3 Camera::ray(double x, double y, const Box& frame) const {
    const auto r = rotationMatrix(rotate);
    const double f = focalLength / sensorWidth * frame.width();
    const Vec3 local{(x - frame.x0 - frame.width() / 2.0) / f, -(y - frame.y0 - frame.height() / 2.0) / f, -1};
    return add(add(mul(column(r, 0), local[0]), mul(column(r, 1), local[1])), mul(column(r, 2), local[2]));
}

std::vector<ParamSpec> CameraNode::paramSpecs() const {
    using namespace specs;
    auto s = placement("The camera's");
    s.push_back(make("focal_length", Kind::Double, 50.0, "Lens focal length, in millimetres", 1, 300));
    s.push_back(make("sensor_width", Kind::Double, 36.0,
                     "Sensor width across the frame's width, in millimetres (Blender's Sensor size)", 1, 100));
    return s;
}

ImageInfo CameraNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const>) const {
    Camera::from(name(), params());  // checks the values
    return {Box{}, ctx.frameBox(), {"R", "G", "B", "A"}};
}

Image CameraNode::compute(const RenderContext&, const Box& region, std::span<const Image* const>) const {
    return Image(region, {"R", "G", "B", "A"});  // nothing to see
}

// --- Card -----------------------------------------------------------------

namespace {

struct CardSetup {
    Camera camera;
    Vec3 centre, u, v, normal;  // u: across the image, v: up it
    double width = 2, height = 2;
    Box picture;  // the image's display window, which fills the card
    resample::Filter filter;
};

CardSetup cardSetup(const Node& node, const ImageInfo& img) {
    const InputParams cam = node.inputParams(1);
    if (std::string(cam.node->typeName()) != "Camera")
        throw Error(node.name() + ": the camera input must be a Camera node, not a " + cam.node->typeName());
    CardSetup s;
    s.camera = Camera::from(cam.node->name(), *cam.params);
    const ParamMap& own = node.params();
    s.centre = vec(own, "translate");
    const auto r = rotationMatrix(vec(own, "rotate"));
    s.u = column(r, 0), s.v = column(r, 1), s.normal = column(r, 2);
    s.width = node.numberParam("width", 2);
    if (!(s.width > 0)) throw Error(node.name() + ": width must be more than 0");
    s.picture = img.displayWindow;
    if (s.picture.empty()) throw Error(node.name() + ": the image has no size");
    s.height = s.width * s.picture.height() / s.picture.width();
    s.filter = resample::parseFilter(node);
    return s;
}

// Where image position (x, y) is on the card, in the world.
Vec3 onCard(const CardSetup& s, double x, double y) {
    const double a = ((x - s.picture.x0) / s.picture.width() - 0.5) * s.width;
    const double b = (0.5 - (y - s.picture.y0) / s.picture.height()) * s.height;
    return add(s.centre, add(mul(s.u, a), mul(s.v, b)));
}

}  // namespace

std::vector<ParamSpec> CardNode::paramSpecs() const {
    using namespace specs;
    auto s = placement("The card's");
    s.push_back(make("width", Kind::Double, 2.0,
                     "The card's width; its height follows the image's shape (2: as wide as Blender's plane)", 0.01,
                     10));
    s.push_back(choice("filter", {"nearest", "bilinear", "cubic"}, "cubic", "Resampling filter"));
    return s;
}

ImageInfo CardNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    const ImageInfo& img = *inputs[0];
    const CardSetup s = cardSetup(*this, img);
    const Box frame = ctx.frameBox();
    ImageInfo info{Box{}, frame, img.channels};
    if (img.dataWindow.empty()) return info;
    // The box round the card's corners as the camera sees them (straight
    // edges stay straight in a pinhole camera). If some are behind the
    // camera, all of the frame; if all are, none of it.
    const Box& d = img.dataWindow;
    double x0 = HUGE_VAL, y0 = HUGE_VAL, x1 = -HUGE_VAL, y1 = -HUGE_VAL;
    int behind = 0;
    for (auto [x, y] : {std::pair{d.x0, d.y0}, std::pair{d.x1, d.y0}, std::pair{d.x1, d.y1}, std::pair{d.x0, d.y1}}) {
        const auto p = s.camera.project(onCard(s, x, y), frame);
        if (!p) {
            ++behind;
            continue;
        }
        x0 = std::min(x0, (*p)[0]), y0 = std::min(y0, (*p)[1]);
        x1 = std::max(x1, (*p)[0]), y1 = std::max(y1, (*p)[1]);
    }
    if (behind > 0) {
        if (behind < 4) info.dataWindow = frame;
        return info;
    }
    const int pad = resample::radius(s.filter) + 1;
    auto clampInt = [&](double v) { return static_cast<int>(std::clamp(v, -1e8, 1e8)); };
    info.dataWindow = Box{clampInt(std::floor(x0)) - pad, clampInt(std::floor(y0)) - pad,
                          clampInt(std::ceil(x1)) + pad, clampInt(std::ceil(y1)) + pad}
                          .intersect(frame);
    return info;
}

Box CardNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    return index == 0 ? inputInfo(0).dataWindow : outputRegion;
}

Image CardNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const CardSetup s = cardSetup(*this, inputInfo(0));
    const Box frame = ctx.frameBox();
    Image out(region, src.channels());
    const int n = src.numChannels();
    std::vector<float> acc(n);
    const Vec3& eye = s.camera.translate;
    const double reach = dot(sub(s.centre, eye), s.normal);
    for (int y = region.y0; y < region.y1; ++y) {
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            // Where this pixel's ray meets the card's plane, if in front.
            const Vec3 dir = s.camera.ray(x + 0.5, y + 0.5, frame);
            const double along = dot(dir, s.normal);
            if (std::fabs(along) < 1e-12) continue;
            const double t = reach / along;
            if (!(t > 0)) continue;
            const Vec3 hit = sub(add(eye, mul(dir, t)), s.centre);
            const double a = dot(hit, s.u) / s.width + 0.5, b = 0.5 - dot(hit, s.v) / s.height;
            resample::sample(src, s.picture.x0 + a * s.picture.width(), s.picture.y0 + b * s.picture.height(),
                             s.filter, acc);
            std::copy(acc.begin(), acc.end(), px);
        }
    }
    return out;
}

}  // namespace puke
