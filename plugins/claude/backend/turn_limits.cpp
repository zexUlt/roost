#include "claude/backend/turn_limits.hpp"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QScopeGuard>

#include <utility>

namespace roost::claude {

namespace {

// The input of a status line is a few KB; more is not one.
constexpr qint64 MAX_BYTES = 1024 * 1024;

}  // namespace

TurnLimitsFile::TurnLimitsFile(QString path, std::chrono::milliseconds debounce,
                               std::function<qint64()> now, QObject* parent)
    : QObject(parent), Path_(std::move(path)), Now_(std::move(now)) {
    Timer_.setSingleShot(true);
    Timer_.setInterval(debounce);
    connect(&Timer_, &QTimer::timeout, this, [this] {
        Sync();
        Read();
    });
    // Started once per pause: events that keep coming must not postpone the
    // read for good.
    const auto onEvent = [this] {
        if (!Timer_.isActive()) {
            Timer_.start();
        }
    };
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this, onEvent);
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this, onEvent);
    Sync();
    Read();
}

void TurnLimitsFile::Sync() {
    // The nearest directory that exists: when the missing ones are made, its
    // event runs this again and the watch moves down. A file that was replaced
    // is a new inode: the old watch is gone.
    QString directory = QFileInfo(Path_).absolutePath();
    while (!QFileInfo::exists(directory)) {
        const QString parent = QFileInfo(directory).absolutePath();
        if (parent == directory) {
            break;
        }
        directory = parent;
    }
    // The watch moved down: the ones above it are not needed any more.
    const QStringList watched = Watcher_.directories();
    for (const QString& old : watched) {
        if (old != directory) {
            Watcher_.removePath(old);
        }
    }
    if (!Watcher_.directories().contains(directory)) {
        Watcher_.addPath(directory);
    }
    if (QFileInfo::exists(Path_) && !Watcher_.files().contains(Path_)) {
        Watcher_.addPath(Path_);
    }
}

void TurnLimitsFile::Read() {
    const auto counted = qScopeGuard([this] { ++Reads_; });
    RateLimits limits = Limits_;
    QFile file(Path_);
    if (!file.exists()) {
        limits = {};
    } else if (!file.open(QIODevice::ReadOnly)) {
        qDebug("claude-quota: cannot open %s: %s", qUtf8Printable(Path_),
               qUtf8Printable(file.errorString()));
        return;
    } else if (file.size() > MAX_BYTES) {
        qDebug("claude-quota: %s is over %lld bytes; not read",
               qUtf8Printable(Path_), static_cast<long long>(MAX_BYTES));
        return;
    } else {
        QJsonParseError error;
        const QJsonDocument document =
            QJsonDocument::fromJson(file.readAll(), &error);
        if (error.error != QJsonParseError::NoError || !document.isObject()) {
            qDebug("claude-quota: %s does not parse yet: %s",
                   qUtf8Printable(Path_), qUtf8Printable(error.errorString()));
            return;
        }
        if (const auto parsed =
                ParseStatusLineLimits(document.object(), Now_())) {
            limits = *parsed;
        }
    }
    if (limits == Limits_) {
        return;
    }
    Limits_ = std::move(limits);
    emit Changed();
}

}  // namespace roost::claude
