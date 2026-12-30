#include "claude/backend/chat_sessions.hpp"

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonValue>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUuid>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <deque>
#include <limits>
#include <utility>

#include "claude/backend/chat_dialogs.hpp"
#include "claude/backend/queued_prompts.hpp"
#include "claude/backend/session_files.hpp"
#include "claude/backend/status_line.hpp"
#include "common/backend_process.hpp"

namespace roost::claude {

namespace jsonrpc = plugin::jsonrpc;

namespace {

QString Key(const char* text) { return QString::fromLatin1(text); }

jsonrpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        jsonrpc::Error::FromCode(jsonrpc::EErrorCode::InvalidParams, message));
}

jsonrpc::Result Failed(const QString& message) {
    return std::unexpected(
        jsonrpc::Error::FromCode(jsonrpc::EErrorCode::InternalError, message));
}

// The answer of roostd as the result of our own command: its errors pass as
// they are.
jsonrpc::Result FromResponse(const QJsonObject& response) {
    const QJsonValue error = response.value(Key("error"));
    if (!error.isObject()) {
        return QJsonValue();
    }
    const QJsonObject object = error.toObject();
    jsonrpc::Error result;
    result.Code = object.value(Key("code")).toInt(result.Code);
    result.Message = object.value(Key("message")).toString();
    if (object.contains(Key("data"))) {
        result.Data = object.value(Key("data"));
    }
    return std::unexpected(std::move(result));
}

// A dialog of the terminal is open: `waitingFor` of the listing, or `status:
// waiting` without it.
bool DialogOpen(const QString& waitingFor, const QString& status) {
    return !waitingFor.isEmpty() || status == Key("waiting");
}

// The session waits for a human: a dialog, or `blocked`.
bool Waits(const QString& state, const QString& waitingFor,
           const QString& status) {
    return DialogOpen(waitingFor, status) || state == Key("blocked");
}

// What an open dialog of the terminal is, by `waitingFor`: the person reads it
// in the refusal of a send.
QString DialogText(const QString& waitingFor) {
    if (waitingFor == Key("permission prompt")) {
        return QStringLiteral("Claude asks for permission in the terminal");
    }
    if (waitingFor == Key("input needed")) {
        return QStringLiteral("Claude asks a question in the terminal");
    }
    return QStringLiteral("A dialog is open in the terminal");
}

std::size_t JsonSize(const QJsonObject& item) {
    return static_cast<std::size_t>(
        QJsonDocument(item).toJson(QJsonDocument::Compact).size());
}

std::int64_t SeqOf(const QJsonObject& item) {
    return item.value(Key("seq")).toInteger();
}

struct Page {
    QJsonArray Items;
    bool More = false;
};

// A replaced plan slot: the model shows no row for it.
bool IsHiddenPlan(const QJsonObject& item) {
    return item.value(Key("kind")).toString() == QStringLiteral("plan") &&
           item.value(Key("entries")).toArray().isEmpty();
}

// Up to `limit` items with `seq` below `before`, the nearest to it, in
// ascending order, within MAX_PAGE_BYTES but at least one. Hidden plan slots
// ride along and do not count toward `limit`.
Page TakePage(const std::deque<QJsonObject>& items, std::int64_t before,
              int limit) {
    const auto end = std::ranges::lower_bound(
        items, before, {}, [](const QJsonObject& item) { return SeqOf(item); });
    std::size_t bytes = 0;
    int count = 0;
    int shown = 0;
    for (auto it = end; it != items.begin(); --it) {
        const std::size_t size = JsonSize(*(it - 1));
        const bool hidden = IsHiddenPlan(*(it - 1));
        if (count > 0 &&
            ((!hidden && shown >= limit) || bytes + size > MAX_PAGE_BYTES)) {
            break;
        }
        bytes += size;
        ++count;
        shown += hidden ? 0 : 1;
    }
    const auto begin = end - count;
    Page page;
    for (auto it = begin; it != end; ++it) {
        page.Items.append(*it);
    }
    page.More = begin != items.begin();
    return page;
}

unsigned long long InodeOf(const QString& path) {
    struct stat info{};
    return ::stat(QFile::encodeName(path).constData(), &info) == 0
               ? static_cast<unsigned long long>(info.st_ino)
               : 0;
}

// The pictures of a send, decoded; the error is the text of InvalidParams.
std::expected<std::vector<QByteArray>, QString> DecodeImages(
    const QJsonValue& images) {
    if (images.isUndefined() || images.isNull()) {
        return std::vector<QByteArray>{};
    }
    const QString shape =
        QStringLiteral(
            "images is up to %1 of {mime: \"image/png\", data: base64}")
            .arg(MAX_IMAGES);
    if (!images.isArray() || images.toArray().size() > MAX_IMAGES) {
        return std::unexpected(shape);
    }
    std::vector<QByteArray> decoded;
    std::size_t total = 0;
    for (const QJsonValue& one : images.toArray()) {
        const QJsonObject object = one.toObject();
        if (object.value(Key("mime")).toString() != Key("image/png") ||
            !object.value(Key("data")).isString()) {
            return std::unexpected(shape);
        }
        const auto result = QByteArray::fromBase64Encoding(
            object.value(Key("data")).toString().toLatin1(),
            QByteArray::Base64Encoding |
                QByteArray::AbortOnBase64DecodingErrors);
        if (!result || result.decoded.isEmpty()) {
            return std::unexpected(
                QStringLiteral("an image is not valid base64"));
        }
        const auto size = static_cast<std::size_t>(result.decoded.size());
        total += size;
        if (size > MAX_IMAGE_BYTES || total > MAX_IMAGES_BYTES) {
            return std::unexpected(
                QStringLiteral("an image is up to %1 MiB, all of them up to "
                               "%2 MiB")
                    .arg(MAX_IMAGE_BYTES >> 20)
                    .arg(MAX_IMAGES_BYTES >> 20));
        }
        decoded.push_back(result.decoded);
    }
    return decoded;
}

// A path as the terminal pastes a file (03-terminal.md, "Paste"): a backslash
// before what the shell treats specially. A control character in it, which a
// backslash does not make safe, gives no path.
std::optional<QString> EscapedPath(const QString& path) {
    static const QString SPECIAL = QStringLiteral("\\ ()[]{}<>\"'`!#$&;|*?");
    QString escaped;
    for (const QChar c : path) {
        if (c.unicode() < 0x20 || c.unicode() == 0x7f) {
            return std::nullopt;
        }
        if (SPECIAL.contains(c)) {
            escaped.append(u'\\');
        }
        escaped.append(c);
    }
    return escaped;
}

// The directory of the pictures of a session, owner only; its name is the id
// of a session, so nothing of a request is in the path. The root is that of
// the options (`--images-dir` may name a directory that is not ours): it gets
// 0700 only when it is made here, with the ones above it; only the directory
// of the session is changed afterwards.
std::expected<QString, QString> PictureDirectory(const QString& root,
                                                 const QString& id) {
    constexpr auto ownerOnly = QFileDevice::ReadOwner |
                               QFileDevice::WriteOwner | QFileDevice::ExeOwner;
    const QString directory = root + QLatin1Char('/') + id;
    if (!QDir().mkpath(directory, ownerOnly)) {
        return std::unexpected(
            QStringLiteral("cannot create %1").arg(directory));
    }
    if (!QFile::setPermissions(directory, ownerOnly)) {
        return std::unexpected(
            QStringLiteral("cannot restrict %1 to its owner").arg(directory));
    }
    return directory;
}

// A new file of `directory`, 0600, under a name of our own.
std::expected<QString, QString> WritePicture(const QString& directory,
                                             const QByteArray& bytes) {
    const QString path = directory + QLatin1Char('/') +
                         QUuid::createUuid().toString(QUuid::WithoutBraces) +
                         QStringLiteral(".png");
    const int fd = ::open(QFile::encodeName(path).constData(),
                          O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        return std::unexpected(
            QStringLiteral("cannot write %1: %2")
                .arg(path, QString::fromUtf8(std::strerror(errno))));
    }
    QFile file;
    if (!file.open(fd, QIODevice::WriteOnly, QFileDevice::AutoCloseHandle) ||
        file.write(bytes) != bytes.size() || !file.flush()) {
        const QString why = file.errorString();
        file.close();
        QFile::remove(path);
        return std::unexpected(
            QStringLiteral("cannot write %1: %2").arg(path, why));
    }
    return path;
}

// The bounds of the window that the Stop hook reports.
constexpr qint64 MIN_WINDOW = 1000;
constexpr qint64 MAX_WINDOW = 100'000'000;

const Session* FindByTranscript(const std::vector<Session>& sessions,
                                const QString& transcript) {
    const auto it =
        std::ranges::find(sessions, transcript, &Session::TranscriptId);
    return it == sessions.end() ? nullptr : &*it;
}

const Session* Find(const std::vector<Session>& sessions, const QString& id) {
    const auto it = std::ranges::find(sessions, id, &Session::Id);
    return it == sessions.end() ? nullptr : &*it;
}

// The question of `/model`, "Switch model?", with its answer "Yes" selected
// (the screen of Claude Code 2.1.355). roostd writes our Enter only while this
// is shown: a bare one approves a permission prompt.
constexpr QUtf8StringView SWITCH_QUESTION{"❯ 1. Yes, switch to"};

}  // namespace

struct ChatSessions::Chat {
    // A `/model`, `/effort` or `/context` of the chat that Claude Code has
    // not answered.
    struct Switching {
        EChange Kind = EChange::Model;
        QString To;
        // pending, waiting (for the person, in the terminal) or failed.
        QString State;
        QString Text;
        // The count of replies of its kind in the transcript before it.
        qint64 Replies = 0;
        // `Started_` when roostd had taken it: a later listing is of after it.
        // 0: not written yet.
        unsigned long long Run = 0;
        // The Enter for its question: on its way, written.
        bool Asking = false;
        bool Entered = false;
    };
    // Lives until it ends, also when the chat goes warm.
    std::optional<Switching> Change;
    QTimer ChangeLimit;
    void DropSwitch() {
        Change.reset();
        ChangeLimit.stop();
    }

