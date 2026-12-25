#include "TrackerTool.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

#include "Document.h"
#include "puke/nodes/PlanarTrackerNode.h"

namespace pukegui {

namespace {

double asNumber(const puke::ParamValue& v, double fallback) {
    if (const auto* i = std::get_if<int>(&v)) return *i;
    if (const auto* d = std::get_if<double>(&v)) return *d;
    return fallback;
}

std::optional<QPointF> asPoint(const puke::ParamValue& v) {
    if (const auto* p = std::get_if<puke::Vec2>(&v)) return QPointF((*p)[0], (*p)[1]);
    if (const auto* d = std::get_if<double>(&v)) return QPointF(*d, *d);
    return std::nullopt;
}

QRectF square(QPointF center, double size) {
    return {center.x() - size / 2, center.y() - size / 2, size, size};
}

// How far `p` is from the edge of `r` (0 on it), and whether it's inside.
double edgeDistance(const QRectF& r, QPointF p) {
    const double dx = std::max({r.left() - p.x(), p.x() - r.right(), 0.0});
    const double dy = std::max({r.top() - p.y(), p.y() - r.bottom(), 0.0});
    if (dx > 0 || dy > 0) return std::hypot(dx, dy);
    return std::min({p.x() - r.left(), r.right() - p.x(), p.y() - r.top(), r.bottom() - p.y()});
}

}  // namespace

TrackerTool::TrackerTool(Document& doc, QObject* parent) : ViewerTool(parent), doc_(doc) {
    connect(&doc_, &Document::selectionChanged, this, [this] {
        release({});  // a drag can't carry on to another node
        emit changed();
    });
    connect(&doc_, &Document::paramChanged, this, [this](puke::Node* n) {
        if (n == node()) emit changed();
    });
    // An animated track moves with the frame.
    connect(&doc_, &Document::frameChanged, this, &ViewerTool::changed);
}

TrackerTool::~TrackerTool() {
    cancel_ = true;
    if (thread_.joinable()) thread_.join();
}

puke::TrackingNode* TrackerTool::node() const { return dynamic_cast<puke::TrackingNode*>(doc_.selected()); }

std::optional<TrackerTool::Boxes> TrackerTool::boxes() const {
    puke::TrackingNode* n = node();
    if (!n) return std::nullopt;
    Boxes b;
    b.planar = dynamic_cast<puke::PlanarTrackerNode*>(n) != nullptr;
    const int frame = doc_.frame();
    try {
        const int points = n->points(frame);
        for (int i = 0; i < points; ++i) {
            QPointF center;
            if (const auto v = n->valueAt(n->pointParam(i), frame)) {
                const auto p = asPoint(*v);
                if (!p) return std::nullopt;  // typed in wrong: the render says so
                center = *p;
            }
            b.centers.push_back(center);
        }
        if (const auto* tracker = dynamic_cast<puke::TrackerNode*>(n); tracker && doc_.viewed() == n)
            b.view = tracker->motion(frame);
    } catch (const puke::Error&) {  // the render says what's wrong
        return std::nullopt;
    }
    if (const auto v = n->valueAt("pattern_size", frame)) b.pattern = int(std::lround(asNumber(*v, 25)));
    if (const auto v = n->valueAt("search_size", frame)) b.search = int(std::lround(asNumber(*v, 75)));
    return b;
}

namespace {

QPointF mapped(const puke::Affine& m, QPointF p) {
    const auto [x, y] = m.apply(p.x(), p.y());
    return {x, y};
}

// The view's scale (how big a square looks), for hit testing in the input's pixels.
double viewScale(const puke::Affine& m) { return std::sqrt(std::fabs(m.determinant())); }

}  // namespace

bool TrackerTool::press(QPointF p, double tolerance) {
    const auto b = boxes();
    if (!b || !b->view.invertible()) return false;
    // In the input's pixels, as the squares are.
    const QPointF at = mapped(b->view.inverse(), p);
    tolerance /= viewScale(b->view);
    drag_ = Drag::None;
    if (b->planar) {  // the nearest corner, if it's near enough (handles are a little bigger than a line)
        double best = 2 * tolerance;
        for (int i = 0; i < int(b->centers.size()); ++i) {
            const double d = std::hypot(at.x() - b->centers[i].x(), at.y() - b->centers[i].y());
            if (d <= best) best = d, drag_ = Drag::Move, dragPoint_ = i;
        }
    }
    // Inside a pattern square moves its track, except near its edge (a
    // square too small on screen to have an inside and an edge is all inside).
    const bool small = b->pattern < 4 * tolerance;
    for (int i = 0; i < int(b->centers.size()) && drag_ == Drag::None && !b->planar; ++i) {
        const QRectF pattern = square(b->centers[i], b->pattern), search = square(b->centers[i], b->search);
        if (pattern.contains(at) && (small || edgeDistance(pattern, at) > tolerance))
            drag_ = Drag::Move;
        else if (edgeDistance(pattern, at) <= tolerance)
            drag_ = Drag::Pattern;
        else if (edgeDistance(search, at) <= tolerance)
            drag_ = Drag::Search;
        dragPoint_ = i;
    }
    if (drag_ == Drag::None) return false;
    dragFrom_ = at;
    dragView_ = b->view;
    return true;
}

bool TrackerTool::move(QPointF p) {
    puke::TrackingNode* n = node();
    const auto b = boxes();
    if (drag_ == Drag::None || !n || !b || dragPoint_ >= int(b->centers.size())) return false;
    const QPointF at = mapped(dragView_.inverse(), p);
    if (!editOpen_) {
        doc_.beginEdit(drag_ != Drag::Move ? "Resize track squares" : b->planar ? "Move corner" : "Move track");
        editOpen_ = true;
    }
    const QPointF center = b->centers[dragPoint_];
    if (drag_ == Drag::Move) {
        const QPointF to = center + (at - dragFrom_);
        dragFrom_ = at;
        doc_.setParam(*n, n->pointParam(dragPoint_), puke::Vec2{to.x(), to.y()});
    } else {
        // Square, centred on the track: twice the further of the two distances.
        const QPointF d = at - center;
        const int size = int(std::lround(2 * std::max(std::abs(d.x()), std::abs(d.y()))));
        // The search square stays at least 2 pixels wider than the pattern's.
        if (drag_ == Drag::Pattern) doc_.setParam(*n, "pattern_size", std::clamp(size, 3, std::max(3, b->search - 2)));
        else doc_.setParam(*n, "search_size", std::max(size, b->pattern + 2));
    }
    return true;
}

bool TrackerTool::release(QPointF) {
    if (drag_ == Drag::None) return false;
    drag_ = Drag::None;
    if (editOpen_) {
        doc_.endEdit();
        editOpen_ = false;
    }
    return true;
}

void TrackerTool::paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double) const {
    puke::TrackingNode* n = node();
    const auto b = boxes();
    if (!b) return;
    // Input pixels to the widget, through the view's movement.
    auto toScreen = [&](QPointF q) { return toWidget(mapped(b->view, q)); };
    p.setRenderHint(QPainter::Antialiasing);
    const QColor path(120, 200, 255), live(255, 230, 150), box(255, 190, 60);

    // The tracks' paths: their keys, then what's being tracked now.
    auto drawPath = [&](const std::vector<QPointF>& points, const QColor& color) {
        if (points.empty()) return;
        QPainterPath line;
        line.moveTo(toScreen(points[0]));
        for (std::size_t i = 1; i < points.size(); ++i) line.lineTo(toScreen(points[i]));
        p.setPen(QPen(color, 1));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (const QPointF& q : points) p.drawEllipse(toScreen(q), 1.5, 1.5);
    };
    const int count = int(b->centers.size());
    for (int i = 0; i < count; ++i) {
        if (const puke::Curve* c = n->curve(n->pointParam(i))) {
            std::vector<QPointF> keys;
            for (const auto& k : c->keys())
                if (const auto q = asPoint(k.value)) keys.push_back(*q);
            drawPath(keys, path);
        }
        if (tracking() && trackedNode_.lock().get() == n) {
            std::vector<QPointF> keys;
            for (const auto& k : keys_)
                if (i < int(k.positions.size())) keys.emplace_back(k.positions[i][0], k.positions[i][1]);
            drawPath(keys, live);
        }
    }

    if (b->planar) {  // the surface's outline, and its corners
        QPolygonF outline;
        for (const QPointF& c : b->centers) outline << toScreen(c);
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(box, 1.5));
        p.drawPolygon(outline);
        for (int i = 0; i < count; ++i) {
            const QPointF c = toScreen(b->centers[i]);
            p.drawRect(QRectF(c - QPointF(4, 4), QSizeF(8, 8)));
            p.drawText(c + QPointF(7, -7), QString("%1 %2").arg(QString::fromStdString(n->name())).arg(i + 1));
        }
        return;
    }
    auto quad = [&](const QRectF& r) {
        QPolygonF poly;
        for (const QPointF& c : {r.topLeft(), r.topRight(), r.bottomRight(), r.bottomLeft()}) poly << toScreen(c);
        return poly;
    };
    for (int i = 0; i < count; ++i) {
        p.setBrush(Qt::NoBrush);
        p.setPen(QPen(box, 1, Qt::DashLine));
        const QPolygonF search = quad(square(b->centers[i], b->search));
        p.drawPolygon(search);
        p.setPen(QPen(box, 1.5));
        p.drawPolygon(quad(square(b->centers[i], b->pattern)));
        const QPointF c = toScreen(b->centers[i]);
        p.drawLine(c - QPointF(5, 0), c + QPointF(5, 0));
        p.drawLine(c - QPointF(0, 5), c + QPointF(0, 5));
        QString label = QString::fromStdString(n->name());
        if (count > 1) label += QString(" %1").arg(i + 1);
        p.drawText(search.boundingRect().bottomLeft() + QPointF(0, 14), label);
    }
}

