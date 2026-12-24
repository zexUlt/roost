#include "roostd/session_channels.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFuture>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QPromise>
#include <QTimer>

#include <algorithm>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "core/frame.hpp"
#include "core/login_shell.hpp"
#include "core/rpc.hpp"
#include "core/version.hpp"
#include "roostd/adapter_bridge.hpp"
#include "roostd/plugins.hpp"
#include "roostd/shell_integration.hpp"

namespace roost {

namespace {

constexpr PtySize DEFAULT_SIZE{};

const QString SHELL_AGENT = QStringLiteral("shell");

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

// The most a paste may be, in UTF-8.
constexpr qsizetype MAX_PASTE_BYTES = 256 * 1024;
// The most the text of a whenShown may be, in UTF-8.
constexpr qsizetype MAX_WHEN_SHOWN_BYTES = 256;

// The text of a whenShown: of MAX_WHEN_SHOWN_BYTES at most, without control
// characters, and not of spaces alone, which every row would show.
bool IsScreenText(const QJsonValue& value) {
    const QString text = value.toString();
    return !text.simplified().isEmpty() &&
           text.toUtf8().size() <= MAX_WHEN_SHOWN_BYTES &&
           std::ranges::none_of(text, [](QChar c) {
               return c.category() == QChar::Other_Control;
           });
}

}  // namespace

struct SessionChannels::SendRequest {
    WarmSessionKey Key;
    std::optional<QString> Paste;
    std::vector<EKey> Keys;
    std::optional<QString> WhenShown;
};

struct SessionChannels::PendingSend {
    QPromise<rpc::Result> Promise;
    SendRequest Request;
    // Set by whatever settles the promise first; the others stop.
    bool Done = false;

    void Settle(rpc::Result result) {
        if (!std::exchange(Done, true)) {
            Promise.addResult(std::move(result));
            Promise.finish();
        }
    }
};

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

