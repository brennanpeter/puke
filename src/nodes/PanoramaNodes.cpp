#include "puke/nodes/PanoramaNodes.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <numeric>
#include <sstream>

#include "Resample.h"
#include "Specs.h"

namespace puke {

// --- HDRMerge ---

namespace {

double clipOf(const Node& node) { return std::max(1e-6, node.numberParam("clip", 0.9)); }

// The median of each channel of `values` (n per sample).
std::vector<double> medians(std::vector<float>& values, int n) {
    const std::size_t count = values.size() / n;
    std::vector<double> out(n);
    std::vector<float> one(count);
    for (int c = 0; c < n; ++c) {
        for (std::size_t i = 0; i < count; ++i) one[i] = values[i * n + c];
        auto mid = one.begin() + one.size() / 2;
        std::nth_element(one.begin(), mid, one.end());
        out[c] = *mid;
    }
    return out;
}

}  // namespace

std::vector<ParamSpec> HDRMergeNode::paramSpecs() const {
    using namespace specs;
    return {make("clip", Kind::Double, 0.9,
                 "Values at or above this, in any channel, are taken to be clipped (1 is a raw file's white)", 0, 1)};
}

ImageInfo HDRMergeNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    const ImageInfo* first = nullptr;
    for (const ImageInfo* in : inputs)
        if (in) {
            if (!first) first = in;
            else if (in->displayWindow != first->displayWindow)
                throw Error(name() + ": the exposures must all be the same size");
        }
    ImageInfo info = *first;
    for (const ImageInfo* in : inputs)
        if (in) info.dataWindow = info.dataWindow.unite(in->dataWindow);
    return info;
}

Box HDRMergeNode::inputRegion(const RenderContext&, int index, const Box&) const {
    return inputInfo(index).dataWindow;  // the ratios are measured over the whole frame
}

Image HDRMergeNode::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    std::vector<const Image*> shots;
    for (const Image* in : inputs)
        if (in) shots.push_back(in);
    const ChannelList& channels = shots[0]->channels();
    const int n = static_cast<int>(channels.size());
    for (const Image* s : shots)
        if (s->channels() != channels) throw Error(name() + ": the exposures must all have the same channels");
    const double clip = clipOf(*this);
    const Box frame = shots[0]->region();  // the whole data window (inputRegion())

    // Darkest first, by how bright each is on average (clipped values held
    // at the clip level, so brighter exposures are always brighter).
    const int step = 2;  // every other pixel is plenty for the measuring
    auto brightness = [&](const Image& img) {
        double sum = 0;
        for (int y = frame.y0; y < frame.y1; y += step)
            for (int x = frame.x0; x < frame.x1; x += step)
                for (int c = 0; c < n; ++c) sum += std::min<double>(img.at(x, y, c), clip);
        return sum;
    };
    std::vector<double> mean(shots.size());
    for (std::size_t i = 0; i < shots.size(); ++i) mean[i] = brightness(*shots[i]);
    std::vector<std::size_t> order(shots.size());
    std::iota(order.begin(), order.end(), 0);
    std::stable_sort(order.begin(), order.end(), [&](auto a, auto b) { return mean[a] < mean[b]; });

    // Each shot's gain to the middle one's brightness, chained from
    // neighbour to neighbour through the pixels well exposed in both.
    const double low = clip / 45, high = clip * 0.9;
    auto ratio = [&](const Image& a, const Image& b) {  // a's brightness over b's, per channel
        std::vector<float> ratios;
        for (int y = frame.y0; y < frame.y1; y += step)
            for (int x = frame.x0; x < frame.x1; x += step) {
                bool ok = true;
                for (int c = 0; c < n && ok; ++c) {
                    const float va = a.at(x, y, c), vb = b.at(x, y, c);
                    ok = va > low && va < high && vb > low && vb < high;
                }
                if (!ok) continue;
                for (int c = 0; c < n; ++c) ratios.push_back(a.at(x, y, c) / b.at(x, y, c));
            }
        if (ratios.size() / n < 200)
            throw Error(name() + ": two of the exposures have too few pixels well exposed in both to compare: "
                                 "they're too far apart (add one between them) or don't show the same view");
        return medians(ratios, n);
    };
    const std::size_t count = shots.size(), anchor = count / 2;
    std::vector<std::vector<double>> gain(count, std::vector<double>(n, 1.0));  // indexed by brightness order
    for (std::size_t i = anchor; i-- > 0;) {
        const auto r = ratio(*shots[order[i]], *shots[order[i + 1]]);
        for (int c = 0; c < n; ++c) gain[i][c] = gain[i + 1][c] / r[c];
    }
    for (std::size_t i = anchor + 1; i < count; ++i) {
        const auto r = ratio(*shots[order[i]], *shots[order[i - 1]]);
        for (int c = 0; c < n; ++c) gain[i][c] = gain[i - 1][c] / r[c];
    }

    // Each pixel: the shots weighted by how long they were exposed (less
    // noise), fading out as any channel nears clipping. Where every shot is
    // clipped, the darkest one's value, which is at least too dark.
    const double fade = clip * 0.25;
    Image out(region, channels);
    std::vector<double> acc(n);
    for (int y = region.y0; y < region.y1; ++y) {
        if (ctx.cancelled()) throw Cancelled();  // the whole frame in one go (not tiled)
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            std::fill(acc.begin(), acc.end(), 0.0);
            double weights = 0;
            for (std::size_t i = 0; i < count; ++i) {
                const Image& s = *shots[order[i]];
                float m = 0;
                for (int c = 0; c < n; ++c) m = std::max(m, s.at(x, y, c));
                const double exposure = 1 / gain[i][std::min(1, n - 1)];
                const double w = exposure * std::clamp((clip - m) / fade, 0.0, 1.0);
                if (w <= 0) continue;
                for (int c = 0; c < n; ++c) acc[c] += w * s.at(x, y, c) * gain[i][c];
                weights += w;
            }
            for (int c = 0; c < n; ++c)
                px[c] = weights > 0 ? float(acc[c] / weights) : float(shots[order[0]]->at(x, y, c) * gain[0][c]);
        }
    }
    return out;
}

