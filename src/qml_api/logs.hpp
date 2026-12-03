#pragma once

#include <QtQml/qqmlregistration.h>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtTypes>

#include <optional>

#include "core/log_handler.hpp"
#include "core/log_sink.hpp"

namespace roost::api {
class Api;
}  // namespace roost::api

namespace roost {

// Roost.logs: where the logs are and how many warnings and errors there are
// that the user has not seen (design/06-panels.md). The log plugin's panel and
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
// message handler (InstalledLogCounts), looked at once in POLL_INTERVAL_MS: the
// handler runs in any thread and does not emit a signal, so the numbers come to
// the GUI thread by this poll and change only there. Roostd's are
// `logs.counts`: the event, subscribed before the method is asked
// (design/04-protocol.md), and the method on each connection. A `since` that
// differs from the last one is a roostd that started again: its counts began
// from zero, what markSeen took off the old one does not apply to them, and
// what the old one had unseen stays until the next markSeen. Without roostd
// (not connected yet, or gone) the last numbers stay.
//
// GUI thread.
class Logs : public QObject {
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(QString directory READ directory CONSTANT)
    Q_PROPERTY(QString roostLog READ roostLog CONSTANT)
    Q_PROPERTY(QString roostdLog READ roostdLog CONSTANT)
    Q_PROPERTY(qint64 warnings READ warnings NOTIFY warningsChanged)
    Q_PROPERTY(qint64 errors READ errors NOTIFY errorsChanged)

public:
    static constexpr int POLL_INTERVAL_MS = 500;

    // `windowCounter` must outlive the object.
    explicit Logs(QString directory,
                  const LogCounter& windowCounter = InstalledLogCounts(),
                  int pollIntervalMs = POLL_INTERVAL_MS,
                  QObject* parent = nullptr);

    // From C++ only, once. Takes the counts of roostd over `api`, which must
    // outlive the object.
    void attach(api::Api& api);

    // From C++ only. A snapshot of roostd's counts, {since, warnings, errors}:
    // the answer of logs.counts or its event. Anything else is ignored. A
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

private:
    struct Counts {
        quint64 Warnings = 0;
        quint64 Errors = 0;
    };

    // The shown numbers from the counters and the bases.
    void Refresh();
    void Fetch();

    const QString Directory_;
    const LogCounter& Window_;
    // The last markSeen, or when this object was made if there was none; ms
    // since the epoch, as `since` is: a roostd that started before it has
    // records that are seen or from before the window.
    qint64 SeenMs_;
    QTimer Timer_;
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
