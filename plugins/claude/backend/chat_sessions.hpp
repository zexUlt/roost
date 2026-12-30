#pragma once

#include <QElapsedTimer>
#include <QFileSystemWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <QTemporaryDir>
#include <QTimer>

#include <chrono>
#include <cstdint>
#include <deque>
#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <vector>

#include "claude/backend/acp_reader.hpp"
#include "claude/backend/agents.hpp"
#include "claude/backend/chat_items.hpp"
#include "claude/backend/chat_runtime.hpp"
#include "claude/backend/quota_status.hpp"
#include "common/json_rpc.hpp"

namespace roost::claude {

// The pauses and limits of the reading (design.md §7, "Chat Claude").
inline constexpr std::chrono::milliseconds MIN_READ_PAUSE{100};
inline constexpr int MAX_PAGE_ITEMS = 200;
inline constexpr std::size_t MAX_PAGE_BYTES = 4ULL * 1024 * 1024;
inline constexpr std::size_t MAX_SEND_BYTES = 256ULL * 1024;
// The pictures of one send, in bytes before base64: one picture, all of them
// (their base64 and the frame of the request stay under 16 MiB, frame.hpp).
inline constexpr std::size_t MAX_IMAGE_BYTES = 5ULL * 1024 * 1024;
inline constexpr std::size_t MAX_IMAGES_BYTES = 10ULL * 1024 * 1024;
inline constexpr int MAX_IMAGES = 8;
// A chat that is closed to zero stays loaded (list, cursor, the adapter): at
// most this many of them, each for this long, the oldest closed goes first.
inline constexpr std::size_t MAX_WARM_CHATS = 4;
// The open of a warm chat whose file grew more than this waits for the
// catch-up read, whose items then go in the answer and not in events.
inline constexpr std::int64_t MAX_WARM_GROWTH_BYTES = 256 * 1024;
inline constexpr std::chrono::milliseconds WARM_CHAT_MS{30 * 60 * 1000};

struct ChatHost {
    // bus.publish of an event of this plugin.
    std::function<void(const QString& name, const QJsonObject& payload)>
        Publish;
    // A request of the backend to roostd; the handler gets the whole response.
    std::function<void(const QString& method, const QJsonObject& params,
                       std::function<void(const QJsonObject&)>)>
        Request;
    // A fresh `claude agents --json --all`.
    std::function<void(
        std::function<void(std::expected<std::vector<Session>, QString>)>)>
        RunListing;
    // A listing as soon as there can be one: the transcript of a blocked
    // session changed, so what it waits for may be gone.
    std::function<void()> PollSoon;
};

struct ChatOptions {
    AcpReader::Options Reader;
    // The `claude` of the person (a name looked up in PATH, or a path). Only
    // the second adapter, the one of the limits, gets it (design.md §7); the
    // adapter that reads transcripts never runs `claude`.
    QString ClaudeProgram = QStringLiteral("claude");
    // The poll of the limits of the account for the status line.
    std::chrono::milliseconds QuotaPoll{90'000};
    std::chrono::milliseconds QuotaBackoffMax{30 * 60'000};
    std::chrono::milliseconds QuotaRequestTimeout{60'000};
    // How long the adapter of the limits stays after the last open chat
    // closed: a switch of the chat is a close and an open.
    std::chrono::milliseconds QuotaLinger{60'000};
    // The file with the last input of Claude Code's own status line, which
    // has the plan windows (TurnLimitsFile). Empty: not read.
    QString TurnLimitsPath;
    // The clock of the limits (Unix epoch seconds); empty: the machine's.
    std::function<qint64()> Clock;
    // Esc is sent at most once in this time.
    std::chrono::milliseconds InterruptGap{1'000};
    // Where the pictures of a send are kept, <ImagesDir>/<session>/<name>.png.
    // Empty: a send takes no picture.
    QString ImagesDir;
    // The pause between the paste of the last picture and the text with its
    // Enter. shortcut: a fixed 1 s a message (0.3 s was enough for a 4 MB PNG
    // with claude 2.1.346), because the TUI gives no sign that an attachment
    // is ready; replace it when one appears (the `[Image #N]` mark in the
    // input of the session, or a state of the listing).
    std::chrono::milliseconds PasteSettle{1'000};
    // How long a `/model` or `/effort` of the chat waits for the answer of
    // Claude Code before it is said to have failed.
    std::chrono::milliseconds SwitchLimit{30'000};
    // How long a send that found a dialog and no record of its message waits
    // before it reads the transcript again and says so.
    std::chrono::milliseconds ArrivalSettle{400};
    // A run of the status line command longer than this is killed.
    std::chrono::milliseconds StatusLineTimeout{5'000};
    // The managed settings of an organisation, where the status line is read
    // from too.
    QString ManagedSettings;
    // The pause that batches the events that run the status line again.
    std::chrono::milliseconds StatusLineDebounce{300};
    std::size_t MaxWarmChats = MAX_WARM_CHATS;
    std::chrono::milliseconds WarmFor = WARM_CHAT_MS;
};

// The chats of the sessions that are open (design.md §7, "Chat" and "Chat
// Claude"): for each, the list of items, the file watch of its transcript,
// the reads through AcpReader, and the events. The listing comes from the
// adapter after every run of `claude agents`.
class ChatSessions : public QObject {
    Q_OBJECT

public:
    using Reply = std::function<void(plugin::jsonrpc::Result)>;

    ChatSessions(ChatRuntime& runtime, ChatHost host, ChatOptions options,
                 QObject* parent = nullptr);
    ~ChatSessions() override;

    ChatSessions(const ChatSessions&) = delete;
    ChatSessions& operator=(const ChatSessions&) = delete;

    // The sessions of the last successful run of `claude agents`.
    // The files of the pictures of a session that is not in it go away.
    // `run` is the number BeginListing gave when the run started; a listing
    // that started before the last applied one is ignored.
    void OnListing(const std::vector<Session>& sessions,
                   unsigned long long run);
    // Numbers a run of `claude agents`, at its start.
    unsigned long long BeginListing() { return ++Started_; }

    // The chat of a subagent has the id `<session>--<id of its call>`: it is
    // opened, closed and read (History) as that of a session, and takes
    // nothing else.
    struct SubagentRef {
        QString Session;
        QString Call;
    };
    // nullopt: the id is of a session.
    static std::optional<SubagentRef> SubagentOf(const QString& id);

    // `reply` gets {rev, items, more, status, runtime}, or InvalidParams for a
    // session that the last listing does not have. Counts one open on success;
    // the caller counts that of the runtime.
    void Open(const QString& id, Reply reply);
    // False for a session that is not open: there is nothing to count.
    bool Close(const QString& id);
    // {sessions: [id, ...]}: those whose chat is loaded, that is open or held
    // in memory (warm). The transcript may have grown since: an open reads the
    // growth from the cursor.
    QJsonObject LoadedSet() const;
    // {session, before, limit?} -> {rev, items, more}
    plugin::jsonrpc::Result History(const QJsonObject& args);
    // {session} -> {commands: [{name, description, hint?}]}: what to suggest
    // after `/` in the chat of the session (slash_commands.hpp). InvalidParams
    // for a chat that is not open.
    plugin::jsonrpc::Result Commands(const QJsonObject& args);
    // `images` is absent, null or [{mime: "image/png", data: <base64>}]: each
    // goes to a file of ImagesDir, then to the session as a pasted path, and
    // the text after them.
    void Send(const QString& id, const QJsonValue& text,
              const QJsonValue& images, Reply reply);
    void Interrupt(const QString& id, Reply reply);
    // `/model <value>` or `/effort <value>` through Send, for an open chat; the
    // status says how the change goes (`switching`). A model changes only in a
    // session that does not work.
    void SetModel(const QString& id, const QJsonValue& model, Reply reply);
    void SetEffort(const QString& id, const QJsonValue& effort, Reply reply);
    // `/context` through Send, for an open chat of a session that does not
    // work; the status says how the read goes (`categories`). Claude gets the
    // output with the next message, so it goes only when asked for.
    void ReadContext(const QString& id, Reply reply);
    // The width of the chat column in characters, which the status line
    // command reads as COLUMNS; InvalidParams for a chat that is not open.
    plugin::jsonrpc::Result SetColumns(const QString& id,
                                       const QJsonValue& columns);

    // The request of the `PermissionRequest` hook of the roost plugin
    // (chat_dialogs.hpp) for the chat whose transcript id is its `session_id`.
    // `reply` gets {hookSpecificOutput} once the person answers on the card,
    // or null when the dialog closes in the terminal first, the session leaves
    // the listing, or the chat closes. Requests of one session come to the
    // card one after the other, in the order they came. A session whose chat
    // is not open holds the requests until the chat opens.
    void Dialog(const QJsonObject& request, Reply reply);
    // The window of the model that the `Stop` hook of the plugin reports for
    // the chats of transcript `session_id` (status line, design.md §7);
    // InvalidParams for input out of bounds, null otherwise, also for a
    // session with no chat. Kept in memory, per chat.
    plugin::jsonrpc::Result SetHookWindow(const QJsonObject& args);
    // The answer of the person to the card `dialog` of session `id`
    // (DecisionOfAnswer); InvalidParams for a card that is gone.
    void Answer(const QString& id, const QString& dialog,
                const QJsonObject& answer, Reply reply);

    // Tells whether the session has a chat open.
    bool IsOpen(const QString& id) const;
    // The first listing has come.
    bool Listed() const { return Listed_; }

private:
    struct Chat;
    struct Held;

    // The chat of the session if it has an open; a warm one is not.
    Chat* FindOpen(const QString& id) const;
    // A closed chat is kept loaded; it is read and published by nobody.
    void MakeWarm(Chat& chat);
    // Starts the adapter of the limits while a chat is open, else has it
    // released in QuotaLinger.
    void SyncQuota();
    // The warm chat goes, and the adapter with the last chat.
    // With `epoch`, only the warm chat of that close.
    void DropWarm(QString id, std::optional<quint64> epoch = std::nullopt);
    // The file grew since the close by more than a catch-up should publish.
    // Finds the transcript of the chat.
    bool GrewTooMuch(Chat& chat);
    void MakeStatusLine(Chat& chat);
    // `claude.chat.loaded`, if the set is not the one last published.
    void PublishLoaded();

    bool Ready() const;
    qint64 Now() const;
    static AcpReader::Options QuotaReaderOptions(const ChatOptions& options);
    std::optional<AcpStart> Start() const;
    // The second instance of the adapter, for the service session of the
    // limits: with the person's `claude`; nullopt without one.
    std::optional<AcpStart> QuotaStart() const;
    std::optional<AcpStart> AdapterStart(const QString& claude) const;
    // The `claude` that the adapter runs; empty when there is none.
    QString ClaudePath() const;
    void OnRuntime(const QJsonObject& runtime);
    void ApplyListing(Chat& chat, const Session* found, unsigned long long run);
    void ApplySubagentListing(Chat& chat, const Session* found);
    // Copies what the transcript of the subagent got to the mirror that its
    // adapter reads; false if the mirror cannot be written.
    bool MirrorSubagent(Chat& chat);
    AcpReader& ReaderOf(const Chat& chat);
    void OnSubagentReaderFailed(const QString& problem);
    void ScheduleRead(Chat& chat, bool immediately);
    void StartRead(Chat& chat);
    void OnRead(Chat& chat, AcpRead read);
    void ApplyRead(Chat& chat, AcpRead& read);
    void SetProblem(Chat& chat, const QString& problem);
    void AnswerWaiters(Chat& chat);
    void OnFileEvent(const QString& path);
    void FindTranscript(Chat& chat);
    bool ReplacedFile(Chat& chat);
    void SyncWatcher();
    QString NearestDirectory(const Chat& chat) const;
    void AbandonReads();
    QString ConfigDirectory() const;
    void RemoveGoneImages();
    // The pending dialog ends with no decision: the helper exits with no
    // output and the dialog goes on in the terminal.
    void EndDialog(Chat& chat);
    // The same for the requests that wait for their chat to open (`Held_`).
    void EndHeld(const QString& transcript);
    // The held request of the transcript of `chat` becomes its dialog.
    void AdoptHeld(Chat& chat);
    // Applies a listing to the held requests.
    void ApplyListingToHeld(unsigned long long run);
    // What a send of a command of the chat adds to Send.
    struct SendHooks {
        // Asked with the session of the fresh listing: why nothing is sent;
        // empty: it is.
        std::function<QString(const Session&)> Refuse;
        // Before the first request of `session.send`, and after the last one
        // was taken.
        std::function<void()> Writing;
        std::function<void()> Written;
    };
    void SendWith(const QString& id, const QJsonValue& text,
                  const QJsonValue& images, SendHooks hooks, Reply reply);
    // A command of the chat whose record it waits for.
    enum class EChange { Model, Effort, Context };
    void Switch(const QString& id, EChange kind, const QString& to,
                Reply reply);
    // The chat of the session, open or warm; none: nullptr.
    Chat* FindLoaded(const QString& id) const;
    // After a listing: reads the answer, confirms the question of `/model`, or
    // says that the terminal waits.
    void FollowSwitch(Chat& chat, unsigned long long run);
    // The switch stops its limit while a dialog of the terminal waits for the
    // person, and starts it again after.
    static void AwaitPerson(Chat& chat, const QString& waitingFor);
    void ResumeSwitch(Chat& chat);
    // Reads the transcript for the answer, with or without a read of the
    // adapter.
    void ReadSwitchReply(Chat& chat);
    // After a scan: the answer of Claude Code ends the switch.
    static void EndSwitch(Chat& chat);
    void FailSwitch(Chat& chat, const QString& why);
    // Sends the requests of `session.send` one after the other; the reply is
    // that of the first failure or of the last.
    void SendInTurn(std::vector<QJsonObject> requests, std::size_t at,
                    Reply reply);

    // Where the transcript of a session ends before a send.
    struct TranscriptMark {
        QString Path;
        qint64 Size = 0;
    };
    static TranscriptMark MarkTranscript(const Session& session);
    static bool ArrivedSince(const TranscriptMark& mark,
                             const Session& session);
    // The reply of a send that roostd took: an error if a dialog is open and
    // the transcript did not get the message. `command`: the text is a slash
    // command.
    void ConfirmArrived(const QString& id, const TranscriptMark& mark,
                        bool command, bool pictured, Reply reply);

    QJsonObject OpenResult(const Chat& chat) const;
    QJsonObject StatusOf(const Chat& chat) const;
    void PublishStatus(Chat& chat);
    // The window of the Stop hook, while the model is the one it came with.
    static std::optional<qint64> HookWindowOf(const Chat& chat);
    // Gives the status line what the chat knows of its session.
    void FeedStatusLine(Chat& chat);
    // Publishes an event of the session with the next `rev`.
    void PublishEvent(Chat& chat, const QString& kind, QJsonObject payload);
    void PublishItems(Chat& chat, const std::vector<QJsonObject>& items);
    void PublishReset(Chat& chat);

    ChatRuntime& Runtime_;
    ChatHost Host_;
    ChatOptions Options_;
    AcpReader Reader_;
    // The config directory of SubagentReader_: `_session/read` takes only the
    // main transcript of a session and drops the records with `isSidechain`,
    // so it reads copies of the subagents' transcripts without that mark.
    QTemporaryDir Mirrors_;
    AcpReader SubagentReader_;
    AcpReader QuotaReader_;
    QuotaWatcher Quota_;
    QTimer QuotaLinger_;
    QFileSystemWatcher Watcher_;
    std::vector<Session> Listing_;
    bool Listed_ = false;
    unsigned long long Started_ = 0;
    unsigned long long Applied_ = 0;
    // The last Esc sent, by session.
    std::map<QString, QElapsedTimer> Interrupts_;
    std::set<QString> Warned_;
    // Sessions with a send under way: its pastes and the text go together.
    std::set<QString> Sending_;
    std::map<QString, std::unique_ptr<Chat>> Chats_;
    // What the last `claude.chat.loaded` said.
    QJsonObject LoadedSaid_{{QStringLiteral("sessions"), QJsonArray()}};
    // The requests of the PermissionRequest hook of sessions with no open
    // chat, by transcript id.
    std::map<QString, std::unique_ptr<Held>> Held_;
    // The last skill listing seen in a transcript, by the cwd of its session.
    std::map<QString, std::vector<SlashCommand>> SkillsByCwd_;
    // The warm chats, the oldest closed first.
    std::deque<QString> Warm_;
};

}  // namespace roost::claude
