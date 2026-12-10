#pragma once

#include <QtQml/qqmlregistration.h>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtTypes>

#include <atomic>
#include <functional>
#include <optional>

#include "core/log_handler.hpp"
#include "core/log_sink.hpp"

namespace roost::api {
class Api;
}  // namespace roost::api

namespace roost {

// The end of each look of Logs at the window's counter, whether a number
// changed or not: the end of a round, for a test that must know that nothing
// changed in it. There is no round while no record moves a count. A type of
// its own, so that the signal is not one of Roost.logs.
class LogsLooks : public QObject {
    Q_OBJECT
public:
    explicit LogsLooks(QObject* parent = nullptr) : QObject(parent) {}
signals:
    void Checked();
};

// Roost.logs: where the logs are and how many warnings and errors there are
// that the user has not seen (design.md §6). The log plugin's panel and
// status item read it; the window and roostd write the files.
//
// `directory` is the log directory (protocol::LogDirectory of the socket),
// `roostLog` and `roostdLog` the files in it. They do not change, and they are
// there before roostd answers.
//
// `warnings` and `errors` (the records of level W, and C and F) are the ones
// that came after the last markSeen(), or after the start of the window if
// there was none: the window's own plus roostd's (a roostd that was running
// before the window, or before the last markSeen, counts from its first answer
// to the window, not from its own start). The window's are the counter of its
// message handler (InstalledLogCounts). The handler runs in any thread and
// must not emit a signal, so the counter tells this object (LogCountObserver:
// an atomic flag and one queued call into the GUI thread, as roostd's
// LogCountsService does), which looks at the counter INTERVAL_MS after the
// first record that moved a count: a window with no records does not wake, a
// burst is one look, and the numbers change only in the GUI thread. The counter
// has one observer slot, and this object takes it: one Logs per counter, and
// nothing else may observe the counter of the window's handler. Roostd's are
// `logs.counts`: the event, subscribed before the method is asked
// (design.md §4), and the method on each connection. A `since` that
// differs from the last one is a roostd that started again: its counts began
// from zero, what markSeen took off the old one does not apply to them, and
// what the old one had unseen stays until the next markSeen. Without roostd
// (not connected yet, or gone) the last numbers stay.
//
// GUI thread.
class Logs : public QObject, private LogCountObserver {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString directory READ directory CONSTANT)
    Q_PROPERTY(QString roostLog READ roostLog CONSTANT)
    Q_PROPERTY(QString roostdLog READ roostdLog CONSTANT)
    Q_PROPERTY(qint64 warnings READ warnings NOTIFY warningsChanged)
    Q_PROPERTY(qint64 errors READ errors NOTIFY errorsChanged)

public:
    // The delay between the first record that moves a count of the window and
    // the look at the counter, so the least time between two changes of the
    // numbers that come from it; the records in between make one change.
    static constexpr int INTERVAL_MS = 500;

    // The clock: ms since the Unix epoch, as roostd's `since` is.
    using Clock = std::function<qint64()>;
    static qint64 SystemClock();

    // `windowCounter` must outlive the object, and have no other observer.
    // `now` is read for the start of the object and for each markSeen().
    explicit Logs(QString directory,
                  const LogCounter& windowCounter = InstalledLogCounts(),
                  int intervalMs = INTERVAL_MS, Clock now = &SystemClock,
                  QObject* parent = nullptr);
    ~Logs() override;

    Logs(const Logs&) = delete;
    Logs& operator=(const Logs&) = delete;

    // From C++ only, once. Takes the counts of roostd over `api`, which must
    // outlive the object.
    void attach(api::Api& api);

    // From C++ only. A snapshot of roostd's counts, {since, warnings, errors}:
    // the answer of logs.counts or its event. Anything else is ignored: a
    // number that is not whole, is below zero, or is beyond what a quint64
    // (counts) or a qint64 (`since`) holds, or is not a number. A
    // snapshot of the same `since` that is below what is known (an event that
    // came after the answer that was later) does not lower it.
    void follow(const QJsonObject& counts);

    QString directory() const { return Directory_; }
    QString roostLog() const;
    QString roostdLog() const;
    qint64 warnings() const { return static_cast<qint64>(Warnings_); }
    qint64 errors() const { return static_cast<qint64>(Errors_); }

    // What is counted now is seen: the numbers go to zero and count up again
    // from the records that come after.
    Q_INVOKABLE void markSeen();

signals:
    void warningsChanged();
    void errorsChanged();

public:
    // For tests, C++ only: it is no signal of this type, so plugins do not see
    // it through Roost.logs.
    LogsLooks& Looks() { return Looks_; }

private:
    struct Counts {
        quint64 Warnings = 0;
        quint64 Errors = 0;
    };

    // Any thread, from the message handler.
    void CountsChanged() noexcept override;
    // In the GUI thread.
    void Arm();
    void Check();
    // The shown numbers from the counters and the bases.
    void Refresh();
    void Fetch();

    const QString Directory_;
    const LogCounter& Window_;
    const Clock Now_;
    // The last markSeen, or when this object was made if there was none; ms
    // since the epoch, as `since` is: a roostd that started before it has
    // records that are seen or from before the window.
    qint64 SeenMs_;
    // Single shot: armed by the first change after a look.
    QTimer Timer_;
    LogsLooks Looks_;
    // A change has been told and not looked at yet: the call is posted, or the
    // timer runs. Cleared by Check before it reads the counter, so a record
    // after the read is a new wake-up.
    std::atomic<bool> Pending_{false};
    // What the window's counter had at the last markSeen.
    Counts WindowBase_;
    // The last counts of roostd, the start they belong to (none before the
    // first answer), and what is not counted of them: what markSeen took off,
    // or what came before the window.
    Counts Roostd_;
    std::optional<qint64> Since_;
    Counts RoostdBase_;
    // The unseen part of the roostds that were replaced by a new start, until
    // markSeen.
    Counts Carry_;
    // What the properties say.
    quint64 Warnings_ = 0;
    quint64 Errors_ = 0;
    api::Api* Api_ = nullptr;
};

}  // namespace roost
