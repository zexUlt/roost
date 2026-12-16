#include "claude/backend/quota_status.hpp"

#include <QJsonArray>
#include <QJsonValue>

#include <algorithm>
#include <utility>

namespace roost::claude {

namespace {

QString Key(const char* text) { return QString::fromLatin1(text); }

constexpr qsizetype MAX_SESSION_ID = 256;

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
    connect(&PollTimer_, &QTimer::timeout, this, &QuotaWatcher::Poll);
    connect(&RestartTimer_, &QTimer::timeout, this, &QuotaWatcher::Restart);
    connect(&ExpiryTimer_, &QTimer::timeout, this, [this] {
        // The owner takes Limits().Live(now): the window is gone from it.
        emit Changed();
        ArmExpiry();
    });
    connect(&RequestTimer_, &QTimer::timeout, this, [this] {
        const qint64 id = std::exchange(Request_, 0);
        // A session that is made late has to be closed, so its answer is kept.
        if (!NewPending_) {
            Reader_.Abandon(id);
        }
        Failed();
    });
    connect(&Reader_, &AcpReader::Answered, this, &QuotaWatcher::Poll);
    connect(&Reader_, &AcpReader::Exited, this, &QuotaWatcher::Reset);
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
                }
            });
}

qint64 QuotaWatcher::Send(const QString& method, const QJsonObject& params,
                          AcpReader::Answer answer) {
    NewPending_ = method == QStringLiteral("session/new");
    Request_ = Reader_.Request(
        method, params,
        [this, answer = std::move(answer)](const QJsonObject& response) {
            if (response.value(Key("id")).toInteger() != Request_) {
                CloseLate(response);
                return;
            }
            Request_ = 0;
            RequestTimer_.stop();
            answer(response);
        });
    if (Request_ == 0) {
        Failed();
    } else {
        RequestTimer_.start();
    }
    return Request_;
}

void QuotaWatcher::CloseLate(const QJsonObject& response) {
    const QString id = response.value(Key("result"))
                           .toObject()
                           .value(Key("sessionId"))
                           .toString();
    if (!id.isEmpty() && id.size() <= MAX_SESSION_ID) {
        Reader_.Request(Key("session/close"), {{Key("sessionId"), id}}, {});
    }
}

void QuotaWatcher::Poll() {
    // An adapter with no `quota` capability answers no `quota/status`.
    if (!Reader_.Initialized() || !Reader_.QuotaAdvertised() || Request_ != 0) {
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
                 Failed();
                 return;
             }
             Session_ = id;
             AskStatus();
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
        Failed();
        return;
    }
    Failures_ = 0;
    const RateLimits limits = ParseQuotaStatus(result, Options_.Now());
    SetLimits(limits);
    // No plan limits (an account with no plan): the session stays, and the
    // question is asked rarely.
    PollTimer_.start(limits.Empty() ? Options_.BackoffMax : Options_.Poll);
}

void QuotaWatcher::Failed() {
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
    PollTimer_.stop();
    RequestTimer_.stop();
    RestartTimer_.stop();
    Request_ = 0;
    Session_.clear();
    SetLimits({});
    if (unexpected) {
        ScheduleRestart();
    } else {
        Failures_ = 0;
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
        ExpiryTimer_.start(std::chrono::seconds(next - now));
    }
}

void QuotaWatcher::SetLimits(RateLimits limits) {
    if (limits == Limits_) {
        return;
    }
    Limits_ = std::move(limits);
    ArmExpiry();
    emit Changed();
}

}  // namespace roost::claude
