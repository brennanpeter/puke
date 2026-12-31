#include "puke/engine/Engine.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <memory>
#include <type_traits>
#include <variant>
#include <unordered_map>
#include <vector>

#include "puke/engine/Snapshot.h"
#include "puke/engine/ThreadPool.h"
#include "puke/engine/TileCache.h"

namespace puke {
namespace {

using Entry = Snapshot::Entry;

// Runs a node hook with the snapshot's parameters bound (see ParamScope),
// making sure any exception names the node it came from.
template <typename F>
auto inNode(const Entry& e, const char* stage, F&& f, std::span<const ImageInfo* const> inputInfos = {},
            const CurveMap* curves = nullptr, std::span<const InputAtFrame> otherFrames = {},
            std::span<const InputParams> inputParams = {}) {
    ParamScope scope(*e.node, *e.params, inputInfos, curves, otherFrames, inputParams);
    try {
        return f();
    } catch (const Error&) {
        throw;  // our errors already carry the node name
    } catch (const std::exception& ex) {
        throw Error(e.node->name() + ": " + stage + " failed: " + ex.what());
    }
}

// Each node's inputs' nodes and parameters, from a snapshot at the frame
// rendering (Node::inputParams()).
std::vector<std::vector<InputParams>> inputParamsOf(const Snapshot& snap) {
    const auto& entries = snap.entries();
    std::vector<std::vector<InputParams>> out(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i)
        for (int in : entries[i].inputs)
            out[i].push_back(in >= 0 ? InputParams{entries[in].node, entries[in].params.get()} : InputParams{});
    return out;
}

// Floor division, so negative coordinates land in the right tile.
int floorDiv(int a, int b) { return a / b - ((a % b != 0) && ((a < 0) != (b < 0))); }

// Copies all of `src` into `dst`, which must cover src.region().
void paste(Image& dst, const Image& src) {
    const Box& r = src.region();
    const std::size_t bytes = static_cast<std::size_t>(r.width()) * src.numChannels() * sizeof(float);
    for (int y = r.y0; y < r.y1; ++y) std::memcpy(dst.pixel(r.x0, y), src.pixel(r.x0, y), bytes);
}

void hashParam(Hasher& h, const ParamValue& v) {
    h.add(v.index());  // so 2 (int) and 2.0 (double) differ, as they may to a node
    std::visit(
        [&](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            if constexpr (std::is_same_v<T, std::string>) {
                h.add(std::string_view(x));
            } else if constexpr (std::is_same_v<T, Vec2> || std::is_same_v<T, Color>) {
                for (double d : x) h.add(d);
            } else {
                h.add(x);
            }
        },
        v);
}

// The frames of input `j` that node `e` reads (Node::inputFrames): whether
// it reads the one rendering, and the others, sorted, once each. `curves`
// are its animated parameters (see Node::paramAt).
struct InputFrames {
    bool current = false;
    std::vector<double> others;
};
InputFrames inputFrames(const Entry& e, const CurveMap* curves, const RenderContext& ctx, int j) {
    const std::vector<double> frames = inNode(e, "frames", [&] { return e.node->inputFrames(ctx, j); }, {}, curves);
    if (frames.size() > Node::kMaxInputFrames)
        throw Error(e.node->name() + ": asks for " + std::to_string(frames.size()) + " frames of input " +
                    std::to_string(j) + "; at most " + std::to_string(Node::kMaxInputFrames));
    InputFrames out;
    for (double f : frames) {
        if (!std::isfinite(f))
            throw Error(e.node->name() + ": asks for input " + std::to_string(j) + " at a frame that isn't a number");
        if (f == ctx.frame) out.current = true;
        else out.others.push_back(f);
    }
    std::sort(out.others.begin(), out.others.end());
    out.others.erase(std::unique(out.others.begin(), out.others.end()), out.others.end());
    return out;
}

RenderContext atFrame(const RenderContext& ctx, double frame) {
    RenderContext c = ctx;
    c.frame = frame;
    return c;
}

// Each node's info, bottom-up. A node that reads inputs at other frames
// (Node::inputFrames) gets their infos there too, for Node::inputInfoAt():
// each worked out from the part of the graph above the input, at that frame.
std::vector<ImageInfo> computeInfos(const Snapshot& animated, const RenderContext& ctx) {
    const Snapshot snap = animated.at(ctx.frame);
    const auto& entries = snap.entries();
    std::vector<ImageInfo> infos(entries.size());
    const auto inputParams = inputParamsOf(snap);
    std::vector<const ImageInfo*> ins;
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        const CurveMap* curves = animated.entries()[i].curves.get();
        ins.assign(e.inputs.size(), nullptr);
        std::vector<std::pair<int, double>> wanted;
        for (std::size_t j = 0; j < e.inputs.size(); ++j) {
            if (e.inputs[j] < 0) continue;
            ins[j] = &infos[e.inputs[j]];
            for (double f : inputFrames(e, curves, ctx, static_cast<int>(j)).others)
                wanted.emplace_back(static_cast<int>(j), f);
        }
        std::vector<ImageInfo> otherInfos;
        otherInfos.reserve(wanted.size());
        std::vector<InputAtFrame> others;
        for (const auto& [j, f] : wanted) {
            otherInfos.push_back(computeInfos(animated.upTo(e.inputs[j]), atFrame(ctx, f)).back());
            others.push_back({j, f, nullptr, &otherInfos.back()});
        }
        infos[i] = inNode(e, "info", [&] { return e.node->computeInfo(ctx, ins); }, {}, curves, others,
                          inputParams[i]);
    }
    return infos;
}

// Each node's cache key, bottom-up: the node's identity, type and
// parameters, the frame and format, its inputs' hashes (at every frame it
// reads them), and whatever appendHash() adds.
std::vector<std::uint64_t> computeHashes(const Snapshot& animated, const RenderContext& ctx) {
    const Snapshot snap = animated.at(ctx.frame);
    const auto& entries = snap.entries();
    std::vector<std::uint64_t> hashes(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        const Entry& e = entries[i];
        Hasher h;
        h.add(e.node->id()).add(std::string_view(e.node->typeName()));
        if (e.node->dependsOnFrame()) h.add(ctx.frame);
        h.add(ctx.format.width).add(ctx.format.height).add(ctx.scale);
        h.add(e.params->size());
        for (const auto& [key, value] : *e.params) {  // std::map: sorted, so order is stable
            h.add(std::string_view(key));
            hashParam(h, value);
        }
        for (int j = 0; j < static_cast<int>(e.inputs.size()); ++j) {
            const int in = e.inputs[j];
            h.add(in >= 0 ? hashes[in] : std::uint64_t{0});
            if (in < 0) continue;
            for (double f : inputFrames(e, animated.entries()[i].curves.get(), ctx, j).others)
                h.add(f).add(computeHashes(animated.upTo(in), atFrame(ctx, f)).back());
        }
        inNode(e, "hash", [&] { e.node->appendHash(h, ctx); }, {}, animated.entries()[i].curves.get());
        hashes[i] = h.value();
    }
    return hashes;
}

}  // namespace

