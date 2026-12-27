#include "puke/nodes/LensDistortionNode.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <string>

#include "Resample.h"
#include "Specs.h"

namespace puke {

namespace {

constexpr double kNever = std::numeric_limits<double>::infinity();

}  // namespace

Lens::Lens(Model model, double k1, double k2, double k3, double focalLength, double sensorWidth, Vec2 opticalCenter,
           const Box& frame)
    : model_(model), k1_(k1), k2_(k2), k3_(model == Model::Polynomial ? k3 : 0) {
    focal_ = focalLength * frame.width() / sensorWidth;
    // Blender's optical centre: -1 to 1 from the middle of the frame, y up.
    centre_ = {frame.x0 + frame.width() / 2.0 * (1 + opticalCenter[0]),
               frame.y0 + frame.height() / 2.0 * (1 - opticalCenter[1])};
    // Where it folds back: the first radius where the distorted radius stops
    // growing (or, for divisions, its divisor reaches zero), looked for out to
    // four times the frame's corners.
    const double reach = 4 * std::hypot(frame.width(), frame.height()) / 2 / focal_;
    auto folds = [&](double r) {
        if (model_ == Model::Divisions && 1 + k1_ * r * r + k2_ * r * r * r * r <= 1e-6) return true;
        return slope(r) <= 0;
    };
    fold_ = kNever;
    if (identity()) return;
    const int steps = 4000;
    for (int i = 1; i <= steps; ++i) {
        const double r = reach * i / steps;
        if (!folds(r)) continue;
        double lo = reach * (i - 1) / steps, hi = r;
        for (int j = 0; j < 60; ++j) (folds((lo + hi) / 2) ? hi : lo) = (lo + hi) / 2;
        fold_ = lo;
        break;
    }
}

double Lens::radius(double r) const {
    const double r2 = r * r;
    if (model_ == Model::Polynomial) return r * (1 + r2 * (k1_ + r2 * (k2_ + r2 * k3_)));
    return r / (1 + r2 * (k1_ + r2 * k2_));
}

double Lens::slope(double r) const {
    const double r2 = r * r;
    if (model_ == Model::Polynomial) return 1 + r2 * (3 * k1_ + r2 * (5 * k2_ + r2 * 7 * k3_));
    const double d = 1 + r2 * (k1_ + r2 * k2_);
    return (1 - r2 * (k1_ + r2 * 3 * k2_)) / (d * d);
}

std::optional<Vec2> Lens::distort(Vec2 p) const {
    const double x = (p[0] - centre_[0]) / focal_, y = (p[1] - centre_[1]) / focal_;
    const double r = std::hypot(x, y);
    if (r >= fold_) return std::nullopt;
    const double s = r > 1e-12 ? radius(r) / r : 1;
    return Vec2{centre_[0] + x * s * focal_, centre_[1] + y * s * focal_};
}

std::optional<Vec2> Lens::undistort(Vec2 p) const {
    const double x = (p[0] - centre_[0]) / focal_, y = (p[1] - centre_[1]) / focal_;
    const double rd = std::hypot(x, y);
    if (rd <= 1e-12) return p;
    // The undistorted radius, between lo and hi (the distorted radius only
    // grows up to the fold): Newton's method, halving the bracket when a
    // step would leave it.
    double lo = 0, hi = fold_;
    if (hi == kNever) {
        hi = std::max(rd, 1e-6);
        for (int i = 0; i < 60 && radius(hi) < rd; ++i) hi *= 2;
        if (radius(hi) < rd) return std::nullopt;
    } else if (radius(hi) <= rd) {
        return std::nullopt;  // further out than any of the picture reaches
    }
    double r = std::clamp(rd, lo, hi);
    for (int i = 0; i < 60; ++i) {
        const double f = radius(r) - rd;
        if (std::fabs(f) < 1e-13) break;
        (f > 0 ? hi : lo) = r;
        const double d = slope(r);
        double next = d > 0 ? r - f / d : (lo + hi) / 2;
        if (!(next > lo && next < hi)) next = (lo + hi) / 2;
        if (std::fabs(next - r) < 1e-15) break;
        r = next;
    }
    const double s = r / rd;
    return Vec2{centre_[0] + x * s * focal_, centre_[1] + y * s * focal_};
}

std::optional<Box> Lens::reach(bool distorted) const {
    if (fold_ == kNever) return std::nullopt;
    const double r = (distorted ? radius(fold_) : fold_) * focal_;
    return Box{int(std::floor(centre_[0] - r)), int(std::floor(centre_[1] - r)), int(std::ceil(centre_[0] + r)),
               int(std::ceil(centre_[1] + r))};
}

namespace {

struct Settings {
    bool undistort = true;
    Lens lens;
    resample::Filter filter;
};

Settings settings(const Node& node, const Box& frame) {
    auto text = [&](const std::string& key, const std::string& fallback) { return node.param<std::string>(key, fallback); };
    const std::string mode = text("mode", "undistort"), model = text("model", "polynomial");
    if (mode != "undistort" && mode != "distort")
        throw Error(node.name() + ": mode must be undistort or distort, not '" + mode + "'");
    if (model != "polynomial" && model != "divisions")
        throw Error(node.name() + ": model must be polynomial or divisions, not '" + model + "'");
    const double focal = node.numberParam("focal_length", 35), sensor = node.numberParam("sensor_width", 36);
    if (focal <= 0) throw Error(node.name() + ": focal_length must be more than 0");
    if (sensor <= 0) throw Error(node.name() + ": sensor_width must be more than 0");
    return {mode == "undistort",
            Lens(model == "polynomial" ? Lens::Model::Polynomial : Lens::Model::Divisions, node.numberParam("k1", 0),
                 node.numberParam("k2", 0), node.numberParam("k3", 0), focal, sensor,
                 node.vec2Param("optical_center", {0, 0}), frame),
            resample::parseFilter(node)};
}

// The smallest box holding where `map` takes the edges of `box` (its
// pixels' outer corners, a few pixels apart), and whether every point had
// somewhere to go.
std::pair<Box, bool> mapEdges(const Box& box, const std::function<std::optional<Vec2>(Vec2)>& map) {
    double x0 = HUGE_VAL, y0 = HUGE_VAL, x1 = -HUGE_VAL, y1 = -HUGE_VAL;
    bool all = true;
    auto add = [&](double x, double y) {
        const auto p = map({x, y});
        if (!p) {
            all = false;
            return;
        }
        x0 = std::min(x0, (*p)[0]), y0 = std::min(y0, (*p)[1]);
        x1 = std::max(x1, (*p)[0]), y1 = std::max(y1, (*p)[1]);
    };
    const int nx = std::clamp(box.width() / 4, 1, 1000), ny = std::clamp(box.height() / 4, 1, 1000);
    for (int i = 0; i <= nx; ++i) {
        const double x = box.x0 + double(box.width()) * i / nx;
        add(x, box.y0);
        add(x, box.y1);
    }
    for (int j = 0; j <= ny; ++j) {
        const double y = box.y0 + double(box.height()) * j / ny;
        add(box.x0, y);
        add(box.x1, y);
    }
    if (x0 > x1) return {Box{}, all};
    constexpr double kLimit = 1 << 28;
    auto toInt = [&](double v) { return static_cast<int>(std::clamp(v, -kLimit, kLimit)); };
    return {Box{toInt(std::floor(x0)), toInt(std::floor(y0)), toInt(std::ceil(x1)), toInt(std::ceil(y1))}, all};
}

// How far beyond the frame the picture is kept (strong distortion can
// throw parts of it a long way out).
Box farLimit(const Box& frame) { return frame.padded(std::max(frame.width(), frame.height())); }

}  // namespace

std::vector<ParamSpec> LensDistortionNode::paramSpecs() const {
    using namespace specs;
    return {
        choice("mode", {"undistort", "distort"}, "undistort",
               "undistort: straighten the lens's bent lines; distort: bend straight ones as the lens does"),
        choice("model", {"polynomial", "divisions"}, "polynomial", "Blender's distortion model"),
        make("k1", Kind::Double, 0.0, "First coefficient (polynomial: negative is barrel, positive pincushion)", -1, 1),
        make("k2", Kind::Double, 0.0, "Second coefficient", -1, 1),
        make("k3", Kind::Double, 0.0, "Third coefficient (polynomial only)", -1, 1),
        make("focal_length", Kind::Double, 35.0, "Lens focal length, in millimetres (as in Blender)", 1, 300),
        make("sensor_width", Kind::Double, 36.0, "Camera sensor width, in millimetres (as in Blender)", 1, 100),
        make("optical_center", Kind::Vec2, Vec2{0, 0},
             "Where the lens's axis is, as Blender gives it: -1 to 1 across the frame, 0 the middle, y up", -1, 1),
        choice("filter", {"nearest", "bilinear", "cubic"}, "cubic", "Resampling filter"),
    };
}

ImageInfo LensDistortionNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    const Settings s = settings(*this, info.displayWindow);
    if (s.lens.identity() || info.dataWindow.empty()) return info;
    // Where the input's picture ends up.
    const auto [bounds, all] = mapEdges(info.dataWindow.padded(resample::radius(s.filter)), [&](Vec2 p) {
        return s.undistort ? s.lens.undistort(p) : s.lens.distort(p);
    });
    // Part of it folded away: the rest reaches out as far as the fold.
    const Box reach = all ? bounds : bounds.unite(s.lens.reach(!s.undistort).value_or(farLimit(info.displayWindow)));
    info.dataWindow = reach.intersect(farLimit(info.displayWindow));
    return info;
}