    QString Id;
    int Opens = 0;
    // The chat of a subagent: its session and call, and the copy of `Path`
    // that is read, under a `TranscriptId` of our own.
    std::optional<SubagentRef> Subagent;
    QString Mirror;
    TailState MirrorTail;
    // The file that is scanned.
    const QString& ScanPath() const { return Subagent ? Mirror : Path; }
    // The id of the session in the listing.
    const QString& SessionId() const {
        return Subagent ? Subagent->Session : Id;
    }
    // From the listing.
    QString TranscriptId;
    QString Cwd;
    QString Title;
    QString State;
    QString WaitingFor;
    QString Status;
    bool Present = true;
    // Why the session is not read; empty: it is.
    QString Problem;
    QString Path;
    // The prompts of the transcript that the adapter does not give.
    QueuedPrompts Queued;
    unsigned long long Inode = 0;
    bool NoFile = false;
    // An update of the transcript was over the line limit: no read until the
    // file is another one.
    bool TooLarge = false;
    std::unique_ptr<ChatList> List = std::make_unique<ChatList>();
    std::int64_t Rev = 0;
    // The list holds a read.
    bool Loaded = false;
    // The next read from the start gives a `reset` whatever the diff.
    bool ForceReset = false;
    bool Reading = false;
    // The file changed during the read or the pause.
    bool Dirty = false;
    // Counts what drops the answers of the reads that are going.
    quint64 Generation = 0;
    QTimer Timer;
    // A warm chat goes when this runs out.
    QTimer Expire;
    // Counts the closes to warm: a queued drop is of the one that queued it.
    quint64 WarmEpoch = 0;
    // The size of the file at the start of the going read, and of the last
    // one that landed in the list.
    qint64 ReadSize = 0;
    qint64 ListSize = 0;
    QElapsedTimer ReadStarted;
    QElapsedTimer LastEnd;
    qint64 LastMilliseconds = 0;
    std::vector<Reply> Waiters;
    // Not 0: a warm chat that grew a lot is being opened. The reads to land
    // before the waiters are answered; until then no event goes, the answer
    // has it all.
    int CatchUp = 0;
    QJsonObject LastStatus;
    // The card of the hook's request that waits for the person. `Seen`: the
    // listing has shown the dialog open since, so that its end is told by the
    // listing and not by the one that was older than the request. `Run`: the
    // listing that began after the arrival and does not show the dialog open
    // ends the request, as it ends a held one. Concurrent
    // requests of one session (parallel subagents) queue in the order they
    // came: the first is on the card, the next one comes when it is answered
    // or withdrawn.
    struct PendingDialog {
        QString Id;
        QJsonObject Request;
        QJsonObject Card;
        Reply Settle;
        bool Seen = false;
        unsigned long long Run = 0;
    };
    std::deque<PendingDialog> Dialogs;
    // The `Started_` of the answer on the card: until a listing that began
    // after it is applied, the listing still shows the dialog that is
    // answered, and the status does not say that the session waits.
    unsigned long long AnsweredRun = 0;
    // The status line of Claude Code; made when a window asks for it (columns).
    std::unique_ptr<StatusLine> Line;
    int Columns = 80;
    // The window of the last Stop hook of the roost plugin and the model of
    // the transcript when it came (a `/model` switch makes it stale); lost with
    // the chat and with the transcript.
    std::optional<qint64> HookWindow;
    QString HookModel;
};

// A dialog request of a session whose chat is not open. `Known`: a listing
// has had the session; a session that is not in a listing of a run that
// started after the request (`Run` of its first one) is one that never will be.
struct ChatSessions::Held {
    std::deque<Chat::PendingDialog> Dialogs;
    bool Known = false;
};

namespace {

// Takes the requests off the head of `queue` that the listing `run` ended:
// answered in the terminal (the dialog was shown open, now it is not), or not
// shown at all by a listing that began after the request. While the dialog is
// open the head stays. Returns their replies, to settle with no decision.
template <typename TQueue>
auto WithdrawEnded(TQueue& queue, bool open, unsigned long long run,
                   const QString& transcript) {
    std::vector<decltype(queue.front().Settle)> settles;
    while (!queue.empty()) {
        auto& head = queue.front();
        if (open) {
            head.Seen = true;
            break;
        }
        if (!head.Seen && run <= head.Run) {
            break;
        }
        qInfo(
            "claude-adapter: chat dialog of %s withdrawn: closed in the "
            "terminal",
            qUtf8Printable(transcript));
        settles.push_back(std::move(head.Settle));
        queue.pop_front();
    }
    return settles;
}

}  // namespace

ChatSessions::ChatSessions(ChatRuntime& runtime, ChatHost host,
                           ChatOptions options, QObject* parent)
    : QObject(parent),
      Runtime_(runtime),
      Host_(std::move(host)),
      Options_(options),
      Reader_([this] { return Start(); }, options.Reader),
      SubagentReader_(
          [this] {
              std::optional<AcpStart> start = Start();
              if (start) {
                  start->Environment.insert(Key("CLAUDE_CONFIG_DIR"),
                                            Mirrors_.path());
              }
              return start;
          },
          options.Reader),
      QuotaReader_([this] { return QuotaStart(); },
                   QuotaReaderOptions(options)),
      Quota_(QuotaReader_, {.Poll = options.QuotaPoll,
                            .BackoffMax = options.QuotaBackoffMax,
                            .RequestTimeout = options.QuotaRequestTimeout,
                            .Cwd = QDir::homePath(),
                            .TurnLimitsPath = options.TurnLimitsPath,
                            .TurnLimitsDebounce = options.StatusLineDebounce,
                            .Now = [this] { return Now(); }}) {
    QuotaLinger_.setSingleShot(true);
    connect(&QuotaLinger_, &QTimer::timeout, this,
            [this] { Quota_.Release(); });
    // The limits changed: they are in every status, and every status line runs
    // again, as for a new turn.
    connect(&Quota_, &QuotaWatcher::Changed, this, [this] {
        for (auto& [id, chat] : Chats_) {
            if (chat->Loaded) {
                FeedStatusLine(*chat);
                PublishStatus(*chat);
            }
        }
    });
    connect(&Runtime_, &ChatRuntime::Changed, this, &ChatSessions::OnRuntime);
    connect(&Reader_, &AcpReader::Answered, this, [this] {
        Runtime_.AdapterAnswered();
        // Lazily, once the reader is ready: the opening of a chat does not
        // wait for it.
        SyncQuota();
    });
    // The adapter of the limits lives as long as the one that reads.
    connect(&Reader_, &AcpReader::Exited, this, [this](bool unexpected) {
        QuotaReader_.Stop();
        // No restart of it while the reader is gone; after a crash the wait
        // of the backoff is kept, so that a loop of crashes is not a loop of
        // `claude` processes.
        if (unexpected) {
            Quota_.Lost();
        } else {
            Quota_.Stop();
        }
    });
    connect(&Reader_, &AcpReader::Failed, this,
            [this](const QString& problem, bool beforeAnswer) {
                // An adapter of this very install that dies before it says a
                // word may be a broken download: once, it is installed again.
                // Nobody is waiting for the reads that were going.
                AbandonReads();
                if (!(beforeAnswer && Runtime_.Reinstall())) {
                    Runtime_.ReportFailure(problem);
                }
            });
    connect(&SubagentReader_, &AcpReader::Failed, this,
            &ChatSessions::OnSubagentReaderFailed);
    connect(&Watcher_, &QFileSystemWatcher::fileChanged, this,
            &ChatSessions::OnFileEvent);
    connect(&Watcher_, &QFileSystemWatcher::directoryChanged, this,
            &ChatSessions::OnFileEvent);
}

ChatSessions::~ChatSessions() = default;

bool ChatSessions::Ready() const {
    return !Runtime_.AdapterProgram().isEmpty();
}

bool ChatSessions::IsOpen(const QString& id) const {
    return FindOpen(id) != nullptr;
}

ChatSessions::Chat* ChatSessions::FindOpen(const QString& id) const {
    const auto it = Chats_.find(id);
    return it != Chats_.end() && it->second->Opens > 0 ? it->second.get()
                                                       : nullptr;
}

ChatSessions::Chat* ChatSessions::FindLoaded(const QString& id) const {
    const auto it = Chats_.find(id);
    return it != Chats_.end() ? it->second.get() : nullptr;
}

QString ChatSessions::ConfigDirectory() const {
    const QString configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    return configured.isEmpty() ? QDir::homePath() + QStringLiteral("/.claude")
                                : configured;
}

QString ChatSessions::ClaudePath() const {
    return QStandardPaths::findExecutable(Options_.ClaudeProgram);
}

qint64 ChatSessions::Now() const {
    return Options_.Clock ? Options_.Clock()
                          : QDateTime::currentSecsSinceEpoch();
}

AcpReader::Options ChatSessions::QuotaReaderOptions(
    const ChatOptions& options) {
    AcpReader::Options reader = options.Reader;
    reader.LogName = "claude-acp quota";
    // Low volume, and it holds the adapter's reason for an empty answer.
    reader.StderrAsInfo = true;
    return reader;
}

std::optional<AcpStart> ChatSessions::Start() const { return AdapterStart({}); }

std::optional<AcpStart> ChatSessions::QuotaStart() const {
    const QString claude = ClaudePath();
    if (claude.isEmpty()) {
        return std::nullopt;
    }
    return AdapterStart(claude);
}

std::optional<AcpStart> ChatSessions::AdapterStart(
    const QString& claude) const {
    const QString program = Runtime_.AdapterProgram();
    if (program.isEmpty()) {
        return std::nullopt;
    }
    // The reader gets what design.md §7 lists and nothing is inherited. The
    // path of `claude` leads nowhere, so that the adapter does not run one.
    // The adapter of the limits runs the person's `claude` for its service
    // session, the way `claude agents` runs it: with the whole environment of
    // the backend (USER, LANG, TMPDIR, proxies, certificates and ANTHROPIC_*
    // that its login may need).
    QProcessEnvironment environment;
    if (claude.isEmpty()) {
        environment.insert(Key("HOME"), QDir::homePath());
        environment.insert(Key("PATH"), Key("/usr/bin:/bin"));
        if (const QString config = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
            !config.isEmpty()) {
            environment.insert(Key("CLAUDE_CONFIG_DIR"), config);
        }
    } else {
        environment = QProcessEnvironment::systemEnvironment();
    }
    environment.insert(Key("CLAUDE_AGENT_ACP_PROTOCOL"), Key("v1"));
    environment.insert(Key("CLAUDE_CODE_EXECUTABLE"),
                       claude.isEmpty()
                           ? Runtime_.AdapterDirectory() +
                                 QStringLiteral("/claude-not-installed")
                           : claude);
    return AcpStart{.Program = program,
                    .Version = Runtime_.AdapterVersion(),
                    .Environment = environment};
}

// The answers of the reads that are going are dropped, the open waits are
// answered with what the chats have.
void ChatSessions::AbandonReads() {
    for (auto& [id, chat] : Chats_) {
        chat->Reading = false;
        chat->Timer.stop();
        ++chat->Generation;
        AnswerWaiters(*chat);
    }
}

void ChatSessions::OnRuntime(const QJsonObject& runtime) {
    if (runtime.value(Key("state")).toString() != Key("ready")) {
        Reader_.Stop();
        SubagentReader_.Stop();
        AbandonReads();
        return;
    }
    for (auto& [id, chat] : Chats_) {
        ScheduleRead(*chat, true);
    }
}

