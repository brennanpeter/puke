#include "puke/nodes/TrackerNode.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Resample.h"
#include "Specs.h"
#include "puke/engine/Engine.h"
#include "puke/engine/Snapshot.h"
#include "puke/nodes/PlanarTrackerNode.h"

namespace puke {

namespace {

Vec2 asVec2(const ParamValue& v, const std::string& what) {
    if (const Vec2* p = std::get_if<Vec2>(&v)) return *p;
    if (const double* d = std::get_if<double>(&v)) return {*d, *d};
    if (const int* i = std::get_if<int>(&v)) return {double(*i), double(*i)};
    throw Error(what + " must be a vec2");
}

double asNumber(const ParamValue& v, const std::string& what) {
    if (const double* d = std::get_if<double>(&v)) return *d;
    if (const int* i = std::get_if<int>(&v)) return *i;
    throw Error(what + " must be a number");
}

// Brightness: the average of R, G and B, or the first channel if there's
// no color.
struct Brightness {
    int r = -1, g = -1, b = -1;
    explicit Brightness(const Image& img) {
        r = img.channelIndex("R");
        g = img.channelIndex("G");
        b = img.channelIndex("B");
        if (r < 0 && g < 0 && b < 0) r = img.numChannels() > 0 ? 0 : -1;
    }
    float operator()(const Image& img, int x, int y) const {
        float sum = 0;
        int n = 0;
        for (int c : {r, g, b})
            if (c >= 0) sum += img.at(x, y, c), ++n;
        return n ? sum / n : 0.0f;
    }
};

// Bilinear brightness at continuous coordinates (pixel i's centre: i + 0.5).
float sample(const Image& img, const Brightness& lum, double x, double y) {
    const double sx = x - 0.5, sy = y - 0.5;
    const double fx0 = std::floor(sx), fy0 = std::floor(sy);
    const int x0 = static_cast<int>(fx0), y0 = static_cast<int>(fy0);
    const float fx = static_cast<float>(sx - fx0), fy = static_cast<float>(sy - fy0);
    const float top = lum(img, x0, y0) * (1 - fx) + lum(img, x0 + 1, y0) * fx;
    const float bottom = lum(img, x0, y0 + 1) * (1 - fx) + lum(img, x0 + 1, y0 + 1) * fx;
    return top * (1 - fy) + bottom * fy;
}

// The peak of a parabola through three equally spaced scores, as an offset
// from the middle one (within half a step).
double parabolaPeak(double left, double mid, double right) {
    const double curve = left - 2 * mid + right;
    if (curve >= 0) return 0;  // not a peak
    return std::clamp(0.5 * (left - right) / curve, -0.5, 0.5);
}

}  // namespace

std::optional<PatternMatch> findPattern(const Image& a, Vec2 from, const Image& b, Vec2 guess, int patternSize,
                                        int searchSize, std::string* why) {
    auto fail = [&](std::string message) -> std::optional<PatternMatch> {
        if (why) *why = std::move(message);
        return std::nullopt;
    };
    const int half = std::max(1, patternSize / 2);
    const int n = 2 * half + 1;
    const int reach = std::max(1, searchSize / 2 - half);  // how far the pattern's centre may move

    // The pattern, zero-mean.
    const Brightness lumA(a), lumB(b);
    std::vector<double> pattern(static_cast<std::size_t>(n) * n);
    double mean = 0;
    for (int v = 0; v < n; ++v)
        for (int u = 0; u < n; ++u)
            mean += pattern[v * n + u] = sample(a, lumA, from[0] + u - half, from[1] + v - half);
    mean /= pattern.size();
    double patternVar = 0;
    for (double& p : pattern) {
        p -= mean;
        patternVar += p * p;
    }
    if (patternVar / pattern.size() < 1e-12) return fail("the pattern is flat: there's nothing in it to follow");

    // The search area, sampled once on the grid the pattern moves along.
    const int span = 2 * (reach + half) + 1;
    std::vector<double> area(static_cast<std::size_t>(span) * span);
    for (int j = 0; j < span; ++j)
        for (int i = 0; i < span; ++i)
            area[j * span + i] = sample(b, lumB, guess[0] + i - reach - half, guess[1] + j - reach - half);

    // The score at every whole-pixel offset.
    const int steps = 2 * reach + 1;
    std::vector<double> scores(static_cast<std::size_t>(steps) * steps, -1.0);
    int best = -1;
    for (int dy = 0; dy < steps; ++dy)
        for (int dx = 0; dx < steps; ++dx) {
            double sum = 0, sum2 = 0, cross = 0;
            for (int v = 0; v < n; ++v) {
                const double* row = &area[(dy + v) * span + dx];
                const double* p = &pattern[v * n];
                for (int u = 0; u < n; ++u) {
                    sum += row[u];
                    sum2 += row[u] * row[u];
                    cross += p[u] * row[u];
                }
            }
            const double var = sum2 - sum * sum / pattern.size();
            if (var <= 1e-12 * pattern.size()) continue;  // flat here: no match
            const double score = cross / std::sqrt(patternVar * var);
            scores[dy * steps + dx] = score;
            if (best < 0 || score > scores[best]) best = dy * steps + dx;
        }
    if (best < 0) return fail("the search area is flat");
    const int bx = best % steps, by = best / steps;
    if (bx == 0 || by == 0 || bx == steps - 1 || by == steps - 1)
        return fail("the best match is on the edge of the search area: the feature may have moved further than "
                    "search_size covers");

    // To a fraction of a pixel: a parabola through the best score and its
    // neighbours, then again around that, sampling the image there, as a
    // parabola is only exact close to the peak.
    auto scoreAt = [&](double x, double y) {
        double sum = 0, sum2 = 0, cross = 0;
        for (int v = 0; v < n; ++v)
            for (int u = 0; u < n; ++u) {
                const double w = sample(b, lumB, x + u - half, y + v - half);
                sum += w;
                sum2 += w * w;
                cross += pattern[v * n + u] * w;
            }
        const double var = sum2 - sum * sum / pattern.size();
        return var <= 1e-12 * pattern.size() ? -1.0 : cross / std::sqrt(patternVar * var);
    };
    auto at = [&](int x, int y) { return scores[y * steps + x]; };
    PatternMatch m;
    m.score = at(bx, by);
    m.position = {guess[0] + (bx - reach) + parabolaPeak(at(bx - 1, by), m.score, at(bx + 1, by)),
                  guess[1] + (by - reach) + parabolaPeak(at(bx, by - 1), m.score, at(bx, by + 1))};
    for (int i = 0; i < 4; ++i) {
        const double x = m.position[0], y = m.position[1], mid = scoreAt(x, y);
        const double dx = parabolaPeak(scoreAt(x - 1, y), mid, scoreAt(x + 1, y));
        const double dy = parabolaPeak(scoreAt(x, y - 1), mid, scoreAt(x, y + 1));
        m.position = {x + dx, y + dy};
        m.score = std::max(mid, m.score);
        if (std::fabs(dx) < 0.005 && std::fabs(dy) < 0.005) break;
    }
    m.score = std::min(1.0, std::max(m.score, scoreAt(m.position[0], m.position[1])));
    return m;
}

TrackPlan planTrack(const TrackingNode& tracker, int first, int last) {
    const Node* input = tracker.input(0);
    if (!input) throw Error(tracker.name() + ": nothing to track: its input isn't connected");
    auto value = [&](const std::string& key) { return tracker.valueAt(key, first); };
    auto number = [&](const std::string& key, double fallback) {
        const auto v = value(key);
        return v ? asNumber(*v, tracker.name() + ": " + key) : fallback;
    };
    TrackPlan plan;
    plan.name = tracker.name();
    plan.first = first;
    plan.last = last;
    plan.planar = dynamic_cast<const PlanarTrackerNode*>(&tracker) != nullptr;
    for (int i = 0, n = tracker.points(first); i < n; ++i) {
        const std::string key = tracker.pointParam(i);
        const auto at = value(key);
        plan.starts.push_back(at ? asVec2(*at, tracker.name() + ": " + key) : Vec2{0, 0});
    }
    plan.minScore = number("min_score", 0.8);
    const auto pattern = value("pattern");
    const std::string* p = pattern ? std::get_if<std::string>(&*pattern) : nullptr;
    if (p && *p != "first frame" && *p != "every frame")
        throw Error(tracker.name() + ": pattern must be first frame or every frame, not '" + *p + "'");
    plan.everyFrame = p && *p == "every frame";
    if (plan.planar) {
        checkSurface(tracker.name(), plan.starts);
    } else {
        plan.patternSize = static_cast<int>(std::lround(number("pattern_size", 25)));
        plan.searchSize = static_cast<int>(std::lround(number("search_size", 75)));
        if (plan.patternSize < 3) throw Error(tracker.name() + ": pattern_size must be at least 3");
        if (plan.searchSize <= plan.patternSize + 1)
            throw Error(tracker.name() + ": search_size must be bigger than pattern_size");
    }
    plan.input = std::make_shared<const Snapshot>(Snapshot::of(*input));
    if (const Node* matte = plan.planar ? tracker.input(1) : nullptr)
        plan.matte = std::make_shared<const Snapshot>(Snapshot::of(*matte));
    return plan;
}

TrackResult runTrack(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel,
                     const std::function<void(const TrackKey&)>& progress) {
    if (plan.planar) return trackSurface(plan, project, cancel, progress);
    const int first = plan.first, last = plan.last;
    const std::size_t n = plan.starts.size();
    TrackResult result;
    result.keys.push_back({double(first), plan.starts, 1});
    if (progress) progress(result.keys.back());

    const Snapshot& snap = *plan.input;
    Engine engine;
    // Around `p`, `radius` pixels each way, plus a pixel for bilinear sampling.
    auto around = [](Vec2 p, int radius) {
        return Box{static_cast<int>(std::floor(p[0])) - radius - 1, static_cast<int>(std::floor(p[1])) - radius - 1,
                   static_cast<int>(std::floor(p[0])) + radius + 2, static_cast<int>(std::floor(p[1])) + radius + 2};
    };
    // Each point's pattern: its image, and where in it the feature is.
    std::vector<Image> patterns;
    std::vector<Vec2> from = plan.starts;
    for (const Vec2& s : plan.starts)
        patterns.push_back(engine.render(snap, project.context(first), around(s, plan.patternSize / 2 + 1)));

    const int step = last >= first ? 1 : -1;
    std::vector<Vec2> positions = plan.starts, velocities(n, Vec2{0, 0});
    for (int f = first + step; f != last + step; f += step) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.stopped = "cancelled";
            break;
        }
        TrackKey key{double(f), {}, 1};
        for (std::size_t i = 0; i < n && result.stopped.empty(); ++i) {
            const std::string which = n > 1 ? "point " + std::to_string(i + 1) + ", " : "";
            const Vec2 guess{positions[i][0] + velocities[i][0], positions[i][1] + velocities[i][1]};
            const Image image = engine.render(snap, project.context(f), around(guess, plan.searchSize / 2 + 1));
            std::string why;
            const auto match = findPattern(patterns[i], from[i], image, guess, plan.patternSize, plan.searchSize, &why);
            if (!match) {
                result.stopped = "frame " + std::to_string(f) + ": " + which + why;
                break;
            }
            if (match->score < plan.minScore) {
                char score[32];
                std::snprintf(score, sizeof score, "%.2f", match->score);
                result.stopped = "frame " + std::to_string(f) + ": " + which + "the best match scored " + score +
                                 ", below min_score (the feature may be hidden, blurred or changed too much)";
                break;
            }
            key.positions.push_back(match->position);
            key.score = std::min(key.score, match->score);
            if (plan.everyFrame) {  // look for this frame's pattern on the next
                patterns[i] = engine.render(snap, project.context(f), around(match->position, plan.patternSize / 2 + 1));
                from[i] = match->position;
            }
        }
        if (!result.stopped.empty()) break;
        for (std::size_t i = 0; i < n; ++i) {
            velocities[i] = {key.positions[i][0] - positions[i][0], key.positions[i][1] - positions[i][1]};
            positions[i] = key.positions[i];
        }
        result.keys.push_back(std::move(key));
        if (progress) progress(result.keys.back());
    }
    return result;
}

