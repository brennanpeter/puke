#pragma once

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
// config's scene_linear role; see ColorConfig).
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

    // Every compute() opens the file and reads whole rows, so tiling would
    // repeat that work per tile. TODO: allow tiles once there's a file cache.
    bool supportsTiles() const override { return false; }

    // The file's size and modification time, so cached tiles are dropped
    // when the file on disk changes; and the color config.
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

private:
    ImageInfo fileInfo(const RenderContext& ctx) const;
};

}  // namespace puke
