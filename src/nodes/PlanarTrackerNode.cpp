#include "puke/nodes/PlanarTrackerNode.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

#include "Specs.h"
#include "puke/core/Homography.h"
#include "puke/engine/Engine.h"

namespace puke {

namespace {

constexpr float kNone = std::numeric_limits<float>::quiet_NaN();  // no pixel here (outside the frame)

// A brightness image (the average of R, G and B) over `box`, at one level
// of a pyramid: level k's pixel i covers full-size pixels i * 2^k to
// (i + 1) * 2^k, so a full-size position p is at p / 2^k.
struct Gray {
    Box box;
    std::vector<float> v;

    float at(int x, int y) const {
        if (x < box.x0 || y < box.y0 || x >= box.x1 || y >= box.y1) return kNone;
        return v[std::size_t(y - box.y0) * box.width() + (x - box.x0)];
    }
    // Bilinear, at continuous coordinates (pixel i's centre: i + 0.5); NaN
    // if any of the four pixels is missing.
    float sample(double x, double y) const {
        const double sx = x - 0.5, sy = y - 0.5;
        const double fx0 = std::floor(sx), fy0 = std::floor(sy);
        const int x0 = int(fx0), y0 = int(fy0);
        const float fx = float(sx - fx0), fy = float(sy - fy0);
        const float top = at(x0, y0) * (1 - fx) + at(x0 + 1, y0) * fx;
        const float bottom = at(x0, y0 + 1) * (1 - fx) + at(x0 + 1, y0 + 1) * fx;
        return top * (1 - fy) + bottom * fy;
    }
};

// `img`'s brightness, with pixels outside `frame` (the input's display
// window) missing: there's nothing to match there.
Gray brightness(const Image& img, const Box& frame) {
    Gray g{img.region(), std::vector<float>(std::size_t(img.region().width()) * img.region().height(), kNone)};
    const int r = img.channelIndex("R"), gc = img.channelIndex("G"), b = img.channelIndex("B");
    std::vector<int> channels;
    for (int c : {r, gc, b})
        if (c >= 0) channels.push_back(c);
    if (channels.empty() && img.numChannels() > 0) channels.push_back(0);
    const Box inside = g.box.intersect(frame);
    for (int y = inside.y0; y < inside.y1; ++y)
        for (int x = inside.x0; x < inside.x1; ++x) {
            float sum = 0;
            for (int c : channels) sum += img.at(x, y, c);
            g.v[std::size_t(y - g.box.y0) * g.box.width() + (x - g.box.x0)] = channels.empty() ? 0 : sum / channels.size();
        }
    return g;
}

// Leaves out (makes missing) the pixels of `g` where `matte`'s alpha is
// 0.5 or more: something in front of the surface.
void leaveOut(Gray& g, const Image& matte, const std::string& name) {
    const int a = matte.channelIndex("A");
    if (a < 0) throw Error(name + ": its matte has no alpha (A) channel");
    const Box both = g.box.intersect(matte.region());
    for (int y = both.y0; y < both.y1; ++y)
        for (int x = both.x0; x < both.x1; ++x)
            if (matte.at(x, y, a) >= 0.5f) g.v[std::size_t(y - g.box.y0) * g.box.width() + (x - g.box.x0)] = kNone;
}

// Half the size: each pixel the average of the 2x2 below it that are there.
Gray half(const Gray& g) {
    auto down = [](int v) { return int(std::floor(v / 2.0)); };
    auto up = [](int v) { return int(std::ceil(v / 2.0)); };
    Gray h{Box{down(g.box.x0), down(g.box.y0), up(g.box.x1), up(g.box.y1)}, {}};
    h.v.assign(std::size_t(h.box.width()) * h.box.height(), kNone);
    for (int y = h.box.y0; y < h.box.y1; ++y)
        for (int x = h.box.x0; x < h.box.x1; ++x) {
            float sum = 0;
            int n = 0;
            for (int j = 0; j < 2; ++j)
                for (int i = 0; i < 2; ++i) {
                    const float v = g.at(2 * x + i, 2 * y + j);
                    if (!std::isnan(v)) sum += v, ++n;
                }
            if (n) h.v[std::size_t(y - h.box.y0) * h.box.width() + (x - h.box.x0)] = sum / n;
        }
    return h;
}

std::vector<Gray> pyramid(Gray g, int levels) {
    std::vector<Gray> out{std::move(g)};
    while (int(out.size()) < levels) out.push_back(half(out.back()));
    return out;
}

using Quad = std::array<Vec2, 4>;

// Twice the area of the triangle a b c: positive if it turns one way,
// negative the other.
double turn(const Vec2& a, const Vec2& b, const Vec2& c) {
    return (b[0] - a[0]) * (c[1] - b[1]) - (b[1] - a[1]) * (c[0] - b[0]);
}

bool isConvex(const Quad& q) {
    int sign = 0;
    for (int i = 0; i < 4; ++i) {
        const double t = turn(q[i], q[(i + 1) % 4], q[(i + 2) % 4]);
        const int s = t > 1e-6 ? 1 : t < -1e-6 ? -1 : 0;
        if (s == 0 || (sign != 0 && s != sign)) return false;
        sign = s;
    }
    return true;
}

// How far `p` is inside the (convex) quad: the distance to its nearest
// side, negative outside.
double inside(const Quad& q, Vec2 p) {
    const double orient = turn(q[0], q[1], q[2]) > 0 ? 1 : -1;
    double nearest = HUGE_VAL;
    for (int i = 0; i < 4; ++i) {
        const Vec2 &a = q[i], &b = q[(i + 1) % 4];
        const double len = std::hypot(b[0] - a[0], b[1] - a[1]);
        const double d = orient * ((b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0])) / len;
        nearest = std::min(nearest, d);
    }
    return nearest;
}

Box bounds(const Quad& q, int pad) {
    double x0 = HUGE_VAL, y0 = HUGE_VAL, x1 = -HUGE_VAL, y1 = -HUGE_VAL;
    for (const Vec2& p : q) {
        x0 = std::min(x0, p[0]), y0 = std::min(y0, p[1]);
        x1 = std::max(x1, p[0]), y1 = std::max(y1, p[1]);
    }
    constexpr double kLimit = 1 << 24;
    auto toInt = [&](double v) { return int(std::clamp(v, -kLimit, kLimit)); };
    return Box{toInt(std::floor(x0)) - pad, toInt(std::floor(y0)) - pad, toInt(std::ceil(x1)) + pad,
               toInt(std::ceil(y1)) + pad};
}

std::optional<Quad> mapQuad(const Homography& h, const Quad& q) {
    Quad out;
    for (int i = 0; i < 4; ++i) {
        const auto p = h.apply(q[i][0], q[i][1]);
        if (!p) return std::nullopt;
        out[i] = {(*p)[0], (*p)[1]};
    }
    return out;
}

// Scaled so the last entry is 1 (products and inverses come out at any scale).
Homography normalized(Homography h) {
    if (std::fabs(h.m[8]) > 1e-12)
        for (double& v : h.m) v /= h.m[8];
    return h;
}

// What's matched: the surface's pixels on one frame, at each level of a
// pyramid, in coordinates centred on the surface and scaled to about 1 (so
// the warp's numbers are all of a size).
struct Surface {
    Quad corners;  // where it is on its frame, in pixels
    Vec2 centre{};
    double scale = 1;
    struct Pixel {
        double x, y;  // centred and scaled
        float value;
    };
    std::vector<std::vector<Pixel>> levels;  // [level][pixel]

