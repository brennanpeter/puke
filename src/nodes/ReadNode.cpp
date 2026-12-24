#include "puke/nodes/ReadNode.h"

#include "Specs.h"

#include "puke/color/ColorConfig.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <optional>
#include <vector>

#include <OpenImageIO/imageio.h>

#include "puke/core/FramePattern.h"

namespace puke {
namespace {

namespace OIIO = OIIO_NAMESPACE;

// Between frames, a Read gives the nearest whole frame: a plate holds still
// under motion blur (it has its own), and blending frames is for a retime.
int wholeFrame(double frame) { return static_cast<int>(std::floor(frame + 0.5)); }

struct OpenedFile {
    std::unique_ptr<OIIO::ImageInput> in;
    OIIO::ImageSpec spec;
};

OpenedFile openFile(const std::string& nodeName, const std::string& path) {
    auto in = OIIO::ImageInput::open(path);
    if (!in) throw Error(nodeName + ": cannot open '" + path + "': " + OIIO::geterror());
    OpenedFile f{std::move(in), {}};
    f.spec = f.in->spec();
    if (f.spec.deep) throw Error(nodeName + ": deep images are not supported yet: " + path);
    if (f.spec.depth > 1) throw Error(nodeName + ": volume images are not supported: " + path);
    return f;
}

ImageInfo infoFromSpec(const OIIO::ImageSpec& s) {
    ImageInfo info;
    info.dataWindow = {s.x, s.y, s.x + s.width, s.y + s.height};
    info.displayWindow = {s.full_x, s.full_y, s.full_x + s.full_width, s.full_y + s.full_height};
    info.channels.assign(s.channelnames.begin(), s.channelnames.end());
    return info;
}

// What "auto" means for a file: float files by their chromaticities, or
// the project's default when they have none (or ones not known here);
// integer files are display-referred, so sRGB.
ReadNode::AutoColorSpace chooseAuto(const OIIO::ImageSpec& spec, const std::string& floatDefault) {
    if (!spec.format.is_floating_point()) return {"matte_paint", "an integer file, so sRGB"};
    const auto* chroma = spec.find_attribute("chromaticities", OIIO::TypeDesc(OIIO::TypeDesc::FLOAT, 8));
    if (!chroma) return {floatDefault, "the file doesn't say, so the project's default for float files"};
    ColorConfig::Chromaticities xy;
    std::memcpy(xy.data(), chroma->data(), sizeof(xy));
    if (auto known = ColorConfig::current()->colorSpaceWithChromaticities(xy)) return {*known, "the file's chromaticities"};
    return {floatDefault, "puke has no color space for the file's chromaticities, so the project's default for float files"};
}

}  // namespace

std::optional<ReadNode::AutoColorSpace> ReadNode::autoColorSpace(const RenderContext& ctx) const {
    if (param<std::string>("colorspace", "auto") != "auto") return std::nullopt;
    const std::string path = resolvePath(ctx);
    if (path.empty()) return std::nullopt;
    return chooseAuto(openFile(name(), path).spec, ctx.floatColorSpace);
}

bool isImageFile(const std::string& path) {
    const bool known = OIIO::ImageInput::create(path) != nullptr;
    if (!known) (void)OIIO::geterror();  // don't leave the message for someone else
    return known;
}

std::string ReadNode::resolvePath(const RenderContext& ctx) const {
    const auto pattern = param<std::string>("file");
    int frame = wholeFrame(ctx.frame);

    if (hasParam("first") && hasParam("last")) {
        const int first = param<int>("first");
        const int last = param<int>("last");
        if (frame < first || frame > last) {
            const auto outside = param<std::string>("outside", "hold");
            if (outside != "hold" && outside != "black" && outside != "error")
                throw Error(name() + ": outside must be hold, black or error, not '" + outside + "'");
            if (outside == "black") return {};
            if (outside == "error")
                throw Error(name() + ": frame " + std::to_string(frame) + " is outside " +
                            std::to_string(first) + "-" + std::to_string(last));
            frame = std::clamp(frame, first, last);  // "hold"
        }
    }
    return ctx.filePath(expandFramePattern(pattern, frame));
}

ImageInfo ReadNode::fileInfo(const RenderContext& ctx) const {
    auto path = resolvePath(ctx);
    if (path.empty()) {
        // Black frame outside the range: borrow the format from the first frame.
        RenderContext firstCtx = ctx;
        firstCtx.frame = param<int>("first");
        auto info = infoFromSpec(openFile(name(), resolvePath(firstCtx)).spec);
        info.dataWindow = {};
        return info;
    }
    return infoFromSpec(openFile(name(), path).spec);
}

void ReadNode::appendHash(Hasher& h, const RenderContext& ctx) const {
    const std::string path = resolvePath(ctx);
    h.add(path);
    if (path.empty()) return;
    // If the file can't be stat'ed, hash nothing more: compute() will report
    // the real error when it tries to open it.
    std::error_code ec;
    const auto size = std::filesystem::file_size(path, ec);
    if (!ec) h.add(static_cast<std::uint64_t>(size));
    const auto mtime = std::filesystem::last_write_time(path, ec);
    if (!ec) h.add(static_cast<long long>(mtime.time_since_epoch().count()));
    h.add(ColorConfig::current()->hash());
    h.add(ctx.floatColorSpace);
}

ImageInfo ReadNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const>) const {
    ImageInfo info = fileInfo(ctx);
    info.dataWindow = info.dataWindow.scaled(ctx.scale);  // proxy: the file shrunk
    info.displayWindow = info.displayWindow.scaled(ctx.scale);
    return info;
}

