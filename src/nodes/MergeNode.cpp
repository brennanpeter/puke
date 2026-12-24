#include "puke/nodes/MergeNode.h"

#include "Rows.h"
#include "Specs.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string_view>
#include <utility>
#include <vector>

namespace puke {
namespace {

enum class Op {
    Over, Under, Plus, From, Minus, Multiply, Screen, Difference,
    Max, Min, Average, Copy, In, Out, Atop, Xor, Mask, Stencil
};

Op parseOp(const Node& node, const std::string& s) {
    static const std::pair<std::string_view, Op> table[] = {
        {"over", Op::Over},         {"under", Op::Under},   {"plus", Op::Plus},
        {"from", Op::From},         {"minus", Op::Minus},   {"multiply", Op::Multiply},
        {"screen", Op::Screen},     {"difference", Op::Difference},
        {"max", Op::Max},           {"min", Op::Min},       {"average", Op::Average},
        {"copy", Op::Copy},         {"in", Op::In},         {"out", Op::Out},
        {"atop", Op::Atop},         {"xor", Op::Xor},       {"mask", Op::Mask},
        {"stencil", Op::Stencil},
    };
    for (const auto& [name, op] : table)
        if (name == s) return op;
    throw Error(node.name() + ": unknown merge operation '" + s + "'");
}

inline float apply(Op op, float A, float B, float a, float b) {
    switch (op) {
        case Op::Over: return A + B * (1 - a);
        case Op::Under: return A * (1 - b) + B;
        case Op::Plus: return A + B;
        case Op::From: return B - A;
        case Op::Minus: return A - B;
        case Op::Multiply: return A * B;
        case Op::Screen: return A + B - A * B;
        case Op::Difference: return std::fabs(A - B);
        case Op::Max: return std::max(A, B);
        case Op::Min: return std::min(A, B);
        case Op::Average: return (A + B) * 0.5f;
        case Op::Copy: return A;
        case Op::In: return A * b;
        case Op::Out: return A * (1 - b);
        case Op::Atop: return A * b + B * (1 - a);
        case Op::Xor: return A * (1 - b) + B * (1 - a);
        case Op::Mask: return B * a;
        case Op::Stencil: return B * (1 - a);
    }
    return B;
}

ChannelList mergedChannels(const ChannelList& b, const ChannelList& a) {
    ChannelList out = b;
    for (const auto& ch : a)
        if (std::find(out.begin(), out.end(), ch) == out.end()) out.push_back(ch);
    return out;
}

int indexOf(const ChannelList& list, const std::string& name) {
    auto it = std::find(list.begin(), list.end(), name);
    return it == list.end() ? -1 : static_cast<int>(it - list.begin());
}

// Where each output channel comes from in A's and B's rows (-1: absent, 0).
struct Layout {
    int n, na, nb, aAlpha, bAlpha;
    const int* ia;
    const int* ib;
    float mix;
};

// One row, `width` pixels, for one operation: made a template so the
// operation is chosen once per row, not per pixel and channel.
template <Op op>
void mergeRow(float* px, const float* A, const float* B, int width, const Layout& l) {
    for (int x = 0; x < width; ++x, px += l.n, A += l.na, B += l.nb) {
        const float a = l.aAlpha >= 0 ? A[l.aAlpha] : 0.0f;
        const float b = l.bAlpha >= 0 ? B[l.bAlpha] : 0.0f;
        for (int c = 0; c < l.n; ++c) {
            const float Av = l.ia[c] >= 0 ? A[l.ia[c]] : 0.0f;
            const float Bv = l.ib[c] >= 0 ? B[l.ib[c]] : 0.0f;
            px[c] = Bv + (apply(op, Av, Bv, a, b) - Bv) * l.mix;
        }
    }
}

using RowFn = void (*)(float*, const float*, const float*, int, const Layout&);
template <std::size_t... I>
constexpr std::array<RowFn, sizeof...(I)> rowFns(std::index_sequence<I...>) {
    return {mergeRow<static_cast<Op>(I)>...};
}
constexpr auto kRowFns = rowFns(std::make_index_sequence<static_cast<std::size_t>(Op::Stencil) + 1>{});

}  // namespace

ImageInfo MergeNode::computeInfo(const RenderContext&, std::span<const ImageInfo* const> inputs) const {
    const ImageInfo& B = *inputs[0];
    if (!inputs[1]) return B;
    const ImageInfo& A = *inputs[1];
    parseOp(*this, param<std::string>("operation", "over"));  // report bad names early

    ImageInfo info;
    info.displayWindow = B.displayWindow;
    info.channels = mergedChannels(B.channels, A.channels);

    const std::string bbox = param<std::string>("bbox", "union");
    if (bbox == "union") info.dataWindow = A.dataWindow.unite(B.dataWindow);
    else if (bbox == "intersection") info.dataWindow = A.dataWindow.intersect(B.dataWindow);
    else if (bbox == "A") info.dataWindow = A.dataWindow;
    else if (bbox == "B") info.dataWindow = B.dataWindow;
    else throw Error(name() + ": bbox must be union, intersection, A or B, not '" + bbox + "'");
    return info;
}

Image MergeNode::compute(const RenderContext&, const Box& region,
                         std::span<const Image* const> inputs) const {
    const Image& B = *inputs[0];
    if (!inputs[1]) return cropped(B, region);
    const Image& A = *inputs[1];

    const Op op = parseOp(*this, param<std::string>("operation", "over"));
    const float mix = static_cast<float>(numberParam("mix", 1.0));

    const ChannelList channels = mergedChannels(B.channels(), A.channels());
    const int n = static_cast<int>(channels.size());
    std::vector<int> ia(n), ib(n);
    for (int c = 0; c < n; ++c) {
        ia[c] = indexOf(A.channels(), channels[c]);
        ib[c] = indexOf(B.channels(), channels[c]);
    }
    const int aAlpha = A.channelIndex("A");
    const int bAlpha = B.channelIndex("A");

    Image out(region, channels);
    const Layout layout{n, A.numChannels(), B.numChannels(), aAlpha, bAlpha, ia.data(), ib.data(), mix};
    const RowFn mergeRow = kRowFns[static_cast<std::size_t>(op)];
    RowReader rowsA(A, region.x0, region.x1), rowsB(B, region.x0, region.x1);
    for (int y = region.y0; y < region.y1; ++y)
        mergeRow(out.pixel(region.x0, y), rowsA.row(y), rowsB.row(y), region.width(), layout);
    return out;
}

std::vector<ParamSpec> MergeNode::paramSpecs() const {
    using namespace specs;
    return {
        choice("operation",
               {"over", "under", "plus", "from", "minus", "multiply", "screen", "difference", "max", "min", "average",
                "copy", "in", "out", "atop", "xor", "mask", "stencil"},
               "over", "How A (input 1) combines with B (input 0)"),
        choice("bbox", {"union", "intersection", "A", "B"}, "union", "Output data window"),
        make("mix", Kind::Double, 1.0, "Blend between B (0) and the result (1)"),
    };
}

}  // namespace puke
