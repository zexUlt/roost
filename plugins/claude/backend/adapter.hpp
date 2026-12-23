#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QFuture>
#include <QHash>
#include <QObject>
#include <QPromise>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTimer>

#include <chrono>
#include <expected>
#include <functional>
#include <map>
#include <optional>
#include <vector>

#include "claude/backend/agents.hpp"
#include "claude/backend/chat_runtime.hpp"
#include "claude/backend/chat_sessions.hpp"
#include "claude/backend/claude_run.hpp"
#include "claude/backend/files_sessions.hpp"
#include "common/child_lifeline.hpp"
#include "common/json_rpc.hpp"

class QJsonObject;
class QJsonValue;
class QProcess;

namespace roost::claude {

namespace jsonrpc = plugin::jsonrpc;

struct AdapterOptions {
    QString Program = QStringLiteral("claude");
    // From the end of one run of `claude agents` to the start of the next.
    std::chrono::milliseconds PollInterval{3'000};
    // A run that takes longer is killed and counts as failed.
    std::chrono::milliseconds PollTimeout{20'000};
    // How long a command may run before its `claude` is killed.
    struct CommandTimeouts {
        std::chrono::milliseconds Stop{60'000};
        std::chrono::milliseconds Remove{60'000};
        std::chrono::milliseconds Respawn{300'000};
        std::chrono::milliseconds RespawnAll{300'000};
        std::chrono::milliseconds NewSession{120'000};
    };
    CommandTimeouts Timeouts;
    // Where Claude Code keeps <id>/state.json of each background session
    // (~/.claude/jobs); empty reads none, so no session has a detail.
    QString JobsDir;
    // The readiness of the chat reading (chat_runtime.hpp).
    ChatRuntimeOptions Chat;
    // The reading of the sessions (chat_sessions.hpp).
    ChatOptions Reading;
    // The helper of the `PermissionRequest` hook and the marketplace of the
    // roost plugin of Claude Code, both of the package; the copy that is
    // installed from goes to <Chat.DataDir>/claude-plugin. Empty: the answer
    // of the dialogs in the chat is not offered.
    QString DialogHook;
    // The AppImage the backend runs from ($APPIMAGE), empty elsewhere: the hook
    // command is then `<AppImage> --claude-hook`, not the helper in a mount.
    QString AppImage;
    QString Marketplace;
};

// The Claude adapter (design.md §7): lists Claude Code's background sessions
// by running `<Program> agents --json --all` from the home directory, one run
// at a time, and answers roostd from the last run:
//
//   agent.listSessions {agent: "claude"} -> [{id, state, title, cwd,
//     startedAt?, activeAt?, ended?, detail?}]
//   agent.attachCommand {agent: "claude", session} -> {program, args} that
//     runs `<Program> attach <session>`, or null for a session it does not
//     list; for a pending id (see newSession) -> {program, args, cwd} of the
//     refused start, once, answered at once without a listing
//
// commands.run {command, args?} runs one command of the plugin (plugin.json):
//
//   claude.stop {session}        `<Program> stop <session>`
//   claude.remove {session}      `<Program> rm <session>`
//   claude.respawn {session}     `<Program> respawn <session>`
//   claude.respawnAll {}         `<Program> respawn --all`
//   claude.newSession {cwd, prompt, flags?}
//       `<Program> --bg <flags...> -- <prompt>` in the directory cwd
//
// The commands of the chat (design.md §7, "Чат Claude"), all `internal`:
//
//   claude.chat.setup {allow}  the answer of the person to the question of
//       the download of the adapter, stored in the document of the plugin
//       (`chatAdapter`); `allow: false` stops a download. Result null.
//   claude.chat.runtime {}  the `runtime` of the chat, as in the event; the
//       first one checks the readiness, as the first open. Result: the object.
//   claude.chat.open {session}, claude.chat.close {session}, .history,
//       .send, .interrupt  the chat of a session (chat_sessions.hpp):
//       open checks the readiness of the reading, starts the install once the
//       person agreed, waits for the first listing and answers the snapshot;
//       close answers null, and a close with no open does nothing. The reads
//       of the transcripts go through AcpReader, the events are published as
//       claude.chat.<session>.reset, .items and .status.
//
// The document is read, and store.changed followed, at the first chat command,
// not at the start.
//
// Each change of the readiness is published as the event
// `claude.chat.runtime` {state, problem?, adapterVersion?, downloadBytes?}.
// Nothing downloads before the first open or setup, and these wait for the
// document of the plugin.
//
// The result of the first four is null. The result of newSession is
// {agent: "claude", id, title}: the id and name from the line
// `backgrounded · <id> · <name>` that claude prints once it started the
// session, title being the id if there is no name. Exit 0 without that line
// is InternalError: the last line of the output as the message, or `claude
// --bg printed no session id`. cwd is an absolute path of an existing
// directory, as the adapter does not run in a directory of its own choice;
// prompt is not empty and, like each flag, has no NUL (argv would cut it);
// cwd is a directory that can be read and entered; flags is an optional array
// of strings, which the caller owns (model, permission mode). Other keys of
// args are ignored. Claude refuses a directory it does not trust, with no
// terminal to ask in, with exit 1 and `Workspace not trusted` (a project
// directory) or `is trusted one session at a time` (the home directory). That
// is InternalError as for any failed run, its message the reason of claude,
// and {exitCode, stdout, stderr} as data with {reason: "untrusted", cwd, home,
// pending} added: cwd is the physical path of the directory, home is true for
// the home directory, pending is an id `pending-<32 hex digits>`. The pending
// id stands for the refused run: agent.attachCommand answers it once with the
// same program and arguments and the directory as cwd, so that a terminal can
// run the start where claude asks for trust itself. The ids are kept in
// memory, the last 8; a second attach, an older id and a restarted adapter
// answer null. A stopping adapter keeps no id: its error has no pending.
//
// The result of the others is null. A session is an id of letters, digits, `_`
// and `-` that does not start with `-`: it is one argument for claude, never an
// option. Anything else, an unknown command included, is InvalidParams and runs
// nothing. A run that exits with a code other than 0 is InternalError: the
// reason line of claude as the message, {exitCode, stdout, stderr} as data.
// A run that cannot start, crashes or takes longer than its timeout is
// InternalError with the reason. Commands run beside the polling and each
// other, and each ends with a run of `claude agents` at once, so that its
// effect is sent without waiting for the poll timer.
//
// Requests wait for the first run. While the last run failed, both fail with
// its reason. After every successful run but the first one, each session
// that is new or changed its state since the previous successful run is sent
// as session.stateChanged {agent, session}. Each session of the previous
// successful run that the new one does not list is sent after them as
// session.removed {agent, session: <id>}, in the order of the previous
// listing. A failed run sends nothing: a removal during failed runs is sent
// after the next successful one. A restarted process has no previous listing
// and sends none of this for what changed while it was down: roostd announces
// the restart and the window lists the sessions again.
class Adapter : public QObject {
    Q_OBJECT

public:
    static constexpr QLatin1StringView AGENT{"claude"};

    // Sends one compact JSON-RPC message to roostd.
    using Send = std::function<void(const QByteArray&)>;

    Adapter(AdapterOptions options, Send send, QObject* parent = nullptr);
    // Requests still waiting for the first run fail.
    ~Adapter() override;

    Adapter(const Adapter&) = delete;
    Adapter& operator=(const Adapter&) = delete;

    // Starts the first run.
    void Start();

    // One message from roostd. The future yields the response body, or an
    // empty array if none is due.
    QFuture<QByteArray> Handle(QByteArrayView message);

private:
    struct Waiting {
        std::function<jsonrpc::Result()> Answer;
        QPromise<jsonrpc::Result> Promise;
    };

    void Poll();
    // A run of `claude agents` now: at once if none is going, else right after
    // the one that is, which may have started before the change.
    void PollSoon();
    QFuture<jsonrpc::Result> RunCommand(const QJsonObject& params);
    // claude.chat.setup, .open and .close, after the document is read.
    QFuture<jsonrpc::Result> RunFilesCommand(const QString& id,
                                             const QJsonValue& args);
    QFuture<jsonrpc::Result> RunChatCommand(const QString& id,
                                            const QJsonValue& args);
    // A future that is settled by the reply that `start` is given, now or
    // later.
    static QFuture<jsonrpc::Result> Async(
        std::function<void(ChatSessions::Reply)> start);
    // `then` runs once the document of the plugin is read, or the first run of
    // `claude agents` has ended.
    void AfterDocument(std::function<void()> then);
    void AfterPolled(std::function<void()> then);
    // A run of `claude agents --json --all` of its own, for a chat that
    // needs the state of this moment.
    void RunListing(
        std::function<void(std::expected<std::vector<Session>, QString>)> done);
    using ResponseHandler = std::function<void(const QJsonObject& response)>;
    // A request of the backend to roostd, answered by OnResponse.
    void SendRequest(const QString& method, const QJsonValue& params,
                     ResponseHandler answer);
    void OnResponse(const QJsonObject& response);
    void OnBusEvent(const QJsonObject& params);
    void OnDocument(const QJsonObject& document);
    // The answer now if the document of the plugin is read, else once it is.
    QFuture<jsonrpc::Result> WhenDocumentRead(
        std::function<jsonrpc::Result()> answer);
    QFuture<jsonrpc::Result> StartSession(const QJsonValue& args);
    // One run of claude for a command: failures become errors, a run with exit
    // 0 is answered by onSuccess, and a run of `claude agents` follows.
    // onFailure, if given, sees a run that exited with a code other than 0 and
    // may answer it in place of the generic error: std::nullopt keeps that.
    // claude.chat.dialogPlugin {action: status | install | remove} -> {state:
    // installed | absent}, read back from `claude plugin list --json`.
    QFuture<jsonrpc::Result> RunDialogPlugin(const QJsonValue& args);
    // claude.chat.limitsRelay {action: status|install|remove} (ADR 017).
    jsonrpc::Result RunLimitsRelay(const QJsonValue& args);
    QFuture<jsonrpc::Result> Launch(
        RunRequest request, QString verb,
        std::function<jsonrpc::Result(const RunOutput&)> onSuccess,
        std::function<std::optional<jsonrpc::Result>(const RunOutput&)>
            onFailure = {});
    void OnPolled(std::expected<Listing, QString> listing);
    // Sets Prs of every session from its state.json, and TranscriptId of one
    // with no process. Every listing that is used goes through it.
    void AddJobState(Listing& listing);
    // Sets Detail of the sessions of a listing that are blocked, done or
    // failed: read from state.json when the session came into that state, kept
    // from the last listing while it stays.
    void AddDetails(Listing& listing);
    // Sets ActiveAt of the sessions of a listing that have a transcript to its
    // mtime (one stat each, no read); the others keep StartedAt. A transcript
    // is looked for by the guess of its cwd's folder on every run until it is
    // there, and by a scan of projects/ once per transcript id.
    void AddActivity(Listing& listing);
    // Sends one JSON-RPC notification to roostd.
    void Notify(const QString& method, const QJsonObject& params);
    // The answer now if a run has finished, else once the first one does.
    QFuture<jsonrpc::Result> WhenPolled(
        std::function<jsonrpc::Result()> answer);
    jsonrpc::Result ListSessions() const;
    jsonrpc::Result AttachCommand(const QString& sessionId);
    // The refused start of a session as a pending id: the error that tells
    // the refusal, with the id to attach to.
    jsonrpc::Result RefuseUntrusted(const RunOutput& output,
                                    const QString& reason, const QString& cwd,
                                    const QStringList& argv);

    AdapterOptions Options_;
    Send Send_;
    jsonrpc::Dispatcher Dispatcher_;

    QProcess* Process_ = nullptr;
    // Of the claude agents run that is going: it ends with the adapter.
    plugin::ChildLifeline Lifeline_;
    QTimer PollTimer_;
    QTimer TimeoutTimer_;
    // A run was asked for while another was going.
    bool PollAgain_ = false;
    // The number of the run in flight (ChatSessions::BeginListing).
    unsigned long long PollRun_ = 0;
    // The destructor is running: commands that end do not start runs.
    bool Stopping_ = false;

    // The last run: its sessions or why it failed. Empty before the first.
    std::optional<std::expected<std::vector<Session>, QString>> Last_;
    // The sessions of the last run that succeeded, to tell what changed.
    std::optional<QHash<QString, Session>> Known_;
    // The ids of that run in its order, to send removals deterministically.
    QStringList KnownIds_;
    // A start that claude refused for trust, by its pending id: served once to
    // agent.attachCommand, in memory only.
    struct PendingStart {
        QStringList Args;
        QString WorkingDirectory;
    };
    static constexpr qsizetype MAX_PENDING = 8;
    QHash<QString, PendingStart> Pending_;
    // The ids of Pending_, oldest first.
    QStringList PendingOrder_;
    std::vector<Waiting> Waiting_;
    qint64 NextRequest_ = 1;
    std::map<qint64, ResponseHandler> Requests_;
    ChatRuntime Chat_;
    // The chats of the open sessions: files, reads, events.
    ChatSessions Sessions_;
    // The files of the sessions that have a client. It lives in FilesThread_:
    // calls are posted to it, its answers and events are posted back.
    QThread FilesThread_;
    FilesSessions* Files_ = nullptr;
    // The first chat command subscribes to store.changed and reads the
    // document; the backend that nobody opens a chat in does neither.
    bool DocumentRequested_ = false;
    bool DocumentRead_ = false;
    std::vector<Waiting> WaitingForDocument_;
    // The state a detail was read in and the detail, by session id, for the
    // sessions of the last successful run that are blocked, done or failed.
    QHash<QString, std::pair<QString, QString>> Details_;
    // The transcript path by transcript id for the sessions of the last run
    // that have one, and the ids whose scan of projects/ found none.
    QHash<QString, QString> Transcripts_;
    QSet<QString> Scanned_;
    // Warnings already logged: the same one comes with every run.
    QSet<QString> Warned_;
};

}  // namespace roost::claude
