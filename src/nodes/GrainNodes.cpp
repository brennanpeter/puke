#include "puke/nodes/GrainNodes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "Specs.h"
#include "Vectors.h"

namespace puke {

namespace {

constexpr const char* kRgb[3] = {"R", "G", "B"};

std::uint64_t mix64(std::uint64_t z) {  // splitmix64's finaliser
    z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull;
    z = (z ^ (z >> 27)) * 0x94d049bb133111ebull;
    return z ^ (z >> 31);
}

// A standard normal sample for pixel (x, y), from `stream` (the frame, seed
// and channel, already mixed): Box-Muller on two uniforms from the hash.
float gaussianAt(int x, int y, std::uint64_t stream) {
    const std::uint64_t h1 = mix64(stream ^ (std::uint64_t(std::uint32_t(x)) | std::uint64_t(std::uint32_t(y)) << 32));
    const std::uint64_t h2 = mix64(h1 + 0x9e3779b97f4a7c15ull);
    const double u1 = (double(h1 >> 11) + 0.5) * 0x1p-53;  // in (0, 1)
    const double u2 = double(h2 >> 11) * 0x1p-53;
    return float(std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * std::numbers::pi * u2));
}

// Normalized gaussian taps for a standard deviation (one tap for 0).
std::vector<float> gaussianTaps(double sigma) {
    if (sigma <= 0) return {1.0f};
    const int r = int(std::ceil(3 * sigma));
    std::vector<float> w(2 * r + 1);
    double sum = 0;
    for (int i = -r; i <= r; ++i) sum += w[i + r] = float(std::exp(-i * i / (2 * sigma * sigma)));
    for (auto& v : w) v = float(v / sum);
    return w;
}

double sumSquares(const std::vector<float>& taps) {
    double s = 0;
    for (float t : taps) s += double(t) * t;
    return s;
}

// Grain for one channel over `region`: white noise blurred by `taps` both
// ways, scaled back to a standard deviation of 1.
std::vector<float> grainField(const Box& region, const std::vector<float>& taps, std::uint64_t stream) {
    const int r = int(taps.size()) / 2, w = region.width(), h = region.height();
    const float norm = float(1.0 / sumSquares(taps));  // 1 / sqrt(sumSq^2): blurring both ways squares it
    const int pw = w + 2 * r, ph = h + 2 * r;
    std::vector<float> noise(std::size_t(pw) * ph);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < pw; ++x)
            noise[std::size_t(y) * pw + x] = gaussianAt(region.x0 - r + x, region.y0 - r + y, stream);
    std::vector<float> across(std::size_t(w) * ph, 0.0f);
    for (int y = 0; y < ph; ++y)
        for (int x = 0; x < w; ++x) {
            float s = 0;
            for (int k = 0; k <= 2 * r; ++k) s += taps[k] * noise[std::size_t(y) * pw + x + k];
            across[std::size_t(y) * w + x] = s;
        }
    std::vector<float> out(std::size_t(w) * h, 0.0f);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            float s = 0;
            for (int k = 0; k <= 2 * r; ++k) s += taps[k] * across[std::size_t(y + k) * w + x];
            out[std::size_t(y) * w + x] = s * norm;
        }
    return out;
}

// How grain of `size` (as AddGrain makes it) correlates with its neighbour
// one pixel away, and the size for a correlation (0 for white noise).
double neighbourCorrelation(double size) {
    const auto taps = gaussianTaps(size / 2);
    double s = 0;
    for (std::size_t i = 0; i + 1 < taps.size(); ++i) s += double(taps[i]) * taps[i + 1];
    return s / sumSquares(taps);
}

double sizeForCorrelation(double rho) {
    if (!(rho > 0.01)) return 0;
    double lo = 0, hi = 100;
    if (rho >= neighbourCorrelation(hi)) return hi;
    for (int i = 0; i < 50; ++i) {
        const double mid = 0.5 * (lo + hi);
        (neighbourCorrelation(mid) < rho ? lo : hi) = mid;
    }
    return 0.5 * (lo + hi);
}

Color colorOr(const Node& node, const std::string& key, const Color& fallback) {
    return node.hasParam(key) ? node.colorParam(key, 0.0) : fallback;
}

}  // namespace

std::vector<ParamSpec> AddGrainNode::paramSpecs() const {
    using namespace specs;
    return {
        make("size", Kind::Color, kSize, "Grain width in pixels, per channel (0: single pixels)", 0, 5),
        make("intensity", Kind::Color, kIntensity, "The grain's strength (standard deviation) at mid-gray, per channel",
             0, 0.05),
        make("response", Kind::Double, 0.5,
             "How grain scales with brightness: 0 the same everywhere, 0.5 like a digital sensor, about 1 like film", 0,
             1.5),
        make("seed", Kind::Int, 0, "Another seed gives different grain", 0, 100),
    };
}

