#include "TrackerTool.h"

#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

#include "Document.h"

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

puke::TrackerNode* TrackerTool::node() const { return dynamic_cast<puke::TrackerNode*>(doc_.selected()); }

std::optional<TrackerTool::Boxes> TrackerTool::boxes() const {
    puke::TrackerNode* n = node();
    if (!n) return std::nullopt;
    Boxes b;
    const int frame = doc_.frame();
    if (const auto v = n->valueAt("track", frame)) {
        const auto p = asPoint(*v);
        if (!p) return std::nullopt;  // typed in wrong: the render says so
        b.center = *p;
    }
    if (const auto v = n->valueAt("pattern_size", frame)) b.pattern = int(std::lround(asNumber(*v, 25)));
    if (const auto v = n->valueAt("search_size", frame)) b.search = int(std::lround(asNumber(*v, 75)));
    return b;
}

bool TrackerTool::press(QPointF p, double tolerance) {
    const auto b = boxes();
    if (!b) return false;
    const QRectF pattern = square(b->center, b->pattern), search = square(b->center, b->search);
    // Inside the pattern square moves the track, except near its edge (a
    // square too small on screen to have an inside and an edge is all inside).
    const bool small = b->pattern < 4 * tolerance;
    if (pattern.contains(p) && (small || edgeDistance(pattern, p) > tolerance))
        drag_ = Drag::Move;
    else if (edgeDistance(pattern, p) <= tolerance)
        drag_ = Drag::Pattern;
    else if (edgeDistance(search, p) <= tolerance)
        drag_ = Drag::Search;
    else
        return false;
    dragFrom_ = p;
    return true;
}

bool TrackerTool::move(QPointF p) {
    puke::TrackerNode* n = node();
    const auto b = boxes();
    if (drag_ == Drag::None || !n || !b) return false;
    if (!editOpen_) {
        doc_.beginEdit(drag_ == Drag::Move ? "Move track" : "Resize track square");
        editOpen_ = true;
    }
    if (drag_ == Drag::Move) {
        const QPointF to = b->center + (p - dragFrom_);
        dragFrom_ = p;
        doc_.setParam(*n, "track", puke::Vec2{to.x(), to.y()});
    } else {
        // Square, centred on the track: twice the further of the two distances.
        const QPointF d = p - b->center;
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
    puke::TrackerNode* n = node();
    const auto b = boxes();
    if (!b) return;
    p.setRenderHint(QPainter::Antialiasing);
    const QColor path(120, 200, 255), live(255, 230, 150), box(255, 190, 60);

    // The track's path: its keys, then what's being tracked now.
    auto drawPath = [&](const std::vector<QPointF>& points, const QColor& color) {
        if (points.empty()) return;
        QPainterPath line;
        line.moveTo(toWidget(points[0]));
        for (std::size_t i = 1; i < points.size(); ++i) line.lineTo(toWidget(points[i]));
        p.setPen(QPen(color, 1));
        p.setBrush(Qt::NoBrush);
        p.drawPath(line);
        p.setPen(Qt::NoPen);
        p.setBrush(color);
        for (const QPointF& q : points) p.drawEllipse(toWidget(q), 1.5, 1.5);
    };
    if (const puke::Curve* c = n->curve("track")) {
        std::vector<QPointF> keys;
        for (const auto& k : c->keys())
            if (const auto q = asPoint(k.value)) keys.push_back(*q);
        drawPath(keys, path);
    }
    if (tracking() && trackedNode_.lock().get() == n) {
        std::vector<QPointF> keys;
        for (const auto& k : keys_) keys.emplace_back(k.position[0], k.position[1]);
        drawPath(keys, live);
    }

    const QRectF pattern(toWidget(square(b->center, b->pattern).topLeft()),
                         toWidget(square(b->center, b->pattern).bottomRight()));
    const QRectF search(toWidget(square(b->center, b->search).topLeft()),
                        toWidget(square(b->center, b->search).bottomRight()));
    p.setBrush(Qt::NoBrush);
    p.setPen(QPen(box, 1, Qt::DashLine));
    p.drawRect(search);
    p.setPen(QPen(box, 1.5));
    p.drawRect(pattern);
    const QPointF c = toWidget(b->center);
    p.drawLine(c - QPointF(5, 0), c + QPointF(5, 0));
    p.drawLine(c - QPointF(0, 5), c + QPointF(0, 5));
    p.drawText(search.bottomLeft() + QPointF(0, 14), QString::fromStdString(n->name()));
}

bool TrackerTool::track(bool forward, QString* error) {
    auto fail = [&](const QString& why) {
        if (error) *error = why;
        return false;
    };
    puke::TrackerNode* n = node();
    if (!n) return fail("select a Tracker to track");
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
        puke::Curve curve = n->curve("track") ? *n->curve("track") : puke::Curve{};
        for (const puke::TrackKey& k : keys)
            curve.setKey(k.frame, k.position, puke::Curve::Interp::Linear);
        const QString name = QString("Track %1 %2").arg(QString::fromStdString(n->name()), forward_ ? "forward" : "backward");
        doc_.beginEdit(name);  // its own undo step, not merged with a drag before it
        doc_.editCurve(*n, "track", std::move(curve), name);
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
