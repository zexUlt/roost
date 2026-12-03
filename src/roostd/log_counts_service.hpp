#pragma once

#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QtTypes>

#include "core/log_sink.hpp"
#include "roostd/server.hpp"

namespace roost {

// How many warnings and errors roostd has logged, over the socket (design.md
// §4): the status bar of the window shows them without reading a file. It
// adds to the server:
//
//   logs.counts   {since, warnings, errors}
//     warnings are the records of level W, errors those of level C and F, that
//     roostd's own process has logged since it started (the LogCounter it is
//     given, in roostd the counter of the message handler, with and without
//     --log). since is the start of this roostd in ms since the Unix epoch: a
//     window that sees another value knows the daemon was restarted and the
//     counts began again. The records of the plugin backends are not counted:
//     their stderr is the stderr of roostd, which does not read it.
//
// and publishes on the bus
//
//   logs.counts   {since, warnings, errors}
//
// with what the method would answer, when the counts differ from those last
// published (or, at the start, from those at the start). The counts are looked
// at once in `interval` (a second), so an event comes at most that often and
// many records in between make one.
//
// The server and the counter must outlive it; after it is gone, the method
// fails with InternalError.
class LogCountsService : public QObject {
    Q_OBJECT

public:
    static constexpr int INTERVAL_MS = 1000;

    LogCountsService(Server& server, const LogCounter& counter, qint64 sinceMs,
                     int intervalMs = INTERVAL_MS, QObject* parent = nullptr);

    LogCountsService(const LogCountsService&) = delete;
    LogCountsService& operator=(const LogCountsService&) = delete;

signals:
    // After each look at the counts, whether it published or not: the end of
    // a round, for a test that must know that nothing was published in it.
    void Checked();

private:
    QJsonObject Counts() const;
    void Check();

    Server& Server_;
    const LogCounter& Counter_;
    qint64 Since_;
    QTimer Timer_;
    quint64 PublishedWarnings_ = 0;
    quint64 PublishedErrors_ = 0;
};

}  // namespace roost
