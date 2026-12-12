#include "roostd/session_channels.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QFuture>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QPromise>

#include <limits>
#include <optional>
#include <utility>

#include <pwd.h>
#include <unistd.h>

#include "core/frame.hpp"
#include "core/rpc.hpp"
#include "core/version.hpp"
#include "roostd/adapter_bridge.hpp"
#include "roostd/plugins.hpp"
#include "roostd/shell_integration.hpp"

namespace roost {

namespace {

constexpr PtySize DEFAULT_SIZE{};

const QString SHELL_AGENT = QStringLiteral("shell");

// An absolute path of an executable file: what a shell can be started from.
bool UsableShell(const QString& path) {
    const QFileInfo info(path);
    return QDir::isAbsolutePath(path) && info.isFile() && info.isExecutable();
}

// An existing absolute directory as asked, else $HOME.
QString ShellDirectory(const QString& cwd) {
    return QDir::isAbsolutePath(cwd) && QDir(cwd).exists() ? cwd
                                                           : QDir::homePath();
}

// What the window's terminal is: roost says so, other terminals' markers go.
QStringList ShellEnvironment() {
    return {QStringLiteral("TERM_SESSION_ID"),
            QStringLiteral("ITERM_*"),
            QStringLiteral("GHOSTTY_*"),
            QStringLiteral("KITTY_*"),
            QStringLiteral("LC_TERMINAL"),
            QStringLiteral("LC_TERMINAL_VERSION"),
            QStringLiteral("WEZTERM_*"),
            QStringLiteral("VTE_VERSION"),
            QStringLiteral("KONSOLE_*"),
            QStringLiteral("ALACRITTY_*"),
            QStringLiteral("STY"),
            QStringLiteral("ZELLIJ*"),
            QStringLiteral("TMUX"),
            QStringLiteral("TMUX_PANE"),
            QStringLiteral("TERM=xterm-256color"),
            QStringLiteral("COLORTERM=truecolor"),
            QStringLiteral("TERM_PROGRAM=roost"),
            QStringLiteral("TERM_PROGRAM_VERSION=") +
                QString::fromStdString(RoostVersion())};
}

rpc::Error InvalidParamsError(const QString& message) {
    return rpc::Error::FromCode(rpc::EErrorCode::InvalidParams, message);
}

rpc::Error InternalError(const QString& message) {
    return rpc::Error::FromCode(rpc::EErrorCode::InternalError, message);
}

rpc::Result InvalidParams(const QString& message) {
    return std::unexpected(InvalidParamsError(message));
}

rpc::Result Gone() {
    return std::unexpected(
        InternalError(QStringLiteral("session channels are not served")));
}

std::optional<quint16> ToDimension(const QJsonValue& value) {
    const std::optional<qint64> number = rpc::ToInteger(value);
    if (!number || *number < 1 || *number > VtTerminal::MAX_SIZE) {
        return std::nullopt;
    }
    return static_cast<quint16>(*number);
}

std::optional<std::uint32_t> ToChannel(const QJsonValue& value) {
    const std::optional<qint64> number = rpc::ToInteger(value);
    if (!number || *number < 1 ||
        *number > std::numeric_limits<std::uint32_t>::max()) {
        return std::nullopt;
    }
    return static_cast<std::uint32_t>(*number);
}

// A dimension that may be left out; nothing if it is there but bad.
std::optional<std::optional<quint16>> OptionalDimension(
    const QJsonObject& params, const QString& name) {
    const QJsonValue value = params.value(name);
    if (value.isUndefined()) {
        return std::optional<quint16>();
    }
    const std::optional<quint16> dimension = ToDimension(value);
    if (!dimension) {
        return std::nullopt;
    }
    return dimension;
}

QString SizeHint() {
    return QStringLiteral("columns and rows are integers from 1 to %1")
        .arg(VtTerminal::MAX_SIZE);
}

}  // namespace

struct SessionChannels::PendingOpen {
    QPromise<rpc::Result> Promise;
    QPointer<QObject> Peer;
    WarmSessionKey Key;
    PtySize Size;
    // Set if the request gave a size.
    std::optional<PtySize> Requested;
    // How to attach; unset if the session was warm when asked.
    std::optional<PtySpec> Spec;
    std::optional<rpc::Error> Failure;
};

SessionChannels::SessionChannels(Server& server, PluginHost& plugins,
                                 WarmPoolOptions options, QObject* parent)
    : QObject(parent),
      Server_(server),
      Plugins_(plugins),
      Pool_(options, this) {
    // The handlers stay with the server; they find this gone, if it is.
    const QPointer<SessionChannels> self(this);
    using Method = QFuture<rpc::Result> (SessionChannels::*)(const rpc::Call&);
    const auto add = [&](const QString& name, Method method) {
        const bool registered = Server_.Register(
            name,
            [self, method](const rpc::Call& call) -> QFuture<rpc::Result> {
                if (!self) {
                    return rpc::Ready(Gone());
                }
                return (self.data()->*method)(call);
            });
        Q_ASSERT(registered);
        Q_UNUSED(registered);
    };
    add(QStringLiteral("session.open"), &SessionChannels::Open);
    add(QStringLiteral("session.resize"), &SessionChannels::Resize);
    add(QStringLiteral("session.close"), &SessionChannels::Close);
    add(QStringLiteral("session.view"), &SessionChannels::View);
    add(QStringLiteral("sessions.warm"), &SessionChannels::Warm);
    add(QStringLiteral("shell.spawn"), &SessionChannels::SpawnShell);
    add(QStringLiteral("shell.kill"), &SessionChannels::KillShell);
    add(QStringLiteral("shells.list"), &SessionChannels::ListShells);

    connect(&Server_, &Server::InputReceived, this, &SessionChannels::OnInput);
    connect(&Server_, &Server::ConnectionDrained, this,
            [this](Server::ConnectionId connection) {
                const auto it = Connections_.constFind(connection);
                if (it == Connections_.cend()) {
                    return;
                }
                for (const Channel& channel : it->ByNumber) {
                    UpdatePause(channel.Session);
                }
            });
    connect(&Server_, &Server::ConnectionClosed, this,
            &SessionChannels::OnConnectionClosed);

    RemovedSubscription_ = Server_.Bus().Subscribe(
        QStringLiteral("session.removed"),
        [this](const QString&, const QJsonValue& payload) {
            OnSessionRemoved(payload);
        });
    Q_ASSERT(RemovedSubscription_);
}

QString SystemPasswdShell() {
    const passwd* entry = ::getpwuid(::getuid());
    return entry ? QString::fromLocal8Bit(entry->pw_shell) : QString();
}

// The passwd shell, else $SHELL (roostd inherits it from whoever started it,
// so it is accidental), else /bin/sh; an unusable candidate falls through.
QString SessionChannels::LoginShell() const {
    for (const QString& shell :
         {PasswdShell_(), qEnvironmentVariable("SHELL")}) {
        if (UsableShell(shell)) {
            return shell;
        }
    }
    return QStringLiteral("/bin/sh");
}

SessionChannels::~SessionChannels() {
    if (RemovedSubscription_) {
        Server_.Bus().Unsubscribe(*RemovedSubscription_);
    }
}

qsizetype SessionChannels::ChannelCount() const {
    qsizetype count = 0;
    for (const ConnectionChannels& channels : Connections_) {
        count += channels.ByNumber.size();
    }
    return count;
}

QFuture<rpc::Result> SessionChannels::Open(const rpc::Call& call) {
    const QJsonObject params = call.Params.toObject();
    const QJsonValue agent = params.value(QStringLiteral("agent"));
    const QJsonValue session = params.value(QStringLiteral("session"));
    if (!agent.isString() || !session.isString()) {
        return rpc::Ready(InvalidParams(QStringLiteral(
            "session.open takes {agent, session, columns?, rows?}: the agent "
            "and the session are strings")));
    }
    const auto columns = OptionalDimension(params, QStringLiteral("columns"));
    const auto rows = OptionalDimension(params, QStringLiteral("rows"));
    if (!columns || !rows || columns->has_value() != rows->has_value()) {
        return rpc::Ready(InvalidParams(
            SizeHint() + QStringLiteral(", given both or neither")));
    }

    auto open = std::make_shared<PendingOpen>();
    open->Peer = call.Peer;
    open->Key = WarmSessionKey{.Agent = agent.toString(),
                               .Session = session.toString()};
    open->Size = PtySize{.Columns = columns->value_or(DEFAULT_SIZE.Columns),
                         .Rows = rows->value_or(DEFAULT_SIZE.Rows)};
    if (columns->has_value()) {
        open->Requested = open->Size;
    }
    open->Promise.start();
    QFuture<rpc::Result> answer = open->Promise.future();

    const auto complete = [self = QPointer<SessionChannels>(this), open] {
        if (!self) {
            return;
        }
        QMetaObject::invokeMethod(
            self.data(), [self, open] { self->Complete(open); },
            Qt::QueuedConnection);
    };

    if (open->Key.Agent == SHELL_AGENT) {
        const auto shell = Shells_.constFind(open->Key.Session);
        const auto connection = Server_.ConnectionOf(call.Peer);
        if (shell == Shells_.cend() || !connection ||
            shell->Owner != *connection) {
            return rpc::Ready(InvalidParams(
                QStringLiteral("no shell %1").arg(open->Key.Session)));
        }
    }
    if (FindSession(open->Key) != nullptr) {
        complete();
        return answer;
    }
    AdapterBridge* bridge = Plugins_.BridgeOf(open->Key.Agent);
    if (bridge == nullptr) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("no plugin serves agent %1").arg(open->Key.Agent)));
    }
    // The adapter may answer at once: the last step waits for the event loop
    // all the same.
    bridge->AttachCommand(open->Key.Session)
        .then(QtFuture::Launch::Sync,
              [open, complete](
                  const AdapterBridge::Answer<std::optional<PtySpec>>& attach) {
                  if (!attach) {
                      open->Failure = attach.error();
                  } else if (!attach->has_value()) {
                      open->Failure = InvalidParamsError(
                          QStringLiteral(
                              "session %1 of agent %2 cannot be attached to")
                              .arg(open->Key.Session, open->Key.Agent));
                  } else {
                      open->Spec = **attach;
                  }
                  complete();
              });
    return answer;
}

