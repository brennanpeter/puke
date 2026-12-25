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

// Dragging the selected CornerPin node's four `to` corners in the viewer.
//
// It draws the shape they make and a handle at each, numbered. Dragging a
// handle moves that corner (keying it at the current frame once it's
// animated); each drag is one undo step. A corner that isn't set is drawn
// at the project format's corner, and dragging it sets it.
class CornerPinTool : public ViewerTool {
    Q_OBJECT
public:
    explicit CornerPinTool(Document& doc, QObject* parent = nullptr);

    // The selected node, if it's a CornerPin: what this edits.
    puke::Node* node() const;

    bool press(QPointF p, double tolerance) override;
    bool move(QPointF p) override;
    bool release(QPointF p) override;
    void paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double zoom) const override;

private:
    // The `to` corners at the current frame.
    std::optional<std::array<QPointF, 4>> corners() const;

    Document& doc_;
    int drag_ = -1;  // the corner being dragged, or -1
    QPointF dragFrom_;
    bool editOpen_ = false;
};

}  // namespace pukegui