std::vector<Box> tilesOf(const Box& region, int tileSize, bool fullRows) {
    std::vector<Box> tiles;
    if (region.empty()) return tiles;
    if (tileSize < 1) throw Error("tile size must be at least 1, not " + std::to_string(tileSize));
    const int tx0 = floorDiv(region.x0, tileSize), tx1 = floorDiv(region.x1 - 1, tileSize);
    const int ty0 = floorDiv(region.y0, tileSize), ty1 = floorDiv(region.y1 - 1, tileSize);
    if (fullRows) {
        for (int ty = ty0; ty <= ty1; ++ty)
            tiles.push_back(Box{region.x0, ty * tileSize, region.x1, (ty + 1) * tileSize}.intersect(region));
        return tiles;
    }
    tiles.reserve(static_cast<std::size_t>(tx1 - tx0 + 1) * (ty1 - ty0 + 1));
    for (int ty = ty0; ty <= ty1; ++ty)
        for (int tx = tx0; tx <= tx1; ++tx) {
            const Box cell{tx * tileSize, ty * tileSize, (tx + 1) * tileSize, (ty + 1) * tileSize};
            tiles.push_back(cell.intersect(region));
        }
    return tiles;
}

Engine::Engine(EngineOptions options)
    : options_(options), pool_(std::make_unique<ThreadPool>(options.threads)) {
    if (options_.tileSize < 1)
        throw Error("tile size must be at least 1, not " + std::to_string(options_.tileSize));
    if (options_.cacheBytes > 0) cache_ = std::make_unique<TileCache>(options_.cacheBytes);
}

