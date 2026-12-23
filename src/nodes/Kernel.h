#pragma once

// Filter kernels shared by nodes. Internal to src/nodes.

#include <cmath>
#include <vector>

namespace puke::kernels {

// Normalized gaussian weights for offsets -r..r, reaching size/2 pixels each
// way (3 standard deviations). {1} for sizes too small to show.
inline std::vector<float> gaussian(double size) {
    const double sigma = size / 6;
    if (sigma < 0.05) return {1.0f};  // narrower than a pixel can show
    const int r = static_cast<int>(std::ceil(size / 2));
    std::vector<double> w;
    double sum = 0;
    for (int k = -r; k <= r; ++k) {
        w.push_back(std::exp(-k * k / (2 * sigma * sigma)));
        sum += w.back();
    }
    std::vector<float> out;
    for (double v : w) out.push_back(static_cast<float>(v / sum));
    return out;
}

}  // namespace puke::kernels
