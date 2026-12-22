#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "puke/core/Image.h"

namespace puke {

class ColorConfig;

// How a viewer shows working-space pixels.
struct DisplaySettings {
    std::string display, view;  // OCIO display and view; empty: the config's defaults
    double exposure = 0;        // stops, applied before the view (not to alpha)
    enum class Channel { RGB, R, G, B, A } channel = Channel::RGB;  // one channel shows as gray
};

// Working-space pixels -> 8-bit RGB for a screen: pick channels, apply
// exposure, then the display and view (alpha is shown as is). Returns
// width * height * 3 bytes, rows top to bottom. Missing channels read as
// zero; not-a-number and infinite values as black. Throws Error for an
// unknown display or view.
std::vector<std::uint8_t> toDisplay8(const Image& working, const DisplaySettings& settings);
std::vector<std::uint8_t> toDisplay8(const Image& working, const DisplaySettings& settings, const ColorConfig& config);

// 8-bit RGB pixels (as toDisplay8 returns them) as a PNG file's bytes.
std::vector<std::uint8_t> encodePng(int width, int height, const std::vector<std::uint8_t>& rgb);

}  // namespace puke
