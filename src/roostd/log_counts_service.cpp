#include "roostd/log_counts_service.hpp"

#include <QPointer>

#include "core/rpc.hpp"

namespace roost {

namespace {

const QString NAME = QStringLiteral("logs.counts");

}  // namespace

LogCountsService::LogCountsService(Server& server, const LogCounter& counter,
                                   qint64 sinceMs, int intervalMs,
                                   QObject* parent)
    : QObject(parent),
      Server_(server),
      Counter_(counter),
      Since_(sinceMs),
      Timer_(this) {
    // The handler stays with the server; it finds the service gone, if it is.
    const QPointer<LogCountsService> self(this);
    const bool registered = Server_.Register(
        NAME, [self](const rpc::Call&) -> QFuture<rpc::Result> {
            if (!self) {
                return rpc::Ready(std::unexpected(rpc::Error::FromCode(
                    rpc::EErrorCode::InternalError,
                    QStringLiteral("the log counts are not available"))));
            }
            return rpc::Ready(self->Counts());
        });
    Q_ASSERT(registered);
    Q_UNUSED(registered);

    Timer_.setSingleShot(true);
    Timer_.setInterval(intervalMs);
    connect(&Timer_, &QTimer::timeout, this, &LogCountsService::Check);
    // Observed first, read after: a record that lands in between is told, and
    // looked at with no change to publish; one before the read is not news.
    Counter_.SetObserver(this);
    // A read-modify-write, not a plain store of the flag: the loads below may
    // not move above it (a sequentially consistent store does not hold back
    // later relaxed loads on ARM). That orders the loads after a record that
    // saw the observer and set the flag. A record that did not see it never
    // touches the flag, so the C++ model gives no synchronisation with it: the
    // loads may miss its count, and the event for it comes with the next
    // record. The answer of the method reads the counter itself and is right.
    Pending_.exchange(false);
    PublishedWarnings_ = Counter_.Warnings();
    PublishedErrors_ = Counter_.Errors();
}

LogCountsService::~LogCountsService() {
    // Returns after the threads that are inside CountsChanged have left it.
    Counter_.RemoveObserver(this);
}

void LogCountsService::CountsChanged() noexcept {
    // Qt's own queue is the only way into this thread. It does not log, and
    // if it did, the flag is already set, so the record would not post again.
    if (!Pending_.exchange(true)) {
        QMetaObject::invokeMethod(this, &LogCountsService::Arm,
                                  Qt::QueuedConnection);
    }
}

void LogCountsService::Arm() { Timer_.start(); }

QJsonObject LogCountsService::Counts() const {
    // Two relaxed loads, not one snapshot: a record that lands between them
    // may show a warning count that is one newer than the error count, or the
    // other way. The counts only grow, so such a pair never goes back, and
    // the record that tore it also woke the service (CountsChanged), whose
    // next look and event have the pair that is whole.
    return {
        {QStringLiteral("since"), Since_},
        {QStringLiteral("warnings"), static_cast<qint64>(Counter_.Warnings())},
        {QStringLiteral("errors"), static_cast<qint64>(Counter_.Errors())},
    };
}

void LogCountsService::Check() {
    // Before the read: a record after it wakes the service again. Cleared here
    // and not in Arm, so that the records inside the interval join its event
    // (cleared in Arm, each record would restart the interval, and under a
    // steady stream no event would come). An exchange, not a store: the loads
    // below may not move above it (see the constructor).
    Pending_.exchange(false);
    const quint64 warnings = Counter_.Warnings();
    const quint64 errors = Counter_.Errors();
    if (warnings != PublishedWarnings_ || errors != PublishedErrors_) {
        PublishedWarnings_ = warnings;
        PublishedErrors_ = errors;
        Server_.Bus().Publish(NAME, Counts());
    }
    emit Checked();
}

}  // namespace roost
