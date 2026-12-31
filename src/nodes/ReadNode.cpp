#include "puke/nodes/ReadNode.h"

#include "Specs.h"

#include "puke/color/ColorConfig.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <OpenImageIO/imageio.h>

#include "puke/core/FramePattern.h"

namespace puke {
namespace {

// Between frames, a Read gives the nearest whole frame: a plate holds still
// under motion blur (it has its own), and blending frames is for a retime.
int wholeFrame(double frame) { return static_cast<int>(std::floor(frame + 0.5)); }

// One part (OIIO's subimage) of a file whose channels it reads.
struct Part {
    int subimage = 0;
    int channels = 0;
    int tileWidth = 0, tileHeight = 0;  // 0: scanlines
};

struct OpenedFile {
    std::unique_ptr<OIIO::ImageInput> in;
    // The first part's spec, with every read part's channels (in order).
    OIIO::ImageSpec spec;
    std::string path;
    std::vector<Part> parts;
    // The file's size and time when opened, so a changed file isn't reused.
    bool stamped = false;
    std::uintmax_t size = 0;
    long long mtime = 0;
    unsigned generation = 0;  // OpenFiles' when it was opened
};

// Files stay open between reads: the engine reads a frame a band of rows
// at a time, and opening an EXR again for each band about doubles the time
// it takes to decode. Each read takes a file out (so threads never share
// one) and puts it back when it's done; a file that changed on disk since
// it was opened is opened again, as is every file after a Read's reload().
class OpenFiles {
public:
    static OpenFiles& instance() {
        static OpenFiles files;
        return files;
    }

    OpenedFile take(const std::string& nodeName, const std::string& path) {
        std::error_code sizeError, timeError;
        const std::uintmax_t size = std::filesystem::file_size(path, sizeError);
        const auto time = std::filesystem::last_write_time(path, timeError);
        const bool stamped = !sizeError && !timeError;
        const long long mtime = stamped ? time.time_since_epoch().count() : 0;
        const unsigned generation = generation_;
        if (stamped) {
            std::lock_guard lock(mutex_);
            for (auto it = idle_.begin(); it != idle_.end(); ++it)
                if (it->path == path && it->size == size && it->mtime == mtime && it->generation == generation) {
                    OpenedFile f = std::move(*it);
                    idle_.erase(it);
                    return f;
                }
        }
        OpenedFile f = open(nodeName, path);
        f.stamped = stamped;
        f.size = size;
        f.mtime = mtime;
        f.generation = generation;
        return f;
    }

    // Files open now aren't reused: ones being read are dropped when given
    // back, and the rest straight away.
    void renew() {
        std::lock_guard lock(mutex_);
        ++generation_;
        idle_.clear();
    }

    // Only files that read without errors come back, as a failed read can
    // leave a reader in a bad state.
    void giveBack(OpenedFile f) {
        if (!f.stamped) return;  // couldn't be stat'ed: can't tell if it changes
        std::lock_guard lock(mutex_);
        if (f.generation != generation_) return;  // opened before a reload
        idle_.push_front(std::move(f));
        if (idle_.size() > kMaxIdle) idle_.pop_back();  // the longest unused
    }

private:
    static OpenedFile open(const std::string& nodeName, const std::string& path) {
        // Camera raw files decoded as linear light (OIIO's default bends
        // them with a gamma curve); other formats ignore this.
        OIIO::ImageSpec config;
        config.attribute("raw:ColorSpace", "linear");
        auto in = OIIO::ImageInput::open(path, &config);
        if (!in) throw Error(nodeName + ": cannot open '" + path + "': " + OIIO::geterror());
        OpenedFile f{std::move(in), {}, path, {}};
        f.spec = f.in->spec();
        if (std::string(f.in->format_name()) == "raw") f.spec.attribute("puke:raw", 1);
        if (f.spec.deep) throw Error(nodeName + ": deep images are not supported yet: " + path);
        if (f.spec.depth > 1) throw Error(nodeName + ": volume images are not supported: " + path);
        f.parts.push_back({0, f.spec.nchannels, f.spec.tile_width, f.spec.tile_height});
        // Multi-part EXRs (Blender 5 writes each render pass as a part):
        // the parts the same size as the first are read as one image, their
        // channels after the first part's.
        for (int i = 1;; ++i) {
            const OIIO::ImageSpec part = f.in->spec(i, 0);
            if (part.undefined()) break;
            if (part.deep || part.depth > 1 || part.x != f.spec.x || part.y != f.spec.y ||
                part.width != f.spec.width || part.height != f.spec.height || part.full_x != f.spec.full_x ||
                part.full_y != f.spec.full_y || part.full_width != f.spec.full_width ||
                part.full_height != f.spec.full_height)
                continue;
            f.parts.push_back({i, part.nchannels, part.tile_width, part.tile_height});
            for (const auto& c : part.channelnames) f.spec.channelnames.push_back(c);
            f.spec.nchannels += part.nchannels;
        }
        return f;
    }

