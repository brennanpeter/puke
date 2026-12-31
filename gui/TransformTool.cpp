#include "TransformTool.h"

#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <cmath>
#include <numbers>
#include <string>

#include "Document.h"
#include "puke/engine/Engine.h"

namespace pukegui {

namespace {

double length(QPointF v) { return std::hypot(v.x(), v.y()); }

// The angle of `v` in degrees, counter-clockwise on screen (y points down),
// as Transform's rotate turns.
double screenAngle(QPointF v) { return std::atan2(-v.y(), v.x()) * 180 / std::numbers::pi; }

// Keeps a scale from reaching zero (which can't be undone by dragging).
double notZero(double s) { return std::fabs(s) < 1e-3 ? (s < 0 ? -1e-3 : 1e-3) : s; }

}  // namespace

QPointF TransformTool::State::linear(QPointF v) const {
    // As TransformNode::matrix: rotate(-degrees) * scale.
    const double a = -rotate * std::numbers::pi / 180, cs = std::cos(a), sn = std::sin(a);
    const double x = scale.x() * v.x(), y = scale.y() * v.y();
    return {cs * x - sn * y, sn * x + cs * y};
}

QPointF TransformTool::State::unlinear(QPointF v) const {
    const double a = -rotate * std::numbers::pi / 180, cs = std::cos(a), sn = std::sin(a);
    const double x = cs * v.x() + sn * v.y(), y = -sn * v.x() + cs * v.y();
    return {x / notZero(scale.x()), y / notZero(scale.y())};
}

QPointF TransformTool::State::map(QPointF p) const { return pivot() + linear(p - center); }

TransformTool::TransformTool(Document& doc, QObject* parent) : ViewerTool(parent), doc_(doc) {
    connect(&doc_, &Document::selectionChanged, this, [this] {
        release({});  // a drag can't carry on to another node
        inputFrameValid_ = false;
        emit changed();
    });
    // Anything upstream, or the frame, can change the input's frame.
    auto refresh = [this] {
        inputFrameValid_ = false;
        if (node()) emit changed();
    };
    connect(&doc_, &Document::paramChanged, this, refresh);
    connect(&doc_, &Document::structureChanged, this, refresh);
    connect(&doc_, &Document::settingsChanged, this, refresh);
    connect(&doc_, &Document::frameChanged, this, refresh);
}

puke::Node* TransformTool::node() const {
    puke::Node* n = doc_.selected();
    return n && std::string(n->typeName()) == "Transform" ? n : nullptr;
}

std::optional<TransformTool::State> TransformTool::state() const {
    puke::Node* n = node();
    if (!n) return std::nullopt;
    const double frame = doc_.frame();
    auto vec2 = [&](const char* key, QPointF fallback) -> std::optional<QPointF> {
        const auto v = n->valueAt(key, frame);
        if (!v) return fallback;
        if (const auto* p = std::get_if<puke::Vec2>(&*v)) return QPointF((*p)[0], (*p)[1]);
        return std::nullopt;  // typed in wrong: the render says so
    };
    const auto invert = n->valueAt("invert", frame);
    if (invert && std::get_if<bool>(&*invert) && std::get<bool>(*invert)) return std::nullopt;
    State s;
    const auto t = vec2("translate", {0, 0}), c = vec2("center", {0, 0});
    if (!t || !c) return std::nullopt;
    s.translate = *t, s.center = *c;
    s.scale = {1, 1};
    // A number may be stored as an int (typed in, or from a file).
    auto number = [](const puke::ParamValue& v) -> std::optional<double> {
        if (const auto* d = std::get_if<double>(&v)) return *d;
        if (const auto* i = std::get_if<int>(&v)) return *i;
        return std::nullopt;
    };
    if (const auto v = n->valueAt("scale", frame)) {
        if (const auto d = number(*v)) s.scale = {*d, *d};
        else if (const auto* p = std::get_if<puke::Vec2>(&*v)) s.scale = {(*p)[0], (*p)[1]};
        else return std::nullopt;
    }
    if (const auto v = n->valueAt("rotate", frame)) {
        const auto d = number(*v);
        if (!d) return std::nullopt;
        s.rotate = *d;
    }
    return s;
}

std::optional<std::array<QPointF, 4>> TransformTool::outline(const State& s) const {
    puke::Node* n = node();
    if (!n) return std::nullopt;
    if (!inputFrameValid_) {
        inputFrameValid_ = true;
        inputFrame_.reset();
        if (const puke::Node* input = n->input(0)) {
            try {
                puke::Engine engine(puke::EngineOptions{.threads = 1});
                const puke::Box f = engine.info(*input, doc_.settings().context(doc_.frame())).displayWindow;
                inputFrame_ = {double(f.x0), double(f.y0), double(f.x1), double(f.y1)};
            } catch (const puke::Error&) {  // the input can't render: no handle
            }
        }
    }
    if (!inputFrame_) return std::nullopt;
    const auto& [x0, y0, x1, y1] = *inputFrame_;
    return std::array<QPointF, 4>{s.map({x0, y0}), s.map({x1, y0}), s.map({x1, y1}), s.map({x0, y1})};
}

bool TransformTool::press(QPointF p, double tolerance) {
    const auto s = state();
    const auto o = s ? outline(*s) : std::nullopt;
    if (!o) return false;
    part_ = Part::None;
    const QPointF pivot = s->pivot();
    auto near = [&](QPointF a, double within) { return length(p - a) <= within; };
    if (near(pivot, 1.5 * tolerance)) {
        part_ = Part::Pivot;
    } else {
        for (int i = 0; i < 4 && part_ == Part::None; ++i)
            if (near((*o)[i], 2 * tolerance)) part_ = Part::Corner, handle_ = i;
        for (int i = 0; i < 4 && part_ == Part::None; ++i)
            if (near(((*o)[i] + (*o)[(i + 1) % 4]) / 2, 2 * tolerance)) part_ = Part::Side, handle_ = i;
        if (part_ == Part::None && std::fabs(length(p - pivot) - kRingRadius * tolerance) <= tolerance)
            part_ = Part::Ring;
        if (part_ == Part::None && QPolygonF({(*o)[0], (*o)[1], (*o)[2], (*o)[3]}).containsPoint(p, Qt::WindingFill))
            part_ = Part::Move;
    }
    if (part_ == Part::None) return false;
    from_ = p;
    start_ = *s;
    startOutline_ = *o;
    return true;
}

bool TransformTool::move(QPointF p) {
    puke::Node* n = node();
    if (part_ == Part::None || !n) return false;
    if (!editOpen_) {
        static const char* names[] = {"", "Move", "Scale", "Scale", "Rotate", "Move pivot of"};
        doc_.beginEdit(QString("%1 %2").arg(names[int(part_)], QString::fromStdString(n->name())));
        editOpen_ = true;
    }
    const State& s = start_;
    const QPointF pivot = s.pivot(), delta = p - from_;
    auto setVec2 = [&](const char* key, QPointF v) { doc_.setParam(*n, key, puke::Vec2{v.x(), v.y()}); };
    switch (part_) {
    case Part::Move:
        setVec2("translate", s.translate + delta);
        break;
    case Part::Corner: {
        // Evenly, by how much further the corner is from the pivot.
        const double before = length(from_ - pivot);
        if (before < 1e-9) break;
        const double k = length(p - pivot) / before;
        setVec2("scale", {notZero(s.scale.x() * k), notZero(s.scale.y() * k)});
        break;
    }
    case Part::Side: {
        // Across the side only: its distance from the pivot along the
        // input's x (left and right sides) or y (top and bottom).
        const bool across = handle_ == 1 || handle_ == 3;  // right, left: x
        const QPointF a = s.unlinear(from_ - pivot), b = s.unlinear(p - pivot);
        const double before = across ? a.x() : a.y(), now = across ? b.x() : b.y();
        if (std::fabs(before) < 1e-9) break;
        QPointF scale = s.scale;
        (across ? scale.rx() : scale.ry()) = notZero((across ? scale.x() : scale.y()) * now / before);
        setVec2("scale", scale);
        break;
    }
    case Part::Ring: {
        double turn = screenAngle(p - pivot) - screenAngle(from_ - pivot);
        turn = std::remainder(turn, 360.0);
        doc_.setParam(*n, "rotate", s.rotate + turn);
        break;
    }
    case Part::Pivot: {
        // The pivot moves with the mouse; translate makes up for the new
        // center, so the picture stays where it is.
        const QPointF center = s.center + s.unlinear(delta);
        setVec2("center", center);
        setVec2("translate", s.translate + s.center - center + delta);
        break;
    }
    case Part::None:
        break;
    }
    return true;
}

bool TransformTool::release(QPointF) {
    if (part_ == Part::None) return false;
    part_ = Part::None;
    if (editOpen_) {
        doc_.endEdit();
        editOpen_ = false;
    }
    return true;
}

void TransformTool::paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double) const {
    const auto s = state();
    const auto o = s ? outline(*s) : std::nullopt;
    if (!o) return;
    p.setRenderHint(QPainter::Antialiasing);
    const QColor line(255, 190, 60), dark(30, 30, 30);
    QPainterPath frame;
    frame.moveTo(toWidget((*o)[0]));
    for (int i = 1; i < 4; ++i) frame.lineTo(toWidget((*o)[i]));
    frame.closeSubpath();
    p.setPen(QPen(line, 1.5));
    p.setBrush(Qt::NoBrush);
    p.drawPath(frame);
    auto square = [&](QPointF at, bool active) {
        p.setBrush(active ? line : dark);
        p.drawRect(QRectF(toWidget(at) - QPointF(4, 4), QSizeF(8, 8)));
    };
    for (int i = 0; i < 4; ++i) {
        square((*o)[i], part_ == Part::Corner && handle_ == i);
        square(((*o)[i] + (*o)[(i + 1) % 4]) / 2, part_ == Part::Side && handle_ == i);
    }
    // The ring, with a tick at the rotation, and the pivot.
    const QPointF pivot = toWidget(s->pivot());
    const double r = kRingRadius * kHitPixels;
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(line, part_ == Part::Ring ? 2.5 : 1.2));
    p.drawEllipse(pivot, r, r);
    const double a = s->rotate * std::numbers::pi / 180;
    p.drawLine(pivot + QPointF(std::cos(a), -std::sin(a)) * (r - 8), pivot + QPointF(std::cos(a), -std::sin(a)) * (r + 8));
    p.setPen(QPen(line, part_ == Part::Pivot ? 2.5 : 1.5));
    p.drawEllipse(pivot, 5, 5);
    p.drawLine(pivot - QPointF(10, 0), pivot + QPointF(10, 0));
    p.drawLine(pivot - QPointF(0, 10), pivot + QPointF(0, 10));
}

}  // namespace pukegui