    Vec2 toUnit(Vec2 p) const { return {(p[0] - centre[0]) / scale, (p[1] - centre[1]) / scale}; }
    Vec2 fromUnit(Vec2 p) const { return {centre[0] + p[0] * scale, centre[1] + p[1] * scale}; }
    // Pixels to unit coordinates, as a homography.
    Homography unit() const {
        Homography n;
        n.m = {1 / scale, 0, -centre[0] / scale, 0, 1 / scale, -centre[1] / scale, 0, 0, 1};
        return n;
    }
    Homography pixels() const {
        Homography n;
        n.m = {scale, 0, centre[0], 0, scale, centre[1], 0, 0, 1};
        return n;
    }
};

// No more pixels than this are used at a level: on a big surface every
// other pixel (or fewer) is plenty, and much quicker.
constexpr std::size_t kMaxPixels = 40000;

// Behind a matte, when a full fit can't tell where the surface's corners are
// to within this many pixels (one standard deviation), its shape is kept
// instead: what's seen, a strip beside someone in front, is too little to
// tell it from, and a full fit stretches it.
constexpr double kUnsure = 0.5;

Surface makeSurface(const std::vector<Gray>& image, const Quad& corners) {
    Surface s;
    s.corners = corners;
    for (const Vec2& c : corners) s.centre[0] += c[0] / 4, s.centre[1] += c[1] / 4;
    for (const Vec2& c : corners) s.scale = std::max(s.scale, std::hypot(c[0] - s.centre[0], c[1] - s.centre[1]));
    for (std::size_t k = 0; k < image.size(); ++k) {
        const Gray& g = image[k];
        const double size = std::ldexp(1.0, int(k));
        // Pixels whose footprint is inside the surface: a pixel's worth from
        // its edges (which may be against something else).
        const double margin = size + 1;
        std::vector<Surface::Pixel> all;
        for (int y = g.box.y0; y < g.box.y1; ++y)
            for (int x = g.box.x0; x < g.box.x1; ++x) {
                const float v = g.at(x, y);
                if (std::isnan(v)) continue;
                const Vec2 p{(x + 0.5) * size, (y + 0.5) * size};
                if (inside(corners, p) < margin) continue;
                const Vec2 u = s.toUnit(p);
                all.push_back({u[0], u[1], v});
            }
        if (all.size() > kMaxPixels) {  // an even spread of them
            std::vector<Surface::Pixel> some;
            const double step = double(all.size()) / kMaxPixels;
            for (double i = 0; i < all.size(); i += step) some.push_back(all[std::size_t(i)]);
            all = std::move(some);
        }
        s.levels.push_back(std::move(all));
    }
    return s;
}

// Solves A x = b (n unknowns, A symmetric) in place; false if it's singular.
bool solve(std::vector<double>& A, std::vector<double>& b, int n) {
    for (int col = 0; col < n; ++col) {
        int pivot = col;
        for (int r = col + 1; r < n; ++r)
            if (std::fabs(A[r * n + col]) > std::fabs(A[pivot * n + col])) pivot = r;
        if (std::fabs(A[pivot * n + col]) < 1e-15) return false;
        if (pivot != col) {
            for (int c = 0; c < n; ++c) std::swap(A[col * n + c], A[pivot * n + c]);
            std::swap(b[col], b[pivot]);
        }
        for (int r = 0; r < n; ++r) {
            if (r == col) continue;
            const double k = A[r * n + col] / A[col * n + col];
            if (k == 0) continue;
            for (int c = col; c < n; ++c) A[r * n + c] -= k * A[col * n + c];
            b[r] -= k * b[col];
        }
    }
    for (int i = 0; i < n; ++i) b[i] /= A[i * n + i];
    return true;
}

struct Fit {
    Homography warp;  // the surface's frame to this one, in pixels
    double score = 0;
    double covered = 0;  // the share of the surface's pixels on this frame
    double unsure = 0;   // how far off its corners could be, in pixels (one standard deviation, the worst corner)
};

// The part of `surface` seen on a frame (`image`, where `warp` puts it): its
// pixels that land on ones there, not behind a matte or off the frame.
Surface seenPart(const Surface& surface, const std::vector<Gray>& image, const Homography& warp) {
    Surface seen = surface;
    const Homography h = normalized(surface.unit() * warp * surface.pixels());  // in unit coordinates
    for (std::size_t k = 0; k < seen.levels.size(); ++k) {
        const double size = std::ldexp(1.0, int(k));
        std::vector<Surface::Pixel> kept;
        for (const Surface::Pixel& px : seen.levels[k]) {
            const auto p = h.apply(px.x, px.y);
            if (!p) continue;
            const Vec2 at = surface.fromUnit({(*p)[0], (*p)[1]});
            if (!std::isnan(image[k].sample(at[0] / size, at[1] / size))) kept.push_back(px);
        }
        seen.levels[k] = std::move(kept);
    }
    return seen;
}

// The move, turn and even scale that best take quad `a` onto `b` (least
// squares, as complex numbers: b = s a + t).
Homography similarity(const Quad& a, const Quad& b) {
    Vec2 ma{}, mb{};
    for (int i = 0; i < 4; ++i) ma[0] += a[i][0] / 4, ma[1] += a[i][1] / 4, mb[0] += b[i][0] / 4, mb[1] += b[i][1] / 4;
    double re = 0, im = 0, norm = 0;
    for (int i = 0; i < 4; ++i) {
        const double ax = a[i][0] - ma[0], ay = a[i][1] - ma[1], bx = b[i][0] - mb[0], by = b[i][1] - mb[1];
        re += bx * ax + by * ay, im += by * ax - bx * ay, norm += ax * ax + ay * ay;
    }
    const double c = norm > 0 ? re / norm : 1, sn = norm > 0 ? im / norm : 0;
    Homography h;
    h.m = {c, -sn, mb[0] - (c * ma[0] - sn * ma[1]), sn, c, mb[1] - (sn * ma[0] + c * ma[1]), 0, 0, 1};
    return h;
}

// What `align` may change in its guess.
enum class Fitting {
    everything,  // the whole warp: moving, turning, scaling, shearing and perspective
    // Only moving, turning and scaling evenly, keeping the shape it starts
    // with: for when too little of the surface is seen (a strip beside
    // someone in front) to tell its shape, which a full fit then gets wrong.
    keepShape,
};

// The warp that best lines `surface` up with `image` (a pyramid as deep as
// the surface's), starting from `guess`: Gauss-Newton on the warp's eight
// numbers (or, keeping its shape, four) and a brightness gain and offset,
// coarse to fine.
std::optional<Fit> align(const Surface& surface, const std::vector<Gray>& image, const Homography& guess, double& gain,
                         double& offset, Fitting fitting = Fitting::everything) {
    // The warp in unit coordinates: h = (a b c / d e f / g h 1).
    Homography h = normalized(surface.unit() * guess * surface.pixels());
    const Quad unitCorners{surface.toUnit(surface.corners[0]), surface.toUnit(surface.corners[1]),
                           surface.toUnit(surface.corners[2]), surface.toUnit(surface.corners[3])};
    constexpr int kParams = 10;  // the warp's a..h, gain and offset
    const int fitted = fitting == Fitting::everything ? kParams : 6;
    std::vector<double> lastA;  // the finest level's last normal equations, for how sure the fit is
    double lastR2 = 0;
    std::size_t lastUsed = 0;
    Homography lastH;
    for (int k = int(surface.levels.size()) - 1; k >= 0; --k) {
        const Gray& g = image[k];
        const double size = std::ldexp(1.0, k);
        const double toLevel = surface.scale / size;  // unit coordinates to this level's pixels
        const double centreX = surface.centre[0] / size, centreY = surface.centre[1] / size;
        for (int iter = 0; iter < 40; ++iter) {
            // How each number fitted changes the ten: all of them, or, keeping
            // the shape, an even scale s, turn r and move tx, ty applied after
            // the warp, (1 + s, -r, tx / r, 1 + s, ty / 0, 0, 1) times h.
            const auto& m = h.m;
            std::vector<double> P(kParams * fitted, 0.0);  // [param][fitted]
            if (fitting == Fitting::everything)
                for (int i = 0; i < kParams; ++i) P[i * fitted + i] = 1;
            else {
                for (int c = 0; c < 3; ++c) {
                    const double row2 = c < 2 ? m[6 + c] : 1;
                    P[c * fitted + 0] = m[c], P[c * fitted + 1] = -m[3 + c], P[c * fitted + 2] = row2;
                    P[(3 + c) * fitted + 0] = m[3 + c], P[(3 + c) * fitted + 1] = m[c], P[(3 + c) * fitted + 3] = row2;
                }
                P[8 * fitted + 4] = 1, P[9 * fitted + 5] = 1;  // gain and offset
            }
            std::vector<double> A(fitted * fitted, 0.0), b(fitted, 0.0);
            std::size_t used = 0;
            double r2 = 0;
            for (const Surface::Pixel& px : surface.levels[k]) {
                const double w = m[6] * px.x + m[7] * px.y + 1;
                if (w <= 1e-6) continue;
                const double u = (m[0] * px.x + m[1] * px.y + m[2]) / w, v = (m[3] * px.x + m[4] * px.y + m[5]) / w;
                const double lx = centreX + u * toLevel, ly = centreY + v * toLevel;
                const float here = g.sample(lx, ly);
                const float left = g.sample(lx - 1, ly), right = g.sample(lx + 1, ly);
                const float up = g.sample(lx, ly - 1), down = g.sample(lx, ly + 1);
                if (std::isnan(here) || std::isnan(left) || std::isnan(right) || std::isnan(up) || std::isnan(down))
                    continue;
                // The image's slope, per unit of u and v.
                const double gu = 0.5 * (right - left) * toLevel, gv = 0.5 * (down - up) * toLevel;
                const double full[kParams] = {gu * px.x / w,
                                              gu * px.y / w,
                                              gu / w,
                                              gv * px.x / w,
                                              gv * px.y / w,
                                              gv / w,
                                              -(gu * u + gv * v) * px.x / w,
                                              -(gu * u + gv * v) * px.y / w,
                                              -px.value,
                                              -1.0};
                double J[kParams] = {};
                for (int i = 0; i < kParams; ++i)
                    if (full[i] != 0)
                        for (int j = 0; j < fitted; ++j) J[j] += full[i] * P[i * fitted + j];
                const double r = here - (gain * px.value + offset);
                r2 += r * r;
                for (int i = 0; i < fitted; ++i) {
                    b[i] -= J[i] * r;
                    for (int j = i; j < fitted; ++j) A[i * fitted + j] += J[i] * J[j];
                }
                ++used;
            }
            if (used < 16) return std::nullopt;
            for (int i = 0; i < fitted; ++i) {
                for (int j = 0; j < i; ++j) A[i * fitted + j] = A[j * fitted + i];
                A[i * fitted + i] *= 1 + 1e-6;  // a touch of damping, against flat directions
            }
            if (k == 0) lastA = A, lastR2 = r2, lastUsed = used, lastH = h;
            if (!solve(A, b, fitted)) return std::nullopt;
            double step[kParams] = {};
            for (int i = 0; i < kParams; ++i)
                for (int j = 0; j < fitted; ++j) step[i] += P[i * fitted + j] * b[j];
            Homography next = h;
            for (int i = 0; i < 8; ++i) next.m[i] += step[i];
            gain += step[8];
            offset += step[9];
            // Done when no corner moves more than a fiftieth of this level's pixel.
            const auto before = mapQuad(h, unitCorners), after = mapQuad(next, unitCorners);
            h = next;
            if (!before || !after) return std::nullopt;
            double moved = 0;
            for (int i = 0; i < 4; ++i)
                moved = std::max(moved, std::hypot((*after)[i][0] - (*before)[i][0], (*after)[i][1] - (*before)[i][1]));
            if (moved * toLevel < 0.02) break;
        }
    }

    // How well it matches, at full size: the correlation of the surface's
    // pixels with the frame's where the warp puts them.
    const Gray& g = image[0];
    double st = 0, si = 0, stt = 0, sii = 0, sti = 0;
    std::size_t n = 0;
    for (const Surface::Pixel& px : surface.levels[0]) {
        const auto p = h.apply(px.x, px.y);
        if (!p) continue;
        const Vec2 at = surface.fromUnit({(*p)[0], (*p)[1]});
        const float v = g.sample(at[0], at[1]);
        if (std::isnan(v)) continue;
        st += px.value, si += v, stt += double(px.value) * px.value, sii += double(v) * v, sti += double(px.value) * v;
        ++n;
    }
    if (n < 16) return std::nullopt;
    const double vt = stt - st * st / n, vi = sii - si * si / n;
    Fit fit;
    fit.warp = normalized(surface.pixels() * h * surface.unit());
    fit.score = vt > 1e-12 && vi > 1e-12 ? (sti - st * si / n) / std::sqrt(vt * vi) : 0;
    fit.covered = double(n) / std::max<std::size_t>(1, surface.levels[0].size());
    // How sure: the corners' spread from the fit's covariance (the inverse
    // of its normal equations, times the leftover noise).
    if (fitting == Fitting::everything && lastUsed > std::size_t(kParams)) {
        const double noise = lastR2 / double(lastUsed - kParams);
        std::vector<double> inv(kParams * kParams, 0.0);
        for (int c = 0; c < kParams; ++c) {
            std::vector<double> A = lastA, e(kParams, 0.0);
            e[c] = 1;
            if (!solve(A, e, kParams)) {  // nothing to tell them by
                fit.unsure = HUGE_VAL;
                return fit;
            }
            for (int r = 0; r < kParams; ++r) inv[r * kParams + c] = e[r];
        }
        const auto& m = lastH.m;
        for (const Vec2& c : unitCorners) {
            const double x = c[0], y = c[1], w = m[6] * x + m[7] * y + 1;
            const double u = (m[0] * x + m[1] * y + m[2]) / w, v = (m[3] * x + m[4] * y + m[5]) / w;
            const double du[8] = {x / w, y / w, 1 / w, 0, 0, 0, -u * x / w, -u * y / w};
            const double dv[8] = {0, 0, 0, x / w, y / w, 1 / w, -v * x / w, -v * y / w};
            double vu = 0, vv = 0;
            for (int i = 0; i < 8; ++i)
                for (int j = 0; j < 8; ++j)
                    vu += du[i] * inv[i * kParams + j] * du[j], vv += dv[i] * inv[i * kParams + j] * dv[j];
            fit.unsure = std::max(fit.unsure, std::sqrt(std::max(0.0, (vu + vv) * noise)) * surface.scale);
        }
    }
    return fit;
}

}  // namespace