void SessionChannels::Complete(const std::shared_ptr<PendingOpen>& open) {
    const auto finish = [&open](rpc::Result result) {
        open->Promise.addResult(std::move(result));
        open->Promise.finish();
    };
    if (open->Failure) {
        finish(std::unexpected(*open->Failure));
        return;
    }
    const std::optional<Server::ConnectionId> connection =
        Server_.ConnectionOf(open->Peer.data());
    if (!connection) {
        finish(std::unexpected(
            InternalError(QStringLiteral("the connection is closed"))));
        return;
    }

    // Warm by now, if it was when asked or another open attached first.
    WarmSession* session = FindSession(open->Key);
    if (session != nullptr) {
        if (open->Requested && session->Size() != *open->Requested) {
            if (auto resized = session->Resize(*open->Requested); !resized) {
                finish(std::unexpected(InternalError(resized.error())));
                return;
            }
        }
    } else if (open->Spec) {
        auto opened = Pool_.Open(open->Key, *open->Spec, open->Size);
        if (!opened) {
            finish(std::unexpected(InternalError(opened.error())));
            return;
        }
        session = *opened;
    } else {
        finish(std::unexpected(
            InternalError(QStringLiteral("the session is closed"))));
        return;
    }

    // From the snapshot on, nothing runs that could add output.
    // A shell's long history is cut to fit; an agent's terminal keeps the
    // library's small limit and never needs it.
    const auto snapshot = open->Key.Agent == SHELL_AGENT
                              ? session->SnapshotWithin(MAX_CHANNEL_BYTES)
                              : session->Snapshot();
    if (!snapshot) {
        finish(std::unexpected(InternalError(snapshot.error())));
        return;
    }
    if (snapshot->size() > MAX_CHANNEL_BYTES) {
        finish(std::unexpected(InternalError(
            QStringLiteral("the snapshot does not fit a frame"))));
        return;
    }
    Pool_.Touch(session);
    const std::uint32_t number = AddChannel(*connection, session);
    // The answer goes out inside finish(), the snapshot after it.
    finish(
        QJsonObject{{QStringLiteral("channel"), static_cast<qint64>(number)}});
    Server_.SendToChannel(*connection, EFrameKind::Snapshot, number, *snapshot);

    const auto it = Connections_.find(*connection);
    if (it == Connections_.end() || !it->ByNumber.contains(number)) {
        return;
    }
    Channel& channel = it->ByNumber[number];
    channel.OutputLink = connect(
        session, &WarmSession::Output, this,
        // A PTY emits about a megabyte at most: one frame.
        [this, id = *connection, number](const QByteArray& bytes) {
            Server_.SendToChannel(id, EFrameKind::Output, number, bytes);
            if (Server_.IsCongested(id)) {
                WarmSession* session = SessionOf(id, number);
                if (session != nullptr && !session->IsOutputPaused()) {
                    qInfo(
                        "roostd: pausing the output of a session: a window "
                        "does not read it");
                    session->SetOutputPaused(true);
                }
            }
        });
}

