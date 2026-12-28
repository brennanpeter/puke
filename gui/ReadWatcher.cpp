#include "ReadWatcher.h"

#include <QDir>
#include <QFileInfo>
#include <QFileSystemWatcher>
#include <QTimer>

#include <algorithm>
#include <filesystem>
#include <set>
#include <string>

#include "Document.h"
#include "puke/nodes/ReadNode.h"

namespace pukegui {

ReadWatcher::ReadWatcher(Document& doc)
    : QObject(&doc), doc_(doc), watcher_(new QFileSystemWatcher(this)), settle_(new QTimer(this)),
      refresh_(new QTimer(this)) {
    settle_->setSingleShot(true);
    settle_->setInterval(kSettleMs);
    refresh_->setSingleShot(true);
    refresh_->setInterval(0);
    connect(watcher_, &QFileSystemWatcher::fileChanged, this, &ReadWatcher::changed);
    connect(watcher_, &QFileSystemWatcher::directoryChanged, this, &ReadWatcher::changed);
    connect(settle_, &QTimer::timeout, this, &ReadWatcher::settled);
    connect(refresh_, &QTimer::timeout, this, &ReadWatcher::update);
    // What the Reads read changes with the graph, a Read's parameters, and
    // the project's range and folder.
    auto later = [this] { refresh_->start(); };
    connect(&doc_, &Document::structureChanged, this, later);
    connect(&doc_, &Document::settingsChanged, this, later);
    connect(&doc_, &Document::pathChanged, this, later);
    connect(&doc_, &Document::paramChanged, this, [later](puke::Node* node) {
        if (dynamic_cast<puke::ReadNode*>(node)) later();
    });
    later();
}

QStringList ReadWatcher::watchedFiles() const { return watcher_->files(); }
QStringList ReadWatcher::watchedFolders() const { return watcher_->directories(); }

void ReadWatcher::update() {
    const puke::ProjectSettings& project = doc_.settings();
    std::set<std::string> files;
    std::set<std::string> folders;
    stamps_.clear();
    for (const auto& node : doc_.graph().nodes()) {
        const auto* read = dynamic_cast<const puke::ReadNode*>(node.get());
        if (!read) continue;
        // The project's range, and the Read's own (a TimeOffset may reach it).
        int first = project.firstFrame, last = project.lastFrame;
        try {
            if (read->hasParam("first") && read->hasParam("last")) {
                first = std::min(first, read->param<int>("first"));
                last = std::max(last, read->param<int>("last"));
            }
        } catch (const puke::Error&) {
        }
        std::string previous;
        for (int f = first; f <= last && files.size() < std::size_t(kMaxFiles); ++f) {
            std::string path;
            try {
                path = read->resolvePath(project.context(f));
            } catch (const puke::Error&) {
                continue;  // no file set, or a frame it can't read: nothing to watch
            }
            if (path.empty() || path == previous) continue;  // held frames read one file
            previous = path;
            const QFileInfo info(QString::fromStdString(path));
            // Size and time as the engine's cache keys have them (to the nanosecond).
            std::error_code sizeError, timeError;
            const auto size = std::filesystem::file_size(path, sizeError);
            const auto time = std::filesystem::last_write_time(path, timeError);
            const bool there = !sizeError && !timeError;
            stamps_[path] = {there, there ? qint64(size) : 0, there ? qint64(time.time_since_epoch().count()) : 0};
            if (info.exists()) files.insert(path);
            if (info.absoluteDir().exists()) folders.insert(info.absolutePath().toStdString());
        }
    }

    QSet<QString> want;
    for (const auto& f : files) want.insert(QString::fromStdString(f));
    for (const auto& f : folders) want.insert(QString::fromStdString(f));
    QStringList drop, add;
    for (const QString& p : watcher_->files() + watcher_->directories())
        if (!want.contains(p)) drop << p;
    const QStringList now = watcher_->files() + watcher_->directories();
    for (const QString& p : want)
        if (!now.contains(p)) add << p;
    if (!drop.isEmpty()) watcher_->removePaths(drop);
    if (!add.isEmpty()) watcher_->addPaths(add);
}

void ReadWatcher::changed() { settle_->start(); }

void ReadWatcher::settled() {
    // A file replaced by a rename (how many programs save) stops being
    // watched; new files may have appeared: watch what's there now.
    const auto before = stamps_;
    update();
    if (stamps_ != before) emit doc_.renderNeeded();
}

}  // namespace pukegui
