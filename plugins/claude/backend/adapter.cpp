#include "claude/backend/adapter.hpp"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonValue>
#include <QProcess>
#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <array>
#include <optional>
#include <utility>

#include "claude/backend/chat_dialogs.hpp"
#include "claude/backend/claude_run.hpp"
#include "claude/backend/session_files.hpp"
#include "claude/backend/status_relay.hpp"
#include "common/backend_process.hpp"

namespace roost::claude {

namespace {

void Settle(QPromise<jsonrpc::Result>& promise, jsonrpc::Result result) {
    promise.addResult(std::move(result));
    promise.finish();
}

jsonrpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        jsonrpc::Error::FromCode(jsonrpc::EErrorCode::InvalidParams, message));
}

jsonrpc::Result Failed(const QString& message) {
    return std::unexpected(
        jsonrpc::Error::FromCode(jsonrpc::EErrorCode::InternalError, message));
}

bool IsOurs(const QJsonObject& params) {
    return params.value(QStringLiteral("agent")).toString() == Adapter::AGENT;
}

// ": <the first line of stderr>", or nothing if it is empty.
QString StderrSuffix(const QByteArray& text) {
    const QString line = QString::fromUtf8(text.trimmed()).section(u'\n', 0, 0);
    return line.isEmpty() ? QString() : QStringLiteral(": ") + line;
}

// A command of the plugin and the `claude` run behind it.
struct CommandSpec {
    QLatin1StringView Id;
    // The first argument of claude.
    QLatin1StringView Verb;
    // The session id follows the verb; else `--all` does.
    bool TakesSession;
    std::chrono::milliseconds AdapterOptions::CommandTimeouts::* Timeout;
};

constexpr QLatin1StringView NEW_SESSION{"claude.newSession"};
constexpr QLatin1StringView CHAT_SETUP{"claude.chat.setup"};
constexpr QLatin1StringView CHAT_RUNTIME{"claude.chat.runtime"};
constexpr QLatin1StringView CHAT_OPEN{"claude.chat.open"};
constexpr QLatin1StringView CHAT_CLOSE{"claude.chat.close"};
constexpr QLatin1StringView CHAT_HISTORY{"claude.chat.history"};
constexpr QLatin1StringView CHAT_SEND{"claude.chat.send"};
constexpr QLatin1StringView CHAT_SET_MODEL{"claude.chat.setModel"};
constexpr QLatin1StringView CHAT_SET_EFFORT{"claude.chat.setEffort"};
constexpr QLatin1StringView CHAT_READ_CONTEXT{"claude.chat.readContext"};
constexpr QLatin1StringView CHAT_INTERRUPT{"claude.chat.interrupt"};
constexpr QLatin1StringView CHAT_DIALOG{"claude.chat.dialog"};
constexpr QLatin1StringView CHAT_WINDOW{"claude.chat.window"};
constexpr QLatin1StringView CHAT_ANSWER{"claude.chat.answer"};
constexpr QLatin1StringView CHAT_DIALOG_PLUGIN{"claude.chat.dialogPlugin"};
constexpr QLatin1StringView CHAT_LIMITS_RELAY{"claude.chat.limitsRelay"};
constexpr QLatin1StringView CHAT_COLUMNS{"claude.chat.columns"};
constexpr QLatin1StringView CHAT_COMMANDS{"claude.chat.commands"};
constexpr QLatin1StringView CHAT_LOADED{"claude.chat.loaded"};
constexpr QLatin1StringView FILES_OPEN{"claude.files.open"};
constexpr QLatin1StringView FILES_CLOSE{"claude.files.close"};

constexpr std::array<CommandSpec, 4> COMMANDS{{
    {QLatin1StringView("claude.stop"), QLatin1StringView("stop"), true,
     &AdapterOptions::CommandTimeouts::Stop},
    {QLatin1StringView("claude.remove"), QLatin1StringView("rm"), true,
     &AdapterOptions::CommandTimeouts::Remove},
    {QLatin1StringView("claude.respawn"), QLatin1StringView("respawn"), true,
     &AdapterOptions::CommandTimeouts::Respawn},
    {QLatin1StringView("claude.respawnAll"), QLatin1StringView("respawn"),
     false, &AdapterOptions::CommandTimeouts::RespawnAll},
}};

// The longest stdout or stderr that goes into an error.
constexpr qsizetype MAX_ERROR_TEXT = 4096;

QString ErrorText(const QByteArray& text) {
    const QByteArray trimmed = text.trimmed();
    return QString::fromUtf8(
        trimmed.first(qMin<qsizetype>(trimmed.size(), MAX_ERROR_TEXT)));
}

// An id of letters, digits, `_` and `-` that does not start with `-`: claude
// would take such an id for an option, and `respawn --all` for every session.
bool IsSessionId(const QString& text) {
    static const QRegularExpression PATTERN(
        QStringLiteral(R"(\A[0-9A-Za-z_][0-9A-Za-z_-]*\z)"));
    return PATTERN.match(text).hasMatch();
}

// The text of a run without terminal colours, other CSI sequences, OSC
// sequences (a hyperlink, a title; ended by BEL or ESC \) and the CR of CRLF
// line ends.
QString WithoutEscapes(const QByteArray& text) {
    static const QRegularExpression ESCAPES(QStringLiteral(
        R"(\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\))"));
    return QString::fromUtf8(text).remove(ESCAPES).remove(u'\r');
}

// A directory claude can start in: one that is read and entered, else the
// start fails after the check. A directory that goes away later still fails.
bool IsUsableDirectory(const QString& path) {
    const QFileInfo info(path);
    return info.isDir() && info.isReadable() && info.isExecutable();
}

struct Backgrounded {
    QString Id;
    // Empty if claude printed no name.
    QString Name;
};

// The session that `claude --bg` announced: its first line
// `backgrounded · <id> · <name>`. The lines after it are hints.
std::optional<Backgrounded> FindBackgrounded(const RunOutput& output) {
    static const QRegularExpression LINE(
        QStringLiteral(R"(^[ \t]*backgrounded · ([0-9A-Za-z_][0-9A-Za-z_-]*))"
                       R"((?: · ([^\n]*))?$)"),
        QRegularExpression::MultilineOption);
    const QString text = WithoutEscapes(output.StandardOutput) + u'\n' +
                         WithoutEscapes(output.StandardError);
    const QRegularExpressionMatch match = LINE.match(text);
    if (!match.hasMatch()) {
        return std::nullopt;
    }
    return Backgrounded{match.captured(1), match.captured(2).trimmed()};
}

