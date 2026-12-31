#pragma once

#include <QObject>
#include <QPointF>

#include <functional>

class QPainter;

namespace pukegui {

// Something that edits the selected node in the viewer (RotoTool,
// TrackerTool). The canvas forwards its mouse and key events, in image
// pixel coordinates, to each tool in turn until one uses them, and asks
// each to paint over the picture. A tool does nothing unless the selected
// node is one it edits.
class ViewerTool : public QObject {
    Q_OBJECT
public:
    using QObject::QObject;

    // How near, in widget pixels, a press must be to hit something; tools
    // get it in image pixels as `tolerance`.
    static constexpr double kHitPixels = 6;

    // Whether the canvas should take `key` from the window's shortcuts.
    virtual bool wantsKey(int) const { return false; }

    // Events, with `tolerance` the hit distance in image pixels. Each
    // returns whether it used the event.
    virtual bool press(QPointF p, double tolerance) = 0;
    virtual bool move(QPointF p) = 0;
    virtual bool release(QPointF p) = 0;
    virtual bool doubleClick(QPointF, double) { return false; }
    virtual bool key(int) { return false; }

    // Draws over the picture; `toWidget` maps image to widget points,
    // `zoom` is widget pixels per image pixel.
    virtual void paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double zoom) const = 0;

signals:
    void changed();  // repaint
};

}  // namespace pukegui
