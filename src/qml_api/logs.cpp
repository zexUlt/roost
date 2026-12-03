#include "qml_api/logs.hpp"

#include <QDateTime>
#include <QJsonValue>

#include <algorithm>
#include <utility>

#include "api/api.hpp"
#include "core/protocol.hpp"

namespace roost {

namespace {

const QString EVENT = QStringLiteral("logs.counts");

// A count that roostd sent: a whole number from 0, as a double or an integer.
std::optional<quint64> countOf(const QJsonValue& value) {
    if (!value.isDouble()) {
        return std::nullopt;
    }
    const double number = value.toDouble();
    if (number < 0 ||
        number != static_cast<double>(static_cast<quint64>(number))) {
        return std::nullopt;
    }
    return static_cast<quint64>(number);
}

}  // namespace

Logs::Logs(QString directory, const LogCounter& windowCounter,
           int pollIntervalMs, QObject* parent)
    : QObject(parent),
      Directory_(std::move(directory)),
      Window_(windowCounter),
      SeenMs_(QDateTime::currentMSecsSinceEpoch()),
      Timer_(this) {
    Refresh();
    Timer_.setInterval(pollIntervalMs);
    connect(&Timer_, &QTimer::timeout, this, &Logs::Refresh);
    Timer_.start();
}

QString Logs::roostLog() const {
    return Directory_ + u'/' + protocol::WINDOW_LOG_FILE;
}

QString Logs::roostdLog() const {
    return Directory_ + u'/' + protocol::DAEMON_LOG_FILE;
}

void Logs::attach(api::Api& api) {
    if (Api_ != nullptr) {
        qWarning("roost: Roost.logs attached twice; ignored");
        return;
    }
    Api_ = &api;
    // The event first, then the method (design/04-protocol.md): a record
    // between the two is in one of them at least. The listener stays across
    // lost connections; the bus asks roostd again after each hello, before
    // Connected.
    const auto subscription = api.Bus().Subscribe(
        EVENT, this,
        [this](const QString& /*name*/, const QJsonValue& payload) {
            follow(payload.toObject());
        });
    if (!subscription) {
        qWarning("roost: Roost.logs cannot subscribe to %s: %s",
                 qPrintable(EVENT), qPrintable(subscription.error().Message));
    }
    connect(&api, &api::Api::Connected, this, &Logs::Fetch);
    if (api.IsConnected()) {
        Fetch();
    }
}

void Logs::Fetch() {
    Api_->Io().Request(EVENT).then(this, [this](const rpc::Result& answer) {
        if (answer) {
            follow(answer->toObject());
        }
    });
}

void Logs::follow(const QJsonObject& counts) {
    const QJsonValue since = counts.value(QStringLiteral("since"));
    const std::optional<quint64> warnings =
        countOf(counts.value(QStringLiteral("warnings")));
    const std::optional<quint64> errors =
        countOf(counts.value(QStringLiteral("errors")));
    if (!since.isDouble() || !warnings || !errors) {
        return;
    }
    const auto start = static_cast<qint64>(since.toDouble());
    if (Since_ && *Since_ == start) {
        // The same roostd: the counts only grow, so a lower one is older.
        Roostd_.Warnings = std::max(Roostd_.Warnings, *warnings);
        Roostd_.Errors = std::max(Roostd_.Errors, *errors);
    } else {
        // Another roostd (or the first answer): its counts began from zero,
        // and what was taken off the old one does not apply to them. What the
        // old one had that was unseen stays until markSeen.
        if (Since_) {
            Carry_.Warnings += Roostd_.Warnings - RoostdBase_.Warnings;
            Carry_.Errors += Roostd_.Errors - RoostdBase_.Errors;
        }
        Since_ = start;
        Roostd_ = {.Warnings = *warnings, .Errors = *errors};
        // A roostd that started before the window or the last markSeen has
        // records from before it: they are not counted, the snapshot is its
        // base. One that started after counts from zero.
        RoostdBase_ = start < SeenMs_ ? Roostd_ : Counts{};
    }
    Refresh();
}

void Logs::markSeen() {
    WindowBase_ = {.Warnings = Window_.Warnings(), .Errors = Window_.Errors()};
    RoostdBase_ = Roostd_;
    Carry_ = {};
    SeenMs_ = QDateTime::currentMSecsSinceEpoch();
    Refresh();
}

void Logs::Refresh() {
    const quint64 warnings = (Window_.Warnings() - WindowBase_.Warnings) +
                             (Roostd_.Warnings - RoostdBase_.Warnings) +
                             Carry_.Warnings;
    const quint64 errors = (Window_.Errors() - WindowBase_.Errors) +
                           (Roostd_.Errors - RoostdBase_.Errors) +
                           Carry_.Errors;
    if (warnings != Warnings_) {
        Warnings_ = warnings;
        emit warningsChanged();
    }
    if (errors != Errors_) {
        Errors_ = errors;
        emit errorsChanged();
    }
}

}  // namespace roost
