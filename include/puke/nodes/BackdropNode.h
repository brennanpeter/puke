#pragma once

#include "puke/graph/Node.h"

namespace puke {

// A labelled, colored box behind a group of nodes in the node graph, for
// organizing a script (like Nuke's BackdropNode). It has no inputs and its
// output is empty; it only exists for the editor.
//
// Parameters:
//   label  (string, "")                 text shown in the box's title bar
//   color  (color, 0.27 0.30 0.36 1)    fill color
//   size   (vec2, 400 250)              width and height in graph units;
//                                       position() is its top-left corner
class BackdropNode : public Node {
public:
    std::string description() const override {
        return "A colored box in the node graph for grouping and labelling nodes. It has no inputs and renders nothing.";
    }
    using Node::Node;

    const char* typeName() const override { return "Backdrop"; }
    bool dependsOnFrame() const override { return false; }
    std::vector<ParamSpec> paramSpecs() const override;

    ImageInfo computeInfo(const RenderContext&, std::span<const ImageInfo* const>) const override { return {}; }
    Image compute(const RenderContext&, const Box& region, std::span<const Image* const>) const override {
        return Image(region, {});
    }
};

}  // namespace puke
