#include "puke/nodes/DespillNode.h"

#include <algorithm>

#include "Specs.h"

namespace puke {

namespace {

// The input's channels, plus A when the spill is output (it goes in R, G, B and A).
ChannelList outputChannels(ChannelList channels, bool spill) {
    if (spill && std::find(channels.begin(), channels.end(), "A") == channels.end()) channels.push_back("A");
    return channels;
}

}  // namespace

std::vector<ParamSpec> DespillNode::paramSpecs() const {
    using namespace specs;
    return {
        choice("screen", {"green", "blue"}, "green", "The screen's color"),
        choice("limit", {"average", "max"}, "average",
               "Limit the screen's channel to the other two's average (removes more) or max (keeps cyans and yellows)"),
        make("mix", Kind::Double, 1.0, "Blend between input (0) and result (1)"),
        choice("output", {"despilled", "spill"}, "despilled", "The despilled image, or the spill taken out, as a matte"),
    };
}

ImageInfo DespillNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    ImageInfo info = *inputs[0];
    for (const char* c : {"R", "G", "B"})
        if (std::find(info.channels.begin(), info.channels.end(), c) == info.channels.end())
            throw Error(name() + ": needs an image with R, G and B");
    info.channels = outputChannels(info.channels, param<std::string>("output", "despilled") == "spill");
    return info;
}

Image DespillNode::compute(const RenderContext&, const Box& region, std::span<const Image* const> inputs) const {
    const std::string screen = param<std::string>("screen", "green");
    if (screen != "green" && screen != "blue") throw Error(name() + ": screen must be green or blue");
    const std::string limit = param<std::string>("limit", "average");
    if (limit != "average" && limit != "max") throw Error(name() + ": limit must be average or max");
    const std::string output = param<std::string>("output", "despilled");
    if (output != "despilled" && output != "spill") throw Error(name() + ": output must be despilled or spill");
    const float mix = static_cast<float>(numberParam("mix", 1.0));

    const Image& src = *inputs[0];
    const bool useMax = limit == "max", spillOut = output == "spill";
    Image out(region, outputChannels(src.channels(), spillOut));
    const int s = out.channelIndex(screen == "green" ? "G" : "B");
    const int o1 = out.channelIndex("R"), o2 = out.channelIndex(screen == "green" ? "B" : "G");
    const int rgba[4] = {out.channelIndex("R"), out.channelIndex("G"), out.channelIndex("B"), out.channelIndex("A")};
    std::vector<int> from;
    for (const auto& c : out.channels()) from.push_back(src.channelIndex(c));
    for (int y = region.y0; y < region.y1; ++y) {
        float* px = out.pixel(region.x0, y);
        for (int x = region.x0; x < region.x1; ++x, px += out.numChannels()) {
            const float* in = src.pixel(x, y);
            for (int c = 0; c < out.numChannels(); ++c) px[c] = from[c] >= 0 ? in[from[c]] : 0.0f;
            const float l = useMax ? std::max(px[o1], px[o2]) : 0.5f * (px[o1] + px[o2]);
            const float spill = std::max(0.0f, px[s] - l) * mix;
            if (spillOut) {
                std::fill(px, px + out.numChannels(), 0.0f);
                for (int c : rgba) px[c] = spill;
            } else {
                px[s] -= spill;
            }
        }
    }
    return out;
}

}  // namespace puke