Box LensDistortionNode::inputRegion(const RenderContext&, int, const Box& outputRegion) const {
    const ImageInfo& in = inputInfo(0);
    const Settings s = settings(*this, in.displayWindow);
    if (s.lens.identity()) return outputRegion;
    const auto [bounds, all] = mapEdges(outputRegion, [&](Vec2 p) {
        return s.undistort ? s.lens.distort(p) : s.lens.undistort(p);
    });
    if (!all) return in.dataWindow;
    // +1 guards against rounding, and +1 against the edges bowing between the points mapped.
    return bounds.padded(resample::radius(s.filter) + 2).intersect(in.dataWindow);
}

Image LensDistortionNode::compute(const RenderContext&, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Settings s = settings(*this, inputInfo(0).displayWindow);
    if (s.lens.identity()) return cropped(src, region);
    Image out(region, src.channels());
    const int n = src.numChannels();
    std::vector<float> acc(n);
    for (int y = region.y0; y < region.y1; ++y) {
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            // Each output pixel shows the input where the lens takes it back to.
            const Vec2 p{x + 0.5, y + 0.5};
            const auto from = s.undistort ? s.lens.distort(p) : s.lens.undistort(p);
            if (!from) continue;
            resample::sample(src, (*from)[0], (*from)[1], s.filter, acc);
            std::copy(acc.begin(), acc.end(), px);
        }
    }
    return out;
}

}  // namespace puke