std::uint32_t SessionChannels::AddChannel(Server::ConnectionId connection,
                                          WarmSession* session) {
    ConnectionChannels& channels = Connections_[connection];
    const std::uint32_t number = ++channels.Last;
    Channel& channel = channels.ByNumber[number];
    channel.Session = session;
    channel.ClosedLink =
        connect(session, &WarmSession::Closed, this,
                [this, connection, number](const QString& reason) {
                    OnSessionClosed(connection, number, reason);
                });
    return number;
}

bool SessionChannels::RemoveChannel(Server::ConnectionId connection,
                                    std::uint32_t number) {
    const auto it = Connections_.find(connection);
    if (it == Connections_.end()) {
        return false;
    }
    const auto channel = it->ByNumber.find(number);
    if (channel == it->ByNumber.end()) {
        return false;
    }
    disconnect(channel->OutputLink);
    disconnect(channel->ClosedLink);
    const QPointer<WarmSession> session = channel->Session;
    it->ByNumber.erase(channel);
    UpdatePause(session);
    return true;
}

WarmSession* SessionChannels::SessionOf(Server::ConnectionId connection,
                                        std::uint32_t number) const {
    const auto it = Connections_.constFind(connection);
    if (it == Connections_.cend()) {
        return nullptr;
    }
    const auto channel = it->ByNumber.constFind(number);
    return channel == it->ByNumber.cend() ? nullptr : channel->Session.data();
}