ImageInfo AddGrainNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    return *inputs[0];
}

Image AddGrainNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Color size = colorOr(*this, "size", kSize);
    const Color intensity = colorOr(*this, "intensity", kIntensity);
    const double response = numberParam("response", 0.5);
    const auto seed = std::int64_t(std::llround(numberParam("seed", 0)));
    for (int c = 0; c < 3; ++c) {
        if (!(size[c] >= 0) || size[c] > 100) throw Error(name() + ": size must be between 0 and 100 pixels");
        if (!(intensity[c] >= 0)) throw Error(name() + ": intensity can't be negative");
    }
    if (!std::isfinite(response)) throw Error(name() + ": response must be a number");

    const Image& src = *inputs[0];
    Image out(region, src.channels());
    for (int y = region.y0; y < region.y1; ++y)
        for (int x = region.x0; x < region.x1; ++x)
            for (int c = 0; c < out.numChannels(); ++c) out.pixel(x, y)[c] = src.at(x, y, c);

    const int a = out.channelIndex("A");
    const auto frame = std::int64_t(std::llround(ctx.frame));
    for (int k = 0; k < 3; ++k) {
        const int c = out.channelIndex(kRgb[k]);
        if (c < 0 || intensity[k] == 0) continue;
        const std::uint64_t stream = mix64(mix64(std::uint64_t(frame)) ^ mix64(std::uint64_t(seed) * 3 + k + 1));
        // At a proxy scale the grain is as big compared with the picture (and as strong).
        const std::vector<float> grain = grainField(region, gaussianTaps(size[k] * ctx.scale / 2), stream);
        const float level = float(intensity[k]);
        for (int y = region.y0; y < region.y1; ++y) {
            float* px = out.pixel(region.x0, y);
            const float* g = &grain[std::size_t(y - region.y0) * region.width()];
            for (int x = 0; x < region.width(); ++x, px += out.numChannels()) {
                const float alpha = a >= 0 ? px[a] : 1.0f;
                if (alpha <= 0) continue;
                const float value = std::max(px[c] / alpha, 0.0f);  // unpremultiplied
                const float scale = response == 0 ? 1.0f : float(std::pow(value / 0.18, response));
                px[c] += g[x] * level * scale * alpha;
            }
        }
    }
    return out;
}

// --- Denoise

namespace {

// How much a neighbour that differs by d grain-strengths counts:
// exp(-d^2 / (2 kRange^2)). Grain alone differs by about 1.4 (two pixels'
// grain), which keeps most of its weight; an edge ten times the grain, none.
constexpr double kRange = 2.0;

int denoiseRadius(const Node& node, double scale) {
    const double size = node.numberParam("size", 3);
    if (!(size >= 0) || size > 20) throw Error(node.name() + ": size must be between 0 and 20 pixels");
    return size > 0 ? std::max(1, int(std::lround(size * scale))) : 0;
}

enum class Method { Spatial, Temporal, Motion };

Method method(const Node& node) {
    const std::string m = node.param<std::string>("method", "spatial");
    if (m == "spatial") return Method::Spatial;
    if (m == "temporal") return Method::Temporal;
    if (m == "motion") return Method::Motion;
    throw Error(node.name() + ": method must be spatial, temporal or motion, not '" + m + "'");
}

// Over frames (temporal or motion), rather than within one.
bool temporal(const Node& node) { return method(node) != Method::Spatial; }

long long frameCount(const Node& node) {
    const long long n = std::llround(node.numberParam("frames", 2));
    if (n < 1 || n > 50) throw Error(node.name() + ": frames must be between 1 and 50");
    return n;
}

// The input's image at `frame`: the one passed in for the current frame, else inputAt()'s.
const Image& frameImage(const Node& node, const RenderContext& ctx, std::span<const Image* const> inputs,
                        double frame) {
    const Image* image = frame == ctx.frame ? inputs[0] : node.inputAt(0, frame);
    if (!image) throw Error(node.name() + ": no image for frame " + std::to_string(frame) + " of its input");
    return *image;
}

}  // namespace

