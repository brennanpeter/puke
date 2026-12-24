#pragma once

// Row access for per-pixel loops. Internal to src/nodes.

#include <algorithm>
#include <vector>

#include "puke/core/Image.h"

namespace puke {

// Rows of an input image over the columns x0..x1, in the image's own
// channel layout, so a loop can read pixel x at row[(x - x0) * channels].
// Where the image covers the whole span, row() points straight into it;
// otherwise it fills a buffer of its own, zero where the image has no
// pixels (as Image::at() would return).
class RowReader {
public:
    RowReader(const Image& img, int x0, int x1)
        : img_(img), x0_(x0), x1_(x1), n_(img.numChannels()),
          buf_(static_cast<std::size_t>(std::max(0, x1 - x0)) * n_) {}

    const float* row(int y) {
        const Box& r = img_.region();
        if (y >= r.y0 && y < r.y1 && r.x0 <= x0_ && r.x1 >= x1_) return img_.pixel(x0_, y);
        std::fill(buf_.begin(), buf_.end(), 0.0f);
        const int from = std::max(x0_, r.x0), to = std::min(x1_, r.x1);
        if (y >= r.y0 && y < r.y1 && from < to)
            std::copy_n(img_.pixel(from, y), static_cast<std::size_t>(to - from) * n_,
                        buf_.data() + static_cast<std::size_t>(from - x0_) * n_);
        return buf_.data();
    }

private:
    const Image& img_;
    int x0_, x1_, n_;
    std::vector<float> buf_;
};

}  // namespace puke