Engine::~Engine() = default;
Engine::Engine(Engine&&) noexcept = default;
Engine& Engine::operator=(Engine&&) noexcept = default;

int Engine::threads() const { return pool_->threads(); }

void Engine::setCacheBytes(std::size_t bytes) {
    options_.cacheBytes = bytes;
    if (bytes == 0) cache_.reset();
    else if (cache_) cache_->setMaxBytes(bytes);
    else cache_ = std::make_unique<TileCache>(bytes);
}

void Engine::clearCache() {
    if (cache_) cache_->clear();
}

std::size_t Engine::cacheBytesUsed() const { return cache_ ? cache_->bytesUsed() : 0; }

ImageInfo Engine::info(const Node& output, const RenderContext& ctx) { return info(Snapshot::of(output), ctx); }

namespace {
void checkScale(const RenderContext& ctx) {
    if (!(ctx.scale > 0 && ctx.scale <= 1))
        throw Error("render scale must be more than 0 and at most 1, not " + std::to_string(ctx.scale));
}
}  // namespace

ImageInfo Engine::info(const Snapshot& snapshot, const RenderContext& ctx) {
    checkScale(ctx);
    return computeInfos(snapshot, ctx).back();
}

namespace {
constexpr std::size_t kMaxSpare = 4;  // a node's inputs and output, and some
}  // namespace

std::vector<float> Engine::takeStorage(std::size_t floats) {
    // The smallest spare buffer big enough, so big ones stay for big images.
    auto best = spare_.end();
    for (auto it = spare_.begin(); it != spare_.end(); ++it)
        if (it->capacity() >= floats && (best == spare_.end() || it->capacity() < best->capacity())) best = it;
    if (best == spare_.end()) return {};
    std::vector<float> out = std::move(*best);
    spare_.erase(best);
    return out;
}

void Engine::recycle(Image& image) {
    std::vector<float> storage = image.releaseStorage();
    if (storage.capacity() == 0) return;
    if (spare_.size() >= kMaxSpare) {
        // Keep the biggest ones.
        auto smallest = std::min_element(spare_.begin(), spare_.end(),
                                         [](const auto& a, const auto& b) { return a.capacity() < b.capacity(); });
        if (smallest->capacity() >= storage.capacity()) return;
        *smallest = std::move(storage);
        return;
    }
    spare_.push_back(std::move(storage));
}

std::uint64_t Engine::renderKey(const Snapshot& snapshot, const RenderContext& ctx) {
    checkScale(ctx);
    return computeHashes(snapshot, ctx).back();
}

Image Engine::render(const Node& output, const RenderContext& ctx, const Box& region) {
    return render(Snapshot::of(output), ctx, region);
}

Image Engine::render(const Snapshot& animated, const RenderContext& ctx, const Box& region) {
    checkScale(ctx);
    stats_ = {};
    return renderSnapshot(animated, ctx, region, nullptr);
}