std::vector<ParamSpec> DenoiseNode::paramSpecs() const {
    using namespace specs;
    return {
        choice("method", {"spatial", "temporal", "motion"}, "spatial",
               "spatial: edge-aware smoothing within each frame; temporal: a median over frames (locked-off shots); "
               "motion: a median over frames lined up by motion vectors (moving shots; a MotionVectors in input 2)"),
        make("noise", Kind::Color, kNoise,
             "Spatial: the grain's strength at mid-gray, per channel (measure_grain's AddGrain intensity)", 0, 0.05),
        make("response", Kind::Double, 0.5, "Spatial: how the grain scales with brightness (as AddGrain's)", 0, 1.5),
        make("size", Kind::Double, 3.0, "Spatial: how far to look, in pixels", 0, 6),
        make("frames", Kind::Int, 2, "Temporal and motion: frames either side to take the median over", 1, 5),
        make("mix", Kind::Double, 1.0, "Blend between input (0) and result (1)"),
    };
}

std::vector<double> DenoiseNode::inputFrames(const RenderContext& ctx, int index) const {
    const Method m = method(*this);
    if (index == 1) {
        // The vectors that line the frames up: from this frame out to one
        // short of the farthest, each way.
        if (m != Method::Motion) return {};
        const long long n = frameCount(*this);
        std::vector<double> out;
        for (long long k = -(n - 1); k <= n - 1; ++k) out.push_back(ctx.frame + double(k));
        return out;
    }
    if (m == Method::Spatial) return {ctx.frame};
    const long long n = frameCount(*this);
    std::vector<double> out;
    for (long long k = -n; k <= n; ++k) out.push_back(ctx.frame + double(k));
    return out;
}

Box DenoiseNode::inputRegion(const RenderContext& ctx, int index, const Box& outputRegion) const {
    const Method m = method(*this);
    if (m == Method::Motion) return outputRegion.unite(inputInfo(index).displayWindow);  // things move in from anywhere
    return m == Method::Temporal ? outputRegion : outputRegion.padded(denoiseRadius(*this, ctx.scale));
}

ImageInfo DenoiseNode::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    if (method(*this) == Method::Motion) {
        if (inputs.size() < 2 || !inputs[1])
            throw Error(name() + ": method motion needs motion vectors: connect a MotionVectors (on the same input) "
                                 "to input 2");
        for (double f : inputFrames(ctx, 1)) {
            const ImageInfo* vec = f == ctx.frame ? inputs[1] : inputInfoAt(1, f);
            if (!vec) continue;
            if (f >= ctx.frame) vectors::require(*this, *vec, true);
            if (f <= ctx.frame) vectors::require(*this, *vec, false);
        }
    }
    return *inputs[0];
}