void checkSurface(const std::string& name, const std::vector<Vec2>& corners) {
    if (corners.size() != 4 || !isConvex({corners[0], corners[1], corners[2], corners[3]}))
        throw Error(name + ": the corners must go round a four-sided shape, in order (top left, top right, bottom "
                           "right, bottom left), with no sides crossing");
}

TrackResult trackSurface(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel,
                         const std::function<void(const TrackKey&)>& progress) {
    checkSurface(plan.name, plan.starts);
    const int first = plan.first, last = plan.last;
    TrackResult result;
    result.keys.push_back({double(first), plan.starts, 1});
    if (progress) progress(result.keys.back());

    const Snapshot& snap = *plan.input;
    Engine engine;
    Quad corners{plan.starts[0], plan.starts[1], plan.starts[2], plan.starts[3]};
    // Levels until the surface is about 24 pixels across at the coarsest
    // (each one lets it move twice as far between frames), at most six.
    auto levelsFor = [](const Quad& q) {
        double across = HUGE_VAL;
        for (int i = 0; i < 4; ++i)
            across = std::min(across, std::hypot(q[(i + 1) % 4][0] - q[i][0], q[(i + 1) % 4][1] - q[i][1]));
        return std::clamp(int(std::floor(std::log2(std::max(1.0, across / 24)))) + 1, 1, 6);
    };
    // The frame around `q`, with room for it to have moved, as a pyramid.
    auto frameAround = [&](int frame, const Quad& q, int levels) {
        const Box b = bounds(q, 0);
        const int pad = std::max(64, std::max(b.width(), b.height()) / 2);
        const RenderContext ctx = project.context(frame);
        const Box frameBox = engine.info(snap, ctx).displayWindow;
        const Box region = bounds(q, pad).intersect(frameBox.padded(2));
        Gray g = brightness(engine.render(snap, ctx, region), frameBox);
        if (plan.matte) leaveOut(g, engine.render(*plan.matte, ctx, region), plan.name);
        return pyramid(std::move(g), levels);
    };
    const int levels = levelsFor(corners);
    Surface surface = makeSurface(frameAround(first, corners, levels), corners);
    if (surface.levels[0].size() < 64)
        throw Error(plan.name +
                    ": the surface is too small (or off the frame, or behind its matte) to track: put its corners "
                    "further apart");
    {
        double s = 0, s2 = 0;
        for (const auto& px : surface.levels[0]) s += px.value, s2 += double(px.value) * px.value;
        const double n = double(surface.levels[0].size());
        if (s2 / n - (s / n) * (s / n) < 1e-10)
            throw Error(plan.name + ": the surface is flat: there's nothing on it to follow");
    }

    Homography toLast;  // the surface's frame to the last frame tracked
    Homography motion;  // how the last frame moved from the one before
    double gain = 1, offset = 0;
    int keptFrom = -1;  // the first of the keys tracked keeping the surface's shape, while it's kept
    Surface seen;       // and the part of the surface seen on the last of them
    const int step = last >= first ? 1 : -1;
    for (int f = first + step; f != last + step; f += step) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.stopped = "cancelled";
            break;
        }
        const std::string at = "frame " + std::to_string(f) + ": ";
        // Expected to carry on as it was moving.
        const Homography guess = normalized(motion * toLast);
        const auto expected = mapQuad(guess, surface.corners);
        if (!expected) {
            result.stopped = at + "lost the surface (it turned away)";
            break;
        }
        const auto image = frameAround(f, *expected, int(surface.levels.size()));
        // Why a fit won't do, or "" if it will.
        auto problem = [&](const std::optional<Fit>& fit) -> std::string {
            const auto quad = fit ? mapQuad(fit->warp, surface.corners) : std::nullopt;
            if (!quad || !isConvex(*quad)) return "lost the surface (it moved too far, or too much of it is hidden)";
            // With a matte saying which pixels are the surface's, it can go
            // on with fewer of them than when they're going out of the frame.
            if (fit->covered < (plan.matte ? 0.05 : 0.3))
                return plan.matte ? "most of the surface is out of the frame or behind the matte"
                                  : "most of the surface has gone out of the frame";
            if (fit->score < plan.minScore) {
                char score[32];
                std::snprintf(score, sizeof score, "%.2f", fit->score);
                return std::string("the surface matched with a score of ") + score +
                       ", below min_score (it may be hidden, blurred or changed too much)";
            }
            return {};
        };
        const double gainBefore = gain, offsetBefore = offset;
        std::optional<Fit> fit = align(surface, image, guess, gain, offset);
        std::string why = problem(fit);
        // The fit keeping the shape the surface had on the last frame, only
        // moving, turning and scaling it (from where it was expected).
        auto keepingShape = [&](const Surface& from, double& keptGain, double& keptOffset) {
            keptGain = gainBefore, keptOffset = offsetBefore;
            const Homography start = normalized(similarity(corners, *expected) * toLast);
            std::optional<Fit> kept = align(from, image, start, keptGain, keptOffset, Fitting::keepShape);
            return problem(kept).empty() ? kept : std::nullopt;
        };
        // Behind a matte, what's still seen can be too little (a strip beside
        // or above someone in front) to tell the surface's shape from: a full
        // fit then stretches it, or loses it. Then its shape is kept instead.
        // (Matching the frame before's surface, only when it's lost: that
        // surface is just the strip, so the full fit is never sure.)
        bool keeping = false;
        if (plan.matte && (!why.empty() || (!plan.everyFrame && fit->unsure > kUnsure))) {
            double keptGain, keptOffset;
            if (auto kept = keepingShape(surface, keptGain, keptOffset)) {
                fit = kept, gain = keptGain, offset = keptOffset, why.clear();
                keeping = true;
            }
        }
        if (!why.empty()) {
            result.stopped = at + why;
            break;
        }
        const Quad now = *mapQuad(fit->warp, surface.corners);
        // Back to a full fit after keeping the shape: how far the kept one
        // drifted (as the surface turned, unseen) shows as the difference
        // between this fit and keeping it here too, fitted to the part that
        // was seen while it was kept. That's spread back over the frames
        // kept, so they join this one smoothly rather than jumping to it.
        if (!keeping && keptFrom >= 0) {
            double keptGain, keptOffset;
            if (auto kept = keepingShape(seen, keptGain, keptOffset)) {
                const Quad drifted = *mapQuad(kept->warp, surface.corners);
                const std::size_t count = result.keys.size() - std::size_t(keptFrom);
                for (std::size_t j = 0; j < count; ++j) {
                    const double share = double(j + 1) / double(count + 1);
                    auto& positions = result.keys[std::size_t(keptFrom) + j].positions;
                    for (int i = 0; i < 4; ++i)
                        for (int c = 0; c < 2; ++c) positions[i][c] += share * (now[i][c] - drifted[i][c]);
                }
            }
            keptFrom = -1;
        }
        if (keeping && !plan.everyFrame) {
            if (keptFrom < 0) keptFrom = int(result.keys.size());
            seen = seenPart(surface, image, fit->warp);
        }
        motion = normalized(fit->warp * toLast.inverse());
        toLast = fit->warp;
        corners = now;
        result.keys.push_back({double(f), {corners[0], corners[1], corners[2], corners[3]}, fit->score});
        if (progress) progress(result.keys.back());
        if (plan.everyFrame) {  // match this frame's surface on the next
            surface = makeSurface(frameAround(f, corners, int(surface.levels.size())), corners);
            toLast = Homography{};
            gain = 1, offset = 0;
            if (surface.levels[0].size() < 64) {
                result.stopped = at + (plan.matte ? "most of the surface is out of the frame or behind the matte"
                                                  : "most of the surface has gone out of the frame");
                break;
            }
        }
    }
    return result;
}

