#include "puke/nodes/STMapNode.h"

#include <algorithm>
#include <cmath>
#include <string>

#include "Resample.h"
#include "Specs.h"

namespace puke {

std::vector<ParamSpec> STMapNode::paramSpecs() const {
    using namespace specs;
    std::vector<ParamSpec> out{
        choice("u", {"R", "G", "B", "A"}, "R", "The map's channel holding u: across the source, 0 at its left, 1 at its right"),
        choice("v", {"R", "G", "B", "A"}, "G", "The map's channel holding v: up the source, 0 at its bottom, 1 at its top"),
        choice("filter", {"nearest", "bilinear", "cubic"}, "cubic", "Resampling filter"),
    };
    out[0].openChoice = out[1].openChoice = true;  // any channel the map has
    return out;
}

ImageInfo STMapNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    resample::parseFilter(*this);  // report a bad name early
    const ImageInfo& map = *inputs[1];
    for (const char* key : {"u", "v"}) {
        const std::string channel = param<std::string>(key, key == std::string("u") ? "R" : "G");
        if (std::find(map.channels.begin(), map.channels.end(), channel) == map.channels.end())
            throw Error(name() + ": the ST map has no channel '" + channel + "' for " + key);
    }
    ImageInfo info = map;
    info.channels = inputs[0]->channels;
    return info;
}

Box STMapNode::inputRegion(const RenderContext&, int index, const Box& outputRegion) const {
    // Where the map points can't be known before reading it: all of the source.
    return index == 0 ? inputInfo(0).dataWindow : outputRegion;
}

Image STMapNode::compute(const RenderContext&, const Box& region, std::span<const Image* const> inputs) const {
    const Image& src = *inputs[0];
    const Image& map = *inputs[1];
    Image out(region, src.channels());
    const int u = map.channelIndex(param<std::string>("u", "R")), v = map.channelIndex(param<std::string>("v", "G"));
    const resample::Filter filter = resample::parseFilter(*this);
    const Box frame = inputInfo(0).displayWindow;
    const int n = src.numChannels();
    std::vector<float> acc(n);
    for (int y = region.y0; y < region.y1; ++y) {
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += n) {
            const float s = map.at(x, y, u), t = map.at(x, y, v);
            if (!std::isfinite(s) || !std::isfinite(t)) continue;
            resample::sample(src, frame.x0 + s * double(frame.width()), frame.y0 + (1 - t) * double(frame.height()),
                             filter, acc);
            std::copy(acc.begin(), acc.end(), px);
        }
    }
    return out;
}

}  // namespace puke
