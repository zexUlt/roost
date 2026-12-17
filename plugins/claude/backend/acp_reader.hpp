#pragma once

#include <QByteArray>
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSet>
#include <QString>
#include <QTimer>

#include <chrono>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include "claude/backend/chat_items.hpp"
#include "common/child_lifeline.hpp"

// The process of claude-agent-acp and `_session/read` over its stdio
// (design.md §7, "Chat Claude"): one process per backend, the reads one at a
// time in a queue, a cursor per session.
namespace roost::claude {

// One line of the adapter's stdout may not be longer than this.
inline constexpr qsizetype MAX_LINE_LENGTH = 16LL * 1024 * 1024;

// What the adapter is started with: the binary, its version for the messages,
// and the whole environment (nothing is inherited).
struct AcpStart {
    QString Program;
    QString Version;
    QProcessEnvironment Environment;
};

// The answer to one read, by the table of design.md §7 (checked top to
// bottom).
struct AcpRead {
    enum class EKind {
        // The items (List) or the updates (Updates) of the read.
        Updates,
        // -32002: the file is not there yet.
        NoFile,
        // An error that the person is told about; Problem is its text.
        Problem,
        // An error that goes away by itself: read again at the next change.
        Retry,
        // A line over MAX_LINE_LENGTH: Problem is set, the adapter restarts,
        // and this is no crash.
        TooLarge,
        // No answer in time: Problem is set, the adapter was killed.
        Timeout
    };
    EKind Kind = EKind::Updates;
    // A read by a cursor: its updates in the order they came; a read is the
    // changes since the last one, and is held whole.
    std::vector<QJsonObject> Updates;
    // A read from the start: the list built as the updates came, cut by the
    // limits of an item and of the list. The raw updates of a transcript of
    // 92 MB are never held.
    std::unique_ptr<ChatList> List;
    // Updates: the read began at the start of the transcript (the first one,
    // one after `{}`, or the fallback after invalid_cursor).
    bool FromStart = true;
    QString Problem;
};

class AcpReader : public QObject {
    Q_OBJECT

public:
    // Called whenever the adapter has to be started: nullopt if the reading
    // is not ready.
    using StartSource = std::function<std::optional<AcpStart>()>;
    using Done = std::function<void(AcpRead)>;

    struct Options {
        // For `initialize` and for each `_session/read`.
        std::chrono::milliseconds Timeout{30'000};
        // Crashes and timeouts in a row after which the reader gives up.
        int MaxFailures = 3;
        // The prefix of the lines of the adapter in the log.
        const char* LogName = "claude-acp";
        // The lines of the adapter's stderr go to the log at Info (each
        // distinct line once, at most 64 per process), not Debug.
        bool StderrAsInfo = false;
    };

    AcpReader(StartSource source, Options options, QObject* parent = nullptr);
    ~AcpReader() override;

    AcpReader(const AcpReader&) = delete;
    AcpReader& operator=(const AcpReader&) = delete;

    // Queues a read of a session; `done` is called once, unless Forget or Stop
    // drops it first. One session has at most one read queued or going.
    // `queued` gives the prompts of the transcript that the adapter does not
    // give; a read from the start asks it when the read is sent, so that the
    // scan sees no less of the file than the adapter, and puts them into its
    // list (ChatList::SetQueued).
    using Queued = std::function<std::vector<QueuedPrompt>()>;
    void Read(const QString& sessionId, Queued queued, Done done);
    // Drops the cursor, and the read of the session if it is queued or going:
    // `done` is never called for it.
    void Forget(const QString& sessionId);
    // Kills the adapter and drops everything, cursors included.
    void Stop();

    bool Running() const { return State_ != EState::Stopped; }
    // The `initialize` answer has `agentCapabilities.quota`.
    bool QuotaAdvertised() const { return QuotaAdvertised_; }
    // The adapter has answered `initialize` and runs.
    bool Initialized() const {
        return State_ == EState::Idle || State_ == EState::Reading;
    }

