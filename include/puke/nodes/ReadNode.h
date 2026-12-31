#pragma once

#include <atomic>
#include <optional>
#include <string>

#include "puke/graph/Node.h"

namespace puke {

// Whether this is a file OpenImageIO can read: it exists and some reader
// takes it (by its extension, or failing that by its contents).
bool isImageFile(const std::string& path);

// Reads an image or image sequence from disk via OpenImageIO.
//
// Parameters:
//   file      (string, required)  path, may contain a frame token: plate.####.exr
//   first     (int, optional)     first frame of the sequence
//   last      (int, optional)     last frame of the sequence
//   outside   (string, "hold")    frames outside [first, last]: "hold", "black" or "error"
//   colorspace (string, "auto")   the file's color space (or an OCIO role). "auto":
//                                 float and half files by their chromaticities (EXR)
//                                 when they're linear Rec.709, ACEScg or ACES2065-1,
//                                 otherwise the project's default for float files
//                                 (RenderContext::floatColorSpace, linear Rec.709
//                                 unless changed); integer files (8-, 16-bit) are
//                                 sRGB, via the config's "matte_paint" role.
//
// Pixels are returned as float32, converted into the working space (the
// config's scene_linear role; see ColorConfig). Only R, G and B are
// converted; other channels (alpha, depth, render passes) are as stored.
//
// Multi-part EXRs (Blender 5 writes each render pass as a part) read as
// one image: the parts with the same data window as the first, their
// channels one after another.
//
// Blender's multilayer EXRs ("ViewLayer.Combined.R", "ViewLayer.Shadow
// Catcher.R", ...) read with the Combined pass as R, G, B and A, and the
// other passes without the view layer's name ("Shadow Catcher.R") when
// there's only one view layer.
class ReadNode : public Node {
public:
    std::string description() const override {
        return "Reads an image or image sequence from disk (EXR, PNG, JPEG, TIFF, DPX, ...), converting it to the working color space.";
    }
    using Node::Node;

    const char* typeName() const override { return "Read"; }
    std::vector<ParamSpec> paramSpecs() const override;
    int maxInputs() const override { return 0; }

    ImageInfo computeInfo(const RenderContext& ctx,
                          std::span<const ImageInfo* const> inputs) const override;
    // Full-size pixels of `region`, in the working space.
    Image readRegion(const RenderContext& ctx, const Box& region) const;
    Image compute(const RenderContext& ctx, const Box& region,
                  std::span<const Image* const> inputs) const override;

    // Files are read a whole row at a time, so tiles are bands of rows: the
    // engine reads them in parallel, decoding and converting each row once.
    bool tilesAreRows() const override { return true; }

    // The file's size and modification time, so cached tiles are dropped
    // when the file on disk changes; the color config; and how many times
    // it's been reloaded.
    void appendHash(Hasher& h, const RenderContext& ctx) const override;
    // The frame only matters through the file it picks, which appendHash()
    // adds, so frames that read the same file (held ones) share tiles.
    bool dependsOnFrame() const override { return false; }

    // The file path that would be read for this context, or "" if the frame
    // is outside the range and `outside` is "black".
    std::string resolvePath(const RenderContext& ctx) const;

    // What "auto" chose for the file this context reads, and why, so a user
    // interface can show it. Empty when colorspace isn't "auto" or no file is
    // read (outside the range, with outside "black"). Throws if the file
    // can't be opened.
    struct AutoColorSpace {
        std::string colorspace;  // as given to the config (may be a role)
        std::string reason;      // "the file's chromaticities", ...
    };
    std::optional<AutoColorSpace> autoColorSpace(const RenderContext& ctx) const;

    // Reads its files from disk again on the next render, even ones that
    // look unchanged (the same size and time: a network drive's coarse
    // times, a copy that kept the old ones). Renders made before it are
    // left alone; it changes this node's hash, so their cached tiles aren't
    // used again, and no file opened before it is reused.
    void reload();

private:
    ImageInfo fileInfo(const RenderContext& ctx) const;
    std::atomic<unsigned> reloads_{0};
};

}  // namespace puke
