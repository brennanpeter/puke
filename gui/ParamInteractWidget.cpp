#include "ParamInteractWidget.h"

#include <QFocusEvent>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPaintEvent>

#include "Document.h"
#include "OverlayRenderer.h"

namespace pukegui {

ParamInteractWidget::ParamInteractWidget(Document& doc, OverlayRenderer& renderer,
                                         std::unique_ptr<puke::ofx::ParamInteract> interact, QWidget* parent)
    : QWidget(parent),
      doc_(doc),
      renderer_(renderer),
      node_(interact->node().shared_from_this()),
      interact_(std::move(interact)),
      size_(interact_->size()) {
    setMouseTracking(true);  // the plugin sees the pen move, as in the viewer
    setFocusPolicy(Qt::StrongFocus);
    if (size_.aspect > 0) {
        setFixedSize(size_.width, size_.height);  // keeps the plugin's proportions
    } else {
        setMinimumWidth(size_.minWidth);
        setFixedHeight(size_.height);
        setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    }

    puke::Node* node = node_.get();
    const QString text = QString("Edit %1 %2").arg(QString::fromStdString(node->name()),
                                                   QString::fromStdString(interact_->param()));
    edit_ = [this, node, text](const std::string& key, puke::ParamValue value) {
        if (!editOpen_) {
            doc_.beginEdit(text);
            editOpen_ = true;
        }
        doc_.setParam(*node, key, std::move(value));
    };
}

ParamInteractWidget::~ParamInteractWidget() {
    finishEdit();
}

QSize ParamInteractWidget::sizeHint() const { return {size_.width, size_.height}; }
QSize ParamInteractWidget::minimumSizeHint() const { return {size_.minWidth, size_.minHeight}; }

puke::ofx::ParamInteract::View ParamInteractWidget::view() const {
    puke::ofx::ParamInteract::View v;
    v.time = doc_.frame();
    v.width = width();
    v.height = height();
    const QColor bg = palette().color(QPalette::Base);
    v.background = {bg.redF(), bg.greenF(), bg.blueF()};
    v.format = doc_.settings().format;
    return v;
}

void ParamInteractWidget::updateAfter(bool used) {
    if (interact_->takeRedrawRequest() || used) update();
}

void ParamInteractWidget::finishEdit() {
    if (!editOpen_) return;
    doc_.endEdit();
    editOpen_ = false;
}

void ParamInteractWidget::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.fillRect(rect(), palette().color(QPalette::Base));
    const puke::ofx::ParamInteract::View v = view();
    // (0, 0) at the bottom left, in pixels: OFX's parameter interact space.
    const QImage img = renderer_.render([&] { interact_->draw(v); }, size(),
                                        {0, 0, double(v.width), double(v.height)});
    if (!img.isNull()) {
        p.drawImage(0, 0, img);
    } else {  // no OpenGL: the area still takes the mouse and keys
        p.setPen(palette().color(QPalette::PlaceholderText));
        p.drawText(rect(), Qt::AlignCenter, "(needs OpenGL)");
    }
    interact_->takeRedrawRequest();  // drawn: anything asked for while drawing is done
}

void ParamInteractWidget::mousePressEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton) return QWidget::mousePressEvent(e);
    const QPointF p = e->position();
    dragging_ = interact_->penDown(view(), p.x(), p.y(), edit_);
    if (!dragging_) finishEdit();
    updateAfter(dragging_);
}

void ParamInteractWidget::mouseMoveEvent(QMouseEvent* e) {
    const QPointF p = e->position();
    const bool used = interact_->penMotion(view(), p.x(), p.y(), edit_);
    if (!dragging_) finishEdit();  // a hover's changes are a step of their own
    updateAfter(used);
}

void ParamInteractWidget::mouseReleaseEvent(QMouseEvent* e) {
    if (e->button() != Qt::LeftButton || !dragging_) return QWidget::mouseReleaseEvent(e);
    dragging_ = false;
    const QPointF p = e->position();
    const bool used = interact_->penUp(view(), p.x(), p.y(), edit_);
    finishEdit();
    updateAfter(used);
}

void ParamInteractWidget::keyPressEvent(QKeyEvent* e) {
    const bool used = interact_->keyDown(view(), ofxKey(e->key()), e->text().toStdString(), edit_);
    finishEdit();
    updateAfter(used);
    if (!used) QWidget::keyPressEvent(e);
}

void ParamInteractWidget::keyReleaseEvent(QKeyEvent* e) {
    const bool used = interact_->keyUp(view(), ofxKey(e->key()), e->text().toStdString(), edit_);
    finishEdit();
    updateAfter(used);
    if (!used) QWidget::keyReleaseEvent(e);
}

void ParamInteractWidget::focusInEvent(QFocusEvent* e) {
    interact_->gainFocus(view());
    updateAfter(false);
    QWidget::focusInEvent(e);
}

void ParamInteractWidget::focusOutEvent(QFocusEvent* e) {
    interact_->loseFocus(view());
    updateAfter(false);
    QWidget::focusOutEvent(e);
}

}  // namespace pukegui
