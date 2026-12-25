#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

#include "puke/core/Box.h"

namespace puke {

// 2D perspective transform (a homography) in pixel coordinates (y down):
//   w  = g*x + h*y + 1
//   x' = (a*x + b*y + c) / w
//   y' = (d*x + e*y + f) / w
// It maps any four-sided shape onto any other: what a flat surface does
// when the camera looks at it from a different place. Points where w is
// zero or negative are on or behind the new view's horizon: they have no
// place in it. fromQuads() scales the matrix so w is positive at its
// `from` points.
struct Homography {
    std::array<double, 9> m{1, 0, 0, 0, 1, 0, 0, 0, 1};  // a b c / d e f / g h 1, row by row

    using Point = std::array<double, 2>;
    using Quad = std::array<Point, 4>;

    // The homography taking each of `from` to the same point of `to`. The
    // points needn't be a shape's corners (tracking markers anywhere on a
    // surface will do), but no three of either may be in a line, and `to`
    // must be `from` as a camera could see it: nullopt if the map would
    // put any of them beyond the horizon (one point crossing a line through
    // two others, or a shape's sides crossing).
    static std::optional<Homography> fromQuads(const Quad& from, const Quad& to) {
        if (!general(from) || !general(to)) return std::nullopt;
        // Eight equations in a..h, two per point, solved by Gaussian elimination.
        double A[8][9];
        for (int i = 0; i < 4; ++i) {
            const double x = from[i][0], y = from[i][1], u = to[i][0], v = to[i][1];
            const double r0[9] = {x, y, 1, 0, 0, 0, -u * x, -u * y, u};
            const double r1[9] = {0, 0, 0, x, y, 1, -v * x, -v * y, v};
            std::copy(r0, r0 + 9, A[2 * i]);
            std::copy(r1, r1 + 9, A[2 * i + 1]);
        }
        for (int col = 0; col < 8; ++col) {
            int pivot = col;
            for (int r = col + 1; r < 8; ++r)
                if (std::fabs(A[r][col]) > std::fabs(A[pivot][col])) pivot = r;
            if (std::fabs(A[pivot][col]) < 1e-12) return std::nullopt;
            std::swap(A[col], A[pivot]);
            for (int r = 0; r < 8; ++r) {
                if (r == col) continue;
                const double k = A[r][col] / A[col][col];
                for (int c = col; c < 9; ++c) A[r][c] -= k * A[col][c];
            }
        }
        Homography H;
        for (int i = 0; i < 8; ++i) H.m[i] = A[i][8] / A[i][i];
        H.m[8] = 1;
        if (H.m[6] * from[0][0] + H.m[7] * from[0][1] + 1 < 0)
            for (double& v : H.m) v = -v;  // the same map, with w positive where the points are
        for (const auto& [x, y] : from)
            if (H.m[6] * x + H.m[7] * y + H.m[8] <= 1e-9) return std::nullopt;  // some on each side of the horizon
        return H;
    }

    // Whether no three of the four points are in a line.
    static bool general(const Quad& q) {
        for (int skip = 0; skip < 4; ++skip) {
            const Point* p[3];
            for (int i = 0, n = 0; i < 4; ++i)
                if (i != skip) p[n++] = &q[i];
            const Point &a = *p[0], &b = *p[1], &c = *p[2];
            const double cross = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
            if (std::fabs(cross) <= 1e-9) return false;
        }
        return true;
    }

    bool isIdentity() const { return m == Homography{}.m; }

    double determinant() const {
        return m[0] * (m[4] * m[8] - m[5] * m[7]) - m[1] * (m[3] * m[8] - m[5] * m[6]) +
               m[2] * (m[3] * m[7] - m[4] * m[6]);
    }
    bool invertible() const { return std::fabs(determinant()) > 1e-12; }

    // The inverse, up to scale: its w may be negative where it's meant to be
    // used (fromQuads() with the corners swapped doesn't have that problem).
    Homography inverse() const {
        const double id = 1.0 / determinant();
        Homography r;
        r.m = {(m[4] * m[8] - m[5] * m[7]) * id, (m[2] * m[7] - m[1] * m[8]) * id, (m[1] * m[5] - m[2] * m[4]) * id,
               (m[5] * m[6] - m[3] * m[8]) * id, (m[0] * m[8] - m[2] * m[6]) * id, (m[2] * m[3] - m[0] * m[5]) * id,
               (m[3] * m[7] - m[4] * m[6]) * id, (m[1] * m[6] - m[0] * m[7]) * id, (m[0] * m[4] - m[1] * m[3]) * id};
        return r;
    }

    // (A * B) applies B first, then A.
    Homography operator*(const Homography& o) const {
        Homography r;
        for (int i = 0; i < 3; ++i)
            for (int j = 0; j < 3; ++j) {
                double s = 0;
                for (int k = 0; k < 3; ++k) s += m[i * 3 + k] * o.m[k * 3 + j];
                r.m[i * 3 + j] = s;
            }
        return r;
    }

    // Where (x, y) goes; nullopt if it goes to infinity or beyond (the
    // point is on or behind the horizon of the new view).
    std::optional<Point> apply(double x, double y) const {
        const double w = m[6] * x + m[7] * y + m[8];
        if (w <= 1e-9) return std::nullopt;
        return Point{(m[0] * x + m[1] * y + m[2]) / w, (m[3] * x + m[4] * y + m[5]) / w};
    }

    // Smallest pixel box containing the mapped area of `box`; nullopt if
    // part of it goes beyond the horizon (it has no bounds). Empty in,
    // empty out.
    std::optional<Box> mapBounds(const Box& box) const {
        if (box.empty()) return Box{};
        double minX = HUGE_VAL, minY = HUGE_VAL, maxX = -HUGE_VAL, maxY = -HUGE_VAL;
        for (const auto& [x, y] : {Point{double(box.x0), double(box.y0)}, Point{double(box.x1), double(box.y0)},
                                   Point{double(box.x0), double(box.y1)}, Point{double(box.x1), double(box.y1)}}) {
            const auto p = apply(x, y);
            if (!p) return std::nullopt;
            minX = std::min(minX, (*p)[0]);
            minY = std::min(minY, (*p)[1]);
            maxX = std::max(maxX, (*p)[0]);
            maxY = std::max(maxY, (*p)[1]);
        }
        constexpr double kLimit = 1 << 28;
        auto toInt = [&](double v) { return static_cast<int>(std::clamp(v, -kLimit, kLimit)); };
        constexpr double eps = 1e-9;
        return Box{toInt(std::floor(minX + eps)), toInt(std::floor(minY + eps)), toInt(std::ceil(maxX - eps)),
                   toInt(std::ceil(maxY - eps))};
    }
};

}  // namespace puke
