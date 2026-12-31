#include "Viewer.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QElapsedTimer>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QLabel>
#include <QPainter>
#include <QSpinBox>
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>
#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <unistd.h>
#endif
#include <cmath>
#include <utility>

#include "Document.h"
#include "CornerPinTool.h"
#include "TransformTool.h"
#include "RotoTool.h"
#include "TrackerTool.h"
#include "puke/color/ColorConfig.h"
#include "puke/color/Display.h"
#include "puke/engine/Engine.h"

namespace pukegui {

// ================================================================ worker

namespace {

// Working-space pixels -> an 8-bit image for the screen (puke::toDisplay8:
// channels, exposure, then the OCIO display and view).
// The frame cache's default limit: a quarter of the computer's memory, at
// least 1 GB.
std::size_t defaultCacheLimit() {
    std::size_t total = 0;
#ifdef _WIN32
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m)) total = static_cast<std::size_t>(m.ullTotalPhys);
#else
    const long pages = sysconf(_SC_PHYS_PAGES), pageSize = sysconf(_SC_PAGE_SIZE);
    if (pages > 0 && pageSize > 0) total = static_cast<std::size_t>(pages) * static_cast<std::size_t>(pageSize);
#endif
    return std::max(total / 4, std::size_t(1) << 30);
}

QImage toDisplay(const puke::Image& working, const ViewRequest& req) {
    puke::DisplaySettings s;
    s.display = req.display;
    s.view = req.view;
    s.exposure = req.exposure;
    s.channel = static_cast<puke::DisplaySettings::Channel>(req.channel);
    const std::vector<std::uint8_t> rgb = puke::toDisplay8(working, s);
    const puke::Box& r = working.region();
    QImage img(r.width(), r.height(), QImage::Format_RGB32);
    const std::uint8_t* in = rgb.data();
    for (int y = 0; y < r.height(); ++y) {
        auto* line = reinterpret_cast<QRgb*>(img.scanLine(y));
        for (int x = 0; x < r.width(); ++x, in += 3) line[x] = qRgb(in[0], in[1], in[2]);
    }
    return img;
}

}  // namespace

RenderWorker::RenderWorker(std::function<void(ViewResult)> deliver)
    : deliver_(std::move(deliver)), thread_([this] { run(); }) {}

RenderWorker::~RenderWorker() {
    {
        std::lock_guard lock(mutex_);
        stopping_ = true;
        cancel_ = true;  // don't wait for the frame being rendered
    }
    wake_.notify_all();
    thread_.join();
}

void RenderWorker::request(ViewRequest r) {
    {
        std::lock_guard lock(mutex_);
        if (!r.background && runningBackground_) cancel_ = true;  // the screen comes first
        (r.background ? pendingBackground_ : pending_) = std::move(r);  // replaces one not started yet
    }
    wake_.notify_one();
}

void RenderWorker::run() {
    puke::Engine engine(puke::EngineOptions{.cacheBytes = std::size_t(1) << 30});
    for (;;) {
        ViewRequest req;
        {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || pending_ || pendingBackground_; });
            if (stopping_) return;
            auto& next = pending_ ? pending_ : pendingBackground_;  // the screen first
            req = std::move(*next);
            next.reset();
            runningBackground_ = req.background;
            cancel_ = false;
        }
        ViewResult res;
        res.serial = req.serial;
        res.frame = req.frame;
        res.background = req.background;
        res.key = req.key;
        QElapsedTimer timer;
        timer.start();
        try {
            puke::RenderContext ctx = req.project.context(req.frame, req.scale);
            ctx.cancel = &cancel_;
            res.scale = req.scale;
            const puke::ImageInfo info = engine.info(*req.snapshot, ctx);
            res.displayWindow = info.displayWindow;
            // At full size, asked for rather than scaled back up (rounding).
            res.fullFrame = req.scale == 1 ? info.displayWindow
                                       : engine.info(*req.snapshot, req.project.context(req.frame)).displayWindow;
            // The frame, plus whatever overscan exists around it (up to a
            // quarter of the frame size on each side).
            const puke::Box& f = info.displayWindow;
            const int pad = std::max(f.width(), f.height()) / 4;
            puke::Box region = f.unite(info.dataWindow.intersect(f.padded(pad)));
            if (f.empty()) region = info.dataWindow.intersect({-4096, -4096, 4096, 4096});
            res.full = region;
            if (req.visible) {  // only what's on screen, with a margin for small pans
                const puke::Box v = req.visible->scaled(req.scale);
                region = region.intersect(v.padded(std::max(32, std::max(v.width(), v.height()) / 8)));
            }
            res.region = region;
            auto working = std::make_shared<puke::Image>(engine.render(*req.snapshot, ctx, region));
            res.image = toDisplay(*working, req);
            res.working = std::move(working);
        } catch (const puke::Cancelled&) {
            res.cancelled = true;
        } catch (const std::exception& e) {
            res.error = QString::fromStdString(e.what());
        }
        res.milliseconds = timer.nsecsElapsed() / 1e6;
        {
            std::lock_guard lock(mutex_);
            runningBackground_ = false;
        }
        deliver_(std::move(res));
    }
}