    // Starts the adapter with no read queued (the adapter of the limits);
    // Answered comes when it has initialized. Nothing if it runs.
    void Start() {
        if (State_ == EState::Stopped) {
            StartProcess();
        }
    }

    // A request of the client outside the queue of reads (the service session
    // of quota_status.hpp): sent at once, whatever a read is doing. `answer`
    // gets the whole response, and is never called if the adapter stops
    // first or the request is abandoned; null: no answer is wanted. Returns
    // the id for Abandon, 0 when the adapter is not initialized.
    using Answer = std::function<void(const QJsonObject& response)>;
    qint64 Request(const QString& method, const QJsonObject& params,
                   Answer answer);
    void Abandon(qint64 id) { Pending_.erase(id); }

signals:
    // The adapter answered `initialize`: it is installed right.
    void Answered();
    // The reader gave up: the adapter cannot read sessions, exited before it
    // answered (`beforeAnswer`), or failed `MaxFailures` times in a row. It
    // has stopped and dropped everything.
    void Failed(const QString& problem, bool beforeAnswer);
    // `initialize` got no answer in time and the process is killed, with the
    // next one to start (not the end of the reader: `Failed` is that).
    void StartTimedOut(const QString& problem);
    // A notification of the adapter that is no session update, and the
    // `available_commands_update` of a session that is not being read.
    void Notification(const QString& method, const QJsonObject& params);
    // Stop was called and the adapter still runs: the last moment for a
    // Request, which is written before the adapter is killed.
    void Stopping();
    // The adapter process is gone: the requests that were open are dropped.
    // `unexpected`: it ended by itself (exit, crash, timeout, an oversized
    // line), not by Stop.
    void Exited(bool unexpected);

private:
    enum class EState { Stopped, Starting, Idle, Reading };
    struct Entry {
        QString SessionId;
        Done Callback;
        Queued Prompts;
        // Set once sent.
        bool FromStart = true;
    };

    void Pump();
    void StartProcess();
    void SendRead();
    void Write(const QJsonObject& message);
    void OnOutput();
    // Reads the stderr; `last`: the process ended, so no line is still coming.
    void OnStderr(bool last);
    void OnLine(const QByteArray& line);
    void OnInitialized(const QJsonObject& response);
    void OnReadResponse(const QJsonObject& response);
    void OnExited(const QString& how);
    void OnTimeout();
    // Kills the process; the queue stays.
    void Kill(bool unexpected);
    // Entry going now to the callback, the reader Idle (or Stopped after a
    // kill), and the queue pumped.
    void Finish(AcpRead result);
    // One crash or timeout in a row: true if that was the last one allowed.
    bool CountFailure();
    void GiveUp(const QString& problem, bool beforeAnswer);

    StartSource Source_;
    Options Options_;
    EState State_ = EState::Stopped;
    std::unique_ptr<QProcess> Process_;
    std::unique_ptr<plugin::ChildLifeline> Lifeline_;
    QTimer Timer_;
    QByteArray Buffer_;
    QString Version_;
    QString LastStderr_;
    // The end of the stderr read so far, which has no newline yet.
    QByteArray StderrPartial_;
    // The lines already logged (StderrAsInfo): at most MAX_SEEN_STDERR, then
    // StderrCapped_ and no more.
    QSet<QString> SeenStderr_;
    bool StderrCapped_ = false;
    qint64 NextId_ = 1;
    qint64 InitializeId_ = 0;
    qint64 ReadId_ = 0;
    std::deque<Entry> Queue_;
    std::map<qint64, Answer> Pending_;
    // Of the entry that is sent (the front of the queue while Reading): the
    // updates of a read by a cursor, or the list of a read from the start.
    std::vector<QJsonObject> Updates_;
    std::unique_ptr<ChatList> List_;
    QHash<QString, QString> Cursors_;
    int Failures_ = 0;
    bool QuotaAdvertised_ = false;
    // Lines of the adapter that are no JSON are logged once.
    bool MalformedLogged_ = false;
};

}  // namespace roost::claude
