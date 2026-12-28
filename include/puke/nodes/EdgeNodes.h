#pragma once

#include "puke/graph/Node.h"

namespace puke {

// Shrinks (erodes) or grows (dilates) an image: each pixel becomes the
// smallest (or largest) value within `size` pixels of it, in a circle. For
// mattes: pull a key's edge in off a fringe, or push a garbage matte out.
//
// Parameters:
//   size  (double, 1)  how far, in pixels: positive shrinks, negative grows;
//                      fractions blend between whole pixels, so it can be
//                      animated smoothly
//
// Every channel is eroded alike: erode a matte before copying it into
// alpha. The frame's edges are extended outwards, so a matte touching the
// edge of frame isn't eaten in from it; inside the frame, outside the data
// window is black as everywhere. Growing grows the data window.
class ErodeNode : public Node {
public:
    std::string description() const override {
        return "Shrinks (positive size) or grows (negative size) an image, mattes especially, by a number of pixels.";
    }
    using Node::Node;

    const char* typeName() const override { return "Erode"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

// The background's light spilling over a keyed foreground's edges, as it
// does around anything filmed in front of a bright background: the
// background blurred, kept just inside the foreground's edge, and added to
// it. Makes a key sit in its new background.
//
// Inputs: 0 "fg" (premultiplied, with alpha: the keyed element), 1 "bg"
// (the background it goes over).
//
// Parameters:
//   size       (double, 20)  how far the light reaches in from the edge, in
//                            pixels (the blur of the background and the
//                            edge)
//   intensity  (double, 1)   how strong it is
//
// The output is the foreground with the wrap added (its alpha unchanged):
// Merge it over the background as the foreground was. The wrap is
// blur(bg) * a * (1 - blur(a)) * intensity: strongest at the edge, nothing
// deep inside or outside. The frame's edges are extended outwards, so a
// foreground running off the frame (an actor's body at the bottom) gets
// no wrap along it.
class LightWrapNode : public Node {
public:
    std::string description() const override {
        return "Spills the background's light over a keyed foreground's edges (blurred, just inside its alpha), so "
               "it sits in the background. Merge the result over the background.";
    }
    using Node::Node;

    const char* typeName() const override { return "LightWrap"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 2; }
    bool inputOptional(int index) const override { return index == 1; }
    std::string inputLabel(int index) const override { return index == 0 ? "fg" : "bg"; }

    ImageInfo computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const override;
    Box inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const override;
    Image compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const override;
};

}  // namespace puke