// --- Stitch360 ---

namespace {

constexpr double kPi = 3.14159265358979323846;
double radians(double deg) { return deg * kPi / 180; }

// Reads `count` numbers separated by '_' from `s` at `pos`; false if they aren't.
bool readNumbers(std::string_view s, std::size_t& pos, int count, double* out) {
    for (int i = 0; i < count; ++i) {
        const char* begin = s.data() + pos;
        const char* end = s.data() + s.size();
        auto [ptr, ec] = std::from_chars(begin, end, out[i]);
        if (ec != std::errc() || ptr == begin || ptr == end || *ptr != '_') return false;
        pos = ptr - s.data() + 1;
    }
    return true;
}

// Brightness across an X3 raw image by distance from a lens's centre (1 at
// the image circle's edge, 100 degrees off axis), relative to the centre:
// 1 + a r^2 + b r^4 for R, G and B. Measured against the camera's own
// corrected JPEGs (green) and on an evenly lit floor (red and blue, which
// fall off a little more).
constexpr double kVignette[3][2] = {{-0.813, 0.386}, {-0.761, 0.386}, {-0.806, 0.386}};

struct Mat3 {
    double m[3][3];
};

Mat3 rotation(double yaw, double pitch, double roll) {
    const double y = radians(yaw), p = radians(pitch), r = radians(roll);
    const Mat3 ry{{{std::cos(y), 0, std::sin(y)}, {0, 1, 0}, {-std::sin(y), 0, std::cos(y)}}};
    const Mat3 rp{{{1, 0, 0}, {0, std::cos(p), -std::sin(p)}, {0, std::sin(p), std::cos(p)}}};
    const Mat3 rr{{{std::cos(r), -std::sin(r), 0}, {std::sin(r), std::cos(r), 0}, {0, 0, 1}}};
    auto mul = [](const Mat3& a, const Mat3& b) {
        Mat3 o{};
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j)
                for (int k = 0; k < 3; ++k) o.m[i][j] += a.m[i][k] * b.m[k][j];
        return o;
    };
    return mul(mul(ry, rp), rr);
}

// Calibrations read from files, by path, size and time.
std::mutex calibrationMutex;
std::map<std::string, std::pair<std::string, std::optional<Stitch360Node::Calibration>>> calibrations;

std::string fileStamp(const std::string& path) {
    std::error_code e1, e2;
    const auto size = std::filesystem::file_size(path, e1);
    const auto time = std::filesystem::last_write_time(path, e2);
    if (e1 || e2) return {};
    return std::to_string(size) + ":" + std::to_string(time.time_since_epoch().count());
}

}  // namespace

