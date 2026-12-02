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
      Timer_(this),
      PublishedWarnings_(counter.Warnings()),
      PublishedErrors_(counter.Errors()) {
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

    Timer_.setInterval(intervalMs);
    connect(&Timer_, &QTimer::timeout, this, &LogCountsService::Check);
    Timer_.start();
}

QJsonObject LogCountsService::Counts() const {
    return {
        {QStringLiteral("since"), Since_},
        {QStringLiteral("warnings"), static_cast<qint64>(Counter_.Warnings())},
        {QStringLiteral("errors"), static_cast<qint64>(Counter_.Errors())},
    };
}

void LogCountsService::Check() {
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