WarmSession* SessionChannels::FindSession(const WarmSessionKey& key) const {
    if (key.Agent == SHELL_AGENT) {
        return Shells_.value(key.Session).Session.data();
    }
    return Pool_.Find(key);
}

QFuture<rpc::Result> SessionChannels::SpawnShell(const rpc::Call& call) {
    const QJsonObject params = call.Params.toObject();
    const auto connection = Server_.ConnectionOf(call.Peer);
    if (!connection) {
        return rpc::Ready(std::unexpected(
            InternalError(QStringLiteral("the connection is closed"))));
    }
    const auto columns = OptionalDimension(params, QStringLiteral("columns"));
    const auto rows = OptionalDimension(params, QStringLiteral("rows"));
    const QJsonValue command = params.value(QStringLiteral("command"));
    const QJsonValue cwd = params.value(QStringLiteral("cwd"));
    QStringList argv;
    bool commandOk = command.isUndefined() || command.isArray();
    for (const QJsonValue& word : command.toArray()) {
        commandOk = commandOk && word.isString();
        argv.append(word.toString());
    }
    if (!columns || !rows || columns->has_value() != rows->has_value() ||
        !commandOk || (command.isArray() && argv.isEmpty()) ||
        !(cwd.isUndefined() || cwd.isString())) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("shell.spawn takes {command?, cwd?, columns?, "
                           "rows?}: command is a non-empty array of strings, "
                           "cwd a string; ") +
            SizeHint() + QStringLiteral(", given both or neither")));
    }
    if (argv.isEmpty()) {
        argv = {LoginShell(), QStringLiteral("-l")};
    }
    PtySpec spec;
    spec.Program = argv.takeFirst();
    spec.Arguments = argv;
    spec.WorkingDirectory = ShellDirectory(cwd.toString());
    spec.Environment = ShellEnvironment();
    if (Pool_.ShellIntegration()) {
        const QString scripts =
            ShellIntegrationDirectory(QCoreApplication::applicationDirPath());
        if (scripts.isEmpty()) {
            if (!std::exchange(LoggedNoScripts_, true)) {
                qWarning(
                    "roostd: shell integration is on, but its scripts are "
                    "not next to %s; the shells start without",
                    qUtf8Printable(QCoreApplication::applicationDirPath()));
            }
        } else if (const auto injection = InjectShellIntegration(
                       spec.Program, spec.Arguments, scripts,
                       QProcessEnvironment::systemEnvironment())) {
            spec.Arguments = injection->Arguments;
            spec.Environment << injection->Environment;
        }
    }
    const QString id =
        QStringLiteral("shell-%1-%2").arg(ShellToken_).arg(++LastShell_);
    auto session =
        Pool_.Spawn(WarmSessionKey{.Agent = SHELL_AGENT, .Session = id}, spec,
                    PtySize{.Columns = columns->value_or(DEFAULT_SIZE.Columns),
                            .Rows = rows->value_or(DEFAULT_SIZE.Rows)});
    if (!session) {
        return rpc::Ready(std::unexpected(InternalError(session.error())));
    }
    Shells_.insert(id, Shell{.Session = *session, .Owner = *connection});
    // Closed comes once, whatever ends it: the shell leaves the list.
    connect(*session, &WarmSession::Closed, this,
            [this, id] { Shells_.remove(id); });
    return rpc::Ready(QJsonObject{{QStringLiteral("id"), id}});
}

