#pragma once

#include <QFileSystemWatcher>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <functional>

#include "claude/backend/status_line.hpp"

namespace roost::claude {

// The plan windows from the file that a relay of Claude Code's own status line
// writes: the last input of the `statusLine` command, which has
// `rate_limits` after the first answer of the API (design.md §7, "Лимиты").
// Nothing here writes the file or makes its directory. The file and its
// directory (or the nearest one that exists) are watched: the file may not
// exist yet, may be replaced, or may be deleted. The events are batched by
// `debounce`, and the file is read once at the start.
//
// A file that does not parse (a torn write, two sessions writing at once) is
// skipped: the next write fires the watcher again. An input with no
// `rate_limits` keeps the windows of the last one; a deleted file drops them.
class TurnLimitsFile : public QObject {
    Q_OBJECT

public:
    // `now`: the clock in Unix epoch seconds.
    TurnLimitsFile(QString path, std::chrono::milliseconds debounce,
                   std::function<qint64()> now, QObject* parent = nullptr);

    const RateLimits& Limits() const { return Limits_; }
    // How many reads have ended, whatever they found: a test waits for the
    // next one to know that an input that changed nothing was seen.
    int Reads() const { return Reads_; }

signals:
    // After a read that changed Limits().
    void Changed();

private:
    void Sync();
    void Read();

    QString Path_;
    std::function<qint64()> Now_;
    QFileSystemWatcher Watcher_;
    QTimer Timer_;
    RateLimits Limits_;
    int Reads_ = 0;
};

}  // namespace roost::claude