QJsonObject ChatSessions::StatusOf(const Chat& chat) const {
    // The person has just answered on the card: the listing that is older
    // than the answer still shows the dialog.
    const bool answered = chat.AnsweredRun != 0 && chat.Dialogs.empty();
    const QString state = !chat.Present ? Key("removed")
                          : answered    ? Key("working")
                          : Waits(chat.State, chat.WaitingFor, chat.Status)
                              ? Key("blocked")
                              : chat.State;
    QJsonObject status{{Key("state"), state}};
    if (chat.Present && !answered && DialogOpen(chat.WaitingFor, chat.Status)) {
        status.insert(Key("detail"), chat.WaitingFor.isEmpty()
                                         ? Key("dialog open")
                                         : chat.WaitingFor);
    }
    if (!chat.Problem.isEmpty()) {
        status.insert(Key("problem"), chat.Problem);
    }
    if (chat.Present && !chat.Dialogs.empty()) {
        QJsonObject card = chat.Dialogs.front().Card;
        card.insert(Key("id"), chat.Dialogs.front().Id);
        status.insert(Key("dialog"), card);
    }
    // From the transcript, as the last read left it.
    if (!chat.Queued.Waiting().isEmpty()) {
        QJsonArray queued;
        for (const QString& text : chat.Queued.Waiting()) {
            queued.append(QJsonObject{{Key("text"), text}});
        }
        status.insert(Key("queued"), queued);
    }
    if (!chat.Queued.Model().isEmpty()) {
        status.insert(Key("model"), chat.Queued.Model());
        status.insert(Key("modelName"), DisplayName(chat.Queued.Model()));
    }
    if (!chat.Queued.Mode().isEmpty()) {
        status.insert(Key("mode"), chat.Queued.Mode());
    }
    if (!chat.Queued.Effort().isEmpty()) {
        status.insert(Key("effort"), chat.Queued.Effort());
    }
    if (!chat.Queued.SwitchedModel().isEmpty()) {
        status.insert(Key("modelName"), chat.Queued.SwitchedModel());
    }
    // What the chat offers to switch to: the aliases of `/model`, and the
    // levels the model of now takes. A subagent takes no command.
    if (!chat.Subagent) {
        status.insert(Key("models"),
                      QJsonArray{Key("fable"), Key("opus"), Key("sonnet"),
                                 Key("haiku"), Key("default")});
        if (const QStringList levels =
                EffortLevels(status.value(Key("modelName")).toString());
            !levels.isEmpty()) {
            status.insert(Key("efforts"), QJsonArray::fromStringList(levels));
        }
    }
    // What the context is made of, and how a read of it goes; a window offers
    // the read where `categories` is there.
    const bool reading = chat.Change && chat.Change->Kind == EChange::Context;
    QJsonObject categories{
        {Key("state"), reading ? chat.Change->State : Key("idle")}};
    if (const ContextReply& last = chat.Queued.Categories();
        !last.Rows.empty()) {
        QJsonArray rows;
        for (const ContextCategory& row : last.Rows) {
            rows.append(QJsonObject{{Key("name"), row.Name},
                                    {Key("tokens"), row.Tokens}});
        }
        categories.insert(Key("rows"), rows);
        categories.insert(Key("at"), last.At);
        // Tells a new answer from the last one, also with the same numbers.
        categories.insert(Key("count"), last.Count);
    }
    if (!chat.Subagent) {
        status.insert(Key("categories"), categories);
    }
    if (chat.Change && !reading) {
        QJsonObject change{
            {Key("kind"), chat.Change->Kind == EChange::Effort ? Key("effort")
                                                               : Key("model")},
            {Key("to"), chat.Change->To},
            {Key("state"), chat.Change->State}};
        if (!chat.Change->Text.isEmpty()) {
            change.insert(Key("text"), chat.Change->Text);
        }
        status.insert(Key("switching"), change);
    }
    // After a compaction the usage of the last answer is of a context that is
    // gone.
    if (const auto& usage = chat.Queued.Usage();
        usage && !chat.Queued.Compacted()) {
        const ContextUsage context =
            ContextOf(*usage, chat.Queued.Model(), chat.Queued.WideWindow(),
                      HookWindowOf(chat));
        status.insert(
            Key("context"),
            QJsonObject{{Key("tokens"), context.Tokens},
                        {Key("cacheRead"), usage->CacheRead},
                        {Key("window"), context.Window},
                        {Key("compactWindow"), context.CompactWindow},
                        {Key("usedPercentage"), context.UsedPercentage}});
    }
    if (const RateLimits limits = Quota_.Limits().Live(Now());
        !limits.Empty()) {
        QJsonObject windows;
        for (const auto& [key, window] :
             {std::pair{Key("fiveHour"), limits.FiveHour},
              std::pair{Key("sevenDay"), limits.SevenDay}}) {
            if (window) {
                windows.insert(
                    key,
                    QJsonObject{{Key("usedPercentage"), window->UsedPercentage},
                                {Key("resetsAt"), window->ResetsAt}});
            }
        }
        status.insert(Key("limits"), windows);
    }
    if (chat.Line) {
        if (const QJsonObject line = chat.Line->Output(); !line.isEmpty()) {
            status.insert(Key("statusLine"), line);
        }
    }
    // A session that is over runs nothing, though a call in its transcript
    // may have no end.
    // shortcut: that a live session with a background task is neither `done`
    // nor `failed` in the listing is not verified.
    if (state != QStringLiteral("done") && state != QStringLiteral("failed") &&
        state != QStringLiteral("removed")) {
        if (const QJsonArray work =
                chat.Queued.Work().ToJson(QDateTime::currentMSecsSinceEpoch());
            !work.isEmpty()) {
            status.insert(Key("work"), work);
        }
    }
    return status;
}

QJsonObject ChatSessions::OpenResult(const Chat& chat) const {
    const Page page =
        TakePage(chat.List->Items(), std::numeric_limits<std::int64_t>::max(),
                 MAX_PAGE_ITEMS);
    return {{Key("rev"), static_cast<qint64>(chat.Rev)},
            {Key("items"), page.Items},
            {Key("more"), page.More},
            {Key("status"), StatusOf(chat)},
            {Key("runtime"), Runtime_.Runtime()}};
}

void ChatSessions::PublishEvent(Chat& chat, const QString& kind,
                                QJsonObject payload) {
    // A warm chat has no client: its changes are in the list, and the open
    // that wakes it answers with them.
    if (chat.Opens == 0 || chat.CatchUp > 0) {
        return;
    }
    payload.insert(Key("rev"), static_cast<qint64>(++chat.Rev));
    Host_.Publish(QStringLiteral("claude.chat.%1.%2").arg(chat.Id, kind),
                  payload);
}

QJsonObject ChatSessions::LoadedSet() const {
    QJsonArray sessions;
    for (const auto& [id, chat] : Chats_) {
        // An open of a session that left the listing is refused, warm or not.
        if (chat->Loaded && Find(Listing_, id) != nullptr) {
            sessions.append(id);
        }
    }
    return {{Key("sessions"), sessions}};
}

void ChatSessions::PublishLoaded() {
    QJsonObject loaded = LoadedSet();
    if (loaded != LoadedSaid_) {
        LoadedSaid_ = std::move(loaded);
        Host_.Publish(QStringLiteral("claude.chat.loaded"), LoadedSaid_);
    }
}

void ChatSessions::PublishStatus(Chat& chat) {
    const QJsonObject status = StatusOf(chat);
    if (chat.LastStatus.isEmpty()) {
        // The first one is what the open answers with.
        chat.LastStatus = status;
        return;
    }
    if (status == chat.LastStatus) {
        return;
    }
    chat.LastStatus = status;
    PublishEvent(chat, Key("status"), status);
}

std::optional<qint64> ChatSessions::HookWindowOf(const Chat& chat) {
    return chat.HookModel == chat.Queued.Model() ? chat.HookWindow
                                                 : std::nullopt;
}

void ChatSessions::FeedStatusLine(Chat& chat) {
    if (!chat.Line) {
        return;
    }
    StatusLineSession session;
    session.SessionId = chat.TranscriptId;
    // A session with no name of its own is listed under its id.
    session.SessionName = chat.Title == chat.Id ? QString() : chat.Title;
    session.TranscriptPath = chat.Path;
    session.Cwd = chat.Cwd;
    session.ModelId = chat.Queued.Model();
    session.Mode = chat.Queued.Mode();
    session.Usage = chat.Queued.Usage();
    session.WideWindow = chat.Queued.WideWindow();
    session.HookWindow = HookWindowOf(chat);
    session.Turns = chat.Queued.Turns();
    session.Compactions = chat.Queued.Compactions();
    session.Columns = chat.Columns;
    session.Limits = Quota_.Limits().Live(Now());
    chat.Line->SetSession(session);
}

jsonrpc::Result ChatSessions::Commands(const QJsonObject& args) {
    const QString id = args.value(Key("session")).toString();
    Chat* open = FindOpen(id);
    if (open == nullptr) {
        return InvalidParams(
            QStringLiteral("the chat of the session is not open"));
    }
    Chat& chat = *open;
    // No listing in the transcript before the first turn: the one that another
    // session of the same folder had is the best guess.
    static const std::vector<SlashCommand> NONE;
    const auto cached = SkillsByCwd_.find(chat.Cwd);
    const std::vector<SlashCommand>& skills =
        !chat.Queued.Skills().empty()  ? chat.Queued.Skills()
        : cached != SkillsByCwd_.end() ? cached->second
                                       : NONE;
    QJsonArray commands;
    for (const SlashCommand& command :
         MergeCommands({&skills, &Quota_.Commands(), &HiddenBuiltIns()})) {
        commands.append(ToJson(command));
    }
    return QJsonObject{{Key("commands"), commands}};
}

jsonrpc::Result ChatSessions::SetColumns(const QString& id,
                                         const QJsonValue& columns) {
    Chat* open = FindOpen(id);
    if (open == nullptr) {
        return InvalidParams(
            QStringLiteral("the chat of the session is not open"));
    }
    const auto width = jsonrpc::ToInteger(columns);
    if (!width || *width < 0 || *width > 1000) {
        return InvalidParams(
            QStringLiteral("columns is an integer from 0 to 1000"));
    }
    Chat& chat = *open;
    // The window shows no status line (its setting is off, the default): the
    // command of the person is not run.
    if (*width == 0) {
        chat.Line.reset();
        PublishStatus(chat);
        return QJsonValue();
    }
    chat.Columns = static_cast<int>(*width);
    if (!chat.Line) {
        MakeStatusLine(chat);
    }
    if (chat.Loaded) {
        FeedStatusLine(chat);
    }
    return QJsonValue();
}

void ChatSessions::PublishReset(Chat& chat) {
    const Page page =
        TakePage(chat.List->Items(), std::numeric_limits<std::int64_t>::max(),
                 MAX_PAGE_ITEMS);
    PublishEvent(chat, Key("reset"),
                 {{Key("items"), page.Items}, {Key("more"), page.More}});
}

void ChatSessions::PublishItems(Chat& chat,
                                const std::vector<QJsonObject>& items) {
    QJsonArray batch;
    std::size_t bytes = 0;
    const auto flush = [&] {
        if (!batch.isEmpty()) {
            PublishEvent(chat, Key("items"), {{Key("items"), batch}});
            batch = {};
            bytes = 0;
        }
    };
    for (const QJsonObject& item : items) {
        const std::size_t size = JsonSize(item);
        if (!batch.isEmpty() && bytes + size > MAX_PAGE_BYTES) {
            flush();
        }
        batch.append(item);
        bytes += size;
    }
    flush();
}

void ChatSessions::SetProblem(Chat& chat, const QString& problem) {
    if (chat.Problem == problem) {
        return;
    }
    chat.Problem = problem;
    PublishStatus(chat);
}

void ChatSessions::AnswerWaiters(Chat& chat) {
    chat.CatchUp = 0;
    std::vector<Reply> waiters = std::exchange(chat.Waiters, {});
    for (Reply& reply : waiters) {
        reply(OpenResult(chat));
    }
}

// The transcript of the session: where the listing says it is, else in any
// directory of projects/.
void ChatSessions::FindTranscript(Chat& chat) {
    if (!chat.Path.isEmpty() && QFile::exists(chat.Path)) {
        return;
    }
    chat.Queued = {};
    if (chat.Subagent) {
        const Session* session = Find(Listing_, chat.Subagent->Session);
        chat.Path = session == nullptr
                        ? QString()
                        : FindSubagentTranscript(
                              FindTranscriptFile(session->WorkingDirectory,
                                                 session->TranscriptId, true),
                              chat.Subagent->Call);
        return;
    }
    chat.Path = FindTranscriptFile(chat.Cwd, chat.TranscriptId, true);
}