// The last line of the text of a run that has words.
QString LastLine(const QByteArray& standardOutput,
                 const QByteArray& standardError) {
    const QStringList lines =
        (WithoutEscapes(standardOutput) + u'\n' + WithoutEscapes(standardError))
            .split(u'\n');
    for (auto line = lines.crbegin(); line != lines.crend(); ++line) {
        if (!line->trimmed().isEmpty()) {
            return line->trimmed();
        }
    }
    return {};
}

// The refusal of a directory that claude does not trust, which it makes with
// no terminal to ask in: exit 1 and one of two reasons.
bool IsUntrustedRefusal(const RunOutput& output) {
    if (output.ExitCode != 1) {
        return false;
    }
    // A terminal wraps the sentence anywhere: runs of white space are one.
    const QString text = (WithoutEscapes(output.StandardOutput) + u'\n' +
                          WithoutEscapes(output.StandardError))
                             .simplified();
    return text.contains(QStringLiteral("Workspace not trusted")) ||
           text.contains(QStringLiteral("is trusted one session at a time"));
}

QString CanonicalPath(const QString& path) {
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical.isEmpty() ? path : canonical;
}

QJsonObject FailureData(const RunOutput& output) {
    return {
        {QStringLiteral("exitCode"), output.ExitCode},
        {QStringLiteral("stdout"), ErrorText(output.StandardOutput)},
        {QStringLiteral("stderr"), ErrorText(output.StandardError)},
    };
}

}  // namespace

Adapter::Adapter(AdapterOptions options, Send send, QObject* parent)
    : QObject(parent),
      Options_(std::move(options)),
      Send_(std::move(send)),
      Chat_(Options_.Chat,
            [this](const QString& value) {
                SendRequest(
                    QStringLiteral("store.patch"),
                    QJsonObject{
                        {QStringLiteral("patch"),
                         QJsonObject{{QStringLiteral("chatAdapter"), value}}}},
                    [this](const QJsonObject& response) {
                        Chat_.ConsentSaved();
                        if (response.contains(QStringLiteral("error"))) {
                            qWarning(
                                "cannot store the answer about the chat "
                                "adapter: %s",
                                qUtf8Printable(QJsonDocument(response).toJson(
                                    QJsonDocument::Compact)));
                        }
                    });
            }),
      Sessions_(
          Chat_,
          ChatHost{.Publish =
                       [this](const QString& name, const QJsonObject& payload) {
                           Notify(QStringLiteral("bus.publish"),
                                  {{QStringLiteral("name"), name},
                                   {QStringLiteral("payload"), payload}});
                       },
                   .Request =
                       [this](const QString& method, const QJsonObject& params,
                              std::function<void(const QJsonObject&)> answer) {
                           SendRequest(method, params, std::move(answer));
                       },
                   .RunListing =
                       [this](std::function<void(
                                  std::expected<std::vector<Session>, QString>)>
                                  done) { RunListing(std::move(done)); },
                   .PollSoon =
                       [this] {
                           if (!Stopping_) {
                               PollSoon();
                           }
                       }},
          Options_.Reading) {
    Files_ = new FilesSessions(
        [this](const QString& name, const QJsonObject& payload) {
            QMetaObject::invokeMethod(
                this,
                [this, name, payload] {
                    Notify(QStringLiteral("bus.publish"),
                           {{QStringLiteral("name"), name},
                            {QStringLiteral("payload"), payload}});
                },
                Qt::QueuedConnection);
        },
        Options_.Reading.MaxWarmChats, Options_.Reading.WarmFor);
    Files_->moveToThread(&FilesThread_);
    connect(&FilesThread_, &QThread::finished, Files_, &QObject::deleteLater);
    FilesThread_.start();
    connect(&Chat_, &ChatRuntime::Changed, this,
            [this](const QJsonObject& runtime) {
                Notify(QStringLiteral("bus.publish"),
                       {{QStringLiteral("name"),
                         QStringLiteral("claude.chat.runtime")},
                        {QStringLiteral("payload"), runtime}});
            });
    PollTimer_.setSingleShot(true);
    connect(&PollTimer_, &QTimer::timeout, this, &Adapter::Poll);
    TimeoutTimer_.setSingleShot(true);

    const bool registered =
        Dispatcher_.Register(
            QStringLiteral("agent.listSessions"),
            [this](const jsonrpc::Call& call) {
                if (!IsOurs(call.Params.toObject())) {
                    return jsonrpc::Ready(InvalidParams(
                        QStringLiteral("agent.listSessions takes {agent: "
                                       "\"claude\"}")));
                }
                return WhenPolled([this] { return ListSessions(); });
            }) &&
        Dispatcher_.Register(
            QStringLiteral("agent.attachCommand"),
            [this](const jsonrpc::Call& call) {
                const QJsonObject params = call.Params.toObject();
                const QString session =
                    params.value(QStringLiteral("session")).toString();
                if (!IsOurs(params) || session.isEmpty()) {
                    return jsonrpc::Ready(InvalidParams(
                        QStringLiteral("agent.attachCommand takes {agent: "
                                       "\"claude\", session}")));
                }
                // A pending start needs no listing.
                if (Pending_.contains(session)) {
                    return jsonrpc::Ready(AttachCommand(session));
                }
                return WhenPolled(
                    [this, session] { return AttachCommand(session); });
            }) &&
        Dispatcher_.Register(QStringLiteral("commands.run"),
                             [this](const jsonrpc::Call& call) {
                                 return RunCommand(call.Params.toObject());
                             });
    Q_ASSERT(registered);
    Q_UNUSED(registered);
}

Adapter::~Adapter() {
    Stopping_ = true;
    // A read that is going stops at its next chunk.
    FilesThread_.requestInterruption();
    FilesThread_.quit();
    FilesThread_.wait();
    // Kills the commands still running and fails their requests.
    for (ClaudeRun* run :
         findChildren<ClaudeRun*>(Qt::FindDirectChildrenOnly)) {
        delete run;
    }
    if (Process_ != nullptr) {
        Process_->disconnect(this);
        plugin::StopRun(*Process_);
    }
    for (Waiting& waiting : Waiting_) {
        Settle(waiting.Promise,
               Failed(QStringLiteral("the adapter stopped before claude "
                                     "agents answered")));
    }
    for (Waiting& waiting : WaitingForDocument_) {
        Settle(waiting.Promise,
               Failed(QStringLiteral("the adapter stopped before its document "
                                     "was read")));
    }
}