Image DenoiseNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const float mix = float(numberParam("mix", 1.0));
    const Image& src = *inputs[0];
    Image out(region, src.channels());
    for (int y = region.y0; y < region.y1; ++y)
        for (int x = region.x0; x < region.x1; ++x)
            for (int c = 0; c < out.numChannels(); ++c) out.pixel(x, y)[c] = src.at(x, y, c);
    int rgb[3];
    for (int k = 0; k < 3; ++k) rgb[k] = out.channelIndex(kRgb[k]);

    if (method(*this) == Method::Motion) {
        // Each frame either side, lined up with this one: a pixel's place
        // there found by following the vectors out from here, frame by frame.
        const long long n = frameCount(*this);
        const Box frame = inputInfo(0).displayWindow;
        auto vecAt = [&](double f) {
            const Image* v = f == ctx.frame ? inputs[1] : inputAt(1, f);
            if (!v) throw Error(name() + ": no motion vectors for frame " + std::to_string(f));
            return v;
        };
        struct Side {
            std::vector<vectors::Field> steps;          // the k-th takes a pixel from k frames away to k + 1
            std::vector<const Image*> images;           // the frames 1, 2, ... n away
            std::vector<std::array<int, 3>> channels;   // R, G and B in each (-1 if missing)
        };
        Side sides[2];
        for (int s = 0; s < 2; ++s) {
            const double dir = s == 0 ? 1 : -1;
            for (long long k = 0; k < n; ++k) {
                sides[s].steps.emplace_back(*vecAt(ctx.frame + dir * double(k)), s == 0);
                const Image& img = frameImage(*this, ctx, inputs, ctx.frame + dir * double(k + 1));
                sides[s].images.push_back(&img);
                sides[s].channels.push_back(
                    {img.channelIndex(kRgb[0]), img.channelIndex(kRgb[1]), img.channelIndex(kRgb[2])});
            }
        }
        std::vector<float> values[3];
        for (auto& v : values) v.reserve(std::size_t(2 * n + 1));
        for (int y = region.y0; y < region.y1; ++y) {
            if (ctx.cancelled()) throw Cancelled();
            for (int x = region.x0; x < region.x1; ++x) {
                float* px = out.pixel(x, y);
                for (int c = 0; c < 3; ++c) {
                    values[c].clear();
                    if (rgb[c] >= 0) values[c].push_back(px[rgb[c]]);
                }
                for (const Side& side : sides) {
                    double sx = x + 0.5, sy = y + 0.5;
                    for (std::size_t k = 0; k < side.steps.size(); ++k) {
                        const vectors::Field& field = side.steps[k];
                        if (!field.usable()) break;
                        field.step(sx, sy);
                        if (!(sx >= frame.x0 && sx <= frame.x1 && sy >= frame.y0 && sy <= frame.y1)) break;  // gone
                        const Image& img = *side.images[k];
                        for (int c = 0; c < 3; ++c)
                            if (rgb[c] >= 0 && side.channels[k][c] >= 0)
                                values[c].push_back(float(vectors::sampleEdge(img, sx, sy, side.channels[k][c])));
                    }
                }
                for (int c = 0; c < 3; ++c) {
                    if (rgb[c] < 0 || values[c].empty()) continue;
                    auto& v = values[c];
                    auto mid = v.begin() + v.size() / 2;
                    std::nth_element(v.begin(), mid, v.end());
                    float& p = px[rgb[c]];
                    p += (*mid - p) * mix;
                }
            }
        }
        return out;
    }

    if (temporal(*this)) {
        const std::vector<double> frames = inputFrames(ctx, 0);
        std::vector<const Image*> images;
        for (double f : frames) images.push_back(&frameImage(*this, ctx, inputs, f));
        std::vector<int> from(images.size());
        std::vector<float> values(images.size());
        for (int k = 0; k < 3; ++k) {
            if (rgb[k] < 0) continue;
            for (std::size_t i = 0; i < images.size(); ++i) from[i] = images[i]->channelIndex(kRgb[k]);
            for (int y = region.y0; y < region.y1; ++y)
                for (int x = region.x0; x < region.x1; ++x) {
                    for (std::size_t i = 0; i < images.size(); ++i)
                        values[i] = from[i] >= 0 ? images[i]->at(x, y, from[i]) : 0.0f;
                    auto mid = values.begin() + values.size() / 2;
                    std::nth_element(values.begin(), mid, values.end());
                    float& px = out.pixel(x, y)[rgb[k]];
                    px += (*mid - px) * mix;
                }
        }
        return out;
    }

    const int r = denoiseRadius(*this, ctx.scale);
    const Color noise = colorOr(*this, "noise", kNoise);
    const double response = numberParam("response", 0.5);
    if (!std::isfinite(response)) throw Error(name() + ": response must be a number");
    std::vector<int> used;  // channels to denoise: present, with some noise
    std::vector<double> level;
    for (int k = 0; k < 3; ++k) {
        if (!(noise[k] >= 0)) throw Error(name() + ": noise can't be negative");
        if (rgb[k] >= 0 && noise[k] > 0) used.push_back(k), level.push_back(noise[k]);
    }
    if (r == 0 || used.empty()) return out;

    // Spatial weights: a gaussian falling to about 0.1 at the edge of the window.
    std::vector<float> spatial(std::size_t(2 * r + 1) * (2 * r + 1));
    const double sigma = r / 2.0 + 0.25;
    for (int dy = -r; dy <= r; ++dy)
        for (int dx = -r; dx <= r; ++dx)
            spatial[std::size_t(dy + r) * (2 * r + 1) + dx + r] = float(std::exp(-(dx * dx + dy * dy) / (2 * sigma * sigma)));
    const int nu = int(used.size());
    const int si[3] = {nu > 0 ? src.channelIndex(kRgb[used[0]]) : -1, nu > 1 ? src.channelIndex(kRgb[used[1]]) : -1,
                       nu > 2 ? src.channelIndex(kRgb[used[2]]) : -1};
    for (int y = region.y0; y < region.y1; ++y)
        for (int x = region.x0; x < region.x1; ++x) {
            float centre[3], inv[3];
            for (int u = 0; u < nu; ++u) {
                centre[u] = src.at(x, y, si[u]);
                const double strength =
                    level[u] * (response == 0 ? 1.0 : std::pow(std::max(double(centre[u]), 0.0) / 0.18, response));
                // How many grain-strengths a difference is, squared and spread over the channels, for the weight.
                inv[u] = float(1.0 / (std::max(strength, 1e-6) * std::max(strength, 1e-6) * kRange * kRange * 2 * nu));
            }
            double sum[3] = {0, 0, 0}, total = 0;
            for (int dy = -r; dy <= r; ++dy)
                for (int dx = -r; dx <= r; ++dx) {
                    float v[3], d2 = 0;
                    for (int u = 0; u < nu; ++u) {
                        v[u] = src.at(x + dx, y + dy, si[u]);
                        const float diff = v[u] - centre[u];
                        d2 += diff * diff * inv[u];
                    }
                    const double w = spatial[std::size_t(dy + r) * (2 * r + 1) + dx + r] * std::exp(-double(d2));
                    total += w;
                    for (int u = 0; u < nu; ++u) sum[u] += w * v[u];
                }
            float* px = out.pixel(x, y);
            for (int u = 0; u < nu; ++u) {
                float& p = px[rgb[used[u]]];
                p += (float(sum[u] / total) - p) * mix;
            }
        }
    return out;
}