bool TrackerTool::track(bool forward, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    puke::TrackingNode* n = node();
    if (!n) return fail("select a Tracker or PlanarTracker to track");
    if (tracking()) return fail("already tracking");
    const int first = doc_.frame();
    const int last = forward ? doc_.settings().lastFrame : doc_.settings().firstFrame;
    if (forward ? first >= last : first <= last)
        return fail(forward ? "already at the end of the frame range" : "already at the start of the frame range");
    puke::TrackPlan plan;
    try {
        plan = puke::planTrack(*n, first, last);
    } catch (const puke::Error& e) {
        return fail(QString::fromStdString(e.what()));
    }

    trackedNode_ = n->shared_from_this();
    forward_ = forward;
    keys_.clear();
    progress_.clear();
    result_.reset();
    cancel_ = false;
    const puke::ProjectSettings project = doc_.settings();
    thread_ = std::thread([this, plan = std::move(plan), project] {
        puke::TrackResult result;
        try {
            result = puke::runTrack(plan, project, &cancel_, [this](const puke::TrackKey& k) {
                {
                    std::lock_guard lock(mutex_);
                    progress_.push_back(k);
                }
                QMetaObject::invokeMethod(this, &TrackerTool::takeProgress, Qt::QueuedConnection);
            });
        } catch (const std::exception& e) {  // a render failed
            result.stopped = e.what();
        }
        {
            std::lock_guard lock(mutex_);
            result_ = std::move(result);
        }
        QMetaObject::invokeMethod(this, &TrackerTool::takeProgress, Qt::QueuedConnection);
    });
    setStatus(QString("Tracking %1 from frame %2").arg(QString::fromStdString(n->name())).arg(first));
    emit trackingChanged(true);
    return true;
}

