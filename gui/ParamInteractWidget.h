#pragma once

#include <QWidget>

#include <memory>

#include "puke/ofx/Overlay.h"

namespace puke {
class Node;
}

namespace pukegui {

class Document;
class OverlayRenderer;

// An OFX parameter's custom interface, in the properties panel in place of
// the parameter's usual control: the plugin draws it (offscreen, with
// OpenGL) and takes its mouse and key events. Values the plugin sets are
// undoable edits, a drag's changes one undo step.
//
// Its size is the plugin's preferred size. A plugin that allows any aspect
// ratio gets the panel's width as well.
class ParamInteractWidget : public QWidget {
    Q_OBJECT
public:
    ParamInteractWidget(Document& doc, OverlayRenderer& renderer,
                        std::unique_ptr<puke::ofx::ParamInteract> interact, QWidget* parent = nullptr);
    ~ParamInteractWidget() override;

    QSize sizeHint() const override;
    QSize minimumSizeHint() const override;

    puke::ofx::ParamInteract& interact() { return *interact_; }

protected:
    void paintEvent(QPaintEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void focusInEvent(QFocusEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;

private:
    puke::ofx::ParamInteract::View view() const;
    // After an event: redraw if the plugin used it or asked to be.
    void updateAfter(bool used);
    void finishEdit();  // closes the undo step the plugin's edits went into

    Document& doc_;
    OverlayRenderer& renderer_;
    std::shared_ptr<puke::Node> node_;  // kept alive until the interact is gone
    std::unique_ptr<puke::ofx::ParamInteract> interact_;
    puke::ofx::ParamInteract::Edit edit_;
    puke::ofx::ParamInteract::Size size_;
    bool dragging_ = false;
    bool editOpen_ = false;
};

}  // namespace pukegui
