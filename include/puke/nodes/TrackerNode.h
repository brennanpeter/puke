#pragma once

#include <atomic>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "puke/engine/Snapshot.h"
#include "puke/graph/Graph.h"
#include "puke/graph/Node.h"

namespace puke {

// Follows one feature of its input through time, and can move the input by
// the track: to hold the feature still (stabilize) or to make something
// else follow it (match-move).
//
// The track itself is the `track` parameter: the feature's position, keyed
// on every frame tracked. trackFrames() works it out; puke_gui, Python
// (Node.track) and the MCP server's `track` tool run it and key the result.
//
// Parameters:
//   track            (vec2, 0 0)        the feature's position, in pixels
//   pattern_size     (int, 25)          width of the square around it that's
//                                       looked for on other frames
//   search_size      (int, 75)          width of the square around where it's
//                                       expected that's searched
//   min_score        (double, 0.8)      tracking stops on a frame whose best
//                                       match is worse than this (1: perfect)
//   mode             (choice, none)     none: the input as it is;
//                                       stabilize: moved so the feature stays
//                                       where it is on the reference frame;
//                                       match-move: moved as the feature moves
//                                       from there
//   reference_frame  (int, 1)           the frame where the input isn't moved.
//                                       puke_gui sets it to the current frame
//                                       when it creates the node.
class TrackerNode : public Node {
public:
    std::string description() const override {
        return "Tracks a feature through the shot, and can stabilize the input on it or match-move by it.";
    }
    using Node::Node;

    const char* typeName() const override { return "Tracker"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    // How far the input is moved at the frame being rendered, in pixels at
    // `scale`. Only inside a render, as it reads the track at the reference
    // frame with paramAt().
    Vec2 offset(const RenderContext& ctx) const;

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
    Vec2 position{};
    double score = 1;
};

struct TrackResult {
    // From `first` (where the track starts: its position there, score 1)
    // towards `last`, one per frame, as far as it got.
    std::vector<TrackKey> keys;
    // Why it stopped before `last`; empty if it got there.
    std::string stopped;
};

// Tracks `tracker`'s feature from frame `first` to `last` (either way),
// starting from its `track` at `first`, with its pattern, search and
// min_score parameters. The pattern is always the one at `first`, so the
// track doesn't drift; tracking stops at a frame where the feature can't be
// found well enough. Renders the tracker's input at full size, with the
// project's settings; changes nothing (the caller keys the result).
// `cancel` stops it between frames, keeping what's been tracked (stopped:
// "cancelled"); `progress` is told each frame as it's done.
TrackResult trackFrames(const TrackerNode& tracker, const ProjectSettings& project, int first, int last,
                        const std::atomic<bool>* cancel = nullptr,
                        const std::function<void(const TrackKey&)>& progress = {});

// trackFrames() in two halves, for tracking on another thread (puke_gui):
// planTrack() reads the tracker's parameters at `first` and snapshots its
// input, on the thread that edits the graph, and throws Error where
// trackFrames() would; runTrack() does the tracking, using only the plan.
struct TrackPlan {
    std::string name;  // the tracker's, for messages
    int first = 0, last = 0;
    Vec2 start{};
    int patternSize = 25, searchSize = 75;
    double minScore = 0.8;
    std::shared_ptr<const Snapshot> input;
};
TrackPlan planTrack(const TrackerNode& tracker, int first, int last);
TrackResult runTrack(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel = nullptr,
                     const std::function<void(const TrackKey&)>& progress = {});

}  // namespace puke