void TrackerTool::takeProgress() {
    std::optional<puke::TrackResult> result;
    {
        std::lock_guard lock(mutex_);
        keys_.insert(keys_.end(), progress_.begin(), progress_.end());
        progress_.clear();
        result.swap(result_);
    }
    if (result) {
        thread_.join();  // it has nothing left to do
        finish(*result);
        return;
    }
    if (!keys_.empty() && thread_.joinable())
        setStatus(QString("Tracking: frame %1, score %2")
                      .arg(keys_.back().frame)
                      .arg(keys_.back().score, 0, 'f', 2));
    emit changed();
}

void TrackerTool::finish(const puke::TrackResult& result) {
    keys_.clear();
    const auto& keys = result.keys;
    const int tracked = int(keys.size()) - 1;  // the first key is where it started
    QString status;
    if (result.stopped.empty()) status = QString("Tracked %1 frames").arg(tracked);
    else if (result.stopped == "cancelled") status = QString("Stopped after %1 frames").arg(tracked);
    else status = QString("Tracked %1 frames, then stopped: %2").arg(tracked).arg(QString::fromStdString(result.stopped));

    // The node may have gone (deleted, or another project opened) meanwhile.
    const std::shared_ptr<puke::Node> n = trackedNode_.lock();
    const auto& nodes = doc_.graph().nodes();
    if (tracked > 0 && n && std::find(nodes.begin(), nodes.end(), n) != nodes.end()) {
        const QString name = QString("Track %1 %2").arg(QString::fromStdString(n->name()), forward_ ? "forward" : "backward");
        doc_.beginEdit(name);  // its own undo step, not merged with a drag before it
        for (auto& [key, curve] : puke::trackedCurves(static_cast<const puke::TrackingNode&>(*n), result))
            doc_.editCurve(*n, key, std::move(curve), name);
        doc_.endEdit();
        doc_.setFrame(int(keys.back().frame));
    } else if (tracked > 0) {
        status = "Tracked, but the Tracker is gone: nothing keyed";
    }
    trackedNode_.reset();
    setStatus(status);
    emit trackingChanged(false);
    emit changed();
}

void TrackerTool::setStatus(const QString& status) {
    if (status == status_) return;
    status_ = status;
    emit statusChanged(status_);
}

}  // namespace pukegui
