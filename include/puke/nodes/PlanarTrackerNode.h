#pragma once

#include "puke/nodes/TrackerNode.h"

namespace puke {

// Follows a flat surface through the shot (a screen, a sign, a wall, a
// table top) by its four corners, for a CornerPin to pin something onto
// it.
//
// Where a Tracker follows a small square around each point, this follows
// every pixel inside the four corners at once: on each frame it finds the
// perspective warp that best lines the surface up with how it looked
// (matching brightness and contrast too), coarse to fine, so it can
// follow surfaces with little detail, ones that turn and change shape, and
// ones whose corners can't be tracked themselves (off the frame, or in
// front of something else).
//
// Input 1 (optional, "matte"): what passes in front of the surface (a
// person, a hand), as alpha, for instance a Roto. Wherever its alpha is
// 0.5 or more on a frame, those pixels are left out of the match, so the
// surface is followed by what can still be seen of it. Where that's too
// little to tell its shape from (a strip beside someone in front), its
// shape is kept, only moved, turned and scaled, until it's seen well again.
//
// It passes its input through untouched. trackFrames() keys the corners;
// puke_gui (the viewer's Track buttons), Python (Node.track) and the MCP
// server's `track` tool run it, and cornerPinFromTracker() makes a
// CornerPin following them (invert it to stabilize the surface instead).
//
// Parameters:
//   corner1 .. corner4  (vec2)        the surface's corners, in pixels, going
//                                     round it: top left, top right, bottom
//                                     right, bottom left (keyed by tracking).
//                                     The pixels inside are what's followed,
//                                     so they should all be on the surface
//                                     (they can be inside its edges)
//   min_score  (double, 0.8)          tracking stops on a frame where the
//                                     surface matches worse than this (the
//                                     correlation of its pixels, 1: perfect)
//   pattern    (choice, "first frame")  what's matched: the surface as it is
//                                     on the frame tracking starts from (no
//                                     drift), or on "every frame", the one
//                                     before (follows changes in light or
//                                     focus, but drifts a little a frame)
//   reference_frame (int, 1)          the frame a CornerPin made from it
//                                     changes nothing on. puke_gui sets it to
//                                     the current frame when it creates the node.
class PlanarTrackerNode : public TrackingNode {
public:
    std::string description() const override {
        return "Tracks a flat surface (a screen, a sign, a wall) by every pixel inside its four corners, in "
               "perspective, leaving out what a matte covers, and gives the corners to a CornerPin.";
    }
    using TrackingNode::TrackingNode;

    const char* typeName() const override { return "PlanarTracker"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    bool inputOptional(int index) const override { return index == 1; }
    std::string inputLabel(int index) const override { return index == 1 ? "matte" : ""; }

    static std::string cornerParam(int i) { return "corner" + std::to_string(i + 1); }
    std::string pointParam(int i) const override { return cornerParam(i); }
    int points(double) const override { return 4; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    // The matte is only for tracking: nothing of it is rendered.
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// Throws Error (naming `name`) unless the four corners go round a
// four-sided shape, in order, with no sides crossing.
void checkSurface(const std::string& name, const std::vector<Vec2>& corners);

// runTrack() for a PlanarTracker's plan.
TrackResult trackSurface(const TrackPlan& plan, const ProjectSettings& project, const std::atomic<bool>* cancel,
                         const std::function<void(const TrackKey&)>& progress);

}  // namespace puke
