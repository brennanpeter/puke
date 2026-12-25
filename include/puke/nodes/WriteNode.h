#pragma once

#include <string>

#include "puke/engine/Engine.h"
#include "puke/graph/Node.h"

namespace puke {

// Writes its input to disk via OpenImageIO.
//
// Parameters:
//   file         (string, required)  output path, may contain a frame token: out.####.exr
//   datatype     (string, "half")    "float", "half", "uint8" or "uint16"
//   compression  (string, optional)  passed to the writer, e.g. "zip", "piz", "dwaa" for EXR
//   colorspace   (string, "auto")    color space (or OCIO role) to write in. "auto": float
//                                    and half files get the project's float color space
//                                    (RenderContext::floatColorSpace, linear Rec.709 unless
//                                    changed), what Read's auto reads untagged float files
//                                    as; integer files (8-, 16-bit) get sRGB, via the
//                                    "matte_paint" role.
//                                    Decided by what the format actually writes: PNG asked
//                                    for "half" writes integers, so gets sRGB.
//
// Formats with data windows (EXR, TIFF) get the input's data window and
// display window. Those without (PNG, JPEG) get the display window, as a
// frame at 0,0: overscan outside it is cropped, black fills the rest.
//
// Files are written to "<path>.partial" and renamed into place when complete,
// so an interrupted render never leaves a truncated frame behind.
class WriteNode : public Node {
public:
    std::string description() const override {
        return "Writes its input to disk (EXR, PNG, ...), one file per frame, when the Write node is executed (rendered).";
    }
    using Node::Node;

    const char* typeName() const override { return "Write"; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 1; }

    // Pass-through: a Write node can sit in the middle of a graph.
    ImageInfo computeInfo(const RenderContext&,
                          std::span<const ImageInfo* const> inputs) const override {
        return *inputs[0];
    }
    Image compute(const RenderContext&, const Box& region,
                  std::span<const Image* const> inputs) const override {
        return cropped(*inputs[0], region);
    }

    // Renders the input's full data window for this frame and writes the file.
    // Returns the path that was written.
    std::string execute(Engine& engine, const RenderContext& ctx) const;
    // The same from a snapshot whose output is this node, taken earlier on
    // the editing thread: renders and writes what the graph was then, on any
    // thread, while the graph goes on being edited.
    std::string execute(Engine& engine, const Snapshot& snapshot, const RenderContext& ctx) const;
};

}  // namespace puke