void Adapter::Start() { Poll(); }

QFuture<QByteArray> Adapter::Handle(QByteArrayView message) {
    // The answers to the requests of this backend and the events it asked for
    // come on the stream of the requests of roostd.
    const QJsonObject object =
        QJsonDocument::fromJson(message.toByteArray()).object();
    const bool hasId = object.contains(QStringLiteral("id"));
    const QJsonValue method = object.value(QStringLiteral("method"));
    if (!method.isString() && hasId) {
        OnResponse(object);
        return QtFuture::makeReadyValueFuture(QByteArray());
    }
    if (!hasId && method.toString() == QStringLiteral("bus.event")) {
        OnBusEvent(object.value(QStringLiteral("params")).toObject());
        return QtFuture::makeReadyValueFuture(QByteArray());
    }
    return Dispatcher_.Handle(message);
}

void Adapter::SendRequest(const QString& method, const QJsonValue& params,
                          ResponseHandler answer) {
    const qint64 id = NextRequest_++;
    Requests_.emplace(id, std::move(answer));
    Send_(QJsonDocument(QJsonObject{
                            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("id"), id},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), params},
                        })
              .toJson(QJsonDocument::Compact));
}

void Adapter::OnResponse(const QJsonObject& response) {
    const auto id = jsonrpc::ToInteger(response.value(QStringLiteral("id")));
    if (!id) {
        return;
    }
    const auto request = Requests_.find(*id);
    if (request == Requests_.end()) {
        return;
    }
    const ResponseHandler answer = std::move(request->second);
    Requests_.erase(request);
    answer(response);
}

void Adapter::OnBusEvent(const QJsonObject& params) {
    const QJsonObject payload =
        params.value(QStringLiteral("payload")).toObject();
    if (params.value(QStringLiteral("name")).toString() ==
            QStringLiteral("store.changed") &&
        payload.value(QStringLiteral("plugin")).toString() ==
            QStringLiteral("claude")) {
        OnDocument(payload.value(QStringLiteral("document")).toObject());
    }
}

void Adapter::OnDocument(const QJsonObject& document) {
    Chat_.ApplyDocument(document);
    if (DocumentRead_) {
        return;
    }
    DocumentRead_ = true;
    for (Waiting& waiting : std::exchange(WaitingForDocument_, {})) {
        Settle(waiting.Promise, waiting.Answer());
    }
}

QFuture<jsonrpc::Result> Adapter::WhenDocumentRead(
    std::function<jsonrpc::Result()> answer) {
    if (!DocumentRequested_) {
        DocumentRequested_ = true;
        // Subscribed before the document is read: a change between the two is
        // seen as an event, and the later of the two wins.
        SendRequest(
            QStringLiteral("bus.subscribe"),
            QJsonObject{
                {QStringLiteral("pattern"), QStringLiteral("store.changed")}},
            [](const QJsonObject& response) {
                if (response.contains(QStringLiteral("error"))) {
                    qWarning("cannot subscribe to store.changed: %s",
                             qUtf8Printable(QJsonDocument(response).toJson(
                                 QJsonDocument::Compact)));
                }
            });
        SendRequest(QStringLiteral("store.get"), QJsonObject{},
                    [this](const QJsonObject& response) {
                        const QJsonValue document =
                            response.value(QStringLiteral("result"))
                                .toObject()
                                .value(QStringLiteral("document"));
                        if (!document.isObject()) {
                            qWarning(
                                "cannot read the document of the plugin: "
                                "%s",
                                qUtf8Printable(QJsonDocument(response).toJson(
                                    QJsonDocument::Compact)));
                        }
                        OnDocument(document.toObject());
                    });
    }
    if (DocumentRead_) {
        return jsonrpc::Ready(answer());
    }
    QPromise<jsonrpc::Result> promise;
    QFuture<jsonrpc::Result> future = promise.future();
    promise.start();
    WaitingForDocument_.push_back({std::move(answer), std::move(promise)});
    return future;
}

