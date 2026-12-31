#pragma once

#include <QObject>
#include <QSet>
#include <QString>

#include <map>
#include <string>
#include <tuple>

class QFileSystemWatcher;
class QTimer;

namespace pukegui {

class Document;

// Watches the files the project's Read nodes read, so the viewer shows a
// file again when it changes on disk: a frame re-rendered in Blender, a
// plate replaced, a sequence's missing frames written. Owned by the
// Document; it asks for a render with Document::renderNeeded.
//
// It watches every existing file a Read uses over the project's frame
// range and the Read's own, and their folders (for files that appear, or
// are replaced by a rename). After a change it waits until nothing has
// changed for kSettleMs, so a file still being written isn't read half
// done, then asks for a render only if a file a Read uses did change
// (appeared, went, or got a new size or time): other files in the same
// folders (a Write's renders, say) don't count. Renders only redo frames
// whose files changed: the engine's cache keys include each file's size
// and time.
class ReadWatcher : public QObject {
    Q_OBJECT
public:
    static constexpr int kSettleMs = 400;
    static constexpr int kMaxFiles = 4000;  // across all Reads; the rest aren't watched

    explicit ReadWatcher(Document& doc);

    // What's watched now (for tests).
    QStringList watchedFiles() const;
    QStringList watchedFolders() const;

    // Watches what the Reads read now (done by itself after edits and
    // changes; also after a reload, in case files appeared unnoticed).
    void update();

private:
    void changed();        // a watched file or folder changed
    void settled();        // nothing has changed for kSettleMs

    // Each file a Read uses (there or not): whether it's there, its size
    // and time, when last looked at.
    using Stamp = std::tuple<bool, qint64, qint64>;
    std::map<std::string, Stamp> stamps_;

    Document& doc_;
    QFileSystemWatcher* watcher_;
    QTimer* settle_;   // after a change: render
    QTimer* refresh_;  // after edits: update what's watched (once per burst)
};

}  // namespace pukegui