std::optional<ChatSessions::SubagentRef> ChatSessions::SubagentOf(
    const QString& id) {
    const qsizetype at = id.indexOf(QStringLiteral("--"));
    if (at <= 0 || at + 2 == id.size()) {
        return std::nullopt;
    }
    return SubagentRef{.Session = id.first(at), .Call = id.sliced(at + 2)};
}

AcpReader& ChatSessions::ReaderOf(const Chat& chat) {
    return chat.Subagent ? SubagentReader_ : Reader_;
}

bool ChatSessions::MirrorSubagent(Chat& chat) {
    if (chat.Path.isEmpty()) {
        return true;
    }
    QFile mirror(chat.Mirror);
    constexpr auto mode = QIODevice::WriteOnly | QIODevice::Append;
    if (!QDir().mkpath(QFileInfo(chat.Mirror).absolutePath()) ||
        !mirror.open(mode)) {
        return false;
    }
    ReadNewLines(
        chat.Path, chat.MirrorTail,
        [&] {
            // Another file: the mirror is a new one too. A failure is in
            // error(), below.
            mirror.remove();
            static_cast<void>(mirror.open(mode));
        },
        [&](QByteArrayView line) {
            QByteArray copy = line.toByteArray();
            // A quote inside a text is escaped, so this is only the field.
            copy.replace("\"isSidechain\":true", "\"isSidechain\":false");
            mirror.write(copy + '\n');
        });
    if (mirror.flush() && mirror.error() == QFileDevice::NoError) {
        return true;
    }
    mirror.remove();
    chat.MirrorTail = {};
    return false;
}

void ChatSessions::OnSubagentReaderFailed(const QString& problem) {
    for (auto& [id, chat] : Chats_) {
        if (chat->Subagent) {
            chat->Reading = false;
            chat->Timer.stop();
            ++chat->Generation;
            SetProblem(*chat, problem);
            AnswerWaiters(*chat);
        }
    }
}

// The session is only looked at for whether it lives; the rest is told by the
// files of the subagent.
void ChatSessions::ApplySubagentListing(Chat& chat, const Session* found) {
    chat.Present = found != nullptr;
    if (found != nullptr) {
        chat.Cwd = found->WorkingDirectory;
        FindTranscript(chat);
        const bool over =
            found->State == Key("done") || found->State == Key("failed");
        chat.State =
            over || (!chat.Path.isEmpty() && SubagentFinished(chat.Path))
                ? Key("done")
                : Key("working");
        ReplacedFile(chat);
        if (chat.NoFile || (!chat.Loaded && !chat.Reading)) {
            ScheduleRead(chat, !chat.Loaded);
        }
    }
    PublishStatus(chat);
}

// True if the file is another one than at the last look and the chat was
// blocked by a line over the limit in the old one: it is read again.
bool ChatSessions::ReplacedFile(Chat& chat) {
    if (chat.Path.isEmpty()) {
        return false;
    }
    const unsigned long long inode = InodeOf(chat.Path);
    if (inode == chat.Inode) {
        return false;
    }
    chat.Inode = inode;
    return std::exchange(chat.TooLarge, false);
}

// Where a chat without a file is watched: the nearest directory of its
// project that is there, empty if none of three levels is.
QString ChatSessions::NearestDirectory(const Chat& chat) const {
    QString directory = ConfigDirectory() + QStringLiteral("/projects/") +
                        MungedDirectory(chat.Cwd);
    for (int up = 0; up < 3; ++up) {
        if (QDir(directory).exists()) {
            return directory;
        }
        directory = QFileInfo(directory).absolutePath();
    }
    return {};
}

// The file and its directory of every open chat; a chat whose file is not
// there yet has the nearest directory that is.
void ChatSessions::SyncWatcher() {
    QSet<QString> wanted;
    for (const auto& [id, chat] : Chats_) {
        if (chat->Opens == 0) {
            continue;
        }
        if (!chat->Path.isEmpty()) {
            wanted.insert(chat->Path);
            wanted.insert(QFileInfo(chat->Path).absolutePath());
            continue;
        }
        if (const QString directory = NearestDirectory(*chat);
            !directory.isEmpty()) {
            wanted.insert(directory);
        }
    }
    QStringList have = Watcher_.files();
    have += Watcher_.directories();
    QStringList stale;
    for (const QString& path : have) {
        if (!wanted.contains(path)) {
            stale.append(path);
        }
    }
    if (!stale.isEmpty()) {
        Watcher_.removePaths(stale);
    }
    QStringList missing;
    for (const QString& path : wanted) {
        if (!have.contains(path)) {
            missing.append(path);
        }
    }
    if (!missing.isEmpty()) {
        Watcher_.addPaths(missing);
    }
}

void ChatSessions::OnFileEvent(const QString& path) {
    for (auto& [id, chat] : Chats_) {
        if (chat->Opens == 0) {
            continue;
        }
        // Only the file of a chat, its directory, or, with no file, the
        // directory it is watched by.
        const bool mine =
            chat->Path.isEmpty()
                ? path == NearestDirectory(*chat)
                : path == chat->Path ||
                      path == QFileInfo(chat->Path).absolutePath();
        if (!mine) {
            continue;
        }
        FindTranscript(*chat);
        ReplacedFile(*chat);
        ScheduleRead(*chat, false);
        if (Waits(chat->State, chat->WaitingFor, chat->Status)) {
            // The person answered in the terminal, or the agent went on.
            Host_.PollSoon();
        }
    }
    // A file that was replaced is no longer watched by its name.
    SyncWatcher();
}

void ChatSessions::ScheduleRead(Chat& chat, bool immediately) {
    if (!Ready() || chat.Opens == 0 || chat.TooLarge ||
        !IsTranscriptId(chat.TranscriptId)) {
        return;
    }
    if (chat.Reading) {
        chat.Dirty = true;
        return;
    }
    if (chat.Timer.isActive()) {
        return;
    }
    // Not sooner than the longer of 100 ms and the last read after its end.
    qint64 wait = 0;
    if (chat.LastEnd.isValid()) {
        const qint64 pause =
            std::max<qint64>(MIN_READ_PAUSE.count(), chat.LastMilliseconds);
        wait = std::max<qint64>(0, pause - chat.LastEnd.elapsed());
    }
    if (!immediately) {
        wait = std::max<qint64>(wait, MIN_READ_PAUSE.count());
    }
    // An open waits for this read: no pause.
    if (chat.CatchUp > 0) {
        wait = 0;
    }
    chat.Timer.start(std::chrono::milliseconds(wait));
}

void ChatSessions::StartRead(Chat& chat) {
    if (!Ready() || chat.Reading || chat.Opens == 0) {
        return;
    }
    if (chat.Subagent && !MirrorSubagent(chat)) {
        SetProblem(chat, QStringLiteral("cannot write %1").arg(chat.Mirror));
        AnswerWaiters(chat);
        return;
    }
    chat.Reading = true;
    chat.Dirty = false;
    chat.ReadStarted.start();
    chat.ReadSize = chat.Path.isEmpty() ? 0 : QFileInfo(chat.Path).size();
    const QString id = chat.Id;
    const quint64 generation = chat.Generation;
    ReaderOf(chat).Read(
        chat.TranscriptId,
        [this, id, generation]() -> std::vector<QueuedPrompt> {
            const auto it = Chats_.find(id);
            if (it == Chats_.end() || it->second->Generation != generation) {
                return {};
            }
            return it->second->Queued.Scan(it->second->ScanPath());
        },
        [this, id, generation](AcpRead read) {
            const auto it = Chats_.find(id);
            if (it == Chats_.end() || it->second->Generation != generation) {
                return;
            }
            OnRead(*it->second, std::move(read));
        });
}

void ChatSessions::OnRead(Chat& chat, AcpRead read) {
    chat.Reading = false;
    chat.LastMilliseconds = chat.ReadStarted.elapsed();
    chat.LastEnd.start();
    switch (read.Kind) {
        case AcpRead::EKind::Updates:
            chat.NoFile = false;
            ApplyRead(chat, read);
            chat.ListSize = chat.ReadSize;
            SetProblem(chat, {});
            PublishStatus(chat);
            break;
        case AcpRead::EKind::NoFile: {
            // A chat with nothing in it, for now.
            chat.NoFile = true;
            AcpRead empty;
            ApplyRead(chat, empty);
            chat.ListSize = 0;
            // A subagent that has just started has no file for a moment.
            SetProblem(chat, chat.Subagent && chat.State == Key("done")
                                 ? QStringLiteral("no transcript is found")
                                 : QString());
            PublishStatus(chat);
            break;
        }
        case AcpRead::EKind::TooLarge:
            chat.TooLarge = true;
            chat.Inode = InodeOf(chat.Path);
            SetProblem(chat, read.Problem);
            break;
        case AcpRead::EKind::Problem:
        case AcpRead::EKind::Timeout:
            SetProblem(chat, read.Problem);
            break;
        case AcpRead::EKind::Retry:
            break;
    }
    // The read that was going at the open may have started before the growth.
    // A read over the line limit has no next one.
    if (chat.CatchUp > 1 && !chat.TooLarge) {
        --chat.CatchUp;
    } else {
        AnswerWaiters(chat);
    }
    if (chat.Dirty) {
        ScheduleRead(chat, false);
    }
}

void ChatSessions::ApplyRead(Chat& chat, AcpRead& read) {
    // A line for each warning once for the life of the backend, though every
    // read from the start builds a new list.
    const auto log = [this](ChatList& list) {
        for (const QString& warning : list.TakeWarnings()) {
            if (Warned_.insert(warning).second) {
                qWarning("claude-adapter: chat: %s", qUtf8Printable(warning));
            }
        }
    };
    // The kinds of the transcript that the scan does not know: its own set
    // makes it once per chat, Warned_ once for the life of the backend.
    const auto logKinds = [this, &chat] {
        for (const QString& warning : chat.Queued.TakeWarnings()) {
            if (!Warned_.insert(warning).second) {
                continue;
            }
            qWarning("claude-adapter: chat: %s", qUtf8Printable(warning));
        }
    };
    // What the scan sees is no less than what the adapter read: it ran before.
    // shortcut: an answer written between the scan when the read from the start
    // was sent and the adapter's own read puts its prompt at the end, until the
    // next read from the start.
    const std::vector<QueuedPrompt>& queued = chat.Queued.Scan(chat.ScanPath());
    logKinds();
    chat.Queued.Work().RefreshSteps(chat.ScanPath());
    // The cwd is never sent out; a session of the folder that has not had its
    // first turn takes this listing.
    if (!chat.Subagent && !chat.Cwd.isEmpty() &&
        !chat.Queued.Skills().empty()) {
        SkillsByCwd_[chat.Cwd] = chat.Queued.Skills();
    }
    EndSwitch(chat);
    FeedStatusLine(chat);
    // The pictures of a send are files of the directory of the chat; an image
    // that came with no path of its own is looked for there by its bytes.
    const QString pictures =
        Options_.ImagesDir.isEmpty()
            ? QString()
            : Options_.ImagesDir + QLatin1Char('/') + chat.Id;
    if (!read.FromStart) {
        chat.List->SetQueued(queued);
        for (const QJsonObject& update : read.Updates) {
            chat.List->Apply(update);
        }
        chat.List->FlushQueued();
        chat.List->ResolvePictures(pictures);
        chat.List->Reapply();
        log(*chat.List);
        PublishItems(chat, chat.List->TakeChanged());
        return;
    }
    // No list: the file is not there yet, an empty chat.
    std::unique_ptr<ChatList> next =
        read.List ? std::move(read.List) : std::make_unique<ChatList>();
    next->SetQueued(queued);
    next->FlushQueued();
    next->ResolvePictures(pictures);
    next->SetWaiting(Waits(chat.State, chat.WaitingFor, chat.Status));
    next->TakeChanged();
    log(*next);
    const ItemsDiff diff = DiffItems(chat.List->Items(), next->Items());
    chat.List = std::move(next);
    const bool first = !std::exchange(chat.Loaded, true);
    const bool forced = std::exchange(chat.ForceReset, false);
    if (first) {
        PublishLoaded();
        // An open that waits is answered with the list itself; one that has
        // got its empty answer already needs the event.
        if (static_cast<int>(chat.Waiters.size()) < chat.Opens) {
            PublishReset(chat);
        }
    } else if (forced || diff.Reset) {
        PublishReset(chat);
    } else {
        PublishItems(chat, diff.Items);
    }
}

