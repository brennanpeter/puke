#pragma once

#include <array>
#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "puke/core/Affine.h"
#include "puke/engine/Snapshot.h"
#include "puke/graph/Curve.h"
#include "puke/graph/Graph.h"
#include "puke/graph/Node.h"

namespace puke {

// A node whose parameters are points followed through the shot by
// tracking: Tracker (features) and PlanarTracker (a surface's corners).
// trackFrames() and the functions below work on either.
class TrackingNode : public Node {
public:
    using Node::Node;
    // How many points are tracked at `frame`; throws Error if that's wrong.
    virtual int points(double frame) const = 0;
    // Point i's parameter.
    virtual std::string pointParam(int i) const = 0;
};

// Follows up to four features of its input through time, and can move the
// input by them: to hold them still (stabilize) or to make something else
// follow them (match-move).
//
// Each track is a parameter: the feature's position, keyed on every frame
// tracked. trackFrames() works them out; puke_gui, Python (Node.track) and
// the MCP server's `track` tool run it and key the result. With four
// points, cornerPinFromTracker() gives a CornerPin that follows them.
//
// Parameters:
//   points           (int, 1)           how many features are tracked (1 to 4)
//   track            (vec2, 0 0)        the first feature's position, in pixels
//   track2 .. track4 (vec2, 0 0)        the others'. For a corner pin, the
//                                       four go round the surface: top left,
//                                       top right, bottom right, bottom left
//   pattern_size     (int, 25)          width of the square around each that's
//                                       looked for on other frames
//   search_size      (int, 75)          width of the square around where it's
//                                       expected that's searched
//   min_score        (double, 0.8)      tracking stops on a frame where a
//                                       feature's best match is worse than
//                                       this (1: perfect)
//   pattern          (choice, "first frame")  what's looked for: the pattern
//                                       on the frame tracking starts from (it
//                                       can't drift, but loses features that
//                                       turn, grow or change), or on "every
//                                       frame", the one before (follows
//                                       changes, but drifts a little a frame)
//   mode             (choice, none)     none: the input as it is;
//                                       stabilize: moved so the features stay
//                                       where they are on the reference frame;
//                                       match-move: moved as they move from there
//   transform        (choice, "translate")  how the input is moved: by the
//                                       features' average movement, or
//                                       "rotate and scale" too (two or more
//                                       points), the best fit to them all
//   reference_frame  (int, 1)           the frame where the input isn't moved.
//                                       puke_gui sets it to the current frame
//                                       when it creates the node.
class TrackerNode : public TrackingNode {
public:
    static constexpr int kMaxPoints = 4;

    std::string description() const override {
        return "Tracks up to four features through the shot; can stabilize the input on them or match-move by them "
               "(translate, or rotate and scale), and gives four tracks to a CornerPin.";
    }
    using TrackingNode::TrackingNode;

    const char* typeName() const override { return "Tracker"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    // Point i's parameter: "track", "track2", "track3" or "track4".
    static std::string trackParam(int i) { return i == 0 ? "track" : "track" + std::to_string(i + 1); }
    std::string pointParam(int i) const override { return trackParam(i); }
    // How many points are tracked at `frame` (1 to 4); throws Error out of range.
    int points(double frame) const override;

    // How the input is moved at `frame`, in pixels at `scale` (identity for
    // mode none). Works inside a render (its snapshot) and outside it (the
    // live parameters), so a viewer can draw the tracks where they end up.
    Affine motion(double frame, double scale = 1) const;

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
    void appendHash(Hasher& h, const RenderContext& ctx) const override;
};

// Where a pattern from one image is in another. `pattern` is the square
// of `patternSize` pixels centred on `from` in `a`; it's looked for at every
// whole-pixel step within `searchSize` of `guess` in `b`, by zero-mean
// normalized cross-correlation of their brightness (so a change in exposure
// doesn't throw it), then to a fraction of a pixel by fitting a parabola
// through the best score and its neighbours. Positions are in pixels (a
// pixel's centre at i + 0.5); the images are sampled bilinearly, and are
// zero outside their regions.
struct PatternMatch {
    Vec2 position{};
    double score = 0;  // -1 to 1; 1 is a perfect match
};
// nullopt, with `why` saying why, if the pattern is flat (nothing to follow)
// or the best match is on the edge of the search area (the feature has
// moved further than that).
std::optional<PatternMatch> findPattern(const Image& a, Vec2 from, const Image& b, Vec2 guess, int patternSize,
                                        int searchSize, std::string* why = nullptr);

// One tracked frame.
struct TrackKey {
    double frame = 0;
    std::vector<Vec2> positions;  // one per point
    double score = 1;             // the worst of the points' matches
};

struct TrackResult {
    // From `first` (where the tracks start: their positions there, score 1)
    // towards `last`, one per frame, as far as it got.
    std::vector<TrackKey> keys;
    // Why it stopped before `last`; empty if it got there.
    std::string stopped;
};

// Tracks `tracker`'s points from frame `first` to `last` (either way),
// starting from where they are at `first`: a Tracker's features, with its
// pattern, search, min_score and pattern parameters, or a PlanarTracker's
// surface (see PlanarTrackerNode.h). Tracking stops at a frame where a
// feature, or the surface, can't be found well enough. Renders the tracker's input at
// full size, with the project's settings; changes nothing (the caller keys
// the result: trackedCurves()). `cancel` stops it between frames, keeping
// what's been tracked (stopped: "cancelled"); `progress` is told each
// frame as it's done.
TrackResult trackFrames(const TrackingNode& tracker, const ProjectSettings& project, int first, int last,
                        const std::atomic<bool>* cancel = nullptr,
                        const std::function<void(const TrackKey&)>& progress = {});

// trackFrames() in two halves, for tracking on another thread (puke_gui):
// planTrack() reads the tracker's parameters at `first` and snapshots its
// input, on the thread that edits the graph, and throws Error where
// trackFrames() would; runTrack() does the tracking, using only the plan.
struct TrackPlan {
    std::string name;  // the tracker's, for messages
    int first = 0, last = 0;
    bool planar = false;       // a PlanarTracker's surface, not features
    std::vector<Vec2> starts;  // one per point
    int patternSize = 25, searchSize = 75;  // features only
    double minScore = 0.8;
    bool everyFrame = false;  // the pattern from the frame before, not the first
    std::shared_ptr<const Snapshot> input;
    std::shared_ptr<const Snapshot> matte;  // a PlanarTracker's matte input, or null
};
TrackPlan planTrack(const TrackingNode& tracker, int first, int last);
TrackResult runTrack(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel = nullptr,
                     const std::function<void(const TrackKey&)>& progress = {});

// The tracker's point parameters with `result` keyed in (linear), as
// (parameter, curve) pairs, for the caller to set.
std::vector<std::pair<std::string, Curve>> trackedCurves(const TrackingNode& tracker, const TrackResult& result);

// A CornerPin that moves what's under the four points on the tracker's
// reference frame as they move: `from` the points there, `to` the points
// (their curves, or their values if they're not animated). Throws Error
// unless the tracker has four points.
struct CornerPinKeys {
    std::array<Vec2, 4> from{};
    std::array<Curve, 4> to{};
};
CornerPinKeys cornerPinFromTracker(const TrackingNode& tracker);

}  // namespace puke