std::optional<Stitch360Node::Calibration> Stitch360Node::parseCalibration(std::string_view bytes) {
    // "2_" then, for each of the two lenses: xi fx fy cx cy, yaw pitch roll,
    // a translation (3), k1 k2 k3 p1 p2, then the image's width and height
    // and one more number. The width and height are the file's: twice as
    // wide as high in an .insp, the other way round in a DNG (whose lens
    // centres are where they are there). Insta360 files hold other calibration strings too
    // (a simpler fisheye model); this one is told apart by its length.
    for (std::size_t at = bytes.find("2_"); at != std::string_view::npos; at = bytes.find("2_", at + 1)) {
        if (at > 0 && (std::isdigit(static_cast<unsigned char>(bytes[at - 1])) || bytes[at - 1] == '.' || bytes[at - 1] == '_'))
            continue;
        std::size_t pos = at + 2;
        Calibration cal;
        bool ok = true;
        for (int l = 0; l < 2 && ok; ++l) {
            double v[19];
            ok = readNumbers(bytes, pos, 19, v) && v[0] > 0.1 && v[0] < 10 && v[1] > 0 && v[16] > 0 && v[17] > 0;
            const bool sideBySide = std::fabs(v[16] - 2 * v[17]) < 1, stacked = std::fabs(v[17] - 2 * v[16]) < 1;
            ok = ok && (sideBySide || stacked);
            if (!ok) break;
            Lens& lens = cal.lenses[l];
            lens.xi = v[0], lens.fx = v[1], lens.fy = v[2], lens.cx = v[3], lens.cy = v[4];
            for (int k = 0; k < 5; ++k) lens.distortion[k] = v[11 + k];
            cal.width = sideBySide ? v[16] : 2 * v[16];
            // A DNG's lenses are one above the other: its back lens's centre
            // moved to where it is side by side.
            if (stacked && lens.cy >= v[16]) lens.cx += v[16], lens.cy -= v[16];
        }
        if (ok) return cal;
    }
    return std::nullopt;
}

Stitch360Node::Calibration Stitch360Node::typicalX3() {
    Calibration cal;
    cal.width = 11904;
    cal.lenses[0] = {1.948170, 4622.460, 4621.700, 2986.200, 2995.900, {0.39759511, 1.30118394, -4.02869940, 0.00145809, -0.00081110}};
    cal.lenses[1] = {1.948170, 4635.210, 4635.300, 8927.420, 2993.930, {0.41994950, 1.15664542, -3.77357745, -0.00002612, -0.00034401}};
    return cal;
}

std::vector<ParamSpec> Stitch360Node::paramSpecs() const {
    using namespace specs;
    return {
        make("calibration", Kind::File, std::string(),
             "The camera's own .insp or .dng file, which holds its lens calibration (empty: a typical Insta360 X3's)"),
        make("width", Kind::Int, 4096, "The panorama's width in pixels (its height is half)", 512, 8192),
        make("yaw", Kind::Double, 0.0, "Turns the back lens's view left or right, in degrees, to line up the seams", -5, 5),
        make("pitch", Kind::Double, 0.0, "Tilts the back lens's view up or down, in degrees, to line up the seams", -5, 5),
        make("roll", Kind::Double, 0.0, "Rolls the back lens's view, in degrees, to line up the seams", -5, 5),
        make("blend", Kind::Double, 4.0, "How wide the blend across the seams is, in degrees (wide blends ghost nearby things)", 0, 20),
        make("vignetting", Kind::Bool, false,
             "Brighten the lenses' edges, as the camera does for its JPEGs: on for an Insta360 X3's raw (DNG) files"),
    };
}

Box Stitch360Node::panorama(const RenderContext& ctx) const {
    const int width = std::max(2, static_cast<int>(numberParam("width", 4096)));
    return Box{0, 0, width, width / 2}.scaled(ctx.scale);
}

Stitch360Node::Calibration Stitch360Node::calibration(const RenderContext& ctx) const {
    const std::string file = param<std::string>("calibration", "");
    if (file.empty()) return typicalX3();
    const std::string path = ctx.filePath(file);
    const std::string stamp = fileStamp(path);
    if (stamp.empty()) throw Error(name() + ": cannot read the calibration file '" + path + "'");
    std::lock_guard lock(calibrationMutex);
    auto it = calibrations.find(path);
    if (it == calibrations.end() || it->second.first != stamp) {
        std::ifstream in(path, std::ios::binary);
        std::stringstream bytes;
        bytes << in.rdbuf();
        if (calibrations.size() > 64) calibrations.clear();
        it = calibrations.insert_or_assign(path, std::pair{stamp, parseCalibration(bytes.str())}).first;
    }
    if (!it->second.second) throw Error(name() + ": no Insta360 lens calibration found in '" + path + "'");
    return *it->second.second;
}

void Stitch360Node::appendHash(Hasher& h, const RenderContext& ctx) const {
    const std::string file = param<std::string>("calibration", "");
    if (!file.empty()) h.add(fileStamp(ctx.filePath(file)));
}