void ChatSessions::ApplyListing(Chat& chat, const Session* found,
                                unsigned long long run) {
    if (chat.Subagent) {
        ApplySubagentListing(chat, found);
        return;
    }
    if (found == nullptr) {
        chat.Present = false;
        EndDialog(chat);
        chat.DropSwitch();
        PublishStatus(chat);
        return;
    }
    chat.Present = true;
    const bool changed = !chat.TranscriptId.isEmpty() &&
                         chat.TranscriptId != found->TranscriptId;
    chat.Cwd = found->WorkingDirectory;
    chat.Title = found->Title;
    chat.State = found->State;
    chat.WaitingFor = found->WaitingFor;
    chat.Status = found->Status;
    if (run > chat.AnsweredRun) {
        chat.AnsweredRun = 0;
    }
    if (!chat.Dialogs.empty()) {
        // Answered in the terminal, or not shown by a listing that began after
        // the request: the hook waits for nothing now. The next request of the
        // session, if any, is checked the same way and then on the card.
        const auto settles = WithdrawEnded(
            chat.Dialogs, DialogOpen(chat.WaitingFor, chat.Status), run,
            chat.TranscriptId);
        if (!settles.empty() && !chat.Dialogs.empty()) {
            qInfo("claude-adapter: chat dialog of %s shown in the open chat",
                  qUtf8Printable(chat.TranscriptId));
        }
        for (const Reply& settle : settles) {
            settle(QJsonValue());
        }
    }
    if (changed) {
        // Another file: the cursor, the answer that is on its way and the
        // path are the old one's.
        Reader_.Forget(chat.TranscriptId);
        ++chat.Generation;
        chat.Reading = false;
        chat.Dirty = false;
        chat.CatchUp = std::min(chat.CatchUp, 1);
        chat.Timer.stop();
        chat.Path.clear();
        chat.Queued = {};
        chat.DropSwitch();
        chat.ListSize = 0;
        chat.HookWindow.reset();
        chat.HookModel.clear();
        chat.Inode = 0;
        chat.TooLarge = false;
        chat.NoFile = false;
        chat.ForceReset = chat.Loaded;
        chat.Problem.clear();
    }
    chat.TranscriptId = found->TranscriptId;
    if (chat.Loaded) {
        FeedStatusLine(chat);
    }
    if (chat.Loaded && !changed) {
        // The change of what the session waits for: the one `tool`, and no
        // read.
        chat.List->SetWaiting(Waits(chat.State, chat.WaitingFor, chat.Status));
        PublishItems(chat, chat.List->TakeChanged());
    }
    FollowSwitch(chat, run);
    // The steps of the subagents move in their own files, which no read of
    // this one sees; the listing is what comes every few seconds. Not while a
    // read is pending: its scan runs later on this thread and ApplyRead
    // refreshes them.
    if (!chat.Reading && !chat.Path.isEmpty()) {
        chat.Queued.Work().RefreshSteps(chat.Path);
    }
    PublishStatus(chat);
    if (!IsTranscriptId(chat.TranscriptId)) {
        // Nothing to read, so nothing to wait for.
        AnswerWaiters(chat);
    }
    FindTranscript(chat);
    const bool replaced = ReplacedFile(chat);
    if (changed || replaced || chat.NoFile || (!chat.Loaded && !chat.Reading)) {
        ScheduleRead(chat, changed || !chat.Loaded);
    }
}

void ChatSessions::OnListing(const std::vector<Session>& sessions,
                             unsigned long long run) {
    // Runs end in any order: one that started before the applied one is older
    // news.
    if (run < Applied_) {
        return;
    }
    Applied_ = run;
    Listing_ = sessions;
    Listed_ = true;
    // Warm chats of another transcript than the listing has now.
    std::vector<QString> replaced;
    for (auto& [id, chat] : Chats_) {
        // A warm chat is brought up to date by the open that wakes it, but
        // the list of another transcript is not kept: that open would answer
        // with it.
        if (chat->Opens == 0) {
            const Session* found = Find(Listing_, id);
            if (found != nullptr && found->TranscriptId != chat->TranscriptId) {
                replaced.push_back(id);
            } else if (chat->Change && found == nullptr) {
                chat->DropSwitch();
            } else if (chat->Change) {
                // A switch goes on to its end: nothing else looks at the
                // state of a warm chat.
                chat->State = found->State;
                chat->WaitingFor = found->WaitingFor;
                chat->Status = found->Status;
                FollowSwitch(*chat, run);
            }
        } else {
            ApplyListing(*chat, Find(Listing_, chat->SessionId()), run);
            // A request that came while the session was away.
            if (chat->Present && Held_.contains(chat->TranscriptId)) {
                AdoptHeld(*chat);
                PublishStatus(*chat);
            }
        }
    }
    for (const QString& id : replaced) {
        DropWarm(id);
    }
    ApplyListingToHeld(run);
    PublishLoaded();
    SyncWatcher();
    RemoveGoneImages();
}

void ChatSessions::ApplyListingToHeld(unsigned long long run) {
    std::vector<Reply> settles;
    std::vector<QString> emptied;
    for (auto& [transcript, held] : Held_) {
        const Session* found = FindByTranscript(Listing_, transcript);
        if (found == nullptr) {
            // The session is gone: every request of it ends.
            if (held->Known || run > held->Dialogs.front().Run) {
                for (Chat::PendingDialog& dialog : held->Dialogs) {
                    qInfo(
                        "claude-adapter: chat dialog of %s withdrawn: the "
                        "session is gone",
                        qUtf8Printable(transcript));
                    settles.push_back(std::move(dialog.Settle));
                }
                emptied.push_back(transcript);
            }
            continue;
        }
        held->Known = true;
        for (Reply& settle : WithdrawEnded(
                 held->Dialogs, DialogOpen(found->WaitingFor, found->Status),
                 run, transcript)) {
            settles.push_back(std::move(settle));
        }
        if (held->Dialogs.empty()) {
            emptied.push_back(transcript);
        }
    }
    for (const QString& transcript : emptied) {
        Held_.erase(transcript);
    }
    for (const Reply& settle : settles) {
        settle(QJsonValue());
    }
}

void ChatSessions::EndHeld(const QString& transcript) {
    const auto it = Held_.find(transcript);
    if (it == Held_.end()) {
        return;
    }
    const std::deque<Chat::PendingDialog> dialogs =
        std::move(it->second->Dialogs);
    Held_.erase(it);
    for (const Chat::PendingDialog& dialog : dialogs) {
        qInfo(
            "claude-adapter: chat dialog of %s withdrawn: replaced by the "
            "requests of the chat that closed",
            qUtf8Printable(transcript));
        dialog.Settle(QJsonValue());
    }
}

void ChatSessions::AdoptHeld(Chat& chat) {
    const auto it = Held_.find(chat.TranscriptId);
    if (it == Held_.end() || !chat.Present) {
        return;
    }
    // What is on the card came first: the held ones queue behind it.
    for (Chat::PendingDialog& dialog : it->second->Dialogs) {
        if (chat.Dialogs.empty()) {
            qInfo("claude-adapter: chat dialog of %s shown in the open chat",
                  qUtf8Printable(chat.TranscriptId));
        } else {
            qInfo(
                "claude-adapter: chat dialog of %s queued in the open chat: "
                "%zu before it",
                qUtf8Printable(chat.TranscriptId), chat.Dialogs.size());
        }
        chat.Dialogs.push_back(std::move(dialog));
    }
    Held_.erase(it);
}

void ChatSessions::RemoveGoneImages() {
    if (Options_.ImagesDir.isEmpty()) {
        return;
    }
    // At the first listing too: the sessions that went while the backend was
    // not running. Only what a send makes goes, `<uuid>.<ext>` in the directory
    // of a session, and the directory if it is then empty: the directory may
    // be one of the person's (`--images-dir`, or a data directory that is not
    // ours), and nothing else in it is touched.
    static const QRegularExpression PICTURE(QStringLiteral(
        R"(\A[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}\.(png|jpg|gif|webp)\z)"));
    const QDir root(Options_.ImagesDir);
    for (const QString& name :
         root.entryList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::NoSymLinks)) {
        if (!IsTranscriptId(name) || Find(Listing_, name) != nullptr) {
            continue;
        }
        QDir directory(root.filePath(name));
        for (const QString& file :
             directory.entryList(QDir::Files | QDir::NoSymLinks)) {
            if (PICTURE.match(file).hasMatch()) {
                directory.remove(file);
            }
        }
        root.rmdir(name);
    }
}

