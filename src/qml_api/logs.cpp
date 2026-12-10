#include "qml_api/logs.hpp"

#include <QDateTime>
#include <QJsonValue>

#include <algorithm>
#include <cmath>
#include <utility>

#include "api/api.hpp"
#include "core/protocol.hpp"

namespace roost {

namespace {

const QString EVENT = QStringLiteral("logs.counts");

// 2^63 and 2^64: the first double above the largest qint64 and quint64. A cast
// of a double that is not below them (or is NaN) is undefined, so the range is
// checked before the cast.
constexpr double TWO_POW_63 = 9223372036854775808.0;
constexpr double TWO_POW_64 = 18446744073709551616.0;

// A whole number of [0, limit) in a JSON value, as a double or an integer.
std::optional<double> wholeBelow(const QJsonValue& value, double limit) {
    if (!value.isDouble()) {
        return std::nullopt;
    }
    const double number = value.toDouble();
    // False for NaN as well.
    if (!(number >= 0 && number < limit) || number != std::trunc(number)) {
        return std::nullopt;
    }
    return number;
}

// A count that roostd sent: a whole number from 0, as a double or an integer.
std::optional<quint64> countOf(const QJsonValue& value) {
    const std::optional<double> number = wholeBelow(value, TWO_POW_64);
    if (!number) {
        return std::nullopt;
    }
    return static_cast<quint64>(*number);
}

// The start of roostd that sent the counts: ms since the Unix epoch, a whole
// number from 0 that a qint64 holds.
std::optional<qint64> startOf(const QJsonValue& value) {
    const std::optional<double> number = wholeBelow(value, TWO_POW_63);
    if (!number) {
        return std::nullopt;
    }
    return static_cast<qint64>(*number);
}

}  // namespace

qint64 Logs::SystemClock() { return QDateTime::currentMSecsSinceEpoch(); }

Logs::Logs(QString directory, const LogCounter& windowCounter, int intervalMs,
           Clock now, QObject* parent)
    : QObject(parent),
      Directory_(std::move(directory)),
      Window_(windowCounter),
      Now_(std::move(now)),
      SeenMs_(Now_()),
      Timer_(this),
      Looks_(this) {
    Timer_.setSingleShot(true);
    Timer_.setInterval(intervalMs);
    connect(&Timer_, &QTimer::timeout, this, &Logs::Check);
    // Observed first, read after: a record that lands in between is told, and
    // looked at with no change to show; one before the read is in the read.
    Window_.SetObserver(this);
    // A read-modify-write, not a plain store of the flag, so that the loads in
    // Refresh do not move above it on ARMv8 and x86 (a plain store would not
    // hold them back there). The C++ memory model gives no such order for a
    // record of a thread that saw no observer: nothing synchronises it with
    // this thread. If such a record is not in the read, the look for it comes
    // with the next record.
    Pending_.exchange(false);
    Refresh();
}

Logs::~Logs() {
    // Returns after the threads that are inside CountsChanged have left it.
    Window_.RemoveObserver(this);
}

void Logs::CountsChanged() noexcept {
    // Qt's own queue is the only way into the GUI thread. It does not log, and
    // if it did, the flag is already set, so the record would not post again.
    if (!Pending_.exchange(true)) {
        QMetaObject::invokeMethod(this, &Logs::Arm, Qt::QueuedConnection);
    }
}

void Logs::Arm() { Timer_.start(); }

void Logs::Check() {
    // Before the read: a record after it wakes this object again. Cleared here
    // and not in Arm, so that the records inside the interval join its look
    // (cleared in Arm, each record would restart the interval, and under a
    // steady stream no look would come). An exchange, not a store: the loads
    // in Refresh may not move above it (see the constructor).
    Pending_.exchange(false);
    Refresh();
    emit Looks_.Checked();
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
    // The event first, then the method (design.md §4): a record
    // between the two is in one of them at least. The listener stays across
    // lost connections; the bus asks roostd again after each hello, before
    // Connected.
    const auto subscription = api.Bus().Subscribe(
        EVENT, this,
        [this](const QString& /*name*/, const QJsonValue& payload) {
            follow(payload.toObject());
        });
    if (!subscription) {
        qWarning(
            "roost: Roost.logs cannot subscribe to %s: %s; the counts "
            "follow only a fetch",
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
    const std::optional<qint64> since =
        startOf(counts.value(QStringLiteral("since")));
    const std::optional<quint64> warnings =
        countOf(counts.value(QStringLiteral("warnings")));
    const std::optional<quint64> errors =
        countOf(counts.value(QStringLiteral("errors")));
    if (!since || !warnings || !errors) {
        return;
    }
    const qint64 start = *since;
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
    SeenMs_ = Now_();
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