ImageInfo Stitch360Node::computeInfo(const RenderContext& ctx, std::span<const ImageInfo* const> inputs) const {
    calibration(ctx);  // report a missing or bad file early
    const Box in = inputs[0]->displayWindow;
    const double aspect = double(in.width()) / std::max(1, in.height());
    if (std::fabs(aspect - 2) > 0.02 && std::fabs(aspect - 0.5) > 0.005)
        throw Error(name() + ": expected a dual fisheye image (twice as wide as it's high, or the other way round)");
    const Box frame = panorama(ctx);
    return {frame, frame, inputs[0]->channels};
}

Box Stitch360Node::inputRegion(const RenderContext&, int index, const Box&) const {
    return inputInfo(index).dataWindow;  // the lenses' views go everywhere
}

Image Stitch360Node::compute(const RenderContext& ctx, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Box in = inputInfo(0).displayWindow;
    const bool stacked = in.height() > in.width();  // an X3 DNG: front lens on top
    const double sideWidth = stacked ? 2.0 * in.width() : in.width();
    Calibration cal = calibration(ctx);
    const double k = sideWidth / cal.width;
    for (Lens& l : cal.lenses) l.fx *= k, l.fy *= k, l.cx *= k, l.cy *= k;
    // The back lens looks the other way: world directions into its frame.
    const Mat3 back = rotation(180 + numberParam("yaw", 0), numberParam("pitch", 0), numberParam("roll", 0));
    const double blend = radians(std::max(1e-3, numberParam("blend", 4)));
    const bool vignetting = param<bool>("vignetting", false);
    const int n = src.numChannels();
    const Box frame = panorama(ctx);
    const double w = frame.width(), h = frame.height();

    struct Hit {
        double x, y, theta;
    };
    auto project = [&](int lens, double dx, double dy, double dz) {
        double lx = dx, ly = dy, lz = dz;
        if (lens == 1) {  // l = R^T d
            const auto& m = back.m;
            lx = m[0][0] * dx + m[1][0] * dy + m[2][0] * dz;
            ly = m[0][1] * dx + m[1][1] * dy + m[2][1] * dz;
            lz = m[0][2] * dx + m[1][2] * dy + m[2][2] * dz;
        }
        const Lens& c = cal.lenses[lens];
        const double X = lx, Y = -ly, Z = lz;  // image y is down
        const double den = std::max(Z + c.xi, 1e-3);
        const double x = X / den, y = Y / den, r2 = x * x + y * y;
        const auto& d = c.distortion;
        const double radial = 1 + d[0] * r2 + d[1] * r2 * r2 + d[2] * r2 * r2 * r2;
        const double xd = x * radial + 2 * d[3] * x * y + d[4] * (r2 + 2 * x * x);
        const double yd = y * radial + d[3] * (r2 + 2 * y * y) + 2 * d[4] * x * y;
        return Hit{c.fx * xd + c.cx, c.fy * yd + c.cy, std::acos(std::clamp(Z, -1.0, 1.0))};
    };

    Image result(region, src.channels());
    std::vector<float> acc(n);
    std::vector<double> sum(n);
    for (int py = region.y0; py < region.y1; ++py) {
        const double lat = kPi / 2 - (py + 0.5) / h * kPi;
        float* px = result.pixel(region.x0, py);
        for (int pxl = region.x0; pxl < region.x1; ++pxl, px += n) {
            const double lon = (pxl + 0.5) / w * 2 * kPi - kPi;
            const double dx = std::cos(lat) * std::sin(lon), dy = std::sin(lat), dz = std::cos(lat) * std::cos(lon);
            const Hit hits[2] = {project(0, dx, dy, dz), project(1, dx, dy, dz)};
            std::fill(sum.begin(), sum.end(), 0.0);
            double weights = 0;
            for (int lens = 0; lens < 2; ++lens) {
                const Hit& hit = hits[lens];
                const double wt = std::clamp((hits[1 - lens].theta - hit.theta) / blend + 0.5, 0.0, 1.0);
                if (wt <= 0) continue;
                double sx = hit.x, sy = hit.y;  // side by side
                if (stacked && lens == 1) sx -= sideWidth / 2, sy += in.height() / 2.0;
                resample::sample(src, in.x0 + sx, in.y0 + sy, resample::Filter::Bilinear, acc);
                for (int c = 0; c < n; ++c) {
                    double v = acc[c];
                    if (vignetting && c < 3) {
                        const Lens& l = cal.lenses[lens];
                        const double r = std::min(std::hypot(hit.x - l.cx, hit.y - l.cy) / (l.fx * 0.626), 1.05);
                        v /= 1 + kVignette[c][0] * r * r + kVignette[c][1] * r * r * r * r;
                    }
                    sum[c] += wt * v;
                }
                weights += wt;
            }
            if (weights > 0)
                for (int c = 0; c < n; ++c) px[c] = float(sum[c] / weights);
        }
    }
    return result;
}

}  // namespace puke