void ChatSessions::Open(const QString& id, Reply reply) {
    const std::optional<SubagentRef> subagent = SubagentOf(id);
    const Session* found = Find(Listing_, subagent ? subagent->Session : id);
    if (!Listed_ || found == nullptr) {
        reply(InvalidParams(
            QStringLiteral("session %1 is not in the listing").arg(id)));
        return;
    }
    std::unique_ptr<Chat>& slot = Chats_[id];
    if (!slot) {
        slot = std::make_unique<Chat>();
        slot->Id = id;
        if (subagent) {
            slot->Subagent = subagent;
            // The adapter reads a session by a UUID only.
            slot->TranscriptId =
                QUuid::createUuidV5(QUuid(), id).toString(QUuid::WithoutBraces);
            slot->Mirror =
                Mirrors_.filePath(QStringLiteral("projects/subagents/%1.jsonl")
                                      .arg(slot->TranscriptId));
        }
        slot->Timer.setSingleShot(true);
        slot->Expire.setSingleShot(true);
        slot->ChangeLimit.setSingleShot(true);
        connect(&slot->ChangeLimit, &QTimer::timeout, this,
                [this, chat = slot.get()] {
                    // The answer may be in the file of a chat that nothing
                    // reads.
                    ReadSwitchReply(*chat);
                    if (chat->Change && chat->Change->State != Key("failed")) {
                        FailSwitch(*chat, QStringLiteral(
                                              "Claude Code has not answered; "
                                              "check the terminal"));
                    } else {
                        PublishStatus(*chat);
                    }
                });
        Chat* chat = slot.get();
        connect(&chat->Timer, &QTimer::timeout, this,
                [this, chat] { StartRead(*chat); });
        // Queued: the chat, with this timer, goes in DropWarm. An open and a
        // close between the two make a new warm chat, which is not this one.
        connect(&chat->Expire, &QTimer::timeout, this, [this, chat, id] {
            QMetaObject::invokeMethod(
                this,
                [this, id, epoch = chat->WarmEpoch] { DropWarm(id, epoch); },
                Qt::QueuedConnection);
        });
        ++slot->Opens;
        ApplyListing(*slot, found, Applied_);
        SyncWatcher();
    } else if (slot->Opens == 0) {
        // A warm chat: the list is there, the file is read from the cursor.
        // The listing is applied while the chat is still silent, so that the
        // answer has all of it and no event goes before the answer.
        Chat& warm = *slot;
        warm.Expire.stop();
        std::erase(Warm_, id);
        // Before the first status is made: what the answer says is the state
        // with no problem, and the catch-up read tells a problem that is still
        // there as a change.
        warm.TooLarge = false;
        warm.Problem.clear();
        warm.LastStatus = {};
        ApplyListing(warm, found, Applied_);
        // Events of a catch-up this big would be more than the answer: the
        // open waits for the read.
        if (Ready() && IsTranscriptId(warm.TranscriptId) && GrewTooMuch(warm)) {
            warm.CatchUp = warm.Reading ? 2 : 1;
        }
        ++warm.Opens;
        SyncWatcher();
        ScheduleRead(warm, true);
    } else {
        ++slot->Opens;
        if (slot->TooLarge) {
            // Opened again: the line limit is tried once more.
            slot->TooLarge = false;
            slot->Problem.clear();
            PublishStatus(*slot);
            ScheduleRead(*slot, true);
        }
    }
    Chat& chat = *slot;
    // The limits may have stopped after the last close.
    SyncQuota();
    AdoptHeld(chat);
    if (!Ready() || (chat.Loaded && chat.CatchUp == 0) ||
        !IsTranscriptId(chat.TranscriptId)) {
        reply(OpenResult(chat));
        return;
    }
    chat.Waiters.push_back(std::move(reply));
    ScheduleRead(chat, true);
}

void ChatSessions::MakeStatusLine(Chat& chat) {
    // The user's settings and the file of the trusted workspaces, where
    // Claude Code keeps them: in CLAUDE_CONFIG_DIR, else in the home.
    const QString configured = qEnvironmentVariable("CLAUDE_CONFIG_DIR");
    chat.Line = std::make_unique<StatusLine>(
        StatusLineFiles{.UserSettings = ConfigDirectory() +
                                        QStringLiteral("/settings.json"),
                        .ClaudeJson = (configured.isEmpty() ? QDir::homePath()
                                                            : configured) +
                                      QStringLiteral("/.claude.json"),
                        .ManagedSettings = Options_.ManagedSettings},
        Options_.StatusLineDebounce, Options_.StatusLineTimeout);
    Chat* self = &chat;
    connect(chat.Line.get(), &StatusLine::Changed, this,
            [this, self] { PublishStatus(*self); });
}

// The second adapter (the limits and the commands) runs while a chat is open
// and QuotaLinger after that: else no second adapter and no `claude` of its
// own.
void ChatSessions::SyncQuota() {
    const bool open = std::ranges::any_of(
        Chats_, [](const auto& entry) { return entry.second->Opens > 0; });
    if (!open) {
        // Not started again: the delay counts from the last close.
        if (!QuotaLinger_.isActive()) {
            QuotaLinger_.start(Options_.QuotaLinger);
        }
        return;
    }
    QuotaLinger_.stop();
    if (Reader_.Initialized()) {
        Quota_.Begin();
    }
}

bool ChatSessions::Close(const QString& id) {
    Chat* open = FindOpen(id);
    if (open == nullptr) {
        return false;
    }
    Chat& chat = *open;
    if (chat.Opens == 1) {
        // The last close: the card goes back to the held requests, where the
        // next open finds it; no card for a session that is gone.
        if (!chat.Dialogs.empty() && chat.Present &&
            IsTranscriptId(chat.TranscriptId)) {
            EndHeld(chat.TranscriptId);
            // The chat was closed from now: older listings say nothing.
            for (Chat::PendingDialog& dialog : chat.Dialogs) {
                dialog.Run = Started_;
            }
            Held_[chat.TranscriptId] =
                std::make_unique<Held>(Held{std::move(chat.Dialogs), true});
            for (size_t i = 0; i < Held_[chat.TranscriptId]->Dialogs.size();
                 ++i) {
                qInfo("claude-adapter: chat dialog of %s held: the chat closed",
                      qUtf8Printable(chat.TranscriptId));
            }
            chat.Dialogs.clear();
            PublishStatus(chat);
        }
        EndDialog(chat);
    }
    if (--chat.Opens > 0) {
        return true;
    }
    AnswerWaiters(chat);
    if (chat.Subagent) {
        // Never warm: it is small, and its adapter starts in a moment.
        SubagentReader_.Forget(chat.TranscriptId);
        QFile::remove(chat.Mirror);
        Chats_.erase(id);
        SyncWatcher();
        if (std::ranges::none_of(Chats_, [](const auto& entry) {
                return entry.second->Subagent.has_value();
            })) {
            SubagentReader_.Stop();
        }
        if (Chats_.empty()) {
            Reader_.Stop();
        }
        SyncQuota();
        return true;
    }
    // A chat with a switch is kept with no list too: its question waits for an
    // Enter.
    // shortcut: WarmFor and MaxWarmChats still drop it, and the question is
    // then the person's.
    if ((!chat.Loaded && !chat.Change) || Options_.MaxWarmChats == 0) {
        ++chat.Generation;
        Reader_.Forget(chat.TranscriptId);
        Chats_.erase(id);
        PublishLoaded();
        SyncWatcher();
        if (Chats_.empty()) {
            Reader_.Stop();
        }
        SyncQuota();
        return true;
    }
    MakeWarm(chat);
    return true;
}

// What belongs to an open chat ends: the dialog (before), the status line
// run, the read that is waiting, the file watch. What the chat needs to be
// current stays: the list, the cursor in the reader, the adapter. A read that
// is going lands and is applied with no event.
void ChatSessions::MakeWarm(Chat& chat) {
    chat.Timer.stop();
    chat.Dirty = false;
    chat.Line.reset();
    chat.LastStatus = {};
    ++chat.WarmEpoch;
    Warm_.push_back(chat.Id);
    chat.Expire.start(Options_.WarmFor);
    SyncWatcher();
    while (Warm_.size() > Options_.MaxWarmChats) {
        DropWarm(Warm_.front());
    }
    SyncQuota();
}

// shortcut: sizes, not what is in them: a rewrite that grows little is not
// counted. Enough for a bound.
bool ChatSessions::GrewTooMuch(Chat& chat) {
    FindTranscript(chat);
    return !chat.Path.isEmpty() &&
           QFileInfo(chat.Path).size() - chat.ListSize > MAX_WARM_GROWTH_BYTES;
}

void ChatSessions::DropWarm(QString id, std::optional<quint64> epoch) {
    const auto it = Chats_.find(id);
    if (it == Chats_.end() || it->second->Opens > 0 ||
        (epoch && *epoch != it->second->WarmEpoch)) {
        return;
    }
    std::erase(Warm_, id);
    Reader_.Forget(it->second->TranscriptId);
    Chats_.erase(it);
    PublishLoaded();
    if (Chats_.empty()) {
        Reader_.Stop();
    }
    SyncQuota();
}

void ChatSessions::EndDialog(Chat& chat) {
    if (chat.Dialogs.empty()) {
        return;
    }
    const std::deque<Chat::PendingDialog> dialogs = std::move(chat.Dialogs);
    chat.Dialogs.clear();
    for (const Chat::PendingDialog& dialog : dialogs) {
        qInfo(
            "claude-adapter: chat dialog of %s withdrawn: the session is gone",
            qUtf8Printable(chat.TranscriptId));
        dialog.Settle(QJsonValue());
    }
    PublishStatus(chat);
}

void ChatSessions::Dialog(const QJsonObject& request, Reply reply) {
    const std::optional<QJsonObject> card = CardOfRequest(request);
    if (!card) {
        qInfo("claude-adapter: chat dialog refused: no card for the request");
        reply(QJsonValue());
        return;
    }
    const QString transcript = request.value(Key("session_id")).toString();
    if (!IsTranscriptId(transcript)) {
        qInfo(
            "claude-adapter: chat dialog refused: the request has no "
            "transcript id");
        reply(QJsonValue());
        return;
    }
    const QString id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    for (auto& [sessionId, chat] : Chats_) {
        if (chat->TranscriptId != transcript || chat->Opens <= 0 ||
            !chat->Present) {
            continue;
        }
        // One after the other: a new request waits behind the one on the card.
        // Not seen open yet: the last listing may still show the answered
        // dialog, and the one that began after this request tells.
        const bool first = chat->Dialogs.empty();
        chat->Dialogs.push_back(Chat::PendingDialog{
            id, request, *card, std::move(reply), false, Started_});
        if (first) {
            qInfo("claude-adapter: chat dialog of %s shown in the open chat",
                  qUtf8Printable(transcript));
            PublishStatus(*chat);
        } else {
            qInfo(
                "claude-adapter: chat dialog of %s queued in the open chat: "
                "%zu before it",
                qUtf8Printable(transcript), chat->Dialogs.size() - 1);
        }
        Host_.PollSoon();
        return;
    }
    // No open chat: the dialog waits for the chat to open. The terminal shows
    // it meanwhile, and the listing ends the wait as it does for a chat.
    const Session* found = FindByTranscript(Listing_, transcript);
    Chat::PendingDialog dialog{id,    request, *card, std::move(reply),
                               false, Started_};
    const auto held = Held_.find(transcript);
    if (held != Held_.end()) {
        // Behind the one that is held already.
        held->second->Dialogs.push_back(std::move(dialog));
        qInfo("claude-adapter: chat dialog of %s held: queued, %zu before it",
              qUtf8Printable(transcript), held->second->Dialogs.size() - 1);
        Host_.PollSoon();
        return;
    }
    Held_[transcript] =
        std::make_unique<Held>(Held{{std::move(dialog)}, found != nullptr});
    qInfo("claude-adapter: chat dialog of %s held: %s",
          qUtf8Printable(transcript),
          found != nullptr ? "the chat is not open"
                           : "the session is not in the listing yet");
    Host_.PollSoon();
}

jsonrpc::Result ChatSessions::SetHookWindow(const QJsonObject& args) {
    const QJsonValue model = args.value(Key("model"));
    const QJsonValue size = args.value(Key("context_window_size"));
    const QJsonValue transcript = args.value(Key("session_id"));
    // The input is of a socket: bounded strings, an integer in a sane range.
    const auto window = jsonrpc::ToInteger(size);
    if (!transcript.isString() || transcript.toString().size() > 64 ||
        !model.isString() || model.toString().size() > 128 || !window ||
        *window < MIN_WINDOW || *window > MAX_WINDOW) {
        return InvalidParams(QStringLiteral(
            "claude.chat.window takes {session_id, model, "
            "context_window_size}: strings up to 64 and 128 characters, an "
            "integer from 1000 to 100000000"));
    }
    for (auto& [id, chat] : Chats_) {
        if (chat->TranscriptId == transcript.toString()) {
            chat->HookWindow = *window;
            chat->HookModel = chat->Queued.Model();
            if (chat->Loaded) {
                FeedStatusLine(*chat);
                PublishStatus(*chat);
            }
        }
    }
    return QJsonValue();
}

