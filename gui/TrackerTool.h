#pragma once

#include <QString>

#include <atomic>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "ViewerTool.h"
#include "puke/nodes/TrackerNode.h"

namespace puke {
class Node;
}

namespace pukegui {

class Document;

// Placing and tracking the selected Tracker's features, or PlanarTracker's
// surface, in the viewer.
//
// For each of a Tracker's points it draws the track at the current frame
// (a cross, numbered when there are several), the pattern square around it
// (solid) and the search square (dashed), and the path of the track's
// keys. Drag inside a pattern square to move that track (keying it at the
// current frame once it's animated), and drag a square's edge to resize
// every point's squares. When the viewer shows the Tracker itself,
// stabilizing or match-moving, the tracks are drawn (and dragged) where
// they are in that picture.
//
// For a PlanarTracker it draws the surface's outline through its four
// corners, numbered, and their paths; drag a corner to move it. Each drag
// is one undo step.
//
// track() follows the features from the current frame to the end (or start)
// of the project's range on a thread of its own, so editing and viewing
// carry on meanwhile; it tracks the graph as it was when it started. When
// it finishes, stops or is stopped, the frames tracked are keyed as one
// undo step and the document goes to the last of them.
class TrackerTool : public ViewerTool {
    Q_OBJECT
public:
    explicit TrackerTool(Document& doc, QObject* parent = nullptr);
    ~TrackerTool() override;  // stops tracking, keying nothing

    // The selected node, if it's a Tracker or PlanarTracker: what this edits.
    puke::TrackingNode* node() const;

    // Starts tracking the selected node. False, with `error` saying why, if
    // it can't (no tracker selected, already tracking, nothing to track,
    // already at that end of the range...).
    bool track(bool forward, QString* error = nullptr);
    bool tracking() const { return thread_.joinable(); }
    void stop() { cancel_ = true; }
    // What tracking is doing, or did last: for the viewer's toolbar.
    const QString& status() const { return status_; }

    bool press(QPointF p, double tolerance) override;
    bool move(QPointF p) override;
    bool release(QPointF p) override;
    void paint(QPainter& p, const std::function<QPointF(QPointF)>& toWidget, double zoom) const override;

signals:
    void trackingChanged(bool tracking);
    void statusChanged(const QString& status);

private:
    enum class Drag { None, Move, Pattern, Search };

    // The selected node's points (tracks or corners) and a Tracker's square
    // sizes at the current frame, in the input's pixels, and how the
    // viewer's picture is moved from the input's (when it shows the Tracker
    // itself).
    struct Boxes {
        std::vector<QPointF> centers;
        bool planar = false;  // corners: no squares, joined up
        int pattern = 25, search = 75;
        puke::Affine view;
    };
    std::optional<Boxes> boxes() const;
    void setStatus(const QString& status);
    void takeProgress();  // on the GUI thread
    void finish(const puke::TrackResult& result);

    Document& doc_;
    Drag drag_ = Drag::None;
    int dragPoint_ = 0;  // which point's square is being dragged
    QPointF dragFrom_;   // in the input's pixels
    puke::Affine dragView_;  // the view as the drag started: moving a track moves a stabilized view
    bool editOpen_ = false;

    // Tracking. Keys come from the thread through `progress_` (a plain
    // mutex, so race checkers can see the hand-over).
    std::weak_ptr<puke::Node> trackedNode_;
    bool forward_ = true;
    std::vector<puke::TrackKey> keys_;  // so far, on the GUI thread
    std::mutex mutex_;
    std::deque<puke::TrackKey> progress_;
    std::optional<puke::TrackResult> result_;  // set when the thread is done
    std::atomic<bool> cancel_{false};
    std::thread thread_;
    QString status_;
};

}  // namespace pukegui