TrackResult trackFrames(const TrackingNode& tracker, const ProjectSettings& project, int first, int last,
                        const std::atomic<bool>* cancel, const std::function<void(const TrackKey&)>& progress) {
    return runTrack(planTrack(tracker, first, last), project, cancel, progress);
}

std::vector<std::pair<std::string, Curve>> trackedCurves(const TrackingNode& tracker, const TrackResult& result) {
    std::vector<std::pair<std::string, Curve>> out;
    const std::size_t n = result.keys.empty() ? 0 : result.keys[0].positions.size();
    for (std::size_t i = 0; i < n; ++i) {
        const std::string key = tracker.pointParam(int(i));
        Curve c = tracker.curve(key) ? *tracker.curve(key) : Curve{};
        for (const TrackKey& k : result.keys) c.setKey(k.frame, k.positions[i], Curve::Interp::Linear);
        out.emplace_back(key, std::move(c));
    }
    return out;
}

CornerPinKeys cornerPinFromTracker(const TrackingNode& tracker) {
    const double ref = std::round(tracker.numberParam("reference_frame", 1));
    if (tracker.points(ref) != 4)
        throw Error(tracker.name() + ": a corner pin needs four points (points is " + std::to_string(tracker.points(ref)) +
                    ")");
    CornerPinKeys out;
    for (int i = 0; i < 4; ++i) {
        const std::string key = tracker.pointParam(i);
        const auto at = tracker.valueAt(key, ref);
        out.from[i] = at ? asVec2(*at, tracker.name() + ": " + key) : Vec2{0, 0};
        if (const Curve* c = tracker.curve(key)) out.to[i] = *c;
        else out.to[i].setKey(ref, out.from[i]);
    }
    return out;
}