Image Engine::renderSnapshot(const Snapshot& animated, const RenderContext& ctx, const Box& region,
                             ImageInfo* clippedInfo) {
    const Snapshot snap = animated.at(ctx.frame);  // parameters as they are at this frame
    const auto& entries = snap.entries();
    const std::vector<ImageInfo> infos = computeInfos(animated, ctx);
    const std::vector<std::uint64_t> hashes =
        cache_ ? computeHashes(animated, ctx) : std::vector<std::uint64_t>(entries.size());
    const int n = static_cast<int>(entries.size());
    // Each node's animated parameters, for Node::paramAt().
    auto curvesOf = [&](int i) { return animated.entries()[i].curves.get(); };
    const auto inputParams = inputParamsOf(snap);

    // Regions and cache lookups, top-down. Reverse topological order
    // guarantees every consumer of a node has added its request before that
    // node passes requests on.
    //
    // Each node's request is clipped to its data window: pixels outside it
    // are zero by definition, so there's nothing to compute. This is what
    // stops, say, a scaled-down image from asking its input for a region many
    // times larger than the input actually is.
    //
    // The request is then split into tiles and each tile looked up in the
    // cache. Only the tiles that missed ask anything of the node's inputs, so
    // a node whose tiles are all cached cuts off everything upstream of it.
    // Hits are held here, so eviction during the render can't lose them.
    std::vector<Box> regions(n);
    std::vector<std::vector<Box>> tiles(n);
    std::vector<std::vector<std::shared_ptr<const Image>>> hits(n);
    // Each node's inputs' infos, bound for its hooks (Node::inputInfo()).
    std::vector<std::vector<const ImageInfo*>> inputInfos(n);
    for (int i = 0; i < n; ++i)
        for (int in : entries[i].inputs) inputInfos[i].push_back(in >= 0 ? &infos[in] : nullptr);
    // Inputs a node reads at other frames (Node::inputFrames): rendered on
    // their own just before it computes.
    struct OtherFrame {
        int index, entry;
        double frame;
        Box region;
    };
    std::vector<std::vector<OtherFrame>> otherFrames(n);

    regions[n - 1] = region;
    for (int i = n - 1; i >= 0; --i) {
        const Entry& e = entries[i];
        const Node* node = e.node;
        regions[i] = regions[i].intersect(infos[i].dataWindow);
        if (regions[i].empty()) continue;

        tiles[i] = node->supportsTiles() ? tilesOf(regions[i], options_.tileSize, node->tilesAreRows())
                                         : std::vector<Box>{regions[i]};
        hits[i].resize(tiles[i].size());
        Box misses;
        for (std::size_t t = 0; t < tiles[i].size(); ++t) {
            if (cache_) hits[i][t] = cache_->get({hashes[i], tiles[i][t]});
            if (!hits[i][t]) misses = misses.unite(tiles[i][t]);
        }
        if (misses.empty()) continue;

        for (int j = 0; j < static_cast<int>(e.inputs.size()); ++j) {
            const int k = e.inputs[j];
            if (k < 0) continue;
            const InputFrames frames = inputFrames(e, curvesOf(i), ctx, j);
            const Box need = inNode(e, "region", [&] { return node->inputRegion(ctx, j, misses); }, inputInfos[i],
                                    curvesOf(i), {}, inputParams[i]);
            if (frames.current) regions[k] = regions[k].unite(need);
            for (double f : frames.others) otherFrames[i].push_back({j, k, f, need});
        }
    }

    // How many times each node's image will be read, so it can be freed early.
    std::vector<int> usesLeft(n, 0);
    for (const Entry& e : entries)
        for (int in : e.inputs)
            if (in >= 0) ++usesLeft[in];

    // Compute, bottom-up.
    std::vector<Image> images(n);
    std::vector<const Image*> ins;
    for (int i = 0; i < n; ++i) {
        if (ctx.cancelled()) throw Cancelled();
        const Entry& e = entries[i];
        const Node* node = e.node;
        const Box& nodeRegion = regions[i];
        if (nodeRegion.empty()) {
            images[i] = Image(Box{}, infos[i].channels);  // nothing needed from this node
        } else {
            ins.assign(e.inputs.size(), nullptr);
            for (std::size_t j = 0; j < e.inputs.size(); ++j)
                if (e.inputs[j] >= 0) ins[j] = &images[e.inputs[j]];

            // Inputs at other frames: each a render of its own, of the part of
            // the graph above the input, at that frame. (One at a time, before
            // this node's tiles start, so it can use the thread pool too.)
            // Frames where the input has the same cache key render the same,
            // so they're rendered once: a plate under a TimeBlur, whose
            // samples all fall on one file, costs one render, not one each.
            std::vector<Image> otherImages;
            std::vector<ImageInfo> otherInfos;
            otherImages.reserve(otherFrames[i].size());
            otherInfos.reserve(otherFrames[i].size());
            struct Rendered {
                int entry;
                Box region;
                std::uint64_t key;
            };
            std::vector<Rendered> rendered;  // what's in otherImages, in step
            std::vector<std::size_t> imageOf;  // each other frame's image in otherImages
            for (const OtherFrame& f : otherFrames[i]) {
                const Snapshot above = animated.upTo(f.entry);
                const RenderContext at = atFrame(ctx, f.frame);
                const std::uint64_t key = computeHashes(above, at).back();
                const auto same = std::find_if(rendered.begin(), rendered.end(), [&](const Rendered& r) {
                    return r.entry == f.entry && r.region == f.region && r.key == key;
                });
                if (same != rendered.end()) {
                    imageOf.push_back(static_cast<std::size_t>(same - rendered.begin()));
                    continue;
                }
                otherInfos.emplace_back();
                otherImages.push_back(renderSnapshot(above, at, f.region, &otherInfos.back()));
                rendered.push_back({f.entry, f.region, key});
                imageOf.push_back(otherImages.size() - 1);
            }
            std::vector<InputAtFrame> others;
            for (std::size_t f = 0; f < otherFrames[i].size(); ++f)
                others.push_back({otherFrames[i][f].index, otherFrames[i][f].frame, &otherImages[imageOf[f]],
                                  &otherInfos[imageOf[f]]});

            // Runs compute() for one tile and checks it kept to the contract.
            auto computeTile = [&](const Box& tile) {
                if (ctx.cancelled()) throw Cancelled();  // the pool skips the tiles left
                Image img = inNode(e, "render", [&] { return node->compute(ctx, tile, ins); }, inputInfos[i],
                                   curvesOf(i), others, inputParams[i]);
                // Cancelled while computing: a node may have stopped part way
                // (OFX plugins told by abort(), say), so don't keep the tile.
                if (ctx.cancelled()) throw Cancelled();
                if (img.region() != tile || img.channels() != infos[i].channels)
                    throw Error(node->name() + ": " + node->typeName() +
                                " node returned a different region or channel list than requested");
                return img;
            };

            const std::vector<Box>& nodeTiles = tiles[i];
            long long missed = 0, missedPixels = 0;
            for (std::size_t t = 0; t < nodeTiles.size(); ++t)
                if (!hits[i][t]) ++missed, missedPixels += nodeTiles[t].area();

            if (!cache_ && nodeTiles.size() == 1) {
                images[i] = computeTile(nodeRegion);  // nothing to share or assemble
            } else {
                // Tiles cover disjoint pixels, so threads can paste without locking.
                const std::size_t floats = static_cast<std::size_t>(nodeRegion.area()) * infos[i].channels.size();
                Image out(nodeRegion, infos[i].channels, takeStorage(floats));
                pool_->parallelFor(nodeTiles.size(), [&](std::size_t t) {
                    if (const auto& hit = hits[i][t]) {
                        paste(out, *hit);
                    } else if (cache_) {
                        auto img = std::make_shared<const Image>(computeTile(nodeTiles[t]));
                        cache_->put({hashes[i], nodeTiles[t]}, img);
                        paste(out, *img);
                    } else {
                        paste(out, computeTile(nodeTiles[t]));
                    }
                });
                images[i] = std::move(out);
            }
            hits[i].clear();  // release this node's hold on cached tiles
            for (Image& img : otherImages) recycle(img);

            stats_.tilesFromCache += static_cast<long long>(nodeTiles.size()) - missed;
            stats_.tilesComputed += missed;
            stats_.pixelsComputed += missedPixels;
            if (missed > 0) ++stats_.nodesComputed;
        }

        for (int k : e.inputs)
            if (k >= 0 && --usesLeft[k] == 0) recycle(images[k]);
    }
    // The output was clipped to its data window; give the caller exactly what
    // they asked for, zero-padded (or, for an input at another frame, just
    // the clipped part, with its info).
    Image result = std::move(images[n - 1]);
    if (clippedInfo) *clippedInfo = infos[n - 1];
    else if (result.region() != region) result = cropped(result, region);
    return result;
}

}  // namespace puke
