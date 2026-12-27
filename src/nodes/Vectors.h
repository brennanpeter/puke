#pragma once

// Reading motion vectors (MotionVectors' forward.u/v and backward.u/v
// channels), for the nodes that follow them: VectorWarp, Retime and
// Denoise in motion mode.

#include <algorithm>
#include <cmath>
#include <string>

#include "puke/core/Image.h"
#include "puke/graph/Node.h"

namespace puke::vectors {

inline const char* uName(bool forward) { return forward ? "forward.u" : "backward.u"; }
inline const char* vName(bool forward) { return forward ? "forward.v" : "backward.v"; }

// Throws unless `info` has the forward (or backward) vector channels.
inline void require(const Node& node, const ImageInfo& info, bool forward) {
    for (const char* c : {uName(forward), vName(forward)})
        if (std::find(info.channels.begin(), info.channels.end(), c) == info.channels.end())
            throw Error(node.name() + ": the vectors input has no " + c + " channel (connect a MotionVectors to it)");
}

// Channel `c` of `img` at position (x, y) (pixel centres at i + 0.5),
// bilinear, holding the edge pixels beyond the image's region.
inline double sampleEdge(const Image& img, double x, double y, int c) {
    const Box& r = img.region();
    if (r.empty() || c < 0) return 0;
    const double sx = std::clamp(x - 0.5, double(r.x0), double(r.x1 - 1));
    const double sy = std::clamp(y - 0.5, double(r.y0), double(r.y1 - 1));
    const int x0 = int(std::floor(sx)), y0 = int(std::floor(sy));
    const int x1 = std::min(x0 + 1, r.x1 - 1), y1 = std::min(y0 + 1, r.y1 - 1);
    const double fx = sx - x0, fy = sy - y0;
    const double a = img.pixel(x0, y0)[c], b = img.pixel(x1, y0)[c];
    const double d = img.pixel(x0, y1)[c], e = img.pixel(x1, y1)[c];
    return (a * (1 - fx) + b * fx) * (1 - fy) + (d * (1 - fx) + e * fx) * fy;
}

// One frame's vectors, ready to sample.
struct Field {
    const Image* image = nullptr;
    int u = -1, v = -1;

    Field() = default;
    Field(const Image& img, bool forward)
        : image(&img), u(img.channelIndex(uName(forward))), v(img.channelIndex(vName(forward))) {}
    bool usable() const { return image && u >= 0 && v >= 0 && !image->region().empty(); }
    // Moves (x, y) by the vector there.
    void step(double& x, double& y) const {
        const double du = sampleEdge(*image, x, y, u), dv = sampleEdge(*image, x, y, v);
        x += du, y += dv;
    }
};

}  // namespace puke::vectors