QFuture<jsonrpc::Result> Adapter::RunChatCommand(const QString& id,
                                                 const QJsonValue& args) {
    const QJsonObject object = args.toObject();
    if (id == CHAT_SETUP) {
        const QJsonValue allow = object.value(QStringLiteral("allow"));
        if (!args.isObject() || !allow.isBool()) {
            return jsonrpc::Ready(InvalidParams(QStringLiteral(
                "claude.chat.setup takes {allow}: true or false")));
        }
        return WhenDocumentRead([this, allow = allow.toBool()] {
            Chat_.Setup(allow);
            return jsonrpc::Result(QJsonValue());
        });
    }
    if (id == CHAT_RUNTIME) {
        if (!args.isObject() || !object.isEmpty()) {
            return jsonrpc::Ready(
                InvalidParams(QStringLiteral("claude.chat.runtime takes {}")));
        }
        return WhenDocumentRead([this] {
            Chat_.Check();
            return jsonrpc::Result(Chat_.Runtime());
        });
    }
    if (id == CHAT_LOADED) {
        if (!args.isObject() || !object.isEmpty()) {
            return jsonrpc::Ready(
                InvalidParams(QStringLiteral("claude.chat.loaded takes {}")));
        }
        return jsonrpc::Ready(jsonrpc::Result(Sessions_.LoadedSet()));
    }
    if (id == CHAT_DIALOG) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.Dialog(object, std::move(reply));
        });
    }
    if (id == CHAT_WINDOW) {
        return jsonrpc::Ready(Sessions_.SetHookWindow(object));
    }
    if (id == CHAT_DIALOG_PLUGIN) {
        return RunDialogPlugin(args);
    }
    if (id == CHAT_LIMITS_RELAY) {
        return jsonrpc::Ready(RunLimitsRelay(args));
    }
    const QString session = object.value(QStringLiteral("session")).toString();
    // `runtime` is an event of the agent, not of a session.
    if (!args.isObject() || !IsSessionId(session) ||
        session == QStringLiteral("runtime")) {
        return jsonrpc::Ready(InvalidParams(
            QStringLiteral("%1 takes {session}: a session id").arg(id)));
    }
    if (ChatSessions::SubagentOf(session) && id != CHAT_OPEN &&
        id != CHAT_CLOSE && id != CHAT_HISTORY) {
        return jsonrpc::Ready(InvalidParams(
            QStringLiteral("the chat of a subagent can only be read")));
    }
    // The count of the runtime is per session: the Retry of a panel is the
    // open of a session that was closed to zero.
    const auto runtimeOpened = [this](const QString& opened) {
        Chat_.Open(opened);
    };
    const auto runtimeClosed = [this](const QString& closed) {
        Chat_.Close(closed);
    };
    if (id == CHAT_OPEN) {
        return Async([=, this](ChatSessions::Reply reply) {
            AfterDocument([=, this] {
                runtimeOpened(session);
                AfterPolled([=, this] {
                    // A failed poll after a good one leaves the sessions as
                    // they were: only the first listing is the open's.
                    if (!Sessions_.Listed()) {
                        runtimeClosed(session);
                        reply(Failed(Last_->error()));
                        return;
                    }
                    Sessions_.Open(session, [=](jsonrpc::Result result) {
                        if (!result) {
                            runtimeClosed(session);
                        }
                        reply(std::move(result));
                    });
                });
            });
        });
    }
    if (id == CHAT_CLOSE) {
        // The same line as the open it follows, which may wait for the first
        // listing.
        return Async([=, this](ChatSessions::Reply reply) {
            AfterDocument([=, this] {
                AfterPolled([=, this] {
                    if (Sessions_.Close(session)) {
                        runtimeClosed(session);
                    }
                    reply(QJsonValue());
                });
            });
        });
    }
    if (id == CHAT_HISTORY) {
        return jsonrpc::Ready(Sessions_.History(object));
    }
    if (id == CHAT_ANSWER) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.Answer(session,
                             object.value(QStringLiteral("dialog")).toString(),
                             object.value(QStringLiteral("answer")).toObject(),
                             std::move(reply));
        });
    }
    if (id == CHAT_COLUMNS) {
        return jsonrpc::Ready(Sessions_.SetColumns(
            session, object.value(QStringLiteral("columns"))));
    }
    if (id == CHAT_COMMANDS) {
        return jsonrpc::Ready(Sessions_.Commands(object));
    }
    if (id == CHAT_SEND) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.Send(session, object.value(QStringLiteral("text")),
                           object.value(QStringLiteral("images")),
                           std::move(reply));
        });
    }
    if (id == CHAT_SET_MODEL) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.SetModel(session, object.value(QStringLiteral("model")),
                               std::move(reply));
        });
    }
    if (id == CHAT_SET_EFFORT) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.SetEffort(session, object.value(QStringLiteral("effort")),
                                std::move(reply));
        });
    }
    if (id == CHAT_READ_CONTEXT) {
        return Async([=, this](ChatSessions::Reply reply) {
            Sessions_.ReadContext(session, std::move(reply));
        });
    }
    return Async([=, this](ChatSessions::Reply reply) {
        AfterPolled([=, this] { Sessions_.Interrupt(session, reply); });
    });
}

QFuture<jsonrpc::Result> Adapter::RunFilesCommand(const QString& id,
                                                  const QJsonValue& args) {
    const QString session =
        args.toObject().value(QStringLiteral("session")).toString();
    if (!args.isObject() || !IsSessionId(session)) {
        return jsonrpc::Ready(InvalidParams(
            QStringLiteral("%1 takes {session}: a session id").arg(id)));
    }
    if (id == FILES_CLOSE) {
        // The same line as the open it follows, which may wait for the first
        // listing.
        return Async([=, this](ChatSessions::Reply reply) {
            AfterPolled([=, this] {
                QMetaObject::invokeMethod(Files_, [files = Files_, session] {
                    files->Close(session);
                });
                reply(QJsonValue());
            });
        });
    }
    return Async([=, this](ChatSessions::Reply reply) {
        AfterPolled([=, this] {
            if (!*Last_) {
                reply(Failed(Last_->error()));
                return;
            }
            QMetaObject::invokeMethod(Files_, [=, this, files = Files_] {
                // Posted before the events of any later change.
                QMetaObject::invokeMethod(
                    this,
                    [reply, result = files->Open(session)] { reply(result); },
                    Qt::QueuedConnection);
            });
        });
    });
}

QFuture<jsonrpc::Result> Adapter::Async(
    std::function<void(ChatSessions::Reply)> start) {
    auto promise = std::make_shared<QPromise<jsonrpc::Result>>();
    promise->start();
    QFuture<jsonrpc::Result> future = promise->future();
    start([promise](jsonrpc::Result result) {
        Settle(*promise, std::move(result));
    });
    return future;
}

void Adapter::AfterDocument(std::function<void()> then) {
    WhenDocumentRead([then = std::move(then)] {
        then();
        return jsonrpc::Result(QJsonValue());
    });
}

void Adapter::AfterPolled(std::function<void()> then) {
    WhenPolled([then = std::move(then)] {
        then();
        return jsonrpc::Result(QJsonValue());
    });
}

void Adapter::RunListing(
    std::function<void(std::expected<std::vector<Session>, QString>)> done) {
    auto* run = new ClaudeRun(
        {.Program = Options_.Program,
         .Args = {QStringLiteral("agents"), QStringLiteral("--json"),
                  QStringLiteral("--all")},
         .WorkingDirectory = {},
         .Timeout = Options_.PollTimeout},
        this);
    run->Start().then(this, [this, done = std::move(done)](RunResult result) {
        if (!result) {
            done(std::unexpected(result.error()));
        } else if (result->ExitCode != 0) {
            done(std::unexpected(
                FailureReason(*result, QStringLiteral("agents"))));
        } else if (auto listing = ParseAgents(result->StandardOutput)) {
            AddJobState(*listing);
            done(std::move(listing->Sessions));
        } else {
            done(std::unexpected(listing.error()));
        }
    });
}

