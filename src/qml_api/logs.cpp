#include "qml_api/logs.hpp"

#include <QJsonValue>

#include <algorithm>
#include <utility>

#include "api/api.hpp"

namespace roost {

namespace {

// The files of design/04-protocol.md: the window's own and roostd's.
const QString ROOST_LOG = QStringLiteral("roost.log");
const QString ROOSTD_LOG = QStringLiteral("roostd.log");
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
      Timer_(this) {
    Refresh();
    Timer_.setInterval(pollIntervalMs);
    connect(&Timer_, &QTimer::timeout, this, &Logs::Refresh);
    Timer_.start();
}

QString Logs::roostLog() const { return Directory_ + u'/' + ROOST_LOG; }

QString Logs::roostdLog() const { return Directory_ + u'/' + ROOSTD_LOG; }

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
        // and what was taken off the old one does not apply to them.
        if (Since_) {
            RoostdBase_ = {};
        }
        Since_ = start;
        Roostd_ = {.Warnings = *warnings, .Errors = *errors};
    }
    Refresh();
}

void Logs::markSeen() {
    WindowBase_ = {.Warnings = Window_.Warnings(), .Errors = Window_.Errors()};
    RoostdBase_ = Roostd_;
    Refresh();
}

void Logs::Refresh() {
    const quint64 warnings = (Window_.Warnings() - WindowBase_.Warnings) +
                             (Roostd_.Warnings - RoostdBase_.Warnings);
    const quint64 errors = (Window_.Errors() - WindowBase_.Errors) +
                           (Roostd_.Errors - RoostdBase_.Errors);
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
