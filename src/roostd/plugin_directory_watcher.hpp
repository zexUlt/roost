#pragma once

#include <QFileSystemWatcher>
#include <QHash>
#include <QObject>
#include <QStringList>
#include <QTimer>

#include <chrono>

#include "roostd/plugins.hpp"

namespace roost {

// Calls PluginHost::Reload when the plugin directories change on disk: a
// plugin directory added, removed or renamed, its plugin.json written, or its
// backend file replaced (a build writing the binary again).
//
// Watched: each directory of the search path, or the nearest directory above
// it that exists while it does not (a user directory made later is noticed),
// each plugin directory, its plugin.json, its backend file and the directory
// of that file. Any event restarts one shared timer of `debounce`; when it
// fires, the host reloads and all the paths are set again from what is on
// disk, since QFileSystemWatcher drops a path that was removed or replaced by
// a rename. The rescan compares with the disk, so there is no state about what
// was seen: an event too many is one idle reload.
//
// A reload on a half-written backend binary starts what it can; a start that
// fails is tried again by the restart policy, and the write that finishes the
// file is one more event, so one more reload.
//
// shortcut: the watch limits of the OS (inotify max_user_watches, file
// descriptors of kqueue on macOS) are not handled; a path that cannot be
// watched is warned about once, and plugins.reload stays the way. Look at it
// if a user has plugins by the hundred.
class PluginDirectoryWatcher : public QObject {
    Q_OBJECT

public:
    // `host` must outlive it. Watches at once.
    PluginDirectoryWatcher(
        PluginHost& host, QStringList searchPath,
        std::chrono::milliseconds debounce = std::chrono::milliseconds(250),
        QObject* parent = nullptr);

signals:
    // After each reload it made and the paths set again.
    void Reloaded();

private:
    // `reset`: drops the paths first, as a replaced file is not the one that
    // was watched; else only adds.
    void Watch(bool reset);
    // An event of a directory that stands in for a missing search directory
    // counts only once the next directory toward it exists.
    bool Counts(const QString& changed) const;

    PluginHost& Host_;
    QStringList SearchPath_;
    QFileSystemWatcher Watcher_;
    QTimer Timer_;
    // Stand-in directory -> the directory below it that the search path wants.
    QHash<QString, QStringList> Next_;
    bool Warned_ = false;
};

}  // namespace roost
