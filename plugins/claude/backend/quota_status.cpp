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

QuotaWatcher::QuotaWatcher(AcpReader& reader, Options options, QObject* parent)
    : QObject(parent), Reader_(reader), Options_(std::move(options)) {
    PollTimer_.setSingleShot(true);
    RequestTimer_.setSingleShot(true);
    RequestTimer_.setInterval(Options_.RequestTimeout);
    connect(&PollTimer_, &QTimer::timeout, this, &QuotaWatcher::Poll);
    connect(&RequestTimer_, &QTimer::timeout, this, [this] {
        Reader_.Abandon(std::exchange(Request_, 0));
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
    Request_ = Reader_.Request(
        method, params,
        [this, answer = std::move(answer)](const QJsonObject& response) {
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

void QuotaWatcher::Poll() {
    if (!Options_.Enabled || !Reader_.Initialized() || Request_ != 0) {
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
    const RateLimits limits = ParseQuotaStatus(
        response.value(Key("result")).toObject(), Options_.Now());
    if (limits.Empty()) {
        // No data: also an adapter whose Claude Code process died, which
        // answers with no pools. The next try starts a session again.
        Failed();
        return;
    }
    Failures_ = 0;
    SetLimits(limits);
    PollTimer_.start(Options_.Poll);
}

void QuotaWatcher::Failed() {
    SetLimits({});
    if (!Session_.isEmpty()) {
        Reader_.Request(Key("session/close"), {{Key("sessionId"), Session_}},
                        {});
        Session_.clear();
    }
    // Twice as long each time, up to BackoffMax.
    std::chrono::milliseconds wait = Options_.Poll;
    for (int i = 0; i < Failures_ && wait < Options_.BackoffMax; ++i) {
        wait *= 2;
    }
    ++Failures_;
    PollTimer_.start(std::min(wait, Options_.BackoffMax));
}

void QuotaWatcher::Reset() {
    PollTimer_.stop();
    RequestTimer_.stop();
    Request_ = 0;
    Session_.clear();
    Failures_ = 0;
    SetLimits({});
}

void QuotaWatcher::SetLimits(RateLimits limits) {
    if (limits == Limits_) {
        return;
    }
    Limits_ = std::move(limits);
    emit Changed();
}

}  // namespace roost::claude
