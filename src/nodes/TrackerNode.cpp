#include "puke/nodes/TrackerNode.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "Resample.h"
#include "Specs.h"
#include "puke/engine/Engine.h"
#include "puke/engine/Snapshot.h"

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

TrackPlan planTrack(const TrackerNode& tracker, int first, int last) {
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
    const auto trackAt = value("track");
    plan.start = trackAt ? asVec2(*trackAt, tracker.name() + ": track") : Vec2{0, 0};
    plan.patternSize = static_cast<int>(std::lround(number("pattern_size", 25)));
    plan.searchSize = static_cast<int>(std::lround(number("search_size", 75)));
    plan.minScore = number("min_score", 0.8);
    if (plan.patternSize < 3) throw Error(tracker.name() + ": pattern_size must be at least 3");
    if (plan.searchSize <= plan.patternSize + 1)
        throw Error(tracker.name() + ": search_size must be bigger than pattern_size");
    plan.input = std::make_shared<const Snapshot>(Snapshot::of(*input));
    return plan;
}

TrackResult runTrack(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel,
                     const std::function<void(const TrackKey&)>& progress) {
    const int first = plan.first, last = plan.last;
    const Vec2 start = plan.start;
    TrackResult result;
    result.keys.push_back({double(first), start, 1});
    if (progress) progress(result.keys.back());

    const Snapshot& snap = *plan.input;
    Engine engine;
    // Around `p`, `radius` pixels each way, plus a pixel for bilinear sampling.
    auto around = [](Vec2 p, int radius) {
        return Box{static_cast<int>(std::floor(p[0])) - radius - 1, static_cast<int>(std::floor(p[1])) - radius - 1,
                   static_cast<int>(std::floor(p[0])) + radius + 2, static_cast<int>(std::floor(p[1])) + radius + 2};
    };
    const Image patternImage = engine.render(snap, project.context(first), around(start, plan.patternSize / 2 + 1));

    const int step = last >= first ? 1 : -1;
    Vec2 position = start, velocity{0, 0};
    for (int f = first + step; f != last + step; f += step) {
        if (cancel && cancel->load(std::memory_order_relaxed)) {
            result.stopped = "cancelled";
            break;
        }
        const Vec2 guess{position[0] + velocity[0], position[1] + velocity[1]};
        const Image image = engine.render(snap, project.context(f), around(guess, plan.searchSize / 2 + 1));
        std::string why;
        const auto match = findPattern(patternImage, start, image, guess, plan.patternSize, plan.searchSize, &why);
        if (!match) {
            result.stopped = "frame " + std::to_string(f) + ": " + why;
            break;
        }
        if (match->score < plan.minScore) {
            char score[32];
            std::snprintf(score, sizeof score, "%.2f", match->score);
            result.stopped = "frame " + std::to_string(f) + ": the best match scored " + score +
                             ", below min_score (the feature may be hidden, blurred or changed too much)";
            break;
        }
        velocity = {match->position[0] - position[0], match->position[1] - position[1]};
        position = match->position;
        result.keys.push_back({double(f), position, match->score});
        if (progress) progress(result.keys.back());
    }
    return result;
}

TrackResult trackFrames(const TrackerNode& tracker, const ProjectSettings& project, int first, int last,
                        const std::atomic<bool>* cancel, const std::function<void(const TrackKey&)>& progress) {
    return runTrack(planTrack(tracker, first, last), project, cancel, progress);
}

// --- the node

std::vector<ParamSpec> TrackerNode::paramSpecs() const {
    using namespace specs;
    return {
        make("track", Kind::Vec2, Vec2{0, 0}, "The tracked feature's position, in pixels (keyed by tracking)", 0, 2000),
        make("pattern_size", Kind::Int, 25, "Width of the square around the feature that's followed, in pixels", 5,
             101),
        make("search_size", Kind::Int, 75, "Width of the square searched on each frame, in pixels", 11, 301),
        make("min_score", Kind::Double, 0.8, "Tracking stops where the best match scores less (1 is perfect)"),
        choice("mode", {"none", "stabilize", "match-move"}, "none",
               "none: input as it is; stabilize: the feature held still; match-move: moved with the feature"),
        make("reference_frame", Kind::Int, 1, "The frame where the input isn't moved", 0, 1000),
    };
}

Vec2 TrackerNode::offset(const RenderContext& ctx) const {
    const auto mode = param<std::string>("mode", "none");
    if (mode == "none") return {0, 0};
    if (mode != "stabilize" && mode != "match-move")
        throw Error(name() + ": mode must be none, stabilize or match-move, not '" + mode + "'");
    const double ref = std::round(numberParam("reference_frame", 1));
    const auto atRef = paramAt("track", ref);
    const Vec2 from = atRef ? asVec2(*atRef, name() + ": track") : Vec2{0, 0};
    const Vec2 now = vec2Param("track", {0, 0});
    const double sign = mode == "stabilize" ? -1 : 1;
    return {sign * (now[0] - from[0]) * ctx.scale, sign * (now[1] - from[1]) * ctx.scale};
}

namespace {
Affine moveBy(Vec2 d) { return Affine::translate(d[0], d[1]); }
constexpr auto kFilter = resample::Filter::Cubic;
}  // namespace

ImageInfo TrackerNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    info.dataWindow = resample::mapDataWindow(info.dataWindow, moveBy(offset(ctx)), kFilter);
    return info;
}

Box TrackerNode::inputRegion(const RenderContext& ctx, int, const Box& outputRegion) const {
    return resample::inputRegion(outputRegion, moveBy(offset(ctx)), kFilter);
}

Image TrackerNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    return resample::apply(*inputs[0], region, moveBy(offset(ctx)), kFilter);
}

void TrackerNode::appendHash(Hasher& h, const RenderContext& ctx) const {
    // The track at the reference frame (another frame's: not among the
    // parameters hashed already).
    const Vec2 d = offset(ctx);
    h.add(d[0]).add(d[1]);
}

}  // namespace puke