// --- the node

std::vector<ParamSpec> PlanarTrackerNode::paramSpecs() const {
    using namespace specs;
    static const char* where[4] = {"top left", "top right", "bottom right", "bottom left"};
    std::vector<ParamSpec> out;
    for (int i = 0; i < 4; ++i)
        out.push_back(make(cornerParam(i), Kind::Vec2, Vec2{0, 0},
                           std::string("The surface's ") + where[i] + " corner, in pixels (keyed by tracking)", 0,
                           2000));
    out.push_back(make("min_score", Kind::Double, 0.8, "Tracking stops where the surface matches worse (1 is perfect)"));
    out.push_back(choice("pattern", {"first frame", "every frame"}, "first frame",
                         "What's matched: the surface on the first frame (no drift), or on the frame before (follows "
                         "changes, drifts)"));
    out.push_back(make("reference_frame", Kind::Int, 1, "The frame a CornerPin made from it changes nothing on", 0, 1000));
    return out;
}

ImageInfo PlanarTrackerNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    return *inputs[0];
}

Box PlanarTrackerNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    return index == 0 ? outputRegion : Box{};
}

Image PlanarTrackerNode::compute(const RenderContext&, const Box& region, std::span<const Image* const> inputs) const {
    return cropped(*inputs[0], region);
}

}  // namespace puke