Image ReadNode::compute(const RenderContext& ctx, const Box& region,
                        std::span<const Image* const> inputs) const {
    if (ctx.scale == 1) return readRegion(ctx, region);
    // Proxy: read the full-size pixels under the region, then average them
    // down (in the working space, so averaging happens in linear light).
    const Box full = region.scaled(1 / ctx.scale);
    (void)inputs;
    return downscale(readRegion(ctx, full), region, ctx.scale);
}

Image ReadNode::readRegion(const RenderContext& ctx, const Box& region) const {
    auto path = resolvePath(ctx);
    if (path.empty()) return Image(region, fileInfo(ctx).channels);  // all zeros

    OpenedFile f = openFile(name(), path);
    const ImageInfo fi = infoFromSpec(f.spec);
    const int nch = f.spec.nchannels;

    Image out(region, fi.channels);
    const Box want = region.intersect(fi.dataWindow);
    if (want.empty()) return out;

    // Files hold whole rows (or whole rows of tiles), so read the rows of
    // the file's data window that the region covers, then keep its columns.
    // When the region spans the data window's width, read straight into it.
    const Box& dw = fi.dataWindow;
    bool ok;
    if (f.spec.tile_width == 0 && region.x0 <= dw.x0 && region.x1 >= dw.x1) {
        ok = f.in->read_scanlines(0, 0, want.y0, want.y1, 0, 0, nch, OIIO::TypeDesc::FLOAT, out.pixel(dw.x0, want.y0),
                                  OIIO::AutoStride, static_cast<OIIO::stride_t>(out.rowStride() * sizeof(float)));
    } else {
        // Tiled files: the rows of tiles covering the wanted rows (tiles
        // start at the data window's corner; the last may be cut short).
        Box rows{dw.x0, want.y0, dw.x1, want.y1};
        if (const int th = f.spec.tile_height; f.spec.tile_width > 0 && th > 0) {
            rows.y0 = dw.y0 + (want.y0 - dw.y0) / th * th;
            rows.y1 = std::min(dw.y1, dw.y0 + (want.y1 - dw.y0 + th - 1) / th * th);
        }
        std::vector<float> buf(static_cast<std::size_t>(rows.area()) * nch);
        ok = f.spec.tile_width > 0
                 ? f.in->read_tiles(0, 0, rows.x0, rows.x1, rows.y0, rows.y1, 0, 1, 0, nch, OIIO::TypeDesc::FLOAT,
                                    buf.data())
                 : f.in->read_scanlines(0, 0, rows.y0, rows.y1, 0, 0, nch, OIIO::TypeDesc::FLOAT, buf.data());
        if (ok) {
            const std::size_t copyBytes = static_cast<std::size_t>(want.width()) * nch * sizeof(float);
            for (int y = want.y0; y < want.y1; ++y) {
                const float* src =
                    buf.data() + (static_cast<std::size_t>(y - rows.y0) * rows.width() + (want.x0 - rows.x0)) * nch;
                std::memcpy(out.pixel(want.x0, y), src, copyBytes);
            }
        }
    }
    if (!ok) throw Error(name() + ": failed reading '" + path + "': " + f.in->geterror());

    // Into the working space.
    std::string colorspace = param<std::string>("colorspace", "auto");
    if (colorspace == "auto") colorspace = chooseAuto(f.spec, ctx.floatColorSpace).colorspace;
    try {
        ColorConfig::current()->convert(out, colorspace, "scene_linear", want);
    } catch (const Error& e) {
        throw Error(name() + ": " + e.what());
    }
    return out;
}

std::vector<ParamSpec> ReadNode::paramSpecs() const {
    using namespace specs;
    return {
        make("file", Kind::File, std::string(), "Image or sequence; frame tokens: #### %04d @@@"),
        optional(make("first", Kind::Int, 1, "First frame of the sequence", 0, 2000)),
        optional(make("last", Kind::Int, 1, "Last frame of the sequence", 0, 2000)),
        choice("outside", {"hold", "black", "error"}, "hold", "Frames outside first..last"),
        colorSpace("colorspace", "auto", "The file's color space (auto: float files by their chromaticities, else the project's float default; integer files sRGB)", true),
    };
}

}  // namespace puke