void Adapter::Poll() {
    auto* process = new QProcess(this);
    Process_ = process;
    PollRun_ = Sessions_.BeginListing();
    process->setProgram(Options_.Program);
    process->setArguments({QStringLiteral("agents"), QStringLiteral("--json"),
                           QStringLiteral("--all")});
    process->setStandardInputFile(QProcess::nullDevice());
    // roostd starts the backend in the plugin directory, inside the installed
    // package. claude treats its working directory as a project, so it runs
    // from the home directory; --all lists every session from anywhere.
    if (const QString home = plugin::HomeDirectory(); !home.isEmpty()) {
        process->setWorkingDirectory(home);
    }
    // Default signal handlers, as roostd gives its backends. The session, a
    // group of its own to kill on a timeout, is made by Lifeline_.Arm, which
    // also makes claude die with the adapter, however that ends.
    process->setUnixProcessParameters(
        QProcess::UnixProcessFlag::ResetSignalHandlers);

    // Exactly one of these ends a run; the process is gone after it.
    const auto finish = [this,
                         process](std::expected<Listing, QString> result) {
        if (Process_ != process) {
            return;
        }
        Process_ = nullptr;
        TimeoutTimer_.stop();
        TimeoutTimer_.disconnect();
        process->disconnect(this);
        plugin::StopRun(*process);
        process->deleteLater();
        OnPolled(std::move(result));
        PollTimer_.start(std::exchange(PollAgain_, false)
                             ? std::chrono::milliseconds::zero()
                             : Options_.PollInterval);
    };
    connect(process, &QProcess::errorOccurred, this,
            [process, finish](QProcess::ProcessError error) {
                if (error == QProcess::FailedToStart) {
                    finish(std::unexpected(
                        QStringLiteral("cannot run claude agents: %1")
                            .arg(process->errorString())));
                }
            });
    connect(
        process, &QProcess::finished, this,
        [process, finish](int code, QProcess::ExitStatus status) {
            if (status != QProcess::NormalExit) {
                finish(
                    std::unexpected(QStringLiteral("claude agents crashed")));
            } else if (code != 0) {
                finish(std::unexpected(
                    QStringLiteral("claude agents exited with code %1%2")
                        .arg(code)
                        .arg(StderrSuffix(process->readAllStandardError()))));
            } else {
                finish(ParseAgents(process->readAllStandardOutput()));
            }
        });
    connect(&TimeoutTimer_, &QTimer::timeout, this, [this, finish] {
        finish(std::unexpected(
            QStringLiteral("claude agents did not finish in %1 ms")
                .arg(Options_.PollTimeout.count())));
    });
    if (const auto armed = Lifeline_.Arm(*process); !armed) {
        finish(std::unexpected(
            QStringLiteral("no pipe for the lifeline of claude agents: %1")
                .arg(armed.error())));
        return;
    }
    TimeoutTimer_.start(Options_.PollTimeout);
    process->start();
}

void Adapter::PollSoon() {
    if (Process_ != nullptr) {
        PollAgain_ = true;
        return;
    }
    PollTimer_.stop();
    Poll();
}

QFuture<jsonrpc::Result> Adapter::RunCommand(const QJsonObject& params) {
    const QString id = params.value(QStringLiteral("command")).toString();
    if (id == NEW_SESSION) {
        return StartSession(params.value(QStringLiteral("args")));
    }
    if (id == FILES_OPEN || id == FILES_CLOSE) {
        return RunFilesCommand(id, params.value(QStringLiteral("args")));
    }
    if (id == CHAT_SETUP || id == CHAT_RUNTIME || id == CHAT_OPEN ||
        id == CHAT_LOADED || id == CHAT_CLOSE || id == CHAT_HISTORY ||
        id == CHAT_SEND || id == CHAT_SET_MODEL || id == CHAT_SET_EFFORT ||
        id == CHAT_READ_CONTEXT || id == CHAT_INTERRUPT || id == CHAT_DIALOG ||
        id == CHAT_WINDOW || id == CHAT_ANSWER || id == CHAT_DIALOG_PLUGIN ||
        id == CHAT_LIMITS_RELAY || id == CHAT_COLUMNS || id == CHAT_COMMANDS) {
        return RunChatCommand(id, params.value(QStringLiteral("args")));
    }
    const auto spec = std::ranges::find(
        COMMANDS, id, [](const CommandSpec& c) { return QString(c.Id); });
    if (spec == COMMANDS.end()) {
        return jsonrpc::Ready(
            InvalidParams(QStringLiteral("unknown command %1").arg(id)));
    }
    // Absent, null or an object: respawnAll takes no arguments but does not
    // mind {}.
    const QJsonValue args = params.value(QStringLiteral("args"));
    QStringList argv{QString(spec->Verb)};
    if (spec->TakesSession) {
        const QString session =
            args.toObject().value(QStringLiteral("session")).toString();
        if (!args.isObject() || !IsSessionId(session)) {
            return jsonrpc::Ready(InvalidParams(
                QStringLiteral("%1 takes {session}: a session id").arg(id)));
        }
        argv.append(session);
    } else {
        if (!args.isUndefined() && !args.isNull() && !args.isObject()) {
            return jsonrpc::Ready(
                InvalidParams(QStringLiteral("%1 takes no arguments").arg(id)));
        }
        argv.append(QStringLiteral("--all"));
    }

    return Launch({.Program = Options_.Program,
                   .Args = argv,
                   .Timeout = Options_.Timeouts.*(spec->Timeout),
                   .Name = QStringLiteral("claude"),
                   .Environment = std::nullopt},
                  QString(spec->Verb), [](const RunOutput&) -> jsonrpc::Result {
                      return QJsonValue();
                  });
}

QFuture<jsonrpc::Result> Adapter::StartSession(const QJsonValue& args) {
    const auto invalid = [] {
        return jsonrpc::Ready(InvalidParams(
            QStringLiteral("claude.newSession takes {cwd, prompt, flags?}: an "
                           "absolute path of a directory, a prompt, and "
                           "strings for claude")));
    };
    if (!args.isObject()) {
        return invalid();
    }
    const QJsonObject object = args.toObject();
    const QJsonValue cwd = object.value(QStringLiteral("cwd"));
    const QJsonValue prompt = object.value(QStringLiteral("prompt"));
    const QJsonValue flags = object.value(QStringLiteral("flags"));
    if (!cwd.isString() || !QDir::isAbsolutePath(cwd.toString()) ||
        !IsUsableDirectory(cwd.toString()) || !prompt.isString() ||
        prompt.toString().trimmed().isEmpty() ||
        prompt.toString().contains(QChar(u'\0')) ||
        (!flags.isUndefined() && !flags.isNull() && !flags.isArray())) {
        return invalid();
    }
    QStringList argv{QStringLiteral("--bg")};
    for (const QJsonValue& flag : flags.toArray()) {
        if (!flag.isString() || flag.toString().contains(QChar(u'\0'))) {
            return invalid();
        }
        argv.append(flag.toString());
    }
    // The prompt is one argument, and no option even if it starts with `-`.
    argv.append(QStringLiteral("--"));
    argv.append(prompt.toString());

    const QString directory = cwd.toString();
    return Launch(
        {.Program = Options_.Program,
         .Args = argv,
         .WorkingDirectory = directory,
         .Timeout = Options_.Timeouts.NewSession,
         .Name = QStringLiteral("claude"),
         .Environment = std::nullopt},
        QStringLiteral("--bg"),
        [](const RunOutput& output) -> jsonrpc::Result {
            const std::optional<Backgrounded> started =
                FindBackgrounded(output);
            if (!started) {
                const QString last =
                    LastLine(output.StandardOutput, output.StandardError);
                return std::unexpected(jsonrpc::Error::FromCode(
                    jsonrpc::EErrorCode::InternalError,
                    last.isEmpty()
                        ? QStringLiteral("claude --bg printed no session id")
                        : last,
                    FailureData(output)));
            }
            return QJsonObject{
                {QStringLiteral("agent"), AGENT},
                {QStringLiteral("id"), started->Id},
                {QStringLiteral("title"),
                 started->Name.isEmpty() ? started->Id : started->Name},
            };
        },
        [this, directory,
         argv](const RunOutput& output) -> std::optional<jsonrpc::Result> {
            if (!IsUntrustedRefusal(output)) {
                return std::nullopt;
            }
            return RefuseUntrusted(output, FailureReason(output, "--bg"),
                                   directory, argv);
        });
}

