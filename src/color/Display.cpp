#include "puke/color/Display.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <system_error>

#include <OpenImageIO/imageio.h>
#include <unistd.h>

#include "puke/color/ColorConfig.h"
#include "puke/graph/Param.h"  // Error

namespace puke {

std::vector<std::uint8_t> toDisplay8(const Image& working, const DisplaySettings& settings) {
    return toDisplay8(working, settings, *ColorConfig::current());
}

std::vector<std::uint8_t> toDisplay8(const Image& working, const DisplaySettings& s, const ColorConfig& config) {
    const Box& r = working.region();
    Image show(r, {"R", "G", "B"});
    const int ch[4] = {working.channelIndex("R"), working.channelIndex("G"), working.channelIndex("B"),
                       std::max(working.channelIndex("A"), working.channelIndex("alpha"))};
    const float gain = static_cast<float>(std::exp2(s.exposure));
    const int pick = static_cast<int>(s.channel);  // 0 rgb, 1-4 one channel
    for (int y = r.y0; y < r.y1; ++y) {
        const float* in = working.pixel(r.x0, y);
        float* out = show.pixel(r.x0, y);
        for (int x = 0; x < r.width(); ++x, in += working.numChannels(), out += 3) {
            if (pick == 0) {
                for (int c = 0; c < 3; ++c) out[c] = (ch[c] >= 0 ? in[ch[c]] : 0.0f) * gain;
            } else {
                const int src = ch[pick - 1];
                const float v = src >= 0 ? in[src] : 0.0f;
                out[0] = out[1] = out[2] = s.channel == DisplaySettings::Channel::A ? v : v * gain;  // alpha: as is
            }
        }
    }
    if (s.channel != DisplaySettings::Channel::A) {
        const std::string display = s.display.empty() ? config.defaultDisplay() : s.display;
        const std::string view = s.view.empty() ? config.defaultView(display) : s.view;
        config.convertToDisplay(show, display, view);
    }

    std::vector<std::uint8_t> bytes(std::size_t(r.width()) * std::size_t(r.height()) * 3);
    auto b = [](float v) { return std::uint8_t(std::isfinite(v) ? int(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f) : 0); };
    std::size_t i = 0;
    for (int y = r.y0; y < r.y1; ++y) {
        const float* in = show.pixel(r.x0, y);
        for (int x = 0; x < r.width() * 3; ++x) bytes[i++] = b(in[x]);
    }
    return bytes;
}

std::vector<std::uint8_t> encodePng(int width, int height, const std::vector<std::uint8_t>& rgb) {
    if (width <= 0 || height <= 0 || rgb.size() != std::size_t(width) * std::size_t(height) * 3)
        throw Error("encodePng: " + std::to_string(rgb.size()) + " bytes isn't " + std::to_string(width) + "x" +
                    std::to_string(height) + " RGB");
    // Through a scratch file: works with every OpenImageIO version.
    static std::atomic<int> counter{0};
    const auto path = std::filesystem::temp_directory_path() /
                      ("puke-preview-" + std::to_string(::getpid()) + "-" + std::to_string(counter++) + ".png");
    struct Remove {
        std::filesystem::path p;
        ~Remove() {
            std::error_code ec;
            std::filesystem::remove(p, ec);
        }
    } remove{path};
    auto out = OIIO::ImageOutput::create(path.string());
    const OIIO::ImageSpec spec(width, height, 3, OIIO::TypeDesc::UINT8);
    if (!out || !out->open(path.string(), spec) || !out->write_image(OIIO::TypeDesc::UINT8, rgb.data()) ||
        !out->close())
        throw Error("encodePng: " + (out ? out->geterror() : OIIO::geterror()));
    out.reset();
    std::ifstream in(path, std::ios::binary);
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(in), {});
}

}  // namespace puke
