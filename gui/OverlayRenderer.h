#pragma once

#include <QImage>
#include <QSize>

#include <array>
#include <functional>
#include <memory>

#include "puke/ofx/Overlay.h"

class QOffscreenSurface;
class QOpenGLContext;
class QOpenGLFramebufferObject;

namespace pukegui {

// Draws OFX overlays and parameter interacts offscreen, for the viewer to
// paint over its picture and the properties panel to show. Those drawn with
// OpenGL need an OpenGL 2.1 compatibility context; where none can be made
// (a headless session) they aren't drawn, though their mouse and key
// handling still works. Overlays drawn with the OFX 1.5 Draw suite are
// drawn with a QPainter, so they always are.
class OverlayRenderer {
public:
    OverlayRenderer();
    ~OverlayRenderer();

    // Whether OpenGL is there (tried once).
    bool available();
    // A transparent image of `size` with the overlay drawn, mapping the
    // canonical rectangle `rect` (left, bottom, right, top) to it. Null if
    // the overlay needs OpenGL and it isn't available.
    QImage render(puke::ofx::Overlay& overlay, const puke::ofx::Overlay::View& view, QSize size,
                  const std::array<double, 4>& rect);
    // The same for any drawing: `draw` runs with the context current.
    QImage render(const std::function<void()>& draw, QSize size, const std::array<double, 4>& rect);

private:
    bool tried_ = false;
    std::unique_ptr<QOpenGLContext> context_;
    std::unique_ptr<QOffscreenSurface> surface_;
    std::unique_ptr<QOpenGLFramebufferObject> fbo_;
};

// The OFX key for a Qt key (Qt::Key_...); Character for anything else,
// which goes with the text typed.
puke::ofx::Overlay::Key ofxKey(int qtKey);

}  // namespace pukegui