// ================================================================ canvas

ViewerCanvas::ViewerCanvas(QWidget* parent) : QWidget(parent) {
    setObjectName("viewerCanvas");
    setMouseTracking(true);
    setFocusPolicy(Qt::StrongFocus);
    setMinimumSize(320, 200);
}

void ViewerCanvas::setResult(const ViewResult& r) {
    result_ = r;
    message_.clear();
    if (!placed_ && !r.full.empty()) fit();  // the first picture: fit it; after that, keep the user's view
    update();
}

std::optional<puke::Box> ViewerCanvas::visibleRegion() const {
    if (!placed_ || width() <= 0 || height() <= 0) return std::nullopt;
    const QPointF a = toImage(QPointF(0, 0)), b = toImage(QPointF(width(), height()));
    return puke::Box{int(std::floor(a.x())), int(std::floor(a.y())), int(std::ceil(b.x())), int(std::ceil(b.y()))};
}

void ViewerCanvas::centerOn(QPointF p) {
    offset_ = QPointF(width() / 2.0, height() / 2.0) - p * zoom_;
    fitted_ = false;
    placed_ = true;
    update();
    emit viewChanged();
}

void ViewerCanvas::setMessage(const QString& m) {
    message_ = m;
    update();
}

void ViewerCanvas::fit() {
    const puke::Box f = result_.fullFrame.empty() ? result_.full.scaled(1 / result_.scale) : result_.fullFrame;
    if (f.empty()) return;
    zoom_ = std::min((width() - 40.0) / f.width(), (height() - 40.0) / f.height());
    zoom_ = std::max(zoom_, 0.01);
    offset_ = QPointF(width() / 2.0 - (f.x0 + f.width() / 2.0) * zoom_, height() / 2.0 - (f.y0 + f.height() / 2.0) * zoom_);
    fitted_ = true;
    placed_ = true;
    update();
    emit viewChanged();
}

void ViewerCanvas::oneToOne() {
    const QPointF centre = toImage(QPointF(width() / 2.0, height() / 2.0));
    zoom_ = 1;
    offset_ = QPointF(width() / 2.0, height() / 2.0) - centre;
    fitted_ = false;
    update();
    emit viewChanged();
}

QPointF ViewerCanvas::toImage(QPointF w) const { return (w - offset_) / zoom_; }

void ViewerCanvas::resizeEvent(QResizeEvent*) {
    if (fitted_) fit();
    else emit viewChanged();
}

