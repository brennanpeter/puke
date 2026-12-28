#pragma once

// Reading motion vectors, for the nodes that follow them: VectorWarp,
// VectorBlur, and Retime and Denoise in motion mode. Two kinds:
//
//   puke's (MotionVectors): forward.u/v, where a pixel's point is on the
//     next frame, and backward.u/v, on the previous one, relative to it, in
//     pixels with y down;
//   Blender's Vector pass (a Read of a multilayer EXR): Vector.X/Y, where
//     the point was on the previous frame, and Vector.Z/W, where it is now
//     relative to the next frame, in pixels with y up. So backward is
//     (X, -Y) and forward (-Z, W).

#include <algorithm>
#include <cmath>
#include <string>

#include "puke/core/Image.h"
#include "puke/graph/Node.h"

namespace puke::vectors {

inline const char* uName(bool forward) { return forward ? "forward.u" : "backward.u"; }
inline const char* vName(bool forward) { return forward ? "forward.v" : "backward.v"; }

// Blender's channels for the forward (or backward) vectors, and the signs
// that make them puke's.
struct Blender {
    const char* u;
    const char* v;
    double su, sv;
};
inline Blender blender(bool forward) {
    return forward ? Blender{"Vector.Z", "Vector.W", -1, 1} : Blender{"Vector.X", "Vector.Y", 1, -1};
}

// Throws unless `info` has the forward (or backward) vectors, either kind.
inline void require(const Node& node, const ImageInfo& info, bool forward) {
    auto has = [&](const char* c) { return std::find(info.channels.begin(), info.channels.end(), c) != info.channels.end(); };
    if (has(blender(forward).u) && has(blender(forward).v) && !has(uName(forward))) return;
    for (const char* c : {uName(forward), vName(forward)})
        if (!has(c))
            throw Error(node.name() + ": the vectors input has no " + c +
                        " channel (connect a MotionVectors to it, or a Read of a Blender render with its Vector pass)");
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

// One frame's vectors, ready to sample, as puke's (either kind).
struct Field {
    const Image* image = nullptr;
    int u = -1, v = -1;
    double su = 1, sv = 1;  // signs: Blender's point the other way in places

    Field() = default;
    Field(const Image& img, bool forward)
        : image(&img), u(img.channelIndex(uName(forward))), v(img.channelIndex(vName(forward))) {
        if (u < 0 && v < 0) {
            const Blender b = blender(forward);
            u = img.channelIndex(b.u), v = img.channelIndex(b.v), su = b.su, sv = b.sv;
        }
    }
    bool usable() const { return image && u >= 0 && v >= 0 && !image->region().empty(); }
    // The vector at (x, y), bilinear.
    void at(double x, double y, double& du, double& dv) const {
        du = su * sampleEdge(*image, x, y, u), dv = sv * sampleEdge(*image, x, y, v);
    }
    // The vector at pixel (x, y), which must be in the image.
    void atPixel(int x, int y, double& du, double& dv) const {
        const float* p = image->pixel(x, y);
        du = su * p[u], dv = sv * p[v];
    }
    // Moves (x, y) by the vector there.
    void step(double& x, double& y) const {
        double du, dv;
        at(x, y, du, dv);
        x += du, y += dv;
    }
};

}  // namespace puke::vectors