jsonrpc::Result Adapter::RefuseUntrusted(const RunOutput& output,
                                         const QString& reason,
                                         const QString& cwd,
                                         const QStringList& argv) {
    // A stopping adapter keeps nothing: there is no one to attach.
    QString id;
    if (!Stopping_) {
        id = QStringLiteral("pending-") +
             QUuid::createUuid().toString(QUuid::Id128);
        Pending_.insert(id, {.Args = argv, .WorkingDirectory = cwd});
        PendingOrder_.append(id);
        while (PendingOrder_.size() > MAX_PENDING) {
            Pending_.remove(PendingOrder_.takeFirst());
        }
    }
    const QString home = plugin::HomeDirectory();
    QJsonObject data = FailureData(output);
    data.insert(QStringLiteral("reason"), QStringLiteral("untrusted"));
    data.insert(QStringLiteral("cwd"), CanonicalPath(cwd));
    data.insert(QStringLiteral("home"),
                !home.isEmpty() && CanonicalPath(cwd) == CanonicalPath(home));
    if (!id.isEmpty()) {
        data.insert(QStringLiteral("pending"), id);
    }
    return std::unexpected(jsonrpc::Error::FromCode(
        jsonrpc::EErrorCode::InternalError, reason, data));
}

jsonrpc::Result Adapter::RunLimitsRelay(const QJsonValue& args) {
    const QString action =
        args.toObject().value(QStringLiteral("action")).toString();
    if (action != QStringLiteral("status") &&
        action != QStringLiteral("install") &&
        action != QStringLiteral("remove")) {
        return InvalidParams(QStringLiteral(
            "claude.chat.limitsRelay takes {action: status, install or "
            "remove}"));
    }
    const QString settings = UserSettingsPath();
    const QString file = Options_.Reading.TurnLimitsPath;
    if (action != QStringLiteral("status") && file.isEmpty()) {
        return Failed(QStringLiteral("roost has no data directory"));
    }
    const RelayResult state =
        action == QStringLiteral("status")    ? RelayStatus(settings, file)
        : action == QStringLiteral("install") ? TurnRelayOn(settings, file)
                                              : TurnRelayOff(settings, file);
    if (!state) {
        if (action != QStringLiteral("status")) {
            qWarning("claude-quota: cannot change %s: %s",
                     qUtf8Printable(settings),
                     qUtf8Printable(state.error().Message));
        }
        QJsonObject data;
        if (state.error().InvalidJson) {
            data.insert(QStringLiteral("reason"),
                        QStringLiteral("invalidJson"));
        }
        return std::unexpected(jsonrpc::Error::FromCode(
            jsonrpc::EErrorCode::InternalError, state.error().Message, data));
    }
    if (state->Changed) {
        if (action == QStringLiteral("install")) {
            qInfo("claude-quota: status line relay turned on in %s",
                  qUtf8Printable(settings));
        } else {
            qInfo(
                "claude-quota: status line relay turned off in %s; the "
                "command is back",
                qUtf8Printable(settings));
        }
    }
    return QJsonObject{
        {QStringLiteral("state"),
         state->On ? QStringLiteral("on") : QStringLiteral("off")},
        {QStringLiteral("hasCommand"), state->HasCommand}};
}