void ViewerCanvas::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), QColor(30, 30, 32));
    if (!result_.image.isNull()) {
        // A proxy picture is drawn at full size, exactly where the full one would be.
        const puke::Box& r = result_.region;
        const double z = zoom_ / result_.scale;
        const QRectF target(offset_.x() + r.x0 * z, offset_.y() + r.y0 * z, r.width() * z, r.height() * z);
        p.setRenderHint(QPainter::SmoothPixmapTransform, zoom_ < 1);
        p.drawImage(target, result_.image);
    }
    if (!result_.full.empty()) {
        const puke::Box& f = result_.fullFrame;
        p.setPen(QPen(QColor(150, 150, 150), 1, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(QRectF(offset_.x() + f.x0 * zoom_, offset_.y() + f.y0 * zoom_, f.width() * zoom_, f.height() * zoom_));
    }
    p.setPen(QColor(200, 200, 200));
    if (!result_.full.empty()) {
        const puke::Box& f = result_.fullFrame;
        const QString proxy = result_.scale < 1 ? QString("   proxy %1%").arg(int(std::lround(result_.scale * 100))) : QString();
        p.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignTop | Qt::AlignRight,
                   QString("%1x%2%5   %3%   %4 ms").arg(f.width()).arg(f.height()).arg(int(zoom_ * 100)).arg(result_.milliseconds, 0, 'f', 0).arg(proxy));
    }
    for (ViewerTool* tool : tools_) {
        p.save();
        tool->paint(p, [this](QPointF q) { return toWidget(q); }, zoom_);
        p.restore();
        p.setPen(QColor(200, 200, 200));
    }
    if (overlay_.overlay && placed_) {
        const puke::ofx::Overlay::View v = overlayView();
        const QPointF a = toImage(QPointF(0, 0)), b = toImage(QPointF(width(), height()));
        const QImage img = overlayRenderer_.render(*overlay_.overlay, v, size(),
                                                   puke::ofx::Overlay::canonicalRect(v, a.x(), a.y(), b.x(), b.y()));
        if (!img.isNull()) p.drawImage(QPoint(0, 0), img);
    }
    if (picking_)
        p.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignTop | Qt::AlignLeft,
                   "Picking a color: click, or drag a box for its average. Escape stops.");
    if (pickDrag_) {
        const QRectF box(toWidget(pickDrag_->first), toWidget(pickDrag_->second));
        p.setPen(QPen(QColor(255, 255, 255), 1, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRect(box.normalized());
        p.setPen(QColor(200, 200, 200));
    }
    if (!readout_.isEmpty()) p.drawText(rect().adjusted(8, 6, -8, -6), Qt::AlignBottom | Qt::AlignLeft, readout_);
    const QString msg = !message_.isEmpty() ? message_ : result_.error;
    if (!msg.isEmpty()) {
        p.setPen(message_.isEmpty() ? QColor(255, 110, 110) : QColor(170, 170, 170));
        p.drawText(rect().adjusted(20, 20, -20, -20), Qt::AlignCenter | Qt::TextWordWrap, msg);
    }
}

void ViewerCanvas::wheelEvent(QWheelEvent* e) {
    const QPointF at = e->position();
    const QPointF before = toImage(at);
    zoom_ = std::clamp(zoom_ * (e->angleDelta().y() > 0 ? 1.2 : 1 / 1.2), 0.01, 64.0);
    offset_ = at - before * zoom_;
    fitted_ = false;
    update();
    emit viewChanged();
}

void ViewerCanvas::setOverlay(OverlayHooks hooks) {
    if (overlayDragging_ && overlay_.done) overlay_.done();
    overlayDragging_ = false;
    overlay_ = std::move(hooks);
    update();
}

puke::ofx::Overlay::View ViewerCanvas::overlayView() const {
    puke::ofx::Overlay::View v = overlay_.view ? overlay_.view() : puke::ofx::Overlay::View{};
    v.pixelScale = 1 / zoom_;
    v.viewportWidth = width();
    v.viewportHeight = height();
    v.background = {30 / 255.0, 30 / 255.0, 32 / 255.0};
    return v;
}

void ViewerCanvas::addTool(ViewerTool* tool) {
    tools_.push_back(tool);
    connect(tool, &ViewerTool::changed, this, qOverload<>(&QWidget::update));
}

// Hits within 6 screen pixels.
constexpr double kHitPixels = ViewerTool::kHitPixels;

std::optional<puke::Color> averageColor(const puke::Image& img, const puke::Box& box) {
    const int r = img.channelIndex("R"), g = img.channelIndex("G"), b = img.channelIndex("B"), a = img.channelIndex("A");
    const puke::Box area = box.intersect(img.region());
    if (r < 0 || g < 0 || b < 0 || area.empty()) return std::nullopt;
    puke::Color sum{0, 0, 0, 0};
    for (int y = area.y0; y < area.y1; ++y)
        for (int x = area.x0; x < area.x1; ++x) {
            const float* p = img.pixel(x, y);
            sum[0] += p[r];
            sum[1] += p[g];
            sum[2] += p[b];
            sum[3] += a >= 0 ? p[a] : 1.0;
        }
    for (double& v : sum) v /= static_cast<double>(area.area());
    return sum;
}

void ViewerCanvas::setPicking(bool on) {
    if (on == picking_) return;
    picking_ = on;
    pickDrag_.reset();
    setCursor(on ? Qt::CrossCursor : Qt::ArrowCursor);
    update();
}

puke::Box ViewerCanvas::pickBox(QPointF a, QPointF b) const {
    const double s = result_.scale;
    return {int(std::floor(std::min(a.x(), b.x()) * s)), int(std::floor(std::min(a.y(), b.y()) * s)),
            int(std::floor(std::max(a.x(), b.x()) * s)) + 1, int(std::floor(std::max(a.y(), b.y()) * s)) + 1};
}

void ViewerCanvas::mousePressEvent(QMouseEvent* e) {
    setFocus();
    if (e->button() == Qt::MiddleButton || (e->button() == Qt::LeftButton && (e->modifiers() & Qt::AltModifier))) {
        panning_ = true;
        lastMouse_ = e->pos();
        fitted_ = false;
        return;
    }
    if (e->button() == Qt::LeftButton && picking_) {
        const QPointF p = toImage(e->position());
        pickDrag_ = {p, p};
        update();
        return;
    }
    if (e->button() == Qt::LeftButton && overlay_.overlay) {
        const QPointF p = toImage(e->position());
        if (overlay_.overlay->penDown(overlayView(), p.x(), p.y(), overlay_.edit)) {
            overlayDragging_ = true;
            update();
            return;
        }
    }
    if (e->button() == Qt::LeftButton)
        for (ViewerTool* tool : tools_)
            if (tool->press(toImage(e->position()), kHitPixels / zoom_)) {
                dragging_ = tool;
                update();
                break;
            }
}

void ViewerCanvas::mouseDoubleClickEvent(QMouseEvent* e) {
    if (e->button() == Qt::LeftButton && !picking_)
        for (ViewerTool* tool : tools_)
            if (tool->doubleClick(toImage(e->position()), kHitPixels / zoom_)) return;
    mousePressEvent(e);
}

bool ViewerCanvas::event(QEvent* e) {
    // Keys the tool wants (Delete for a selected point) aren't the window's
    // shortcuts here (Delete would remove the node).
    if (e->type() == QEvent::ShortcutOverride)
        for (ViewerTool* tool : tools_)
            if (tool->wantsKey(static_cast<QKeyEvent*>(e)->key())) {
                e->accept();
                return true;
            }
    return QWidget::event(e);
}

void ViewerCanvas::mouseMoveEvent(QMouseEvent* e) {
    if (pickDrag_) {
        pickDrag_->second = toImage(e->position());
        readout_.clear();
        if (result_.working)
            if (const auto c = averageColor(*result_.working, pickBox(pickDrag_->first, pickDrag_->second)))
                readout_ = QString("average  R %1  G %2  B %3").arg((*c)[0], 0, 'f', 4).arg((*c)[1], 0, 'f', 4).arg((*c)[2], 0, 'f', 4);
        update();
        return;
    }
    if (overlay_.overlay && !panning_ && !picking_) {
        const QPointF p = toImage(e->position());
        const bool used = overlay_.overlay->penMotion(overlayView(), p.x(), p.y(), overlay_.edit);
        if (used || overlay_.overlay->takeRedrawRequest()) update();
        if (overlayDragging_) return;
    }
    if (dragging_ && dragging_->move(toImage(e->position()))) return;
    if (panning_) {
        offset_ += e->pos() - lastMouse_;
        lastMouse_ = e->pos();
        update();
        emit viewChanged();
        return;
    }
    readout_.clear();
    if (result_.working) {
        // The pixel under the mouse: in a proxy picture, the one covering it.
        const QPointF p = toImage(e->position()) * result_.scale;
        const int x = int(std::floor(p.x())), y = int(std::floor(p.y()));
        const puke::Image& img = *result_.working;
        if (img.region().contains(x, y)) {
            QStringList values;
            for (int c = 0; c < img.numChannels(); ++c)
                values << QString("%1 %2").arg(QString::fromStdString(img.channels()[c])).arg(img.at(x, y, c), 0, 'f', 4);
            const QPointF full = toImage(e->position());
            readout_ = QString("x %1  y %2    %3").arg(int(std::floor(full.x()))).arg(int(std::floor(full.y()))).arg(values.join("  "));
        }
    }
    update();
}

void ViewerCanvas::mouseReleaseEvent(QMouseEvent* e) {
    panning_ = false;
    if (pickDrag_) {
        const auto [a, b] = *pickDrag_;
        pickDrag_.reset();
        update();
        if (result_.working)
            if (const auto c = averageColor(*result_.working, pickBox(a, b))) emit colorPicked(*c);
        return;
    }
    if (overlayDragging_) {
        overlayDragging_ = false;
        const QPointF p = toImage(e->position());
        overlay_.overlay->penUp(overlayView(), p.x(), p.y(), overlay_.edit);
        if (overlay_.done) overlay_.done();
        update();
        return;
    }
    if (dragging_) {
        std::exchange(dragging_, nullptr)->release(toImage(e->position()));
    }
}

void ViewerCanvas::keyPressEvent(QKeyEvent* e) {
    if (picking_ && e->key() == Qt::Key_Escape) {
        emit pickStopped();
        return;
    }
    if (overlay_.overlay) {
        const bool used = overlay_.overlay->keyDown(overlayView(), ofxKey(e->key()), e->text().toStdString(), overlay_.edit);
        if (overlay_.done) overlay_.done();
        if (used) {
            update();
            return;
        }
    }
    for (ViewerTool* tool : tools_)
        if (tool->key(e->key())) return;
    if (e->key() == Qt::Key_F) fit();
    else if (e->key() == Qt::Key_Home) oneToOne();
    else QWidget::keyPressEvent(e);
}

// ================================================================ panel

Viewer::Viewer(Document& doc, QWidget* parent) : QWidget(parent), doc_(doc), cacheLimit_(defaultCacheLimit()) {
    setObjectName("viewer");
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    auto* bar = new QHBoxLayout;
    bar->setContentsMargins(6, 4, 6, 0);
    title_ = new QLabel;
    title_->setObjectName("viewerTitle");
    display_ = new QComboBox;
    display_->setObjectName("viewerDisplay");
    view_ = new QComboBox;
    view_->setObjectName("viewerView");
    exposure_ = new QDoubleSpinBox;
    exposure_->setObjectName("viewerExposure");
    exposure_->setRange(-20, 20);
    exposure_->setSingleStep(0.5);
    exposure_->setPrefix("exp ");
    exposure_->setSuffix(" stops");
    exposure_->setKeyboardTracking(false);
    channel_ = new QComboBox;
    channel_->setObjectName("viewerChannel");
    channel_->addItems({"RGB", "R", "G", "B", "A"});
    // Proxy: render smaller, for speed; parameters and drawing stay full size.
    proxy_ = new QComboBox;
    proxy_->setObjectName("viewerProxy");
    proxy_->setToolTip("Proxy: render the viewer at a fraction of full size, for speed");
    for (auto [name, s] : {std::pair{"Full", 1.0}, {"1/2", 0.5}, {"1/4", 0.25}, {"1/8", 0.125}}) proxy_->addItem(name, s);
    auto* fit = new QToolButton;
    fit->setText("Fit");
    // Draw mode for the selected Roto's shape; only there when one is.
    auto* draw = new QToolButton;
    draw->setObjectName("rotoDraw");
    draw->setText("Draw shape");
    draw->setCheckable(true);
    draw->setToolTip("Click to add points, drag to pull handles; click the first point or press Enter to finish");
    draw->setVisible(false);
    // Tracking the selected Tracker or PlanarTracker; only there when one is, or while tracking.
    auto* trackBack = new QToolButton;
    trackBack->setObjectName("trackBackward");
    trackBack->setText("\u25C0 Track");
    trackBack->setToolTip("Track backwards from this frame to the start of the frame range");
    auto* trackForward = new QToolButton;
    trackForward->setObjectName("trackForward");
    trackForward->setText("Track \u25B6");
    trackForward->setToolTip("Track forwards from this frame to the end of the frame range");
    auto* trackStop = new QToolButton;
    trackStop->setObjectName("trackStop");
    trackStop->setText("Stop");
    trackStop->setToolTip("Stop tracking, keeping the frames tracked so far");
    auto* trackPin = new QToolButton;
    trackPin->setObjectName("trackCornerPin");
    trackPin->setText("CornerPin");
    trackPin->setToolTip("Make a CornerPin that follows the four tracks or corners (from where they are on the reference frame)");
    auto* trackStatus = new QLabel;
    trackStatus->setObjectName("trackStatus");
    // Why tracking stopped can be long: it's cut off rather than widening
    // the viewer, and in full in the tooltip.
    trackStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    for (QWidget* w : std::initializer_list<QWidget*>{trackBack, trackForward, trackStop, trackPin, trackStatus})
        w->setVisible(false);
    bar->addWidget(title_, 1);
    bar->addWidget(trackStatus, 2);
    for (QWidget* w : std::initializer_list<QWidget*>{trackBack, trackStop, trackForward, trackPin, draw, proxy_, channel_,
                                                       exposure_, display_, view_, fit})
        bar->addWidget(w);
    layout->addLayout(bar);
    canvas_ = new ViewerCanvas;
    roto_ = new RotoTool(doc_, this);
    canvas_->addTool(roto_);
    connect(draw, &QToolButton::toggled, roto_, &RotoTool::setDrawing);
    connect(roto_, &RotoTool::drawingChanged, draw, [draw](bool on) {
        QSignalBlocker b(draw);
        draw->setChecked(on);
    });
    connect(&doc_, &Document::selectionChanged, draw, [this, draw] { draw->setVisible(roto_->node() != nullptr); });
    tracker_ = new TrackerTool(doc_, this);
    canvas_->addTool(tracker_);
    cornerPin_ = new CornerPinTool(doc_, this);
    canvas_->addTool(cornerPin_);
    transform_ = new TransformTool(doc_, this);
    canvas_->addTool(transform_);
    auto showTracking = [this, trackBack, trackForward, trackStop, trackPin, trackStatus] {
        const bool tracking = tracker_->tracking();
        const bool shown = tracking || tracker_->node();
        for (QWidget* w : std::initializer_list<QWidget*>{trackBack, trackForward, trackStop, trackStatus}) w->setVisible(shown);
        trackBack->setEnabled(!tracking);
        trackForward->setEnabled(!tracking);
        trackStop->setEnabled(tracking);
        // Only for four points.
        bool four = false;
        try {
            four = tracker_->node() && tracker_->node()->points(doc_.frame()) == 4;
        } catch (const puke::Error&) {
        }
        trackPin->setVisible(four);
        trackPin->setEnabled(!tracking);
    };
    connect(&doc_, &Document::selectionChanged, this, showTracking);
    connect(&doc_, &Document::paramChanged, this, showTracking);
    connect(tracker_, &TrackerTool::trackingChanged, this, showTracking);
    auto setTrackStatus = [trackStatus](const QString& text) {
        trackStatus->setText(text);
        trackStatus->setToolTip(text);
    };
    connect(tracker_, &TrackerTool::statusChanged, trackStatus, setTrackStatus);
    auto startTracking = [this, setTrackStatus](bool forward) {
        QString error;
        if (!tracker_->track(forward, &error)) setTrackStatus(error);
    };
    connect(trackBack, &QToolButton::clicked, this, [startTracking] { startTracking(false); });
    connect(trackForward, &QToolButton::clicked, this, [startTracking] { startTracking(true); });
    connect(trackStop, &QToolButton::clicked, tracker_, &TrackerTool::stop);
    connect(trackPin, &QToolButton::clicked, this, [this, setTrackStatus] {
        puke::TrackingNode* t = tracker_->node();
        if (!t) return;
        try {
            const puke::Node& pin = doc_.cornerPinFromTracker(*t);
            setTrackStatus(QString("Made %1: connect what it should move to its input").arg(QString::fromStdString(pin.name())));
        } catch (const puke::Error& e) {
            setTrackStatus(QString::fromStdString(e.what()));
        }
    });
    connect(&doc_, &Document::selectionChanged, this, &Viewer::updateOverlay);
    connect(&doc_, &Document::structureChanged, this, &Viewer::updateOverlay);
    connect(&doc_, &Document::paramChanged, this, [this](puke::Node* n) {
        if (overlay_ && n == &overlay_->node()) canvas_->update();
    });
    connect(&doc_, &Document::frameChanged, canvas_, qOverload<>(&QWidget::update));

    // Picking a color into the selected node's parameter. The picked
    // R, G and B go in; the parameter keeps its alpha.
    connect(&doc_, &Document::colorPickChanged, this, [this] { canvas_->setPicking(!doc_.colorPick().empty()); });
    connect(canvas_, &ViewerCanvas::pickStopped, this, [this] { doc_.setColorPick({}); });
    connect(canvas_, &ViewerCanvas::colorPicked, this, [this](puke::Color c) {
        puke::Node* node = doc_.selected();
        const std::string key = doc_.colorPick();
        if (!node || key.empty()) return;
        c[3] = 1;
        if (const auto v = node->valueAt(key, doc_.frame())) {
            if (const auto* old = std::get_if<puke::Color>(&*v)) c[3] = (*old)[3];
            else if (const auto* d = std::get_if<double>(&*v)) c[3] = *d;
        } else {
            for (const auto& spec : node->paramSpecs())
                if (spec.name == key)
                    if (const auto* def = std::get_if<puke::Color>(&spec.defaultValue)) c[3] = (*def)[3];
        }
        // Its own undo step, not merged with an edit (or a pick) before it.
        doc_.beginEdit(QString("Pick %1 %2").arg(QString::fromStdString(node->name()), QString::fromStdString(key)));
        doc_.setParam(*node, key, c);
        doc_.endEdit();
    });
    layout->addWidget(canvas_, 1);

    try {
        const auto config = puke::ColorConfig::current();
        for (const auto& d : config->displays()) display_->addItem(QString::fromStdString(d));
        display_->setCurrentText(QString::fromStdString(config->defaultDisplay()));
    } catch (const puke::Error&) {
    }
    fillViews();

    connect(display_, &QComboBox::currentTextChanged, this, [this] {
        fillViews();
        requestRender();
    });
    connect(view_, &QComboBox::currentTextChanged, this, &Viewer::requestRender);
    connect(exposure_, &QDoubleSpinBox::valueChanged, this, &Viewer::requestRender);
    connect(channel_, &QComboBox::currentIndexChanged, this, &Viewer::requestRender);
    connect(proxy_, &QComboBox::currentIndexChanged, this, &Viewer::requestRender);
    connect(&doc_, &Document::frameChanged, this, &Viewer::showFrame);
    // A new project format changes what generators make; range and fps don't.
    // (and a new range has new frames to cache ahead). Frames whose key
    // didn't change stay cached.
    connect(&doc_, &Document::settingsChanged, this, &Viewer::requestRender);
    aheadTimer_ = new QTimer(this);
    aheadTimer_->setSingleShot(true);
    connect(aheadTimer_, &QTimer::timeout, this, &Viewer::fillAhead);
    exactTimer_ = new QTimer(this);
    exactTimer_->setSingleShot(true);
    exactTimer_->setInterval(150);  // longer than a frame at any playback speed
    connect(exactTimer_, &QTimer::timeout, this, [this] {
        const ViewResult& r = canvas_->result();
        if (!busy() && doc_.viewed() && !r.working && r.error.isEmpty()) render();
    });
    roiTimer_ = new QTimer(this);
    roiTimer_->setSingleShot(true);
    roiTimer_->setInterval(30);
    connect(canvas_, &ViewerCanvas::viewChanged, roiTimer_, qOverload<>(&QTimer::start));
    connect(roiTimer_, &QTimer::timeout, this, &Viewer::viewChanged);
    connect(fit, &QToolButton::clicked, canvas_, &ViewerCanvas::fit);
    connect(&doc_, &Document::renderNeeded, this, &Viewer::requestRender);

    worker_ = std::make_unique<RenderWorker>([this](ViewResult r) {
        // On the worker thread: leave the result, and nudge the GUI thread.
        {
            std::lock_guard lock(readyMutex_);
            ready_.push_back(std::move(r));
        }
        QMetaObject::invokeMethod(this, &Viewer::takeReady, Qt::QueuedConnection);
    });
    requestRender();
}

Viewer::~Viewer() {
    worker_.reset();  // stop the thread before the widgets go
    canvas_->setOverlay({});  // and the overlay (its hooks point back here)
    overlay_.reset();
}

void Viewer::fillViews() {
    QSignalBlocker block(view_);
    const QString keep = view_->currentText();
    view_->clear();
    try {
        const auto config = puke::ColorConfig::current();
        const std::string display = display_->currentText().toStdString();
        if (!display.empty()) {
            for (const auto& v : config->views(display)) view_->addItem(QString::fromStdString(v));
            const int i = view_->findText(keep);
            view_->setCurrentText(i >= 0 ? keep : QString::fromStdString(config->defaultView(display)));
        }
    } catch (const puke::Error&) {
    }
}

void Viewer::updateOverlay() {
    puke::Node* sel = doc_.selected();
    if (overlay_ && sel == &overlay_->node()) return;  // the same node
    canvas_->setOverlay({});
    overlay_.reset();
    if (!sel) return;
    try {
        overlay_ = puke::ofx::Overlay::create(*sel);
    } catch (const std::exception&) {
        overlay_.reset();  // a plugin that can't make one: no overlay
    }
    if (!overlay_) return;
    puke::Node* node = sel;
    ViewerCanvas::OverlayHooks hooks;
    hooks.overlay = overlay_.get();
    hooks.view = [this] {
        puke::ofx::Overlay::View v;
        v.time = doc_.frame();
        v.renderScale = proxy_->currentData().toDouble();
        v.format = doc_.settings().format;
        const puke::Box f = canvas_->result().fullFrame.empty() ? v.format.box() : canvas_->result().fullFrame;
        v.flipY = f.y0 + f.y1;
        return v;
    };
    // A drag's changes are one undo step.
    hooks.edit = [this, node](const std::string& key, puke::ParamValue value) {
        if (!overlayEditOpen_) {
            doc_.beginEdit("Edit " + QString::fromStdString(node->name()) + " in the viewer");
            overlayEditOpen_ = true;
        }
        doc_.setParam(*node, key, std::move(value));
    };
    hooks.done = [this] {
        if (overlayEditOpen_) {
            doc_.endEdit();
            overlayEditOpen_ = false;
        }
    };
    canvas_->setOverlay(std::move(hooks));
}

void Viewer::requestRender() {
    refreshKeys();
    if (cacheAhead_) aheadTimer_->start(150);  // let a drag's next edit come first
    showFrame();
}

void Viewer::refreshKeys() {
    puke::Node* node = doc_.viewed();
    title_->setText(node ? QString("<b>%1</b>").arg(QString::fromStdString(node->name())) : QString());
    project_ = doc_.settings();
    scale_ = proxy_->currentData().toDouble();
    puke::Hasher h;
    h.add(std::string_view(display_->currentText().toStdString()))
        .add(std::string_view(view_->currentText().toStdString()))
        .add(exposure_->value())
        .add(channel_->currentIndex());
    try {
        h.add(puke::ColorConfig::current()->hash());
    } catch (const puke::Error&) {
    }
    settingsKey_ = h.value();
    current_.reset();
    snapshotError_.clear();
    if (node) {
        try {
            current_ = std::make_shared<puke::Snapshot>(puke::Snapshot::of(*node));  // here, on the GUI thread
        } catch (const puke::Error& e) {
            snapshotError_ = QString::fromStdString(e.what());
        }
    }
    bool dropped = false;
    for (auto it = cache_.begin(); it != cache_.end();) {
        if (it->second.result.key == keyFor(it->first)) {
            ++it;
            continue;
        }
        cacheBytes_ -= it->second.bytes;
        lru_.erase(it->second.lru);
        it = cache_.erase(it);
        dropped = true;
    }
    std::erase_if(failed_, [this](const auto& f) { return f.second != keyFor(f.first); });
    if (dropped) emit cacheChanged();
}

std::uint64_t Viewer::keyFor(int frame) const {
    if (!current_) return 0;
    try {
        puke::Hasher h;
        h.add(puke::Engine::renderKey(*current_, project_.context(frame, scale_))).add(settingsKey_);
        return std::max<std::uint64_t>(h.value(), 1);
    } catch (const std::exception&) {
        return 0;  // rendering it will report the error
    }
}

ViewRequest Viewer::makeRequest(int frame) const {
    ViewRequest req;
    req.snapshot = current_;
    req.frame = frame;
    req.project = project_;
    req.visible = canvas_->visibleRegion();
    req.scale = scale_;
    req.display = display_->currentText().toStdString();
    req.view = view_->currentText().toStdString();
    req.exposure = exposure_->value();
    req.channel = channel_->currentIndex();
    req.key = keyFor(frame);
    return req;
}

puke::DisplaySettings Viewer::displaySettings() const {
    puke::DisplaySettings s;
    s.display = display_->currentText().toStdString();
    s.view = view_->currentText().toStdString();
    s.exposure = exposure_->value();
    s.channel = static_cast<puke::DisplaySettings::Channel>(channel_->currentIndex());
    return s;
}

void Viewer::setCacheAhead(bool on) {
    if (on == cacheAhead_) return;
    cacheAhead_ = on;
    emit cacheAheadChanged(on);
    if (on) aheadTimer_->start(0);
    else aheadTimer_->stop();
}

void Viewer::fillAhead() {
    if (!cacheAhead_ || backgroundFrame_ || busy() || !current_) return;
    if (lastBytes_ > 0 && cacheBytes_ + lastBytes_ > cacheLimit_) return;  // full: don't push out what's there
    const puke::ProjectSettings& s = doc_.settings();
    const int n = s.lastFrame - s.firstFrame + 1;
    if (n <= 0) return;
    // From the frame after the current one, through the range, wrapping.
    const int from = doc_.frame() - s.firstFrame;
    for (int i = 1; i <= n; ++i) {
        const int frame = s.firstFrame + ((from + i) % n + n) % n;
        if (auto it = cache_.find(frame); it != cache_.end() && covers(it->second.result)) continue;
        if (auto it = failed_.find(frame); it != failed_.end() && it->second == keyFor(frame)) continue;
        ViewRequest req = makeRequest(frame);
        if (req.key == 0) continue;
        req.background = true;
        backgroundFrame_ = frame;
        ++backgroundRequests_;
        worker_->request(std::move(req));
        return;
    }
}

bool Viewer::covers(const ViewResult& r) const {
    const auto visible = canvas_->visibleRegion();
    const puke::Box needed = visible ? r.full.intersect(visible->scaled(r.scale)) : r.full;
    return needed.empty() || r.region.intersect(needed) == needed;
}

void Viewer::viewChanged() {
    // Render again only if the picture on screen doesn't cover it (and no
    // render is already on its way, which will).
    const ViewResult& r = canvas_->result();
    if (busy() || !doc_.viewed() || !r.error.isEmpty() || covers(r)) return;
    render();
}

void Viewer::showFrame() {
    auto it = cache_.find(doc_.frame());
    if (it == cache_.end() || !doc_.viewed() || !covers(it->second.result)) {
        render();
        return;
    }
    ++serial_;  // drop anything still on its way
    shown_ = serial_;
    lru_.splice(lru_.end(), lru_, it->second.lru);
    // The same picture as on screen (after an edit that didn't change it):
    // keep the working-space pixels it already has.
    ViewResult shown = it->second.result;
    const ViewResult& now = canvas_->result();
    if (now.working && now.key == shown.key && now.region == shown.region && now.scale == shown.scale)
        shown.working = now.working;
    canvas_->setResult(shown);
    if (!shown.working) exactTimer_->start();
    emit renderFinished(true);
    if (cacheAhead_ && !aheadTimer_->isActive()) aheadTimer_->start(0);
}

void Viewer::render() {
    ++serial_;
    exactTimer_->stop();
    if (!doc_.viewed()) {
        shown_ = serial_;
        canvas_->setResult(ViewResult{});
        canvas_->setMessage("Nothing to view.\nSelect a node and press 1, or double-click it.");
        emit renderFinished(false);
        return;
    }
    if (!current_) {
        ViewResult r;
        r.serial = serial_;
        r.error = snapshotError_;
        deliver(std::move(r));
        return;
    }
    ViewRequest req = makeRequest(doc_.frame());
    req.serial = serial_;
    worker_->request(std::move(req));
}

void Viewer::takeReady() {
    std::deque<ViewResult> results;
    {
        std::lock_guard lock(readyMutex_);
        results.swap(ready_);
    }
    for (auto& r : results) deliver(std::move(r));
}

void Viewer::deliver(ViewResult r) {
    if (r.background) {
        backgroundFrame_.reset();
        if (r.cancelled) {  // put aside for the screen: try it again later
            if (cacheAhead_ && !aheadTimer_->isActive()) aheadTimer_->start(150);
            return;
        }
        const int frame = static_cast<int>(r.frame);
        if (r.key != keyFor(frame)) return;  // edited meanwhile: the timer will try again
        if (!r.error.isEmpty()) failed_[frame] = r.key;
        else addToCache(r);
        if (cacheAhead_ && !aheadTimer_->isActive()) aheadTimer_->start(0);
        return;
    }
    if (r.serial != serial_ || r.cancelled) return;  // something newer is on its way
    shown_ = serial_;
    const bool ok = r.error.isEmpty();
    if (ok) {
        if (r.key) addToCache(r);
        canvas_->setResult(r);
    } else {
        ViewResult keep = canvas_->result();  // keep showing the last good picture under the error
        keep.error = r.error;
        canvas_->setResult(keep);
    }
    emit renderFinished(ok);
    if (cacheAhead_ && !aheadTimer_->isActive()) aheadTimer_->start(0);
}

// --- frame cache

std::vector<int> Viewer::cachedFrames() const {
    std::vector<int> out;
    for (const auto& [f, c] : cache_) out.push_back(f);
    return out;
}

void Viewer::setCacheLimit(std::size_t bytes) {
    cacheLimit_ = bytes;
    clearCache();
}

void Viewer::clearCache() {
    failed_.clear();
    if (cache_.empty()) return;
    cache_.clear();
    lru_.clear();
    cacheBytes_ = 0;
    emit cacheChanged();
}

void Viewer::addToCache(const ViewResult& r) {
    const int frame = static_cast<int>(r.frame);
    const std::size_t bytes = static_cast<std::size_t>(r.image.sizeInBytes());
    if (bytes > cacheLimit_) return;
    if (auto it = cache_.find(frame); it != cache_.end()) {
        cacheBytes_ -= it->second.bytes;
        lru_.erase(it->second.lru);
        cache_.erase(it);
    }
    while (cacheBytes_ + bytes > cacheLimit_ && !lru_.empty()) {  // make room: least recently shown go first
        auto old = cache_.find(lru_.front());
        cacheBytes_ -= old->second.bytes;
        cache_.erase(old);
        lru_.pop_front();
    }
    lru_.push_back(frame);
    ViewResult kept = r;
    kept.working.reset();  // the picture only (see Viewer)
    cache_[frame] = Cached{std::move(kept), bytes, std::prev(lru_.end())};
    cacheBytes_ += bytes;
    lastBytes_ = bytes;
    failed_.erase(frame);
    emit cacheChanged();
}

}  // namespace pukegui
