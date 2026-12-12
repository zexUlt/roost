#include "roostd/plugin_directory_watcher.hpp"

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include <algorithm>

#include "roostd/manifest.hpp"

namespace roost {

namespace {

// The directory itself if it exists, else the nearest one above it that does.
QString NearestExisting(QString path) {
    while (!QFileInfo(path).isDir()) {
        const QString parent = QFileInfo(path).path();
        if (parent == path) {
            break;
        }
        path = parent;
    }
    return path;
}

}  // namespace

PluginDirectoryWatcher::PluginDirectoryWatcher(
    PluginHost& host, QStringList searchPath,
    std::chrono::milliseconds debounce, QObject* parent)
    : QObject(parent), Host_(host), SearchPath_(std::move(searchPath)) {
    Timer_.setSingleShot(true);
    Timer_.setInterval(debounce);
    const auto restart = [this] { Timer_.start(); };
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this,
            [this, restart](const QString& path) {
                if (Counts(path)) {
                    restart();
                }
            });
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this, restart);
    connect(&Timer_, &QTimer::timeout, this, [this] {
        // Watched before the scan, so what appears after it is an event; the
        // Reloaded of the host adds what the scan found (a new backend file),
        // as it does after a plugins.reload.
        Watch(true);
        Host_.Reload();
        emit Reloaded();
    });
    connect(&Host_, &PluginHost::Reloaded, this, [this] { Watch(false); });
    Watch(true);
}

void PluginDirectoryWatcher::Watch(bool reset) {
    if (reset && !Watcher_.files().isEmpty()) {
        Watcher_.removePaths(Watcher_.files());
    }
    if (reset && !Watcher_.directories().isEmpty()) {
        Watcher_.removePaths(Watcher_.directories());
    }
    QStringList paths;
    QSet<QString> own;
    Next_.clear();
    for (const QString& root : SearchPath_) {
        const QString clean = QDir::cleanPath(root);
        const QString nearest = NearestExisting(clean);
        paths.append(nearest);
        if (nearest == clean) {
            own.insert(nearest);
        } else {
            const QString below =
                QDir(nearest).relativeFilePath(clean).section(u'/', 0, 0);
            Next_[nearest].append(QDir(nearest).filePath(below));
        }
    }
    for (const QString& path : own) {
        Next_.remove(path);
    }
    // A plugin whose manifest is broken has a directory to watch as well.
    for (const QString& directory : FindPluginDirectories(SearchPath_)) {
        paths.append(directory);
        paths.append(directory + QStringLiteral("/plugin.json"));
    }
    for (const PluginManifest& plugin : Host_.Registry().Plugins()) {
        if (!plugin.Backend.isEmpty()) {
            const QFileInfo program(plugin.Backend.first());
            paths.append(program.absoluteFilePath());
            paths.append(program.absolutePath());
        }
    }
    paths.removeDuplicates();
    // A path that is not there (a backend not built yet) is no failure.
    // addPaths reports a path it already has as failed.
    const QStringList watched = Watcher_.files() + Watcher_.directories();
    QStringList present;
    for (const QString& path : paths) {
        if (QFileInfo::exists(path) && !watched.contains(path)) {
            present.append(path);
        }
    }
    // Qt warns of an empty list, and a reload that found nothing new is one.
    if (present.isEmpty()) {
        return;
    }
    const QStringList failed = Watcher_.addPaths(present);
    if (!failed.isEmpty() && !Warned_) {
        Warned_ = true;
        qWarning(
            "roostd: cannot watch %lld plugin paths (first: %s); changes "
            "there are seen by plugins.reload only",
            static_cast<long long>(failed.size()),
            qUtf8Printable(failed.first()));
    }
}

bool PluginDirectoryWatcher::Counts(const QString& changed) const {
    const auto next = Next_.constFind(changed);
    if (next == Next_.cend()) {
        return true;
    }
    return std::ranges::any_of(
        *next, [](const QString& path) { return QFileInfo::exists(path); });
}

}  // namespace roost