QFuture<jsonrpc::Result> Adapter::RunDialogPlugin(const QJsonValue& args) {
    const QString action =
        args.toObject().value(QStringLiteral("action")).toString();
    if (action != QStringLiteral("status") &&
        action != QStringLiteral("install") &&
        action != QStringLiteral("remove")) {
        return jsonrpc::Ready(InvalidParams(QStringLiteral(
            "claude.chat.dialogPlugin takes {action: status, install or "
            "remove}")));
    }
    const auto run =
        [this](QStringList arguments, QString verb,
               std::function<void(jsonrpc::Result, QByteArray)> then) {
            // Failed or not, the next step reads the state back.
            auto* process = new ClaudeRun({.Program = Options_.Program,
                                           .Args = std::move(arguments),
                                           .Timeout = Options_.Timeouts.Respawn,
                                           .Name = QStringLiteral("claude"),
                                           .Environment = std::nullopt},
                                          this);
            process->Start().then(
                QtFuture::Launch::Sync,
                [verb = std::move(verb),
                 then = std::move(then)](RunResult result) {
                    if (!result) {
                        then(Failed(result.error()), {});
                    } else if (result->ExitCode != 0) {
                        then(Failed(FailureReason(*result, verb)), {});
                    } else {
                        then(QJsonValue(), result->StandardOutput);
                    }
                });
        };
    return Async([=, this](ChatSessions::Reply reply) {
        // The state of the plugin, read back, is the answer of every action.
        const auto readBack = [=, this](QString problem) {
            run({QStringLiteral("plugin"), QStringLiteral("list"),
                 QStringLiteral("--json")},
                QStringLiteral("plugin list"),
                [=, this](jsonrpc::Result result, QByteArray output) {
                    const std::optional<bool> installed =
                        result ? PluginInstalled(output) : std::nullopt;
                    if (!installed) {
                        reply(Failed(
                            result ? QStringLiteral("claude plugin list "
                                                    "printed no JSON list")
                                   : result.error().Message));
                        return;
                    }
                    // Installed, but the command of its hook points at a helper
                    // that is gone (an AppImage of another mount), or the copy
                    // differs from what an install would write now (a file
                    // added by a newer roost): "stale", a reinstall fixes it.
                    const QString copy = Options_.Chat.DataDir +
                                         QStringLiteral("/claude-plugin");
                    const bool gone =
                        *installed &&
                        (!HookCommandExists(
                             copy +
                             QStringLiteral("/roost/hooks/hooks.json")) ||
                         !CopyIsCurrent(Options_.Marketplace,
                                        HookCommand(Options_.DialogHook,
                                                    Options_.AppImage),
                                        copy));
                    QJsonObject state{{QStringLiteral("state"),
                                       gone ? QStringLiteral("stale")
                                       : *installed
                                           ? QStringLiteral("installed")
                                           : QStringLiteral("absent")}};
                    if (!problem.isEmpty()) {
                        state.insert(QStringLiteral("problem"), problem);
                    }
                    reply(state);
                });
        };
        if (action == QStringLiteral("status")) {
            readBack({});
            return;
        }
        const QString name = QString::fromLatin1(MARKETPLACE_NAME);
        // Plugin and marketplace go; `next` gets the first failure.
        const auto takeAway = [=](std::function<void(QString)> next) {
            run({QStringLiteral("plugin"), QStringLiteral("uninstall"),
                 QString::fromLatin1(PLUGIN_ID)},
                QStringLiteral("plugin uninstall"),
                [=](jsonrpc::Result first, QByteArray) {
                    run({QStringLiteral("plugin"),
                         QStringLiteral("marketplace"),
                         QStringLiteral("remove"), name},
                        QStringLiteral("plugin marketplace remove"),
                        [=](jsonrpc::Result second, QByteArray) {
                            next(!first    ? first.error().Message
                                 : !second ? second.error().Message
                                           : QString());
                        });
                });
        };
        if (action == QStringLiteral("remove")) {
            takeAway(readBack);
            return;
        }
        if (Options_.DialogHook.isEmpty() || Options_.Marketplace.isEmpty() ||
            Options_.Chat.DataDir.isEmpty()) {
            reply(Failed(QStringLiteral(
                "the plugin files of roost are not in this installation")));
            return;
        }
        const QString copy =
            Options_.Chat.DataDir + QStringLiteral("/claude-plugin");
        // The copy is rewritten only after the old install is gone: Claude
        // still reads the old one while the plugin is installed.
        const auto install = [=, this]() {
            if (const auto prepared = PrepareMarketplace(
                    Options_.Marketplace,
                    HookCommand(Options_.DialogHook, Options_.AppImage), copy);
                !prepared) {
                reply(Failed(prepared.error()));
                return;
            }
            run({QStringLiteral("plugin"), QStringLiteral("marketplace"),
                 QStringLiteral("add"), copy},
                QStringLiteral("plugin marketplace add"),
                [=](jsonrpc::Result added, QByteArray) {
                    if (!added) {
                        readBack(added.error().Message);
                        return;
                    }
                    run({QStringLiteral("plugin"), QStringLiteral("install"),
                         QString::fromLatin1(PLUGIN_ID)},
                        QStringLiteral("plugin install"),
                        [=](jsonrpc::Result installed, QByteArray) {
                            readBack(installed ? QString()
                                               : installed.error().Message);
                        });
                });
        };
        // Taken away first, so that a reinstall replaces the copy of an
        // earlier install (a stale one) and not keeps it. A failure of the
        // uninstall is normal when nothing was installed; it stops the install
        // only when the plugin is still there.
        takeAway([=](QString problem) {
            if (problem.isEmpty()) {
                install();
                return;
            }
            run({QStringLiteral("plugin"), QStringLiteral("list"),
                 QStringLiteral("--json")},
                QStringLiteral("plugin list"),
                [=](jsonrpc::Result result, QByteArray output) {
                    if (result && PluginInstalled(output) == true) {
                        readBack(problem);
                        return;
                    }
                    install();
                });
        });
    });
}

QFuture<jsonrpc::Result> Adapter::Launch(
    RunRequest request, QString verb,
    std::function<jsonrpc::Result(const RunOutput&)> onSuccess,
    std::function<std::optional<jsonrpc::Result>(const RunOutput&)> onFailure) {
    auto* run = new ClaudeRun(std::move(request), this);
    return run->Start().then(
        QtFuture::Launch::Sync,
        [this, verb = std::move(verb), onSuccess = std::move(onSuccess),
         onFailure =
             std::move(onFailure)](RunResult result) -> jsonrpc::Result {
            // Success or not, the list may have changed.
            if (!Stopping_) {
                PollSoon();
            }
            if (!result) {
                return Failed(result.error());
            }
            if (result->ExitCode != 0) {
                if (onFailure) {
                    if (std::optional<jsonrpc::Result> answer =
                            onFailure(*result)) {
                        return *std::move(answer);
                    }
                }
                return std::unexpected(jsonrpc::Error::FromCode(
                    jsonrpc::EErrorCode::InternalError,
                    FailureReason(*result, verb), FailureData(*result)));
            }
            return onSuccess(*result);
        });
}

void Adapter::OnPolled(std::expected<Listing, QString> listing) {
    if (!listing) {
        // A failure is logged when it changes, not on every run.
        if (!Last_ || *Last_ || Last_->error() != listing.error()) {
            qWarning("claude-adapter: %s; the sessions stay as they were",
                     qUtf8Printable(listing.error()));
        }
        Last_ = std::unexpected(listing.error());
    } else {
        for (const QString& warning : listing->Warnings) {
            if (!Warned_.contains(warning)) {
                Warned_.insert(warning);
                qWarning("claude-adapter: %s", qUtf8Printable(warning));
            }
        }
        AddDetails(*listing);
        // Before AddActivity, which stats the transcript.
        AddJobState(*listing);
        AddActivity(*listing);
        QHash<QString, Session> known;
        QStringList ids;
        for (const Session& session : listing->Sessions) {
            known.insert(session.Id, session);
            ids.append(session.Id);
            // A new session, or one whose row changed (activeAt aside).
            const auto before = Known_
                                    ? Known_->constFind(session.Id)
                                    : QHash<QString, Session>::const_iterator();
            if (Known_ &&
                (before == Known_->cend() || before->State != session.State ||
                 before->Title != session.Title ||
                 before->WorkingDirectory != session.WorkingDirectory ||
                 before->Prs != session.Prs ||
                 before->Ended != session.Ended)) {
                Notify(QStringLiteral("session.stateChanged"),
                       QJsonObject{
                           {QStringLiteral("agent"), AGENT},
                           {QStringLiteral("session"), ToJson(session)},
                       });
            }
        }
        if (Known_) {
            // After the changes of this run, in the order of the last listing.
            for (const QString& id : std::as_const(KnownIds_)) {
                if (!known.contains(id)) {
                    Notify(QStringLiteral("session.removed"),
                           QJsonObject{
                               {QStringLiteral("agent"), AGENT},
                               {QStringLiteral("session"), id},
                           });
                }
            }
        }
        // The listing is told whole: the end of it follows the changes.
        Notify(QStringLiteral("session.listed"),
               QJsonObject{{QStringLiteral("agent"), AGENT}});
        KnownIds_ = std::move(ids);
        Known_ = std::move(known);
        Last_ = std::move(listing->Sessions);
        Sessions_.OnListing(**Last_, PollRun_);
        QMetaObject::invokeMethod(Files_, [files = Files_, sessions = **Last_] {
            files->OnListing(sessions);
        });
    }
    std::vector<Waiting> waiting = std::exchange(Waiting_, {});
    for (Waiting& one : waiting) {
        Settle(one.Promise, one.Answer());
    }
}

