#include "claude/backend/quota_status.hpp"
#include "claude/backend/status_relay.hpp"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <utility>

namespace roost::claude {

namespace {

QString Key(const char* text) { return QString::fromLatin1(text); }

constexpr qsizetype MAX_SESSION_ID = 256;
constexpr qint64 MAX_EXPIRY_WAIT_SECONDS = 24 * 3600;

// The options of the Claude Code process of the service session, through the
// `_meta.claudeCode.options` that the adapter hands to the SDK: nothing is
// written to disk (so no transcript and no session of the person's list),
// no settings file is read (so none of the user's hooks, plugins or
// SessionStart commands run), and no MCP server starts.
QJsonObject NewSessionParams(const QString& cwd) {
    return {{Key("cwd"), cwd},
            {Key("mcpServers"), QJsonArray()},
            {Key("_meta"),
             QJsonObject{
                 {Key("claudeCode"),
                  QJsonObject{
                      {Key("options"),
                       QJsonObject{{Key("persistSession"), false},
                                   {Key("settingSources"), QJsonArray()},
                                   {Key("strictMcpConfig"), true},
                                   {Key("mcpServers"), QJsonObject()}}}}}}}};
}

QString ErrorText(const QJsonObject& response, const QString& fallback) {
    const QJsonValue error = response.value(Key("error"));
    if (!error.isObject()) {
        return fallback;
    }
    const QJsonObject object = error.toObject();
    if (const QString message = object.value(Key("message")).toString();
        !message.isEmpty()) {
        return message;
    }
    return object.contains(Key("code"))
               ? QStringLiteral("error code %1")
                     .arg(object.value(Key("code")).toInt())
               : fallback;
}

}  // namespace

std::chrono::milliseconds QuotaBackoff(std::chrono::milliseconds poll,
                                       std::chrono::milliseconds max,
                                       int failures) {
    std::chrono::milliseconds wait = poll;
    for (int i = 0; i < failures && wait < max; ++i) {
        wait *= 2;
    }
    return std::min(wait, max);
}

QuotaWatcher::QuotaWatcher(AcpReader& reader, Options options, QObject* parent)
    : QObject(parent), Reader_(reader), Options_(std::move(options)) {
    PollTimer_.setSingleShot(true);
    RequestTimer_.setSingleShot(true);
    RestartTimer_.setSingleShot(true);
    ExpiryTimer_.setSingleShot(true);
    // A second early would leave the window in the input for another turn.
    ExpiryTimer_.setTimerType(Qt::PreciseTimer);
    RequestTimer_.setInterval(Options_.RequestTimeout);
    if (!Options_.TurnLimitsPath.isEmpty()) {
        TurnFile_ = std::make_unique<TurnLimitsFile>(
            Options_.TurnLimitsPath, Options_.TurnLimitsDebounce, Options_.Now);
        connect(TurnFile_.get(), &TurnLimitsFile::Changed, this,
                [this] { SetTurnLimits(TurnFile_->Limits()); });
        Turn_ = TurnFile_->Limits();
        Merge();
    }
    connect(&PollTimer_, &QTimer::timeout, this, &QuotaWatcher::Poll);
    connect(&RestartTimer_, &QTimer::timeout, this, &QuotaWatcher::Restart);
    connect(&ExpiryTimer_, &QTimer::timeout, this, [this] {
        // The owner takes Limits().Live(now): the window is gone from it.
        emit Changed();
        ArmExpiry();
    });
    connect(&RequestTimer_, &QTimer::timeout, this, [this] {
        const qint64 id = std::exchange(Request_, 0);
        const QString reason = QStringLiteral("no answer in %1 ms")
                                   .arg(Options_.RequestTimeout.count());
        if (NewPending_) {
            // Before the stop: it clears the once-per-process line.
            LogFirstFailure(reason);
            // The adapter may be making the session still, with a Claude Code
            // process, and a second `session/new` would make another. The
            // kill takes the process group, so what it made goes too.
            Reader_.Stop();
            ScheduleRestart();
            return;
        }
        Reader_.Abandon(id);
        Failed(reason);
    });
    connect(&Reader_, &AcpReader::Answered, this, &QuotaWatcher::Poll);
    // No `sessionRead`, a silent `initialize`, a crash before the answer.
    connect(&Reader_, &AcpReader::Failed, this,
            [this](const QString& problem, bool) {
                // The stop before this signal has run Reset, so the line is the
                // first of the process that failed; the flag is not left set
                // for the process that comes next.
                LogFirstFailure(problem);
                LoggedFailed_ = false;
            });
    // A process that says nothing to `initialize` is killed before the reader
    // gives up (it takes MaxFailures of them); the signal is before the kill,
    // which clears the once-per-process line.
    connect(&Reader_, &AcpReader::StartTimedOut, this,
            [this](const QString& problem) { LogFirstFailure(problem); });
    connect(&Reader_, &AcpReader::Exited, this,
            [this](bool unexpected) { Reset(unexpected); });
    // The kill that follows takes the Claude Code process with it (one group);
    // this is the polite end for the adapter that gets to read it.
    connect(&Reader_, &AcpReader::Stopping, this, [this] {
        if (!Session_.isEmpty()) {
            Reader_.Request(Key("session/close"),
                            {{Key("sessionId"), Session_}}, {});
        }
    });
    connect(&Reader_, &AcpReader::Notification, this,
            [this](const QString& method, const QJsonObject& params) {
                // The adapter pushes it when a turn of its own sessions
                // changes a window; roost sends no prompt, so this is rare.
                if (method == QStringLiteral("quota/status_update") &&
                    !Session_.isEmpty()) {
                    SetLimits(ParseQuotaStatus(params, Options_.Now()));
                } else if (method == QStringLiteral("session/update")) {
                    // Claude Code lists its commands after `session/new`, and
                    // again when they change; the one session is the only
                    // source of updates here.
                    if (auto commands = ParseAvailableCommands(params)) {
                        Commands_ = std::move(*commands);
                        // Run for the commands only: they are here, the
                        // process is not needed.
                        if (!StatusWanted_) {
                            Reader_.Stop();
                        }
                    }
                }
            });
}

qint64 QuotaWatcher::Send(const QString& method, const QJsonObject& params,
                          AcpReader::Answer answer) {
    NewPending_ = method == QStringLiteral("session/new");
    Request_ = Reader_.Request(
        method, params,
        [this, answer = std::move(answer)](const QJsonObject& response) {
            Request_ = 0;
            RequestTimer_.stop();
            answer(response);
        });
    if (Request_ == 0) {
        Failed(QStringLiteral("cannot send %1").arg(method));
    } else {
        RequestTimer_.start();
    }
    return Request_;
}

void QuotaWatcher::Poll() {
    if (!Reader_.Initialized() || Request_ != 0) {
        return;
    }
    // Run for the commands only: the session is made, no quota is asked.
    if (!StatusWanted_ && !Session_.isEmpty()) {
        return;
    }
    // An adapter with no `quota` capability answers no `quota/status`: it is
    // not left idle, nor started again until the reader of chats ends.
    if (!Reader_.QuotaAdvertised()) {
        qInfo(
            "claude-quota: the adapter does not advertise `quota` in "
            "`initialize`: no rate limits");
        Disabled_ = true;
        Reader_.Stop();
        return;
    }
    if (!Session_.isEmpty()) {
        AskStatus();
        return;
    }
    Send(Key("session/new"), NewSessionParams(Options_.Cwd),
         [this](const QJsonObject& response) {
             const QString id = response.value(Key("result"))
                                    .toObject()
                                    .value(Key("sessionId"))
                                    .toString();
             if (id.isEmpty() || id.size() > MAX_SESSION_ID) {
                 Failed(ErrorText(response, QStringLiteral("session/new gave "
                                                           "no session id")));
                 return;
             }
             Session_ = id;
             if (StatusWanted_) {
                 AskStatus();
             }
         });
}

void QuotaWatcher::AskStatus() {
    Send(Key("quota/status"), {},
         [this](const QJsonObject& response) { OnStatus(response); });
}

void QuotaWatcher::OnStatus(const QJsonObject& response) {
    const QJsonObject result = response.value(Key("result")).toObject();
    if (!result.value(Key("pools")).isArray()) {
        // An error or no answer at all.
        Failed(ErrorText(response,
                         QStringLiteral("quota/status has no `pools` array")));
        return;
    }
    Failures_ = 0;
    const RateLimits limits = ParseQuotaStatus(result, Options_.Now());
    UsageAnswered_ = true;
    SetLimits(limits);
    if (!limits.Empty()) {
        Empties_ = 0;
        PollTimer_.start(Options_.Poll);
        return;
    }
    const QJsonArray pools = result.value(Key("pools")).toArray();
    const bool hasPlan =
        std::any_of(pools.begin(), pools.end(), [](const QJsonValue& pool) {
            return pool.toObject().value(Key("poolId")).toString() ==
                   QStringLiteral("plan");
        });
    if (!std::exchange(LoggedNoWindows_, true)) {
        // The way out: the relay (ADR 017) is on, or Settings can turn it on.
        const RelayResult relay =
            RelayStatus(UserSettingsPath(), Options_.TurnLimitsPath);
        const bool relayOn =
            !Options_.TurnLimitsPath.isEmpty() && relay && relay->On;
        qInfo(
            "claude-quota: quota/status has no plan windows: %s; the "
            "adapter's own reason, if any, is in the `claude-acp quota` "
            "lines; %s",
            pools.isEmpty() ? "`pools` is empty"
            : hasPlan       ? "the `plan` pool has no usable meters"
                            : "there is no `plan` pool",
            relayOn ? "the windows come from Claude Code's status line"
                    : "Settings → Chat → Limits can take them from Claude "
                      "Code's status line");
    }
    // The adapter builds the pools from a turn's `rate_limit_event` (roost
    // sends no prompt) or its read of the usage, so an account with no plan
    // answers `pools: []` for good, and a failed read the same for a while:
    // soon again at first, then rarely.
    const auto wait =
        QuotaBackoff(Options_.Poll, Options_.BackoffMax, Empties_++);
    // Debug: roostd passes it only on QT_LOGGING_RULES; the test reads it.
    qDebug("claude-quota: next question after an empty answer in %lld ms",
           static_cast<long long>(wait.count()));
    PollTimer_.start(wait);
}

void QuotaWatcher::LogFirstFailure(const QString& reason) {
    if (!std::exchange(LoggedFailed_, true)) {
        qInfo("claude-quota: the first failure: %s", qUtf8Printable(reason));
    }
}

void QuotaWatcher::Failed(const QString& reason) {
    LogFirstFailure(reason);
    UsageAnswered_ = true;
    SetLimits({});
    if (!Session_.isEmpty()) {
        Reader_.Request(Key("session/close"), {{Key("sessionId"), Session_}},
                        {});
        Session_.clear();
    }
    PollTimer_.start(
        QuotaBackoff(Options_.Poll, Options_.BackoffMax, Failures_++));
}

void QuotaWatcher::Reset(bool unexpected) {
    LoggedNoWindows_ = false;
    LoggedFailed_ = false;
    Empties_ = 0;
    PollTimer_.stop();
    RequestTimer_.stop();
    RestartTimer_.stop();
    Request_ = 0;
    Session_.clear();
    if (!Releasing_) {
        UsageAnswered_ = false;
        SetLimits({});
    }
    if (unexpected) {
        ScheduleRestart();
    }
}

void QuotaWatcher::Stop() {
    Reset(false);
    Failures_ = 0;
    Disabled_ = false;
}

void QuotaWatcher::Release() {
    Releasing_ = true;
    Reader_.Stop();
    // A restart that was waiting goes too.
    Reset(false);
    Releasing_ = false;
}

void QuotaWatcher::Lost() {
    Reset(false);
    ++Failures_;
}

void QuotaWatcher::SetStatusWanted(bool wanted) {
    if (std::exchange(StatusWanted_, wanted) == wanted) {
        return;
    }
    if (wanted) {
        // A process that runs for the commands has a session and no poll.
        if (Reader_.Running()) {
            Poll();
        }
    } else {
        PollTimer_.stop();
        if (!Commands_.empty()) {
            Reader_.Stop();
        }
    }
}

void QuotaWatcher::Begin() {
    // The commands are here and nothing else is wanted: no process.
    if (!StatusWanted_ && !Commands_.empty()) {
        return;
    }
    if (Disabled_ || Reader_.Running() || RestartTimer_.isActive()) {
        return;
    }
    if (Failures_ == 0) {
        Reader_.Start();
    } else {
        ScheduleRestart();
    }
}

void QuotaWatcher::ScheduleRestart() {
    RestartTimer_.start(
        QuotaBackoff(Options_.Poll, Options_.BackoffMax, Failures_++));
}

void QuotaWatcher::Restart() {
    Reader_.Start();
    // No `claude` to start it with (the owner looks it up at each start), or
    // a start that failed on the spot, which has scheduled the next one.
    if (!Reader_.Running() && !RestartTimer_.isActive()) {
        ScheduleRestart();
    }
}

void QuotaWatcher::ArmExpiry() {
    ExpiryTimer_.stop();
    const qint64 now = Options_.Now();
    qint64 next = 0;
    for (const auto& window : {Limits_.FiveHour, Limits_.SevenDay}) {
        if (window && window->ResetsAt > now &&
            (next == 0 || window->ResetsAt < next)) {
            next = window->ResetsAt;
        }
    }
    if (next != 0) {
        // A QTimer takes an int of milliseconds (24 days); at the cap the
        // timer fires, tells nothing new, and is armed again.
        ExpiryTimer_.start(std::chrono::seconds(
            std::min<qint64>(next - now, MAX_EXPIRY_WAIT_SECONDS)));
    }
}

void QuotaWatcher::SetLimits(RateLimits limits) {
    Usage_ = std::move(limits);
    Merge();
}

void QuotaWatcher::SetTurnLimits(RateLimits limits) {
    Turn_ = std::move(limits);
    Merge();
}

void QuotaWatcher::Merge() {
    RateLimits merged = Usage_.Empty() ? Turn_ : Usage_;
    if (UsageAnswered_ && Usage_.Empty() && !merged.Empty() &&
        !std::exchange(LoggedTurn_, true)) {
        qInfo(
            "claude-quota: the plan windows come from Claude Code's status "
            "line, not from quota/status");
    }
    if (merged == Limits_) {
        return;
    }
    Limits_ = std::move(merged);
    ArmExpiry();
    emit Changed();
}

}  // namespace roost::claude