void ChatSessions::Answer(const QString& id, const QString& dialog,
                          const QJsonObject& answer, Reply reply) {
    Chat* open = FindOpen(id);
    if (open == nullptr || open->Dialogs.empty() ||
        open->Dialogs.front().Id != dialog) {
        reply(InvalidParams(QStringLiteral("the dialog is gone")));
        return;
    }
    Chat& chat = *open;
    const auto decision =
        DecisionOfAnswer(chat.Dialogs.front().Request, answer);
    if (!decision) {
        reply(InvalidParams(decision.error()));
        return;
    }
    const Reply settle = std::move(chat.Dialogs.front().Settle);
    chat.Dialogs.pop_front();
    if (!chat.Dialogs.empty()) {
        qInfo("claude-adapter: chat dialog of %s shown in the open chat",
              qUtf8Printable(chat.TranscriptId));
    }
    // The listing that comes next tells that the dialog is gone; until then
    // the status does not say that the session waits.
    chat.AnsweredRun = Started_;
    settle(*decision);
    PublishStatus(chat);
    Host_.PollSoon();
    reply(QJsonValue());
}

jsonrpc::Result ChatSessions::History(const QJsonObject& args) {
    const auto before = jsonrpc::ToInteger(args.value(Key("before")));
    if (!before) {
        return InvalidParams(
            QStringLiteral("claude.chat.history takes {session, before, "
                           "limit?}: before is an integer"));
    }
    int limit = MAX_PAGE_ITEMS;
    if (args.contains(Key("limit"))) {
        const auto given = jsonrpc::ToInteger(args.value(Key("limit")));
        if (!given || *given < 1 || *given > MAX_PAGE_ITEMS) {
            return InvalidParams(
                QStringLiteral("limit is an integer from 1 to 200"));
        }
        limit = static_cast<int>(*given);
    }
    const Chat* open = FindOpen(args.value(Key("session")).toString());
    if (open == nullptr) {
        return InvalidParams(
            QStringLiteral("the chat of the session is not open"));
    }
    const Page page = TakePage(open->List->Items(), *before, limit);
    return QJsonObject{{Key("rev"), static_cast<qint64>(open->Rev)},
                       {Key("items"), page.Items},
                       {Key("more"), page.More}};
}

void ChatSessions::Send(const QString& id, const QJsonValue& text,
                        const QJsonValue& images, Reply reply) {
    SendWith(id, text, images, {}, std::move(reply));
}

void ChatSessions::SendWith(const QString& id, const QJsonValue& text,
                            const QJsonValue& images, SendHooks hooks,
                            Reply reply) {
    auto pictures = DecodeImages(images);
    if (!pictures) {
        reply(InvalidParams(pictures.error()));
        return;
    }
    // Pictures alone are a message: the text is absent, null or empty then.
    const bool noText = text.isUndefined() || text.isNull() ||
                        (text.isString() && text.toString().isEmpty());
    if (noText ? pictures->empty()
               : (!text.isString() || text.toString().contains(QChar(0)) ||
                  static_cast<std::size_t>(text.toString().toUtf8().size()) >
                      MAX_SEND_BYTES)) {
        reply(InvalidParams(QStringLiteral(
            "text is a non-empty string without NUL, up to 256 KiB (it may "
            "be absent when there are images)")));
        return;
    }
    if (!pictures->empty() &&
        (Options_.ImagesDir.isEmpty() || !IsTranscriptId(id))) {
        reply(Failed(QStringLiteral("images cannot be kept for this session")));
        return;
    }
    // Another send in between would put its text after the pictures of this
    // one (a chat of the session in a second panel).
    if (!Sending_.insert(id).second) {
        reply(Failed(QStringLiteral(
            "a message is still being sent to this session; try again")));
        return;
    }
    reply = [this, id, reply = std::move(reply)](jsonrpc::Result result) {
        Sending_.erase(id);
        reply(std::move(result));
    };
    // The state is that of a run of `claude agents` that starts now, not of
    // the last poll.
    const unsigned long long started = BeginListing();
    Host_.RunListing([this, id, started, text = text.toString(),
                      pictures = *std::move(pictures), hooks = std::move(hooks),
                      reply = std::move(reply)](
                         std::expected<std::vector<Session>, QString> run) {
        if (!run) {
            reply(Failed(run.error()));
            return;
        }
        // As the poll's: the status of the chat is not left to the next poll.
        OnListing(*run, started);
        const Session* session = Find(*run, id);
        if (session == nullptr) {
            reply(InvalidParams(
                QStringLiteral("session %1 is not in the listing").arg(id)));
            return;
        }
        // An open dialog only: it would take the message and lose it. A
        // `blocked` without it (a question in plain text) takes a prompt.
        if (DialogOpen(session->WaitingFor, session->Status)) {
            reply(Failed(DialogText(session->WaitingFor)));
            return;
        }
        if (hooks.Refuse) {
            if (const QString why = hooks.Refuse(*session); !why.isEmpty()) {
                reply(Failed(why));
                return;
            }
        }
        // One paste for each picture, alone: with text in the same paste the
        // TUI of Claude Code does not make an attachment of the path. Then a
        // pause (PasteSettle), the text with a space before it, and Enter.
        std::vector<QJsonObject> requests;
        if (!pictures.empty()) {
            // Before any file: a path with a control character is not pasted,
            // and a backslash does not make it safe. The names we add are
            // uuids and ".png", so the directory is all there is to check.
            if (!EscapedPath(Options_.ImagesDir + QLatin1Char('/') + id)) {
                reply(Failed(QStringLiteral(
                    "the path of the images has a control character")));
                return;
            }
            const auto directory = PictureDirectory(Options_.ImagesDir, id);
            if (!directory) {
                reply(Failed(directory.error()));
                return;
            }
            QStringList written;
            for (const QByteArray& bytes : pictures) {
                const auto path = WritePicture(*directory, bytes);
                if (!path) {
                    for (const QString& file : std::as_const(written)) {
                        QFile::remove(file);
                    }
                    reply(Failed(path.error()));
                    return;
                }
                written.append(*path);
                requests.push_back({{Key("agent"), Key("claude")},
                                    {Key("session"), id},
                                    {Key("paste"), *EscapedPath(*path)}});
            }
        }
        // The paste and Enter are one request. Into a dialog that opened
        // meanwhile they answer nothing, while an Enter on its own approves a
        // permission prompt (probes with claude 2.1.355, ADR 015 §4).
        // So pictures with no text get a space to paste with their Enter (the
        // text is empty only with pictures).
        requests.push_back(
            {{Key("agent"), Key("claude")},
             {Key("session"), id},
             {Key("paste"),
              pictures.empty() ? text : QStringLiteral(" ") + text},
             {Key("keys"), QJsonArray{Key("Enter")}}});
        // Into a dialog the message is lost all the same, so `ok` of roostd
        // is not the end of it.
        if (hooks.Writing) {
            hooks.Writing();
        }
        SendInTurn(
            std::move(requests), 0,
            [this, id, mark = MarkTranscript(*session),
             command = text.startsWith(u'/'), pictured = !pictures.empty(),
             written = hooks.Written, reply](jsonrpc::Result result) {
                if (!result) {
                    reply(std::move(result));
                    return;
                }
                if (written) {
                    written();
                }
                ConfirmArrived(id, mark, command, pictured, reply);
            });
    });
}

void ChatSessions::SetModel(const QString& id, const QJsonValue& model,
                            Reply reply) {
    const QString name = model.toString();
    // It goes into the input of the terminal: one word, no control characters.
    if (name.isEmpty() || name.size() > 128 ||
        !std::ranges::all_of(
            name, [](QChar c) { return c.isPrint() && !c.isSpace(); })) {
        reply(InvalidParams(QStringLiteral(
            "model is a name of up to 128 characters with no spaces and no "
            "control characters")));
        return;
    }
    Switch(id, EChange::Model, name, std::move(reply));
}

void ChatSessions::SetEffort(const QString& id, const QJsonValue& effort,
                             Reply reply) {
    static const QStringList LEVELS{Key("low"),   Key("medium"), Key("high"),
                                    Key("xhigh"), Key("max"),    Key("auto")};
    if (!LEVELS.contains(effort.toString())) {
        reply(InvalidParams(
            QStringLiteral("effort is low, medium, high, xhigh, max or auto")));
        return;
    }
    Switch(id, EChange::Effort, effort.toString(), std::move(reply));
}

void ChatSessions::ReadContext(const QString& id, Reply reply) {
    Switch(id, EChange::Context, {}, std::move(reply));
}

void ChatSessions::Switch(const QString& id, EChange kind, const QString& to,
                          Reply reply) {
    const Chat* open = FindOpen(id);
    if (open == nullptr) {
        reply(InvalidParams(
            QStringLiteral("the chat of the session is not open")));
        return;
    }
    if (open->Change && open->Change->State == Key("waiting")) {
        reply(Failed(QStringLiteral(
            "the last change waits for an answer in the terminal")));
        return;
    }
    if (Sending_.contains(id) ||
        (open->Change && open->Change->State != Key("failed"))) {
        reply(Failed(QStringLiteral(
            "something is still being sent to this session; try again")));
        return;
    }
    SendHooks hooks;
    hooks.Refuse = [this, id, kind](const Session& session) {
        if (FindLoaded(id) == nullptr) {
            return QStringLiteral("the chat of the session was closed");
        }
        // The dialog of a terminal is refused by the send itself.
        if (kind != EChange::Effort && session.State == Key("working")) {
            return kind == EChange::Model
                       ? QStringLiteral(
                             "Claude is working; change the model when it is "
                             "done")
                       : QStringLiteral(
                             "Claude is working; read the categories when it "
                             "is done");
        }
        return QString();
    };
    hooks.Writing = [this, id, kind, to] {
        Chat& chat = *FindLoaded(id);
        // What the transcript has already is not the answer to this one.
        FindTranscript(chat);
        chat.Queued.Scan(chat.Path);
        chat.Change = Chat::Switching{
            .Kind = kind,
            .To = to,
            .State = Key("pending"),
            .Text = {},
            .Replies = kind == EChange::Context ? chat.Queued.Categories().Count
                       : kind == EChange::Effort
                           ? chat.Queued.EffortReply().Count
                           : chat.Queued.ModelReply().Count};
        PublishStatus(chat);
    };
    hooks.Written = [this, id] {
        Chat* chat = FindLoaded(id);
        // Its output may be read already.
        if (chat == nullptr || !chat->Change ||
            chat->Change->State == Key("failed")) {
            return;
        }
        chat->Change->Run = Started_;
        chat->ChangeLimit.start(Options_.SwitchLimit);
        Host_.PollSoon();
    };
    SendWith(id,
             kind == EChange::Context  ? QString(Key("/context"))
             : kind == EChange::Effort ? Key("/effort ") + to
                                       : Key("/model ") + to,
             {}, std::move(hooks),
             [this, id, reply = std::move(reply)](jsonrpc::Result result) {
                 Chat* chat = FindLoaded(id);
                 // `unconfirmed`: a prompt of the terminal may have taken it,
                 // or may stand before it; the listings say how it goes.
                 if (!result && chat != nullptr && chat->Change &&
                     chat->Change->State != Key("failed") &&
                     !result.error()
                          .Data.toObject()
                          .value(Key("unconfirmed"))
                          .toBool()) {
                     chat->DropSwitch();
                     PublishStatus(*chat);
                 }
                 reply(std::move(result));
             });
}

