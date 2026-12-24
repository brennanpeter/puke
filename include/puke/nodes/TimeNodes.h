#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Nodes that show their input at other frames than the one rendering (see
// Node::inputFrames). Reading a frame outside a Read's range gets what its
// "outside" parameter says (the nearest frame, by default).

// Shows its input `offset` frames later: at frame f, the input's frame
// f - offset. A negative offset shows later frames earlier.
//
// Parameters:
//   offset  (int, 0)  frames to delay the input by
class TimeOffsetNode : public Node {
public:
    std::string description() const override {
        return "Shifts its input in time: at frame f it shows the input's frame f - offset.";
    }
    using Node::Node;

    const char* typeName() const override { return "TimeOffset"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// Shows one frame of its input on every frame: a still.
//
// Parameters:
//   frame  (int, 1)  the input's frame to show. puke_gui sets it to the
//                    current frame when it creates the node.
class FrameHoldNode : public Node {
public:
    std::string description() const override {
        return "Holds one frame of its input, showing it on every frame.";
    }
    using Node::Node;

    const char* typeName() const override { return "FrameHold"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// Averages its input over neighbouring frames: at frame f, frames
// f - before to f + after, equally weighted. Smooths flicker and grain, and
// smears anything that moves.
//
// Parameters:
//   before  (int, 1)  frames before the current one to include
//   after   (int, 1)  frames after it to include
//
// The output covers every frame's data window, with the current frame's
// channels and display window; a channel a frame lacks counts as zero there.
class FrameBlendNode : public Node {
public:
    std::string description() const override {
        return "Averages its input over neighbouring frames, to smooth flicker or grain.";
    }
    using Node::Node;

    const char* typeName() const override { return "FrameBlend"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
