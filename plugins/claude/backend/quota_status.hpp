#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/status_line.hpp"

namespace roost::claude {

// The rate limits of the account for the status line (design.md §7, "Chat
// Claude"): `quota/status` of a second ACP adapter process (the one that
// reads chats runs no `claude`), read through one service session of it. The
// session is made at the
// first poll (`session/new` starts a Claude Code process, and `quota/status`
// reads the usage through its query; no prompt is ever sent), then
// `quota/status` is asked at once, then every Poll, and the adapter's own
// `quota/status_update` is taken when it comes. This never starts the adapter:
// the owner starts the AcpReader after the one that reads is ready, and stops
// it with that one.
//
// A failed, late or empty answer leaves no limits. After a failure the next
// poll waits twice as long as the one before, up to BackoffMax; an answer with
// limits starts over.
class QuotaWatcher : public QObject {
    Q_OBJECT

public:
    struct Options {
        std::chrono::milliseconds Poll{90'000};
        std::chrono::milliseconds BackoffMax{30 * 60'000};
        // One request (the first one starts Claude Code) may take this long.
        std::chrono::milliseconds RequestTimeout{60'000};
        // Where the service session is: its cwd, no workspace of a person.
        QString Cwd;
        // False: nothing is asked (no Claude Code to run the session).
        bool Enabled = true;
        // The clock, in Unix epoch seconds.
        std::function<qint64()> Now;
    };

    QuotaWatcher(AcpReader& reader, Options options, QObject* parent = nullptr);

    // Empty when there is no data.
    const RateLimits& Limits() const { return Limits_; }

signals:
    void Changed();

private:
    void Poll();
    void AskStatus();
    void OnStatus(const QJsonObject& response);
    void Failed();
    void Reset();
    void SetLimits(RateLimits limits);
    qint64 Send(const QString& method, const QJsonObject& params,
                AcpReader::Answer answer);

    AcpReader& Reader_;
    Options Options_;
    QTimer PollTimer_;
    QTimer RequestTimer_;
    QString Session_;
    RateLimits Limits_;
    qint64 Request_ = 0;
    int Failures_ = 0;
};

}  // namespace roost::claude