void ChatSessions::FollowSwitch(Chat& chat, unsigned long long run) {
    if (!chat.Change) {
        return;
    }
    ReadSwitchReply(chat);
    // `/context` asks nothing: no dialog of the terminal is of it.
    if (!chat.Change || chat.Change->Kind == EChange::Context ||
        chat.Change->State == Key("failed") || chat.Change->Run == 0 ||
        run <= chat.Change->Run) {
        return;
    }
    Chat::Switching& change = *chat.Change;
    const bool dialog = DialogOpen(chat.WaitingFor, chat.Status);
    const bool question =
        change.Kind == EChange::Model && chat.WaitingFor == Key("dialog open");
    // The person closed the dialog, or the listing still shows the question
    // that has its Enter: the answer is on the way to the transcript.
    if (!dialog || (question && change.Entered)) {
        ResumeSwitch(chat);
        return;
    }
    if (!question) {
        AwaitPerson(chat, chat.WaitingFor);
        return;
    }
    if (change.Asking) {
        return;
    }
    change.Asking = true;
    Host_.Request(
        Key("session.send"),
        {{Key("agent"), Key("claude")},
         {Key("session"), chat.Id},
         {Key("whenShown"),
          QJsonObject{{Key("text"), SWITCH_QUESTION.toString()},
                      {Key("keys"), QJsonArray{Key("Enter")}}}}},
        [this, id = chat.Id, asked = change.Run](const QJsonObject& response) {
            Chat* loaded = FindLoaded(id);
            // Not of a switch that came after the one that asked.
            if (loaded == nullptr || !loaded->Change ||
                loaded->Change->Run != asked) {
                return;
            }
            const jsonrpc::Result result = FromResponse(response);
            loaded->Change->Asking = false;
            loaded->Change->Entered = result.has_value();
            if (loaded->Change->State == Key("failed")) {
                return;
            }
            if (result) {
                ResumeSwitch(*loaded);
            } else if (result.error()
                           .Data.toObject()
                           .value(Key("notShown"))
                           .toBool()) {
                // Nothing was written: the next listing with a dialog tries
                // again.
                AwaitPerson(*loaded, Key("dialog open"));
            } else {
                // The terminal is gone, or a roostd with no `whenShown`
                // refused the request: the question is still open.
                FailSwitch(*loaded,
                           QStringLiteral("roostd could not confirm the change "
                                          "(%1); answer in the terminal")
                               .arg(result.error().Message));
                return;
            }
            PublishStatus(*loaded);
        });
}

void ChatSessions::AwaitPerson(Chat& chat, const QString& waitingFor) {
    chat.Change->State = Key("waiting");
    chat.Change->Text = DialogText(waitingFor);
    chat.ChangeLimit.stop();
}

void ChatSessions::ResumeSwitch(Chat& chat) {
    if (chat.Change->State != Key("waiting")) {
        return;
    }
    chat.Change->State = Key("pending");
    chat.Change->Text.clear();
    chat.ChangeLimit.start(Options_.SwitchLimit);
}

void ChatSessions::ReadSwitchReply(Chat& chat) {
    FindTranscript(chat);
    chat.Queued.Scan(chat.Path);
    EndSwitch(chat);
}

void ChatSessions::EndSwitch(Chat& chat) {
    if (!chat.Change) {
        return;
    }
    if (chat.Change->Kind == EChange::Context) {
        const ContextReply& read = chat.Queued.Categories();
        if (read.Count <= chat.Change->Replies) {
            return;
        }
        chat.ChangeLimit.stop();
        if (read.Failed) {
            chat.Change->Replies = read.Count;
            chat.Change->State = Key("failed");
        } else {
            chat.Change.reset();
        }
        return;
    }
    const CommandReply& last = chat.Change->Kind == EChange::Effort
                                   ? chat.Queued.EffortReply()
                                   : chat.Queued.ModelReply();
    if (last.Count <= chat.Change->Replies) {
        return;
    }
    chat.ChangeLimit.stop();
    // The session had what was asked for: `Kept model as Opus 5.6` to `opus`.
    const bool had = last.Value.startsWith(QStringLiteral("Kept ")) &&
                     last.Value.contains(QRegularExpression(
                         QStringLiteral("\\b%1\\b")
                             .arg(QRegularExpression::escape(chat.Change->To)),
                         QRegularExpression::CaseInsensitiveOption));
    if (last.Failed && !had) {
        chat.Change->Replies = last.Count;
        chat.Change->State = Key("failed");
        chat.Change->Text = last.Value;
        return;
    }
    chat.Change.reset();
}

void ChatSessions::FailSwitch(Chat& chat, const QString& why) {
    if (!chat.Change) {
        return;
    }
    chat.ChangeLimit.stop();
    chat.Change->State = Key("failed");
    chat.Change->Text = why;
    PublishStatus(chat);
}

void ChatSessions::SendInTurn(std::vector<QJsonObject> requests, std::size_t at,
                              Reply reply) {
    const QJsonObject request = requests[at];
    Host_.Request(
        Key("session.send"), request,
        [this, requests = std::move(requests), at,
         reply = std::move(reply)](const QJsonObject& response) {
            jsonrpc::Result result = FromResponse(response);
            if (!result && at > 0) {
                // The pictures before this paste are in the input of the
                // terminal, and nothing takes them back.
                result.error().Message += QStringLiteral(
                    " (some of the images may already be in the input of "
                    "the terminal)");
            }
            if (!result || at + 1 == requests.size()) {
                reply(std::move(result));
                return;
            }
            if (at + 2 < requests.size()) {
                SendInTurn(requests, at + 1, reply);
                return;
            }
            // The last one is the text and Enter, after the last picture: the
            // TUI makes the attachment of a path by itself and takes an Enter
            // that comes at once for text (seen with claude 2.1.346). The
            // state is read again after the pause: an Enter into a permission
            // prompt that opened meanwhile would answer it.
            QTimer::singleShot(
                Options_.PasteSettle, this, [this, requests, at, reply] {
                    const QString id =
                        requests[at + 1].value(Key("session")).toString();
                    const unsigned long long started = BeginListing();
                    Host_.RunListing(
                        [this, id, started, requests, at, reply](
                            std::expected<std::vector<Session>, QString> run) {
                            if (run) {
                                OnListing(*run, started);
                            }
                            const Session* session =
                                run ? Find(*run, id) : nullptr;
                            const QString why =
                                !run ? run.error()
                                : session == nullptr
                                    ? QStringLiteral(
                                          "session is not in the listing")
                                : DialogOpen(session->WaitingFor,
                                             session->Status)
                                    ? DialogText(session->WaitingFor)
                                    : QString();
                            if (!why.isEmpty()) {
                                reply(Failed(
                                    why +
                                    QStringLiteral(
                                        "; the images are in the input of "
                                        "the terminal, continue there")));
                                return;
                            }
                            SendInTurn(requests, at + 1, reply);
                        });
                });
        });
}

ChatSessions::TranscriptMark ChatSessions::MarkTranscript(
    const Session& session) {
    const QString path = FindTranscriptFile(session.WorkingDirectory,
                                            session.TranscriptId, true);
    return {.Path = path, .Size = path.isEmpty() ? 0 : QFileInfo(path).size()};
}

// Whether the transcript shows a message of the person after `mark`. False
// where it cannot be told too (no file, another file, one that cannot be read):
// there is no proof of the message then.
bool ChatSessions::ArrivedSince(const TranscriptMark& mark,
                                const Session& session) {
    const QString path = FindTranscriptFile(session.WorkingDirectory,
                                            session.TranscriptId, true);
    if (path.isEmpty() || (!mark.Path.isEmpty() && path != mark.Path)) {
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(mark.Size)) {
        return false;
    }
    QueuedPrompts added;
    for (const QByteArray& line : file.readAll().split('\n')) {
        added.Feed(line);
    }
    return added.Received() > 0;
}

// A dialog that opened between the listing of a send and the write took the
// message. It is told by both: the dialog, and no record of the message (one
// that was taken and then led to a dialog has its record).
void ChatSessions::ConfirmArrived(const QString& id, const TranscriptMark& mark,
                                  bool command, bool pictured, Reply reply) {
    const unsigned long long started = BeginListing();
    Host_.RunListing(
        [this, id, started, mark, command, pictured, reply = std::move(reply)](
            std::expected<std::vector<Session>, QString> run) {
            if (run) {
                OnListing(*run, started);
            } else {
                qWarning("claude-adapter: a send is not checked: %s",
                         qUtf8Printable(run.error()));
            }
            const Session* session = run ? Find(*run, id) : nullptr;
            // A slash command may open a dialog of its own and leave no record
            // until it closes: only the prompts of Claude count for one.
            if (session == nullptr ||
                !DialogOpen(session->WaitingFor, session->Status) ||
                (command && session->WaitingFor != Key("permission prompt") &&
                 session->WaitingFor != Key("input needed")) ||
                ArrivedSince(mark, *session)) {
                reply(QJsonValue());
                return;
            }
            // The record may be on its way to the disk: one more look.
            QTimer::singleShot(
                Options_.ArrivalSettle, this,
                [mark, session = *session, pictured, reply] {
                    if (ArrivedSince(mark, session)) {
                        reply(QJsonValue());
                        return;
                    }
                    QString why =
                        QStringLiteral(
                            "May not have been sent: %1. Check there before "
                            "you send it again")
                            .arg(DialogText(session.WaitingFor));
                    if (pictured) {
                        why += QStringLiteral(
                            " (the images may be in the input there)");
                    }
                    // `unconfirmed`: the panel does not say "Not sent".
                    reply(std::unexpected(jsonrpc::Error::FromCode(
                        jsonrpc::EErrorCode::InternalError, why + u'.',
                        QJsonObject{{Key("unconfirmed"), true}})));
                });
        });
}

void ChatSessions::Interrupt(const QString& id, Reply reply) {
    const Session* session = Find(Listing_, id);
    if (session == nullptr || session->State != Key("working") ||
        Waits(session->State, session->WaitingFor, session->Status)) {
        reply(Failed(QStringLiteral("nothing to interrupt")));
        return;
    }
    const auto last = Interrupts_.find(id);
    if (last != Interrupts_.end() && last->second.isValid() &&
        last->second.elapsed() < Options_.InterruptGap.count()) {
        // A second Esc would open the rewind menu of Claude Code.
        reply(QJsonValue());
        return;
    }
    Host_.Request(
        Key("session.send"),
        {{Key("agent"), Key("claude")},
         {Key("session"), id},
         {Key("keys"), QJsonArray{Key("Escape")}}},
        [this, id, reply = std::move(reply)](const QJsonObject& response) {
            jsonrpc::Result result = FromResponse(response);
            if (result) {
                // The pause is of an Esc that went.
                Interrupts_[id].start();
            } else if (result.error().Message ==
                       QStringLiteral("session is not running")) {
                result = Failed(QStringLiteral("nothing to interrupt"));
            }
            reply(std::move(result));
        });
}

}  // namespace roost::claude