    const bool serving =
        Server_.Register(QStringLiteral("session.send"),
                         [self](const rpc::Call& call) -> QFuture<rpc::Result> {
                             if (!self) {
                                 return rpc::Ready(Gone());
                             }
                             return self->Send(call.Params, nullptr);
                         });
    const bool servingBackends = Plugins_.ServeBackendsAsync(
        QStringLiteral("session.send"),
        [self](const QString& pluginId,
               const QJsonValue& params) -> QFuture<rpc::Result> {
            if (!self) {
                return rpc::Ready(Gone());
            }
            return self->Send(params, &pluginId);
        });
    Q_ASSERT(serving);
    Q_ASSERT(servingBackends);
    Q_UNUSED(serving);
    Q_UNUSED(servingBackends);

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

QFuture<rpc::Result> SessionChannels::Send(const QJsonValue& params,
                                           const QString* plugin) {
    const QJsonObject object = params.toObject();
    const QJsonValue agent = object.value(QStringLiteral("agent"));
    const QJsonValue session = object.value(QStringLiteral("session"));
    const QJsonValue paste = object.value(QStringLiteral("paste"));
    const QJsonValue whenShown = object.value(QStringLiteral("whenShown"));
    // Its keys are inside it: a roostd that does not know it finds nothing to
    // send, and does not press them without the condition.
    const QJsonValue keys = whenShown.isUndefined()
                                ? object.value(QStringLiteral("keys"))
                                : whenShown[QStringLiteral("keys")];
    SendRequest request;
    bool valid = agent.isString() && session.isString() &&
                 (paste.isUndefined() || paste.isString()) &&
                 (keys.isUndefined() || keys.isArray()) &&
                 (whenShown.isUndefined() ||
                  (paste.isUndefined() && !object.contains("keys") &&
                   IsScreenText(whenShown[QStringLiteral("text")])));
    if (valid) {
        request.Key = WarmSessionKey{.Agent = agent.toString(),
                                     .Session = session.toString()};
        if (paste.isString()) {
            request.Paste = paste.toString();
            valid = !request.Paste->contains(QChar(0)) &&
                    request.Paste->toUtf8().size() <= MAX_PASTE_BYTES;
        }
        for (const QJsonValue& key : keys.toArray()) {
            if (key == QJsonValue(QStringLiteral("Enter"))) {
                request.Keys.push_back(EKey::Enter);
            } else if (key == QJsonValue(QStringLiteral("Escape"))) {
                request.Keys.push_back(EKey::Escape);
            } else {
                valid = false;
            }
        }
        valid = valid && (request.Paste || !request.Keys.empty());
        if (!whenShown.isUndefined()) {
            request.WhenShown = whenShown[QStringLiteral("text")].toString();
        }
    }
    if (!valid) {
        return rpc::Ready(InvalidParams(
            QStringLiteral("session.send takes {agent, session, paste?, "
                           "keys?, whenShown?}: the agent and the session are "
                           "strings, paste is a string without NUL of at most "
                           "%1 bytes, keys an array of Enter and Escape, and "
                           "there is a paste or a key; whenShown is {text, "
                           "keys} in place of paste and keys, its text not "
                           "blank, without control characters and of at most "
                           "%2 bytes")
                .arg(MAX_PASTE_BYTES)
                .arg(MAX_WHEN_SHOWN_BYTES)));
    }
    if (request.Key.Agent == SHELL_AGENT) {
        return rpc::Ready(
            InvalidParams(QStringLiteral("session.send does not take shells")));
    }
    if (plugin != nullptr) {
        const PluginManifest* owner =
            Plugins_.Registry().AgentOwner(request.Key.Agent);
        if (owner == nullptr || owner->Id != *plugin) {
            return rpc::Ready(InvalidParams(
                QStringLiteral("agent %1 is not an agent of plugin %2")
                    .arg(request.Key.Agent, *plugin)));
        }
    }

    auto send = std::make_shared<PendingSend>();
    send->Request = std::move(request);
    send->Promise.start();
    QFuture<rpc::Result> answer = send->Promise.future();
    // One at a time per session, in the order they came: a request that has
    // to wait (for mode 2004, for an attach) holds back those after it.
    auto& queue = SendQueues_[send->Request.Key];
    queue.push_back(send);
    if (queue.size() == 1) {
        StartSend(send);
    }
    return answer;
}

void SessionChannels::StartSend(const std::shared_ptr<PendingSend>& send) {
    const WarmSessionKey& key = send->Request.Key;
    if (WarmSession* warm = Pool_.Find(key)) {
        Deliver(send, warm);
        return;
    }
    // Keys alone would resume a stopped session with an Escape.
    if (!send->Request.Paste) {
        FinishSend(send, std::unexpected(InternalError(
                             QStringLiteral("session is not running"))));
        return;
    }
    AdapterBridge* bridge = Plugins_.BridgeOf(key.Agent);
    if (bridge == nullptr) {
        FinishSend(
            send,
            InvalidParams(
                QStringLiteral("no plugin serves agent %1").arg(key.Agent)));
        return;
    }
    // From the event loop, as in Open: the adapter may answer at once.
    bridge->AttachCommand(key.Session)
        .then(QtFuture::Launch::Sync,
              [self = QPointer<SessionChannels>(this), send](
                  const AdapterBridge::Answer<std::optional<PtySpec>>& attach) {
                  if (!self) {
                      return;
                  }
                  QMetaObject::invokeMethod(
                      self.data(),
                      [self, send, attach] {
                          const WarmSessionKey& key = send->Request.Key;
                          if (!attach) {
                              self->FinishSend(send,
                                               std::unexpected(attach.error()));
                              return;
                          }
                          if (!attach->has_value()) {
                              self->FinishSend(
                                  send,
                                  InvalidParams(
                                      QStringLiteral("session %1 of agent %2 "
                                                     "cannot be attached to")
                                          .arg(key.Session, key.Agent)));
                              return;
                          }
                          // Warm by now if another request attached first.
                          WarmSession* session = self->Pool_.Find(key);
                          if (session == nullptr) {
                              auto opened =
                                  self->Pool_.Open(key, **attach, DEFAULT_SIZE);
                              if (!opened) {
                                  self->FinishSend(
                                      send, std::unexpected(
                                                InternalError(opened.error())));
                                  return;
                              }
                              session = *opened;
                          }
                          self->Deliver(send, session);
                      },
                      Qt::QueuedConnection);
              });
}

void SessionChannels::FinishSend(const std::shared_ptr<PendingSend>& send,
                                 rpc::Result result, bool failQueue) {
    if (send->Done) {
        return;
    }
    send->Settle(result);
    const auto it = SendQueues_.find(send->Request.Key);
    if (it == SendQueues_.end()) {
        return;
    }
    it->pop_front();
    if (failQueue) {
        for (const auto& waiting : *it) {
            waiting->Settle(result);
        }
        it->clear();
    }
    if (it->empty()) {
        SendQueues_.erase(it);
        return;
    }
    // May settle the next one at once and come back here.
    const auto next = it->front();
    StartSend(next);
}

void SessionChannels::Deliver(const std::shared_ptr<PendingSend>& send,
                              WarmSession* session) {
    if (!send->Request.Paste || session->BracketedPaste()) {
        FinishSend(send, WriteSend(send->Request, session));
        return;
    }
    // Checked after each chunk of output, not by the clock; the timer is only
    // the limit. The waiter goes once the request is settled.
    auto* waiter = new QObject(this);
    auto* timer = new QTimer(waiter);
    timer->setSingleShot(true);
    const auto settle = [this, send, waiter](rpc::Result result,
                                             bool failQueue = false) {
        waiter->deleteLater();
        FinishSend(send, std::move(result), failQueue);
    };
    connect(session, &WarmSession::Output, waiter,
            [this, send, session, settle] {
                if (!send->Done && session->BracketedPaste()) {
                    settle(WriteSend(send->Request, session));
                }
            });
    connect(session, &WarmSession::Closed, waiter, [settle] {
        settle(std::unexpected(
                   InternalError(QStringLiteral("the session is closed"))),
               true);
    });
    connect(timer, &QTimer::timeout, waiter, [settle] {
        settle(std::unexpected(
            InternalError(QStringLiteral("session is not ready for input"))));
    });
    timer->start(PasteReadyTimeout_);
}

rpc::Result SessionChannels::WriteSend(const SendRequest& request,
                                       WarmSession* session) {
    if (session->IsClosed()) {
        return std::unexpected(
            InternalError(QStringLiteral("the session is closed")));
    }
    // Checked in the same synchronous step as the write below: no output can
    // change the terminal in between.
    if (request.WhenShown && !session->ScreenShows(*request.WhenShown)) {
        return std::unexpected(rpc::Error::FromCode(
            rpc::EErrorCode::InternalError,
            QStringLiteral("the screen does not show the text of whenShown"),
            QJsonObject{{"notShown", true}}));
    }
    // Encoded before anything is written: a failure sends nothing.
    QByteArray paste;
    if (request.Paste) {
        auto encoded = VtTerminal::EncodePaste(*request.Paste, true);
        if (!encoded) {
            return std::unexpected(InternalError(encoded.error()));
        }
        paste = *encoded;
    }
    QByteArray keys;
    for (const EKey key : request.Keys) {
        auto encoded = session->EncodeKey(key);
        if (!encoded) {
            return std::unexpected(InternalError(encoded.error()));
        }
        keys.append(*encoded);
    }
    // One write: a paste with its Enter is not pulled apart here, as an Enter
    // on its own would approve a permission prompt that opened meanwhile.
    session->Write(paste + keys);
    Pool_.Touch(session);
    return QJsonValue();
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
        argv = {LoginShell(PasswdShell_(), qEnvironmentVariable("SHELL")),
                QStringLiteral("-l")};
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
