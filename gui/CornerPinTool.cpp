#include "CornerPinTool.h"

#include <QPainter>
#include <QPainterPath>

#include <cmath>
#include <string>

#include "Document.h"

namespace pukegui {

CornerPinTool::CornerPinTool(Document& doc, QObject* parent) : ViewerTool(parent), doc_(doc) {
    connect(&doc_, &Document::selectionChanged, this, [this] {
        release({});  // a drag can't carry on to another node
        emit changed();
    });
    connect(&doc_, &Document::paramChanged, this, [this](puke::Node* n) {
        if (n == node()) emit changed();
    });
    // Animated corners move with the frame.
    connect(&doc_, &Document::frameChanged, this, &ViewerTool::changed);
}

puke::Node* CornerPinTool::node() const {
    puke::Node* n = doc_.selected();
    return n && std::string(n->typeName()) == "CornerPin" ? n : nullptr;
}

std::optional<std::array<QPointF, 4>> CornerPinTool::corners() const {
    puke::Node* n = node();
    if (!n) return std::nullopt;
    const puke::Box f = doc_.settings().format.box();
    std::array<QPointF, 4> out{QPointF(f.x0, f.y0), QPointF(f.x1, f.y0), QPointF(f.x1, f.y1), QPointF(f.x0, f.y1)};
    for (int i = 0; i < 4; ++i)
        if (const auto v = n->valueAt("to" + std::to_string(i + 1), doc_.frame())) {
            const auto* p = std::get_if<puke::Vec2>(&*v);
            if (!p) return std::nullopt;  // typed in wrong: the render says so
            out[i] = QPointF((*p)[0], (*p)[1]);
        }
    return out;
}

bool CornerPinTool::press(QPointF p, double tolerance) {
    const auto c = corners();
    if (!c) return false;
    double best = 2 * tolerance;  // handles are a little bigger than a line's hit distance
    drag_ = -1;
    for (int i = 0; i < 4; ++i) {
        const double d = std::hypot(p.x() - (*c)[i].x(), p.y() - (*c)[i].y());
        if (d <= best) best = d, drag_ = i;
    }
    if (drag_ < 0) return false;
    dragFrom_ = p;
    return true;
}

bool CornerPinTool::move(QPointF p) {
    puke::Node* n = node();
    const auto c = corners();
    if (drag_ < 0 || !n || !c) return false;
    if (!editOpen_) {
        doc_.beginEdit("Move corner " + QString::number(drag_ + 1));
        editOpen_ = true;
    }
    const QPointF to = (*c)[drag_] + (p - dragFrom_);
    dragFrom_ = p;
    doc_.setParam(*n, "to" + std::to_string(drag_ + 1), puke::Vec2{to.x(), to.y()});
    return true;
}

bool CornerPinTool::release(QPointF) {
    if (drag_ < 0) return false;
    drag_ = -1;
    if (editOpen_) {
        doc_.endEdit();
        editOpen_ = false;
    }
    return true;
}

void CornerPinTool::paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double) const {
    const auto c = corners();
    if (!c) return;
    p.setRenderHint(QPainter::Antialiasing);
    const QColor line(255, 190, 60);
    QPainterPath shape;
    shape.moveTo(toWidget((*c)[0]));
    for (int i = 1; i < 4; ++i) shape.lineTo(toWidget((*c)[i]));
    shape.closeSubpath();
    p.setPen(QPen(line, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawPath(shape);
    for (int i = 0; i < 4; ++i) {
        const QPointF w = toWidget((*c)[i]);
        p.setBrush(i == drag_ ? line : QColor(30, 30, 30));
        p.drawRect(QRectF(w - QPointF(4, 4), QSizeF(8, 8)));
        p.drawText(w + QPointF(7, -7), QString::number(i + 1));
    }
}

}  // namespace pukegui
