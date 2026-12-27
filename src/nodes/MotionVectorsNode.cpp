#include "puke/nodes/MotionVectorsNode.h"

#include <algorithm>
#include <cmath>
#include <string>

#include <opencv2/core.hpp>
#include <opencv2/video/tracking.hpp>

#include "Specs.h"

namespace puke {

namespace {

const ChannelList kVectors{"forward.u", "forward.v", "backward.u", "backward.v"};

bool isVector(const std::string& c) { return std::find(kVectors.begin(), kVectors.end(), c) != kVectors.end(); }

enum class Quality { Fast, Medium, Fine };

Quality quality(const Node& node) {
    const std::string q = node.param<std::string>("quality", "medium");
    if (q == "fast") return Quality::Fast;
    if (q == "medium") return Quality::Medium;
    if (q == "fine") return Quality::Fine;
    throw Error(node.name() + ": quality must be fast, medium or fine, not '" + q + "'");
}

// DIS set up for a quality: fast and medium are OpenCV's fast and medium
// presets; fine also works at full resolution (finest scale 0) and refines
// longer.
cv::Ptr<cv::DISOpticalFlow> makeFlow(Quality q) {
    if (q == Quality::Fast) return cv::DISOpticalFlow::create(cv::DISOpticalFlow::PRESET_FAST);
    auto dis = cv::DISOpticalFlow::create(cv::DISOpticalFlow::PRESET_MEDIUM);
    if (q == Quality::Fine) {
        dis->setFinestScale(0);
        dis->setVariationalRefinementIterations(10);
    }
    return dis;
}

// The image's brightness over `frame`, as 8 bits encoded like sRGB (what
// DIS works on). Black outside its data window.
cv::Mat brightness(const Image& img, const Box& frame) {
    cv::Mat out(frame.height(), frame.width(), CV_8UC1, cv::Scalar(0));
    const auto& ch = img.channels();
    auto index = [&](const char* name) {
        auto it = std::find(ch.begin(), ch.end(), name);
        return it == ch.end() ? -1 : int(it - ch.begin());
    };
    const int r = index("R"), g = index("G"), b = index("B");
    const bool rgb = r >= 0 && g >= 0 && b >= 0;
    const int n = img.numChannels();
    if (n == 0) return out;
    const Box area = img.region().intersect(frame);
    for (int y = area.y0; y < area.y1; ++y) {
        const float* p = img.pixel(area.x0, y);
        unsigned char* o = out.ptr<unsigned char>(y - frame.y0) + (area.x0 - frame.x0);
        for (int x = area.x0; x < area.x1; ++x, p += n, ++o) {
            double v = rgb ? 0.2126 * p[r] + 0.7152 * p[g] + 0.0722 * p[b] : p[0];
            if (!(v > 0)) v = 0;
            v = v <= 0.0031308 ? 12.92 * v : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
            *o = static_cast<unsigned char>(std::lround(std::clamp(v, 0.0, 1.0) * 255));
        }
    }
    return out;
}

}  // namespace

std::vector<ParamSpec> MotionVectorsNode::paramSpecs() const {
    using namespace specs;
    return {choice("quality", {"fast", "medium", "fine"}, "medium",
                   "How carefully the motion is worked out: fine is slowest and follows small details best")};
}

std::vector<double> MotionVectorsNode::inputFrames(const RenderContext& ctx, int) const {
    return {ctx.frame - 1, ctx.frame, ctx.frame + 1};
}

ImageInfo MotionVectorsNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    quality(*this);  // checks it
    ImageInfo info = *inputs[0];
    ChannelList channels;
    for (const auto& c : info.channels)
        if (!isVector(c)) channels.push_back(c);  // worked out again
    channels.insert(channels.end(), kVectors.begin(), kVectors.end());
    info.channels = channels;
    return info;
}

Box MotionVectorsNode::inputRegion(const RenderContext&, int, const Box& outputRegion) const {
    return outputRegion.unite(inputInfo(0).displayWindow);  // whole frames, for the flow
}

Image MotionVectorsNode::compute(const RenderContext& ctx, const Box& region,
                                 std::span<const Image* const> inputs) const {
    const Image& cur = *inputs[0];
    const ImageInfo& info = inputInfo(0);
    ChannelList channels;
    for (const auto& c : info.channels)
        if (!isVector(c)) channels.push_back(c);
    const int kept = int(channels.size());
    channels.insert(channels.end(), kVectors.begin(), kVectors.end());
    Image out(region, channels);

    // The input's own channels, as they are.
    const auto& inCh = cur.channels();
    std::vector<int> from;
    for (const auto& c : channels) from.push_back(int(std::find(inCh.begin(), inCh.end(), c) - inCh.begin()));
    const int n = out.numChannels(), m = cur.numChannels();
    const Box have = region.intersect(cur.region());
    for (int y = have.y0; y < have.y1; ++y) {
        const float* p = cur.pixel(have.x0, y);
        float* o = out.pixel(have.x0, y);
        for (int x = have.x0; x < have.x1; ++x, p += m, o += n)
            for (int c = 0; c < kept; ++c) o[c] = p[from[c]];
    }

    // The flow, to the next frame and to the previous one.
    const Box frame = info.displayWindow;
    if (frame.empty() || cur.region().intersect(frame).empty()) return out;
    const cv::Mat here = brightness(cur, frame);
    const Quality q = quality(*this);
    auto flowTo = [&](double f, int channel) {
        const Image* other = inputAt(0, f);
        const ImageInfo* otherInfo = inputInfoAt(0, f);
        if (!other || !otherInfo || otherInfo->dataWindow.intersect(frame).empty()) return;  // no frame there
        if (ctx.cancelled()) throw Cancelled();
        cv::Mat flow;
        makeFlow(q)->calc(here, brightness(*other, frame), flow);
        const Box area = region.intersect(frame);
        for (int y = area.y0; y < area.y1; ++y) {
            const cv::Vec2f* v = flow.ptr<cv::Vec2f>(y - frame.y0) + (area.x0 - frame.x0);
            float* o = out.pixel(area.x0, y) + channel;
            for (int x = area.x0; x < area.x1; ++x, ++v, o += n) o[0] = (*v)[0], o[1] = (*v)[1];
        }
    };
    flowTo(ctx.frame + 1, kept);
    flowTo(ctx.frame - 1, kept + 2);
    return out;
}

}  // namespace puke
