#pragma once

#include <QJsonObject>
#include <QObject>
#include <QTimer>
#include <QtTypes>

#include <atomic>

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
// published (or, at the start, from those at the start). It is driven by the
// counter, not by a clock: a record that moves a count (LogCountObserver) wakes
// the service, which looks at the counts `interval` (a second) later, so an
// idle roostd does not wake at all, an event comes at most that often, and
// many records in between make one. The wake-up from the thread that logged is
// an atomic flag and one queued call into the thread of the service (as
// threads.md asks: no signal is emitted from the message handler).
//
// The server and the counter must outlive it; after it is gone, the method
// fails with InternalError.
class LogCountsService : public QObject, private LogCountObserver {
    Q_OBJECT

public:
    // The delay between the first record that changes the counts and the
    // event, and so the least time between two events.
    static constexpr int INTERVAL_MS = 1000;

    LogCountsService(Server& server, const LogCounter& counter, qint64 sinceMs,
                     int intervalMs = INTERVAL_MS, QObject* parent = nullptr);
    ~LogCountsService() override;

    LogCountsService(const LogCountsService&) = delete;
    LogCountsService& operator=(const LogCountsService&) = delete;

signals:
    // After each look at the counts, whether it published or not: the end of
    // a round, for a test that must know that nothing was published in it.
    // There is no round while no record moves a count.
    void Checked();

private:
    QJsonObject Counts() const;
    // Any thread, from the message handler.
    void CountsChanged() noexcept override;
    // In the thread of the service.
    void Arm();
    void Check();

    Server& Server_;
    const LogCounter& Counter_;
    qint64 Since_;
    // Single shot: armed by the first change after a look.
    QTimer Timer_;
    // A change has been told and not looked at yet: the wake-up is posted, or
    // the timer runs. Cleared by Check before it reads the counts, so a record
    // after the read is a new wake-up.
    std::atomic<bool> Pending_{false};
    quint64 PublishedWarnings_ = 0;
    quint64 PublishedErrors_ = 0;
};

}  // namespace roost