// --- the node

std::vector<ParamSpec> TrackerNode::paramSpecs() const {
    using namespace specs;
    std::vector<ParamSpec> out{
        make("points", Kind::Int, 1, "How many features to track (four for a corner pin)", 1, kMaxPoints),
        make("track", Kind::Vec2, Vec2{0, 0}, "The first feature's position, in pixels (keyed by tracking)", 0, 2000),
    };
    for (int i = 1; i < kMaxPoints; ++i)
        out.push_back(make(trackParam(i), Kind::Vec2, Vec2{0, 0},
                           "Feature " + std::to_string(i + 1) + "'s position, in pixels (keyed by tracking)", 0, 2000));
    for (ParamSpec& spec : std::vector<ParamSpec>{
             make("pattern_size", Kind::Int, 25, "Width of the square around each feature that's followed, in pixels",
                  5, 101),
             make("search_size", Kind::Int, 75, "Width of the square searched on each frame, in pixels", 11, 301),
             make("min_score", Kind::Double, 0.8, "Tracking stops where a best match scores less (1 is perfect)"),
             choice("pattern", {"first frame", "every frame"}, "first frame",
                    "What's looked for: the first frame's pattern (no drift), or the frame before's (follows changes, "
                    "drifts)"),
             choice("mode", {"none", "stabilize", "match-move"}, "none",
                    "none: input as it is; stabilize: the features held still; match-move: moved with the features"),
             choice("transform", {"translate", "rotate and scale"}, "translate",
                    "How the input is moved: by the features' average movement, or rotated and scaled too (two or "
                    "more points)"),
             make("reference_frame", Kind::Int, 1, "The frame where the input isn't moved", 0, 1000),
         })
        out.push_back(std::move(spec));
    return out;
}