QFuture<rpc::Result> SessionChannels::KillShell(const rpc::Call& call) {
    const QJsonValue id = call.Params.toObject().value(QStringLiteral("id"));
    const auto connection = Server_.ConnectionOf(call.Peer);
    const auto shell =
        id.isString() ? Shells_.constFind(id.toString()) : Shells_.cend();
    if (shell == Shells_.cend() || !connection || shell->Owner != *connection) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("shell.kill takes {id}: the id of a shell of this "
                           "connection")));
    }
    Pool_.Hangup(shell->Session, QStringLiteral("killed"));
    return rpc::Ready(QJsonValue());
}

QFuture<rpc::Result> SessionChannels::ListShells(const rpc::Call& call) {
    QJsonArray shells;
    const auto connection = Server_.ConnectionOf(call.Peer);
    for (auto it = Shells_.cbegin(); it != Shells_.cend(); ++it) {
        if (connection && it->Owner == *connection) {
            shells.append(QJsonObject{{QStringLiteral("id"), it.key()}});
        }
    }
    return rpc::Ready(QJsonObject{{QStringLiteral("shells"), shells}});
}

QFuture<rpc::Result> SessionChannels::Resize(const rpc::Call& call) {
    const QJsonObject params = call.Params.toObject();
    const auto number = ToChannel(params.value(QStringLiteral("channel")));
    const auto columns = ToDimension(params.value(QStringLiteral("columns")));
    const auto rows = ToDimension(params.value(QStringLiteral("rows")));
    if (!number || !columns || !rows) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("session.resize takes {channel, columns, rows}: "
                           "a channel number; %1")
                .arg(SizeHint())));
    }
    const auto connection = Server_.ConnectionOf(call.Peer);
    WarmSession* session =
        connection ? SessionOf(*connection, *number) : nullptr;
    if (session == nullptr) {
        return rpc::Ready(
            InvalidParams(QStringLiteral("no channel %1").arg(*number)));
    }
    if (auto resized =
            session->Resize(PtySize{.Columns = *columns, .Rows = *rows});
        !resized) {
        // The size is checked, so this is a closed session or the PTY.
        return rpc::Ready(std::unexpected(InternalError(resized.error())));
    }
    Pool_.Touch(session);
    return rpc::Ready(QJsonValue());
}

