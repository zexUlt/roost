#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/status_line.hpp"

namespace roost::claude {

// The wait after the n-th failure in a row (n from 0): twice as long each
// time, from `poll` up to `max`.
std::chrono::milliseconds QuotaBackoff(std::chrono::milliseconds poll,
                                       std::chrono::milliseconds max,
                                       int failures);

// The rate limits of the account for the status line (design.md §7, "Chat
// Claude"): `quota/status` of a second ACP adapter process (the one that
// reads chats runs no `claude`), read through one service session of it. The
// session is made at the
// first poll (`session/new` starts a Claude Code process, and `quota/status`
// reads the usage through its query; no prompt is ever sent), then
// `quota/status` is asked at once, then every Poll, and the adapter's own
// `quota/status_update` is taken when it comes. The owner starts the AcpReader
// after the one that reads is ready, and stops it (and Stop() here) with that
// one; this starts it only again after it ended by itself.
//
// A failed or late answer leaves no limits, closes the session, and the next
// poll waits twice as long as the one before, up to BackoffMax; a good answer
// starts over. A well-formed answer with no plan limits (an account with no
// plan: an API key, Bedrock) also leaves no limits, but keeps the session and
// asks again every BackoffMax. If the adapter ends by itself, it is started
// again after the same wait. The status line runs again when a window expires.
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
        // The clock, in Unix epoch seconds.
        std::function<qint64()> Now;
    };

    QuotaWatcher(AcpReader& reader, Options options, QObject* parent = nullptr);

    // Empty when there is no data.
    const RateLimits& Limits() const { return Limits_; }

    // The owner stopped the adapter (or it is going to): no restart.
    void Stop() { Reset(false); }

signals:
    void Changed();

private:
    void Poll();
    void AskStatus();
    void OnStatus(const QJsonObject& response);
    void Failed();
    // The adapter is gone; `unexpected`: by itself, so it is started again.
    void Reset(bool unexpected);
    void ScheduleRestart();
    void Restart();
    // The timer of the nearest `resets_at`.
    void ArmExpiry();
    // The answer of a `session/new` that timed out: its session is closed.
    void CloseLate(const QJsonObject& response);
    void SetLimits(RateLimits limits);
    qint64 Send(const QString& method, const QJsonObject& params,
                AcpReader::Answer answer);

    AcpReader& Reader_;
    Options Options_;
    QTimer PollTimer_;
    QTimer RequestTimer_;
    QTimer RestartTimer_;
    QTimer ExpiryTimer_;
    QString Session_;
    RateLimits Limits_;
    qint64 Request_ = 0;
    // The request that is open is a `session/new`: its answer is waited for
    // even after the timeout.
    bool NewPending_ = false;
    int Failures_ = 0;
};

}  // namespace roost::claude
