#include "OverlayRenderer.h"

#include <QFontMetricsF>
#include <QOffscreenSurface>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QPainter>
#include <QPainterPath>
#include <QPen>
#include <QPolygonF>
#include <QSurfaceFormat>
#include <QTransform>
#include <Qt>

#include <GL/gl.h>

namespace pukegui {

namespace {

// The Draw suite onto a QPainter: canonical coordinates (y up) mapped to
// the image by `toImage`, as glOrtho does for OpenGL overlays. Line widths
// and text are in screen pixels, so they're drawn without the mapping.
class QtPainter : public puke::ofx::Painter {
public:
    QtPainter(QPainter& p, QTransform toImage) : p_(p), toImage_(toImage) {}

    void setColour(const Colour& c) override { colour_ = QColor::fromRgbF(c[0], c[1], c[2], c[3]); }
    void setLineWidth(float width) override { width_ = width; }
    void setLineStipple(Stipple s) override { stipple_ = s; }

    void draw(Primitive primitive, const std::vector<Point>& points) override {
        QPolygonF poly;
        for (const Point& pt : points) poly << toImage_.map(QPointF(pt.x, pt.y));
        p_.setBrush(Qt::NoBrush);
        p_.setPen(pen());
        switch (primitive) {
            case Primitive::Lines:
                for (int i = 0; i + 1 < poly.size(); i += 2) p_.drawLine(poly[i], poly[i + 1]);
                break;
            case Primitive::LineStrip: p_.drawPolyline(poly); break;
            case Primitive::LineLoop: p_.drawPolygon(poly); break;
            case Primitive::Ellipse: p_.drawEllipse(QRectF(poly[0], poly[1]).normalized()); break;
            case Primitive::Rectangle:
            case Primitive::Polygon: {
                p_.setPen(Qt::NoPen);
                p_.setBrush(colour_);
                if (primitive == Primitive::Rectangle) p_.drawRect(QRectF(poly[0], poly[1]).normalized());
                else p_.drawPolygon(poly);
                break;
            }
        }
    }

    void drawText(const std::string& text, Point at, int align) override {
        const QString s = QString::fromStdString(text);
        const QFontMetricsF fm(p_.font());
        const QPointF anchor = toImage_.map(QPointF(at.x, at.y));
        // Across: from the left (the default), to the right, or centred.
        const bool left = align & Left, right = align & Right;
        double x = anchor.x();
        if (left && right) x -= fm.horizontalAdvance(s) / 2;
        else if (right) x -= fm.horizontalAdvance(s);
        // Up and down: where the baseline goes (y down here).
        const bool top = align & Top, baseline = align & Baseline;
        double y = anchor.y();
        if (top && baseline) y += (fm.ascent() - fm.descent()) / 2;
        else if (top) y += fm.ascent();
        else if (align & Bottom) y -= fm.descent();
        p_.setPen(colour_);
        p_.drawText(QPointF(x, y), s);
    }

private:
    QPen pen() const {
        QPen pen(colour_, width_);  // 0: a one-pixel line, as the suite asks
        pen.setCosmetic(true);
        switch (stipple_) {
            case Stipple::Solid: break;
            case Stipple::Dot: pen.setStyle(Qt::DotLine); break;
            case Stipple::Dash: pen.setStyle(Qt::DashLine); break;
            case Stipple::AltDash:  // the dash pattern, starting with the gap
                pen.setStyle(Qt::DashLine);
                pen.setDashOffset(4);
                break;
            case Stipple::DotDash: pen.setStyle(Qt::DashDotLine); break;
        }
        return pen;
    }

    QPainter& p_;
    QTransform toImage_;
    QColor colour_ = Qt::white;
    float width_ = 0;
    Stipple stipple_ = Stipple::Solid;
};

}  // namespace

OverlayRenderer::OverlayRenderer() = default;

OverlayRenderer::~OverlayRenderer() {
    if (context_ && surface_ && context_->makeCurrent(surface_.get())) {
        fbo_.reset();  // with its context current
        context_->doneCurrent();
    }
}

bool OverlayRenderer::available() {
    if (tried_) return context_ != nullptr;
    tried_ = true;
    QSurfaceFormat format;
    format.setProfile(QSurfaceFormat::CompatibilityProfile);  // plugins draw with OpenGL 1.x calls
    format.setVersion(2, 1);
    auto context = std::make_unique<QOpenGLContext>();
    context->setFormat(format);
    if (!context->create()) return false;
    auto surface = std::make_unique<QOffscreenSurface>();
    surface->setFormat(context->format());
    surface->create();
    if (!surface->isValid() || !context->makeCurrent(surface.get())) return false;
    context->doneCurrent();
    context_ = std::move(context);
    surface_ = std::move(surface);
    return true;
}

QImage OverlayRenderer::render(puke::ofx::Overlay& overlay, const puke::ofx::Overlay::View& view, QSize size,
                               const std::array<double, 4>& rect) {
    if (!overlay.usesDrawSuite()) return render([&] { overlay.draw(view); }, size, rect);
    // The Draw suite needs no OpenGL: a QPainter on a transparent image.
    if (size.isEmpty()) return {};
    QImage image(size, QImage::Format_ARGB32_Premultiplied);
    image.fill(Qt::transparent);
    QPainter p(&image);
    p.setRenderHint(QPainter::Antialiasing);
    // rect is (left, bottom, right, top) in canonical coordinates.
    const double sx = size.width() / (rect[2] - rect[0]), sy = size.height() / (rect[3] - rect[1]);
    QtPainter painter(p, QTransform(sx, 0, 0, -sy, -rect[0] * sx, rect[3] * sy));
    overlay.draw(view, painter);
    return image;
}

QImage OverlayRenderer::render(const std::function<void()>& draw, QSize size, const std::array<double, 4>& rect) {
    if (size.isEmpty() || !available() || !context_->makeCurrent(surface_.get())) return {};
    if (!fbo_ || fbo_->size() != size) fbo_ = std::make_unique<QOpenGLFramebufferObject>(size);
    fbo_->bind();
    glViewport(0, 0, size.width(), size.height());
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(rect[0], rect[2], rect[1], rect[3], -1, 1);  // canonical coordinates, y up
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_DEPTH_TEST);
    draw();
    glFinish();
    fbo_->release();
    QImage image = fbo_->toImage();  // the right way up
    context_->doneCurrent();
    return image;
}

puke::ofx::Overlay::Key ofxKey(int qtKey) {
    using K = puke::ofx::Overlay::Key;
    switch (qtKey) {
        case Qt::Key_Return: case Qt::Key_Enter: return K::Return;
        case Qt::Key_Escape: return K::Escape;
        case Qt::Key_Delete: return K::Delete;
        case Qt::Key_Backspace: return K::Backspace;
        case Qt::Key_Tab: return K::Tab;
        case Qt::Key_Left: return K::Left;
        case Qt::Key_Right: return K::Right;
        case Qt::Key_Up: return K::Up;
        case Qt::Key_Down: return K::Down;
        default: return K::Character;
    }
}

}  // namespace pukegui
