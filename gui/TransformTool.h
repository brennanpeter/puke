#pragma once

#include <QPointF>

#include <array>
#include <optional>

#include "ViewerTool.h"

namespace puke {
class Node;
}

namespace pukegui {

class Document;

// Moving, scaling and rotating the selected Transform node in the viewer,
// as in a paint program's free transform.
//
// It draws the input's frame where the transform puts it, with a square
// at each corner and in the middle of each side, a ring around the pivot
// (center, moved by translate) and the pivot itself. Dragging:
//   inside the frame     moves it (translate)
//   a corner             scales it evenly about the pivot (scale)
//   a side               scales it across that side only
//   the ring             rotates it about the pivot (rotate)
//   the pivot            moves the pivot (center), leaving the picture where
//                        it is (translate makes up the difference)
// Each drag is one undo step, keying the parameters it changes at the
// current frame once they're animated. Not shown for an inverted
// Transform, or one with no input.
class TransformTool : public ViewerTool {
    Q_OBJECT
public:
    explicit TransformTool(Document& doc, QObject* parent = nullptr);

    // The selected node, if it's a Transform: what this edits.
    puke::Node* node() const;

    // The ring's radius, in hit distances (so it's the same size on screen
    // at any zoom: 72 widget pixels).
    static constexpr double kRingRadius = 12;

    bool press(QPointF p, double tolerance) override;
    bool move(QPointF p) override;
    bool release(QPointF p) override;
    void paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double zoom) const override;

private:
    // The parameters at the current frame.
    struct State {
        QPointF translate, center, scale;
        double rotate = 0;
        QPointF pivot() const { return center + translate; }
        // Input pixels to output pixels.
        QPointF map(QPointF p) const;
        // The scale and rotation alone, and their inverse.
        QPointF linear(QPointF v) const;
        QPointF unlinear(QPointF v) const;
    };
    std::optional<State> state() const;
    // The input's frame, transformed: corners going round from top left.
    std::optional<std::array<QPointF, 4>> outline(const State& s) const;

    enum class Part { None, Move, Corner, Side, Ring, Pivot };
    Document& doc_;
    Part part_ = Part::None;
    int handle_ = -1;  // which corner or side (0..3)
    QPointF from_;     // where the drag started
    State start_;      // the parameters then
    std::array<QPointF, 4> startOutline_{};
    bool editOpen_ = false;
    // The input's frame, worked out once until something changes.
    mutable std::optional<std::array<double, 4>> inputFrame_;
    mutable bool inputFrameValid_ = false;
};

}  // namespace pukegui