void Adapter::AddJobState(Listing& listing) {
    for (Session& session : listing.Sessions) {
        std::optional<JobState> state =
            ReadJobState(Options_.JobsDir, session.Id);
        if (state) {
            session.Prs = std::move(state->Prs);
            // With no process the listing names the first transcript of the
            // session, not the one it went on in.
            if (session.Ended && IsTranscriptId(state->ResumeSessionId)) {
                session.TranscriptId = std::move(state->ResumeSessionId);
            }
        } else if (Known_) {
            // A torn or missing file is no "no pull requests".
            const auto before = Known_->constFind(session.Id);
            if (before != Known_->cend()) {
                session.Prs = before->Prs;
                // A torn one is no way back to the first transcript either;
                // with none the listing is all there is.
                if (session.Ended &&
                    QFile::exists(Options_.JobsDir + u'/' + session.Id +
                                  QStringLiteral("/state.json"))) {
                    session.TranscriptId = before->TranscriptId;
                }
            }
        }
    }
}

void Adapter::AddDetails(Listing& listing) {
    QHash<QString, std::pair<QString, QString>> details;
    for (Session& session : listing.Sessions) {
        if (session.State != QStringLiteral("blocked") &&
            session.State != QStringLiteral("done") &&
            session.State != QStringLiteral("failed")) {
            continue;
        }
        const auto kept = Details_.constFind(session.Id);
        if (kept != Details_.cend() && kept->first == session.State) {
            session.Detail = kept->second;
        } else if (!Options_.JobsDir.isEmpty()) {
            QString problem;
            session.Detail = ReadDetail(Options_.JobsDir, session.Id,
                                        session.State, problem);
            // One line per session, not one per poll or per change.
            const QString key = QStringLiteral("detail ") + session.Id;
            if (!problem.isEmpty() && !Warned_.contains(key)) {
                Warned_.insert(key);
                qWarning("claude-adapter: session %s has no detail: %s",
                         qUtf8Printable(session.Id), qUtf8Printable(problem));
            }
        }
        // An empty result is not kept: the file may appear later, and the next
        // poll reads it again while the session stays in the state.
        if (!session.Detail.isEmpty()) {
            details.insert(session.Id, {session.State, session.Detail});
        }
    }
    Details_ = std::move(details);
}

void Adapter::AddActivity(Listing& listing) {
    QHash<QString, QString> transcripts;
    QSet<QString> scanned;
    for (Session& session : listing.Sessions) {
        const QString& id = session.TranscriptId;
        if (!IsTranscriptId(id)) {
            continue;
        }
        QString path = Transcripts_.value(id);
        QFileInfo info(path);
        if (path.isEmpty() || !info.exists()) {
            // shortcut: a transcript that appears outside its cwd's folder
            // after the one scan is not found until the session takes
            // another transcript.
            const bool scan = !Scanned_.contains(id);
            path = FindTranscriptFile(session.WorkingDirectory, id, scan);
            if (path.isEmpty()) {
                scanned.insert(id);
                continue;
            }
            info.setFile(path);
        }
        transcripts.insert(id, path);
        const QDateTime modified = info.lastModified();
        if (modified.isValid()) {
            session.ActiveAt = modified.toMSecsSinceEpoch();
        }
    }
    Transcripts_ = std::move(transcripts);
    Scanned_ = std::move(scanned);
}

void Adapter::Notify(const QString& method, const QJsonObject& params) {
    Send_(QJsonDocument(QJsonObject{
                            {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                            {QStringLiteral("method"), method},
                            {QStringLiteral("params"), params},
                        })
              .toJson(QJsonDocument::Compact));
}

QFuture<jsonrpc::Result> Adapter::WhenPolled(
    std::function<jsonrpc::Result()> answer) {
    if (Last_) {
        return jsonrpc::Ready(answer());
    }
    QPromise<jsonrpc::Result> promise;
    QFuture<jsonrpc::Result> future = promise.future();
    promise.start();
    Waiting_.push_back({std::move(answer), std::move(promise)});
    return future;
}

jsonrpc::Result Adapter::ListSessions() const {
    if (!*Last_) {
        return Failed(Last_->error());
    }
    QJsonArray sessions;
    for (const Session& session : **Last_) {
        sessions.append(ToJson(session));
    }
    return sessions;
}

jsonrpc::Result Adapter::AttachCommand(const QString& sessionId) {
    if (const auto pending = Pending_.constFind(sessionId);
        pending != Pending_.cend()) {
        // One attach per refused start: a second would start the session twice.
        QJsonArray args;
        for (const QString& arg : pending->Args) {
            args.append(arg);
        }
        QJsonObject command{{QStringLiteral("program"), Options_.Program},
                            {QStringLiteral("args"), args},
                            {QStringLiteral("cwd"), pending->WorkingDirectory}};
        Pending_.erase(pending);
        PendingOrder_.removeOne(sessionId);
        return command;
    }
    if (!*Last_) {
        return Failed(Last_->error());
    }
    for (const Session& session : **Last_) {
        if (session.Id == sessionId) {
            return QJsonObject{
                {QStringLiteral("program"), Options_.Program},
                {QStringLiteral("args"),
                 QJsonArray{QStringLiteral("attach"), sessionId}},
            };
        }
    }
    return QJsonValue();
}

}  // namespace roost::claude
