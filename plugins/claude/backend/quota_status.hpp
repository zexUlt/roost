#pragma once

#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTimer>

#include <chrono>
#include <memory>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/slash_commands.hpp"
#include "claude/backend/status_line.hpp"
#include "claude/backend/turn_limits.hpp"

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
// (Begin) while a chat has a status line to feed, after the one that reads is
// ready, and stops it (and Stop() here) when none has or with that one; this
// starts it only again after it ended by itself.
//
// A failed or late answer leaves no limits, closes the session, and the next
// poll waits twice as long as the one before, up to BackoffMax; a good answer
// starts over. A `session/new` with no answer in time ends the adapter (the
// Claude Code process of the session with it) and starts it again after the
// same wait: a second `session/new` is never sent to a process with one open.
// An adapter with no `quota` capability is stopped and left stopped. A
// well-formed answer with no plan limits (`pools: []`, which the adapter gives
// while it has no usage: an account with no plan (an API key, Bedrock), a
// login without the profile scope, or a read that failed) also leaves no
// limits, but keeps the session, and asks again after the same doubling wait
// as a failure, counted over the answers of this kind in a row, so that a
// transient one is asked again soon and a lasting one converges to BackoffMax;
// an answer with windows starts the count over. If the adapter ends by itself,
// it is started again after the same wait. The status line runs again when a
// window expires.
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
        // The file of the status line's input (TurnLimitsFile); empty: none.
        QString TurnLimitsPath;
        std::chrono::milliseconds TurnLimitsDebounce{300};
        // The clock, in Unix epoch seconds.
        std::function<qint64()> Now;
    };

    QuotaWatcher(AcpReader& reader, Options options, QObject* parent = nullptr);

    // The usage read when it has any window, otherwise the windows of
    // SetTurnLimits. Empty when there is no data.
    const RateLimits& Limits() const { return Limits_; }

    // The commands of Claude Code of the service session, from the adapter's
    // `available_commands_update` (MCP prompts left out); empty while the
    // adapter has told none yet; kept when the adapter ends.
    const std::vector<SlashCommand>& Commands() const { return Commands_; }

    // Whether a status line needs the limits. Without it (the process runs for
    // the commands only) no quota is polled, and the process stops once the
    // commands have arrived; they are kept for the life of the watcher.
    void SetStatusWanted(bool wanted);

    // The owner stopped the adapter (or it is going to) for good: no restart,
    // and the backoff starts over.
    void Stop();
    // The reader of chats ended by itself, and the owner stopped the adapter
    // with it: no restart now, but the backoff goes on, so that a reader that
    // crashes in a loop does not start `claude` each time at once.
    void Lost();
    // No chat is open: the process goes and nothing is asked until Begin. The
    // last limits and the backoff stay.
    void Release();
    // Starts the adapter, after the wait of the backoff if there was a
    // failure; nothing if it runs, or has none of the capability.
    void Begin();

signals:
    void Changed();

private:
    void Poll();
    void AskStatus();
    void OnStatus(const QJsonObject& response);
    void Failed(const QString& reason);
    // The Info line of the first failure of this process of the adapter.
    void LogFirstFailure(const QString& reason);
    // The adapter is gone; `unexpected`: by itself, so it is started again.
    void Reset(bool unexpected);
    void ScheduleRestart();
    void Restart();
    // The timer of the nearest `resets_at`.
    void ArmExpiry();
    // The usage read; Merge() makes Limits_ of it and of the turn windows.
    void SetLimits(RateLimits limits);
    void Merge();
    // The windows that Claude Code's status line gave (TurnLimitsFile): the
    // second source, for the login that gives `quota/status` no windows. The
    // usage read stays the source when it works.
    void SetTurnLimits(RateLimits limits);
    qint64 Send(const QString& method, const QJsonObject& params,
                AcpReader::Answer answer);

    AcpReader& Reader_;
    Options Options_;
    QTimer PollTimer_;
    QTimer RequestTimer_;
    QTimer RestartTimer_;
    QTimer ExpiryTimer_;
    QString Session_;
    std::unique_ptr<TurnLimitsFile> TurnFile_;
    RateLimits Usage_;
    RateLimits Turn_;
    // The merge of the two; what the expiry timer and the owner see.
    RateLimits Limits_;
    std::vector<SlashCommand> Commands_;
    qint64 Request_ = 0;
    // The request that is open is a `session/new`.
    bool NewPending_ = false;
    // The adapter advertised no `quota`: it is not started until Stop.
    bool Disabled_ = false;
    bool StatusWanted_ = true;
    // Inside Release: Reset keeps the limits.
    bool Releasing_ = false;
    // The Info lines are once for a process of the adapter (Reset).
    bool LoggedNoWindows_ = false;
    bool LoggedFailed_ = false;
    // The turn windows were the source once in this backend process.
    bool LoggedTurn_ = false;
    // quota/status has answered (or failed) in this adapter process: until then
    // the file's windows are only a start value, not the chosen source.
    bool UsageAnswered_ = false;
    int Failures_ = 0;
    // Answers with no plan windows in a row (the wait of the next question).
    int Empties_ = 0;
};

}  // namespace roost::claude