    // Enough for every render thread to keep one or two files open.
    const std::size_t kMaxIdle = std::max(8u, 2 * std::thread::hardware_concurrency());
    std::mutex mutex_;
    std::list<OpenedFile> idle_;  // most recently used first
    std::atomic<unsigned> generation_{0};  // reloads so far
};

// The spec of the file at `path` (opening it, or reusing an open one).
OIIO::ImageSpec fileSpec(const std::string& nodeName, const std::string& path) {
    OpenedFile f = OpenFiles::instance().take(nodeName, path);
    OIIO::ImageSpec spec = f.spec;
    OpenFiles::instance().giveBack(std::move(f));
    return spec;
}

// Channel names as puke uses them. Blender's multilayer EXRs name every
// channel "<view layer>.<pass>.<channel>" ("ViewLayer.Combined.R",
// "ViewLayer.Shadow Catcher.R"), with no plain R, G and B: the first view
// layer's Combined pass (in the file's order, which is alphabetical) becomes
// R, G, B and A, so the file reads like any other, and when there's only one
// view layer its name is dropped from the other passes ("Shadow Catcher.R").
std::vector<std::string> channelNames(const std::vector<std::string>& names) {
    auto has = [&](const std::string& n) { return std::find(names.begin(), names.end(), n) != names.end(); };
    if (has("R") || has("G") || has("B") || has("Y")) return names;
    std::string combined;  // "<view layer>.Combined." of the first view layer that has one
    for (const auto& n : names) {
        const auto at = n.find("Combined.");
        if (at != std::string::npos && (at == 0 || n[at - 1] == '.') && n.find('.', at + 9) == std::string::npos) {
            combined = n.substr(0, at + 9);
            break;
        }
    }
    if (combined.empty()) return names;
    // One view layer: every name starts with it.
    const std::string layer = combined.size() > 9 ? combined.substr(0, combined.size() - 9) : "";
    const bool one = !layer.empty() && std::all_of(names.begin(), names.end(), [&](const std::string& n) {
        return n.size() > layer.size() && n.compare(0, layer.size(), layer) == 0;
    });
    std::vector<std::string> out;
    for (const auto& n : names) {
        if (n.size() > combined.size() && n.compare(0, combined.size(), combined) == 0)
            out.push_back(n.substr(combined.size()));
        else if (one)
            out.push_back(n.substr(layer.size()));
        else
            out.push_back(n);
    }
    // Don't make two channels with the same name.
    for (std::size_t i = 0; i < out.size(); ++i)
        for (std::size_t j = i + 1; j < out.size(); ++j)
            if (out[i] == out[j]) return names;
    return out;
}

ImageInfo infoFromSpec(const OIIO::ImageSpec& s) {
    ImageInfo info;
    info.dataWindow = {s.x, s.y, s.x + s.width, s.y + s.height};
    info.displayWindow = {s.full_x, s.full_y, s.full_x + s.full_width, s.full_y + s.full_height};
    const auto names = channelNames({s.channelnames.begin(), s.channelnames.end()});
    info.channels.assign(names.begin(), names.end());
    return info;
}

// What "auto" means for a file: float files by their chromaticities, or
// the project's default when they have none (or ones not known here);
// integer files are display-referred, so sRGB.
ReadNode::AutoColorSpace chooseAuto(const OIIO::ImageSpec& spec, const std::string& floatDefault) {
    if (spec.get_int_attribute("puke:raw", 0))
        return {"Linear Rec.709 (sRGB)", "a camera raw file, which is decoded as linear Rec.709"};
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
    return chooseAuto(fileSpec(name(), path), ctx.floatColorSpace);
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
        auto info = infoFromSpec(fileSpec(name(), resolvePath(firstCtx)));
        info.dataWindow = {};
        return info;
    }
    return infoFromSpec(fileSpec(name(), path));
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
    h.add(static_cast<std::uint64_t>(reloads_.load()));
}

void ReadNode::reload() {
    ++reloads_;
    OpenFiles::instance().renew();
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

    OpenedFile f = OpenFiles::instance().take(name(), path);
    const ImageInfo fi = infoFromSpec(f.spec);
    const int nch = f.spec.nchannels;

    Image out(region, fi.channels);
    const Box want = region.intersect(fi.dataWindow);
    if (want.empty()) {
        OpenFiles::instance().giveBack(std::move(f));
        return out;
    }

    // Files hold whole rows (or whole rows of tiles), so read the rows of
    // the file's data window that the region covers, then keep its columns.
    // When the region spans the data window's width, read straight into it.
    // A multi-part file is read a part at a time, each into its channels.
    const Box& dw = fi.dataWindow;
    const int outChannels = out.numChannels();
    bool ok = true;
    int first = 0;  // the part's first channel in `out`
    for (const Part& part : f.parts) {
        const int pn = part.channels;
        if (part.tileWidth == 0 && region.x0 <= dw.x0 && region.x1 >= dw.x1) {
            ok = f.in->read_scanlines(part.subimage, 0, want.y0, want.y1, 0, 0, pn, OIIO::TypeDesc::FLOAT,
                                      out.pixel(dw.x0, want.y0) + first,
                                      static_cast<OIIO::stride_t>(outChannels * sizeof(float)),
                                      static_cast<OIIO::stride_t>(out.rowStride() * sizeof(float)));
        } else {
            // Tiled files: the rows of tiles covering the wanted rows (tiles
            // start at the data window's corner; the last may be cut short).
            Box rows{dw.x0, want.y0, dw.x1, want.y1};
            if (const int th = part.tileHeight; part.tileWidth > 0 && th > 0) {
                rows.y0 = dw.y0 + (want.y0 - dw.y0) / th * th;
                rows.y1 = std::min(dw.y1, dw.y0 + (want.y1 - dw.y0 + th - 1) / th * th);
            }
            std::vector<float> buf(static_cast<std::size_t>(rows.area()) * pn);
            ok = part.tileWidth > 0
                     ? f.in->read_tiles(part.subimage, 0, rows.x0, rows.x1, rows.y0, rows.y1, 0, 1, 0, pn,
                                        OIIO::TypeDesc::FLOAT, buf.data())
                     : f.in->read_scanlines(part.subimage, 0, rows.y0, rows.y1, 0, 0, pn, OIIO::TypeDesc::FLOAT,
                                            buf.data());
            if (ok) {
                for (int y = want.y0; y < want.y1; ++y) {
                    const float* src =
                        buf.data() + (static_cast<std::size_t>(y - rows.y0) * rows.width() + (want.x0 - rows.x0)) * pn;
                    if (pn == outChannels) {
                        std::memcpy(out.pixel(want.x0, y), src, static_cast<std::size_t>(want.width()) * pn * sizeof(float));
                        continue;
                    }
                    float* dst = out.pixel(want.x0, y) + first;
                    for (int x = 0; x < want.width(); ++x, src += pn, dst += outChannels)
                        std::memcpy(dst, src, static_cast<std::size_t>(pn) * sizeof(float));
                }
            }
        }
        if (!ok) break;
        first += pn;
    }
    if (!ok) throw Error(name() + ": failed reading '" + path + "': " + f.in->geterror());
    const OIIO::ImageSpec spec = f.spec;
    OpenFiles::instance().giveBack(std::move(f));

    // Into the working space.
    std::string colorspace = param<std::string>("colorspace", "auto");
    if (colorspace == "auto") colorspace = chooseAuto(spec, ctx.floatColorSpace).colorspace;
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
        colorSpace("colorspace", "auto", "The file's color space (auto: float files by their chromaticities, else the project's float default; camera raw files linear Rec.709; other integer files sRGB)", true),
    };
}

}  // namespace puke