GrainMeasure measureGrain(const Image& image, const Box& region) {
    if (region.width() < 24 || region.height() < 24)
        throw Error("measuring grain needs a patch at least 24 pixels each way, not " + std::to_string(region.width()) +
                    "x" + std::to_string(region.height()));
    constexpr int R = 8;  // the local average: a (2R+1)-pixel box
    const Box inner{region.x0 + R, region.y0 + R, region.x1 - R, region.y1 - R};
    GrainMeasure m;
    m.pixels = inner.area();
    for (int k = 0; k < 3; ++k) {
        const int c = image.channelIndex(kRgb[k]);
        if (c < 0) continue;
        // Summed-area table of the patch, for box averages.
        const int w = region.width(), h = region.height();
        std::vector<double> sat(std::size_t(w + 1) * (h + 1), 0.0);
        double total = 0;
        for (int y = 0; y < h; ++y) {
            double row = 0;
            for (int x = 0; x < w; ++x) {
                const double v = image.at(region.x0 + x, region.y0 + y, c);
                row += v;
                sat[std::size_t(y + 1) * (w + 1) + x + 1] = sat[std::size_t(y) * (w + 1) + x + 1] + row;
            }
        }
        auto boxMean = [&](int x, int y) {  // around patch pixel (x, y)
            const int x0 = x - R, y0 = y - R, x1 = x + R + 1, y1 = y + R + 1;
            const double s = sat[std::size_t(y1) * (w + 1) + x1] - sat[std::size_t(y0) * (w + 1) + x1] -
                             sat[std::size_t(y1) * (w + 1) + x0] + sat[std::size_t(y0) * (w + 1) + x0];
            return s / double((2 * R + 1) * (2 * R + 1));
        };
        // The residual (pixel minus local average) over the inner patch.
        const int iw = inner.width(), ih = inner.height();
        std::vector<double> res(std::size_t(iw) * ih);
        for (int y = 0; y < ih; ++y)
            for (int x = 0; x < iw; ++x) {
                const double v = image.at(inner.x0 + x, inner.y0 + y, c);
                total += v;
                res[std::size_t(y) * iw + x] = v - boxMean(x + R, y + R);
            }
        double var = 0, lagX = 0, lagY = 0;
        long long nx = 0, ny = 0;
        for (int y = 0; y < ih; ++y)
            for (int x = 0; x < iw; ++x) {
                const double v = res[std::size_t(y) * iw + x];
                var += v * v;
                if (x + 1 < iw) lagX += v * res[std::size_t(y) * iw + x + 1], ++nx;
                if (y + 1 < ih) lagY += v * res[std::size_t(y + 1) * iw + x], ++ny;
            }
        const double n = double(iw) * ih;
        const double resVar = var / n, resLag = 0.5 * (lagX / nx + lagY / ny);
        // Taking away the box average also took away the part of the grain
        // the average follows: for grain of size s, a variance of
        // (1 / sum of squared taps)^2 / box area, relative to the grain's.
        // That depends on the size, so estimate both a few times over.
        double size = 0, grainVar = resVar;
        for (int i = 0; i < 4 && resVar > 0; ++i) {
            const double follows =
                std::min(0.9, std::pow(sumSquares(gaussianTaps(size / 2)), -2) / ((2 * R + 1) * (2 * R + 1)));
            grainVar = resVar / (1 - follows);
            size = sizeForCorrelation((resLag + grainVar - resVar) / grainVar);
        }
        auto& out = m.channels[k];
        out.mean = total / n;
        out.noise = std::sqrt(grainVar);
        out.size = size;
    }
    return m;
}

}  // namespace puke