QFuture<rpc::Result> SessionChannels::Close(const rpc::Call& call) {
    const auto number =
        ToChannel(call.Params.toObject().value(QStringLiteral("channel")));
    if (!number) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("session.close takes {channel}: a channel number")));
    }
    const auto connection = Server_.ConnectionOf(call.Peer);
    if (!connection || !RemoveChannel(*connection, *number)) {
        return rpc::Ready(
            InvalidParams(QStringLiteral("no channel %1").arg(*number)));
    }
    return rpc::Ready(QJsonValue());
}

QFuture<rpc::Result> SessionChannels::View(const rpc::Call& call) {
    const auto number =
        ToChannel(call.Params.toObject().value(QStringLiteral("channel")));
    if (!number) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("session.view takes {channel}: a channel number")));
    }
    const auto connection = Server_.ConnectionOf(call.Peer);
    WarmSession* session =
        connection ? SessionOf(*connection, *number) : nullptr;
    if (session == nullptr) {
        return rpc::Ready(
            InvalidParams(QStringLiteral("no channel %1").arg(*number)));
    }
    Pool_.Touch(session);
    return rpc::Ready(QJsonValue());
}

QFuture<rpc::Result> SessionChannels::Warm(const rpc::Call& /*call*/) {
    QJsonArray sessions;
    for (const WarmSessionKey& key : Pool_.KeysMostRecentFirst()) {
        sessions.append(QJsonObject{
            {QStringLiteral("agent"), key.Agent},
            {QStringLiteral("id"), key.Session},
        });
    }
    return rpc::Ready(QJsonObject{{QStringLiteral("sessions"), sessions}});
}

void SessionChannels::OnInput(Server::ConnectionId connection,
                              std::uint32_t number, const QByteArray& bytes) {
    WarmSession* session = SessionOf(connection, number);
    if (session == nullptr) {
        return;
    }
    session->Write(bytes);
    Pool_.Touch(session);
}

void SessionChannels::OnSessionClosed(Server::ConnectionId connection,
                                      std::uint32_t number,
                                      const QString& reason) {
    if (!RemoveChannel(connection, number)) {
        return;
    }
    Server_.Notify(connection, QStringLiteral("session.closed"),
                   QJsonObject{
                       {QStringLiteral("channel"), static_cast<qint64>(number)},
                       {QStringLiteral("reason"), reason},
                   });
}

void SessionChannels::OnConnectionClosed(Server::ConnectionId connection) {
    // Closed removes the shell from the map: collect first.
    QList<QPointer<WarmSession>> owned;
    for (const Shell& shell : std::as_const(Shells_)) {
        if (shell.Owner == connection) {
            owned.append(shell.Session);
        }
    }
    for (const QPointer<WarmSession>& session : owned) {
        if (session) {
            Pool_.Hangup(session, QStringLiteral("connection closed"));
        }
    }
    const auto it = Connections_.find(connection);
    if (it == Connections_.end()) {
        return;
    }
    QList<QPointer<WarmSession>> sessions;
    for (const Channel& channel : std::as_const(it->ByNumber)) {
        disconnect(channel.OutputLink);
        disconnect(channel.ClosedLink);
        sessions.append(channel.Session);
    }
    Connections_.erase(it);
    for (const QPointer<WarmSession>& session : sessions) {
        UpdatePause(session);
    }
}

void SessionChannels::UpdatePause(WarmSession* session) {
    if (session == nullptr || session->IsClosed()) {
        return;
    }
    bool congested = false;
    for (auto it = Connections_.cbegin(); it != Connections_.cend(); ++it) {
        if (!Server_.IsCongested(it.key())) {
            continue;
        }
        for (const Channel& channel : it->ByNumber) {
            congested = congested || channel.Session == session;
        }
    }
    session->SetOutputPaused(congested);
}

void SessionChannels::OnSessionRemoved(const QJsonValue& payload) {
    const QJsonObject object = payload.toObject();
    const QJsonValue agent = object.value(QStringLiteral("agent"));
    const QJsonValue id = object.value(QStringLiteral("id"));
    if (!agent.isString() || !id.isString()) {
        return;
    }
    // Closed tells the channels of the session and forgets it.
    Pool_.Evict(
        WarmSessionKey{.Agent = agent.toString(), .Session = id.toString()},
        QStringLiteral("removed"));
}

}  // namespace roost
