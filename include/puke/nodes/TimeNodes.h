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

// Motion blur: averages its input over the shutter, at `samples` times
// spread evenly across it (each the middle of an equal slice). Anything
// animated upstream (a Transform, a Roto shape, a Tracker's match-move) is
// evaluated at each of those times, so it smears along its motion.
//
// A Read gives its nearest whole frame at a time between frames, so a plate
// upstream holds still as long as every sample rounds to the frame being
// rendered: a shutter up to 1 centred, or up to 0.5 starting or ending
// there. Beyond that it shows two frames at once; plates have their own
// motion blur, so it's usually best to blur only what's animated, before
// merging it over the plate.
//
// Parameters:
//   samples         (int, 10)          times averaged; more is smoother and slower
//   shutter         (double, 0.5)      how long the shutter is open, in frames
//   shutter_offset  (choice, centred)  where it's open: centred on the frame,
//                                      starting at it, or ending at it
//
// The output covers every sample's data window, with the current frame's
// channels and display window; a channel a sample lacks counts as zero
// there.
class TimeBlurNode : public Node {
public:
    std::string description() const override {
        return "Motion blur: averages its input over the shutter, so anything animated upstream smears along its motion.";
    }
    using Node::Node;

    const char* typeName() const override { return "TimeBlur"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// Changes its input's speed: slow motion, fast motion, or any timing keyed
// by hand. In speed mode, the project's first frame shows the input's first
// frame, and the input moves `speed` frames for every frame after that (an
// animated speed adds up as it changes); in frame mode, `frame` says which
// of the input's frames to show (key it to retime). Between the input's
// frames, the nearest one, or the two either side blended by how close
// each is.
//
// Parameters:
//   mode    (choice, speed)  "speed" or "frame"
//   speed   (double, 1)      input frames per frame: 0.5 is half speed, 2
//                            double, negative plays backwards
//   frame   (double, 1)      frame mode: the input's frame to show
//   filter  (choice, blend)  between frames: "nearest", "blend" or "motion"
//
// The input's frames between which it blends are rendered whole, and a
// Read upstream gives its nearest file for a time between frames, so the
// blend is of two whole frames: it dissolves rather than follows motion.
//
// "motion" follows it instead: with motion vectors of the same input (a
// MotionVectors on it) in input 2, each of the two frames is moved part
// of the way along the motion to the time between them before they're
// blended, so a moving thing lands where it would be in between rather
// than showing twice. Where the vectors are wrong (things appearing from
// behind others, fast blurry motion) it can tear or smear.
class RetimeNode : public Node {
public:
    std::string description() const override {
        return "Retimes its input: slow or fast motion by a speed, or any timing by keying the frame to show.";
    }
    using Node::Node;

    const char* typeName() const override { return "Retime"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    bool inputOptional(int index) const override { return index == 1; }
    std::string inputLabel(int index) const override { return index == 1 ? "vectors" : ""; }

    // The input's time shown at ctx.frame (between frames, before filtering).
    double sourceTime(const RenderContext& ctx) const;

    std::vector<double> inputFrames(const RenderContext& ctx, int index) const override;
    // The blend's weights depend on where between two frames the time
    // falls, which the inputs' keys don't cover.
    void appendHash(Hasher& h, const RenderContext& ctx) const override;
    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;

private:
    // The input's frames to show at ctx.frame, and how much of each.
    struct Blend {
        std::vector<double> frames;
        std::vector<float> weights;
        bool motion = false;  // follow the vectors between them
    };
    Blend blend(const RenderContext& ctx) const;
};

}  // namespace puke