int TrackerNode::points(double frame) const {
    const auto v = paramAt("points", frame);
    const double n = v ? asNumber(*v, name() + ": points") : 1;
    if (n < 1 || n > kMaxPoints || n != std::round(n)) throw Error(name() + ": points must be 1, 2, 3 or 4");
    return int(n);
}

Affine TrackerNode::motion(double frame, double scale) const {
    auto text = [&](const std::string& key, const std::string& fallback) {
        const auto v = paramAt(key, frame);
        const std::string* s = v ? std::get_if<std::string>(&*v) : nullptr;
        return s ? *s : fallback;
    };
    const std::string mode = text("mode", "none");
    if (mode == "none") return {};
    if (mode != "stabilize" && mode != "match-move")
        throw Error(name() + ": mode must be none, stabilize or match-move, not '" + mode + "'");
    const std::string transform = text("transform", "translate");
    if (transform != "translate" && transform != "rotate and scale")
        throw Error(name() + ": transform must be translate or rotate and scale, not '" + transform + "'");
    const auto refValue = paramAt("reference_frame", frame);
    const double ref = std::round(refValue ? asNumber(*refValue, name() + ": reference_frame") : 1);
    const int n = points(frame);
    if (transform == "rotate and scale" && n < 2) throw Error(name() + ": rotate and scale needs two or more points");

    // Where the points are on the reference frame (p) and now (q), and their middles.
    std::vector<Vec2> p, q;
    Vec2 pm{0, 0}, qm{0, 0};
    for (int i = 0; i < n; ++i) {
        const std::string key = trackParam(i);
        const auto atRef = paramAt(key, ref), now = paramAt(key, frame);
        p.push_back(atRef ? asVec2(*atRef, name() + ": " + key) : Vec2{0, 0});
        q.push_back(now ? asVec2(*now, name() + ": " + key) : Vec2{0, 0});
        for (int k = 0; k < 2; ++k) pm[k] += p.back()[k] / n, qm[k] += q.back()[k] / n;
    }
    // The match-move: the rotation and scale that best fit the points around
    // their middles (least squares), then the middles' movement.
    double c = 1, sn = 0;
    if (transform == "rotate and scale") {
        double dot = 0, cross = 0, norm = 0;
        for (int i = 0; i < n; ++i) {
            const double px = p[i][0] - pm[0], py = p[i][1] - pm[1], qx = q[i][0] - qm[0], qy = q[i][1] - qm[1];
            dot += px * qx + py * qy;
            cross += px * qy - py * qx;
            norm += px * px + py * py;
        }
        if (norm < 1e-9) throw Error(name() + ": rotate and scale needs points in different places on the reference frame");
        c = dot / norm;
        sn = cross / norm;
    }
    Affine m{c, -sn, 0, sn, c, 0};
    const auto moved = m.apply(pm[0], pm[1]);
    m.c = qm[0] - moved[0];
    m.f = qm[1] - moved[1];
    if (mode == "stabilize") {
        if (!m.invertible()) throw Error(name() + ": the points have shrunk to nothing: can't stabilize");
        m = m.inverse();
    }
    if (scale != 1) m = Affine::scale(scale, scale) * m * Affine::scale(1 / scale, 1 / scale);
    return m;
}

namespace {
constexpr auto kFilter = resample::Filter::Cubic;
}  // namespace

ImageInfo TrackerNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    info.dataWindow = resample::mapDataWindow(info.dataWindow, motion(ctx.frame, ctx.scale), kFilter);
    return info;
}

Box TrackerNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    return resample::inputRegion(outputRegion, motion(ctx.frame, ctx.scale), kFilter);
}

Image TrackerNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    return resample::apply(*inputs[0], region, motion(ctx.frame, ctx.scale), kFilter);
}

void TrackerNode::appendHash(Hasher& h, const RenderContext& ctx) const {
    // The tracks at the reference frame (another frame's: not among the
    // parameters hashed already), through the motion they make.
    const Affine m = motion(ctx.frame, ctx.scale);
    for (double v : {m.a, m.b, m.c, m.d, m.e, m.f}) h.add(v);
}

}  // namespace puke
