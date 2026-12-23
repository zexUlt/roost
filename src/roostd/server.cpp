#include "roostd/server.hpp"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QTimer>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <limits>
#include <memory>
#include <utility>

#include "core/frame.hpp"
#include "core/protocol.hpp"
#include "core/version.hpp"
#include "roostd/bus_subscriptions.hpp"

namespace roost {

namespace {

// What a subscriber gets for an event.
QByteArray EventMessage(qint64 subscription, const QString& name,
                        const QJsonValue& payload) {
    return QJsonDocument(
               QJsonObject{
                   {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                   {QStringLiteral("method"), QStringLiteral("bus.event")},
                   {QStringLiteral("params"),
                    QJsonObject{
                        {QStringLiteral("subscription"), subscription},
                        {QStringLiteral("name"), name},
                        {QStringLiteral("payload"), payload},
                    }},
               })
        .toJson(QJsonDocument::Compact);
}

bool FitsAFrame(qsizetype size) {
    // The length counts the kind byte too.
    return size < static_cast<qsizetype>(MAX_FRAME_LENGTH);
}

}  // namespace

namespace detail {

// One accepted socket: its frame decoder, its handshake state and the bus
// subscriptions it made. Deletes itself when the socket goes away.
class Connection : public QObject {
    Q_OBJECT

public:
    Connection(QLocalSocket* socket, const rpc::Dispatcher& dispatcher,
               EventBus& bus, Server::ConnectionId id,
               std::chrono::milliseconds stallTimeout, QObject* parent)
        : QObject(parent),
          Socket_(socket),
          Dispatcher_(dispatcher),
          Subscriptions_(bus),
          Id_(id) {
        Socket_->setParent(this);
        connect(Socket_, &QLocalSocket::readyRead, this, &Connection::Read);
        connect(Socket_, &QLocalSocket::disconnected, this, &Connection::Shut);
        StallTimer_.setSingleShot(true);
        StallTimer_.setInterval(stallTimeout);
        connect(&StallTimer_, &QTimer::timeout, this, [this] {
            Close(QStringLiteral("the peer does not read its messages"));
        });
        connect(Socket_, &QLocalSocket::bytesWritten, this, [this] {
            if (!Congested_) {
                return;
            }
            if (Socket_->bytesToWrite() <= Server::RESUME_BYTES) {
                Congested_ = false;
                StallTimer_.stop();
                emit Drained();
            } else {
                // Progress: the peer reads, only slowly.
                StallTimer_.start();
            }
        });
    }

    // The subscriptions go with it.
    ~Connection() override = default;

    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Once the server has wired the signals: reads the bytes that came with
    // the connection.
    void Start() { Read(); }

    Server::ConnectionId Id() const { return Id_; }
    bool Greeted() const { return Greeted_; }
    bool IsOpen() const { return !Closed_; }
    bool IsCongested() const { return Congested_; }
    void Greet() { Greeted_ = true; }

    rpc::Result Subscribe(const QJsonValue& params) {
        return Subscriptions_.HandleSubscribe(
            params, [this](EventBus::SubscriptionId id, const QString& name,
                           const QJsonValue& payload) {
                Send(EventMessage(static_cast<qint64>(id), name, payload));
            });
    }

    rpc::Result Unsubscribe(const QJsonValue& params) {
        return Subscriptions_.HandleUnsubscribe(params);
    }

    // A frame of any kind that the caller has made sure fits. False if the
    // connection is closed, now or before.
    bool SendFrame(const QByteArray& frame) {
        if (Closed_) {
            return false;
        }
        Socket_->write(frame);
        if (Socket_->bytesToWrite() > Server::MAX_UNSENT_BYTES) {
            Close(QStringLiteral("the peer does not read its messages"));
        } else if (Socket_->bytesToWrite() > Server::CONGESTED_BYTES) {
            Congested_ = true;
            if (!StallTimer_.isActive()) {
                StallTimer_.start();
            }
        }
        return !Closed_;
    }

signals:
    void InputReceived(std::uint32_t channel, const QByteArray& bytes);
    // The backlog of a congested connection has gone down.
    void Drained();
    // Once, when the connection stops taking frames.
    void Closed();

private:
    void Read() {
        Decoder_.Feed(Socket_->readAll());
        while (!Closed_) {
            std::optional<Frame> frame = Decoder_.Next();
            if (!frame) {
                break;
            }
            if (frame->Kind == EFrameKind::Input) {
                std::optional<ChannelBody> input =
                    DecodeChannelBody(frame->Body);
                if (!input) {
                    Close(QStringLiteral("an input frame without a channel"));
                    return;
                }
                if (Greeted_) {
                    emit InputReceived(input->Channel, input->Bytes);
                }
                continue;
            }
            if (frame->Kind != EFrameKind::Rpc) {
                Close(QStringLiteral("frames of kind %1 are not served")
                          .arg(static_cast<int>(frame->Kind)));
                return;
            }
            // Dropped with the connection if it closes first.
            Dispatcher_.Handle(frame->Body, this)
                .then(this, [this](const QByteArray& response) {
                    if (!response.isEmpty()) {
                        Send(response);
                    }
                });
        }
        if (Decoder_.Failed()) {
            Close(Decoder_.Error());
        }
    }

    void Send(QByteArrayView body) {
        if (Closed_) {
            return;
        }
        const std::optional<QByteArray> frame =
            EncodeFrame(EFrameKind::Rpc, body);
        if (!frame) {
            Close(QStringLiteral("a message of %1 bytes does not fit a frame")
                      .arg(body.size()));
            return;
        }
        SendFrame(*frame);
    }

    // Drops the connection.
    void Close(const QString& reason) {
        if (Closed_) {
            return;
        }
        qWarning(
            "roostd: closing a connection: %s; the client gets a "
            "disconnect",
            qUtf8Printable(reason));
        Shut();
        Socket_->abort();
    }

    // The object goes once control is back in the event loop, so a caller up
    // the stack never sees it vanish.
    void Shut() {
        if (Closed_) {
            return;
        }
        Closed_ = true;
        StallTimer_.stop();
        deleteLater();
        emit Closed();
    }

    QLocalSocket* Socket_;
    const rpc::Dispatcher& Dispatcher_;
    BusSubscriptions Subscriptions_;
    FrameDecoder Decoder_;
    Server::ConnectionId Id_;
    bool Greeted_ = false;
    bool Closed_ = false;
    bool Congested_ = false;
    // Runs while congested; restarted by every write that gets through.
    QTimer StallTimer_;
};

}  // namespace detail

namespace {

using detail::Connection;

using rpc::ToInteger;

rpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        rpc::Error::FromCode(rpc::EErrorCode::InvalidParams, message));
}

rpc::Result NoConnection() {
    return std::unexpected(rpc::Error::FromCode(
        rpc::EErrorCode::InternalError,
        QStringLiteral("Internal error: the call came from no connection")));
}

std::expected<void, Server::SocketProblem> PrepareDirectory(
    const QString& directory) {
    using SocketProblem = Server::SocketProblem;
    const QByteArray path = QFile::encodeName(directory);
    if (::mkdir(path.constData(), S_IRWXU) != 0 && errno != EEXIST) {
        return std::unexpected(
            SocketProblem{QStringLiteral("cannot create %1: %2")
                              .arg(directory, qt_error_string(errno)),
                          false});
    }
    struct stat info{};
    if (::lstat(path.constData(), &info) != 0) {
        return std::unexpected(
            SocketProblem{QStringLiteral("cannot inspect %1: %2")
                              .arg(directory, qt_error_string(errno)),
                          false});
    }
    // lstat, so a symlink planted in place of the directory is refused too.
    if (!S_ISDIR(info.st_mode)) {
        return std::unexpected(SocketProblem{
            QStringLiteral("%1 is not a directory").arg(directory)});
    }
    if (info.st_uid != ::geteuid()) {
        return std::unexpected(SocketProblem{
            QStringLiteral("%1 belongs to another user").arg(directory)});
    }
    if ((info.st_mode & (S_IRWXG | S_IRWXO)) != 0) {
        return std::unexpected(SocketProblem{
            QStringLiteral("%1 is open to other users (mode %2); chmod 700 it")
                .arg(directory)
                .arg(info.st_mode & ACCESSPERMS, 3, 8, QChar(u'0'))});
    }
    return {};
}

}  // namespace

std::optional<uid_t> PeerUid(qintptr descriptor) {
    const int fd = static_cast<int>(descriptor);
#if defined(__APPLE__)
    uid_t uid = 0;
    gid_t gid = 0;
    if (::getpeereid(fd, &uid, &gid) != 0) {
        return std::nullopt;
    }
    return uid;
#else
    ucred credentials{};
    socklen_t length = sizeof(credentials);
    if (::getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &credentials, &length) != 0 ||
        length != sizeof(credentials)) {
        return std::nullopt;
    }
    return credentials.uid;
#endif
}

Server::Server(QObject* parent) : QObject(parent) { RegisterBuiltins(); }

Server::~Server() {
    // The socket file goes before the lock does: a roostd that takes the lock
    // next must not have its fresh socket removed by this one.
    if (Listener_ != nullptr) {
        Listener_->close();
    }
    // Connections use the dispatcher and the bus, which are gone by the time
    // QObject deletes its children.
    qDeleteAll(findChildren<Connection*>(Qt::FindDirectChildrenOnly));
}

std::expected<void, Server::SocketProblem> Server::PrepareSocket(
    const QString& socketPath) {
    if (!QDir::isAbsolutePath(socketPath)) {
        return std::unexpected(SocketProblem{
            QStringLiteral("socket path \"%1\" is not absolute; set "
                           "ROOST_SOCKET to an absolute path, %2")
                .arg(socketPath,
                     QLatin1String(protocol::DAEMON_RESTART_ROOST))});
    }
    constexpr qsizetype maxPath = sizeof(sockaddr_un{}.sun_path) - 1;
    if (QFile::encodeName(socketPath).size() > maxPath) {
        return std::unexpected(SocketProblem{
            QStringLiteral("socket path %1 is longer than %2 bytes; set a "
                           "shorter ROOST_SOCKET, %3")
                .arg(socketPath)
                .arg(maxPath)
                .arg(QLatin1String(protocol::DAEMON_RESTART_ROOST))});
    }
    return PrepareDirectory(QFileInfo(socketPath).absolutePath());
}

std::expected<void, QString> Server::Listen(const QString& socketPath) {
    if (Listener_ != nullptr) {
        return std::unexpected(QStringLiteral("already listening"));
    }
    if (auto ready = PrepareSocket(socketPath); !ready) {
        return std::unexpected(ready.error().Reason);
    }

    const QString lockPath = socketPath + QStringLiteral(".lock");
    auto lock = std::make_unique<QLockFile>(lockPath);
    // Held for the life of the daemon, so age says nothing; a lock whose
    // process is gone is still taken over.
    lock->setStaleLockTime(0);
    if (!lock->tryLock(0)) {
        if (lock->error() == QLockFile::LockFailedError) {
            qint64 pid = 0;
            QString host;
            QString application;
            lock->getLockInfo(&pid, &host, &application);
            return std::unexpected(
                QStringLiteral("another roostd (pid %1) is serving %2")
                    .arg(pid)
                    .arg(socketPath));
        }
        return std::unexpected(QStringLiteral("cannot lock %1").arg(lockPath));
    }

    // Whatever is left at the path belongs to a roostd that died: the lock
    // says no other one runs.
    QLocalServer::removeServer(socketPath);
    auto* listener = new QLocalServer(this);
    listener->setSocketOptions(QLocalServer::UserAccessOption);
    if (!listener->listen(socketPath)) {
        const QString error = listener->errorString();
        delete listener;
        return std::unexpected(
            QStringLiteral("cannot listen on %1: %2").arg(socketPath, error));
    }
    connect(listener, &QLocalServer::newConnection, this, &Server::Accept);
    Lock_ = std::move(lock);
    Listener_ = listener;
    return {};
}

bool Server::Register(const QString& method, rpc::Handler handler) {
    return Dispatcher_.Register(
        method, [handler = std::move(handler)](const rpc::Call& call) {
            const auto* connection = qobject_cast<Connection*>(call.Peer);
            if (connection == nullptr || !connection->Greeted()) {
                return rpc::Ready(std::unexpected(
                    protocol::MakeError(protocol::EErrorCode::HandshakeRequired,
                                        QStringLiteral("call hello first"))));
            }
            return handler(call);
        });
}

Connection* Server::OpenConnection(ConnectionId connection) const {
    Connection* open = Connections_.value(connection, nullptr);
    return open != nullptr && open->IsOpen() ? open : nullptr;
}

std::optional<Server::ConnectionId> Server::ConnectionOf(
    const QObject* peer) const {
    const auto* connection = qobject_cast<const Connection*>(peer);
    if (connection == nullptr || connection->parent() != this ||
        !connection->IsOpen()) {
        return std::nullopt;
    }
    return connection->Id();
}

bool Server::SendToChannel(ConnectionId connection, EFrameKind kind,
                           std::uint32_t channel, QByteArrayView bytes) {
    Connection* open = OpenConnection(connection);
    if (open == nullptr) {
        return false;
    }
    const std::optional<QByteArray> frame =
        EncodeChannelFrame(kind, channel, bytes);
    return frame && open->SendFrame(*frame);
}

bool Server::IsCongested(ConnectionId connection) const {
    const Connection* open = OpenConnection(connection);
    return open != nullptr && open->IsCongested();
}

bool Server::Notify(ConnectionId connection, const QString& method,
                    const QJsonValue& params) {
    Connection* open = OpenConnection(connection);
    if (open == nullptr) {
        return false;
    }
    const std::optional<QByteArray> frame = EncodeFrame(
        EFrameKind::Rpc,
        QJsonDocument(QJsonObject{
                          {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                          {QStringLiteral("method"), method},
                          {QStringLiteral("params"), params},
                      })
            .toJson(QJsonDocument::Compact));
    return frame && open->SendFrame(*frame);
}

qsizetype Server::ConnectionCount() const {
    return findChildren<Connection*>(Qt::FindDirectChildrenOnly).size();
}

void Server::Accept() {
    while (QLocalSocket* socket = Listener_->nextPendingConnection()) {
        const std::optional<uid_t> uid = PeerUid(socket->socketDescriptor());
        if (!uid || *uid != ::geteuid()) {
            qWarning(
                "roostd: refused a connection from uid %lld: only the "
                "user of the daemon may connect; the client gets a "
                "disconnect",
                uid ? static_cast<long long>(*uid) : -1LL);
            socket->abort();
            socket->deleteLater();
            continue;
        }
        const ConnectionId id = NextConnectionId_++;
        auto* connection =
            new Connection(socket, Dispatcher_, Bus_, id, StallTimeout_, this);
        Connections_.insert(id, connection);
        connect(connection, &Connection::InputReceived, this,
                [this, id](std::uint32_t channel, const QByteArray& bytes) {
                    emit InputReceived(id, channel, bytes);
                });
        connect(connection, &Connection::Drained, this,
                [this, id] { emit ConnectionDrained(id); });
        connect(connection, &Connection::Closed, this, [this, id] {
            Connections_.remove(id);
            // Not from inside a send of the layer above.
            QMetaObject::invokeMethod(
                this, [this, id] { emit ConnectionClosed(id); },
                Qt::QueuedConnection);
        });
        connection->Start();
    }
}

// The longest id makes the longest message.
bool Server::EventFitsAFrame(const QString& name, const QJsonValue& payload) {
    return FitsAFrame(
        EventMessage(std::numeric_limits<qint64>::max(), name, payload).size());
}

// Numeric ids pass through a double: the longest one makes the longest
// response.
bool Server::AnswerFitsAFrame(const QJsonValue& result) {
    return FitsAFrame(
        QJsonDocument(
            QJsonObject{
                {QStringLiteral("jsonrpc"), QStringLiteral("2.0")},
                {QStringLiteral("id"), std::numeric_limits<double>::lowest()},
                {QStringLiteral("result"), result},
            })
            .toJson(QJsonDocument::Compact)
            .size());
}

void Server::RegisterBuiltins() {
    const bool registered =
        Dispatcher_.Register(
            QStringLiteral("hello"),
            [](const rpc::Call& call) {
                auto* connection = qobject_cast<Connection*>(call.Peer);
                if (connection == nullptr) {
                    return rpc::Ready(NoConnection());
                }
                const QJsonObject params = call.Params.toObject();
                const std::optional<qint64> version =
                    ToInteger(params.value(QStringLiteral("protocol")));
                const QJsonValue ghosttyVt =
                    params.value(QStringLiteral("ghosttyVt"));
                if (!version || !ghosttyVt.isString()) {
                    return rpc::Ready(InvalidParams(QStringLiteral(
                        "hello takes {protocol: integer, ghosttyVt: string}")));
                }
                const QString ours = QString::fromStdString(GhosttyVtVersion());
                QJsonObject answer{
                    {QStringLiteral("protocol"), protocol::VERSION},
                    {QStringLiteral("ghosttyVt"), ours},
                };
                if (*version != protocol::VERSION ||
                    ghosttyVt.toString() != ours) {
                    return rpc::Ready(std::unexpected(protocol::MakeError(
                        protocol::EErrorCode::VersionMismatch,
                        QStringLiteral("roostd speaks protocol %1 with "
                                       "libghostty-vt %2; restart roostd")
                            .arg(protocol::VERSION)
                            .arg(ours),
                        answer)));
                }
                connection->Greet();
                answer.insert(QStringLiteral("roostd"),
                              QString::fromStdString(VersionString()));
                return rpc::Ready(answer);
            }) &&
        Register(QStringLiteral("bus.subscribe"),
                 [](const rpc::Call& call) {
                     return rpc::Ready(
                         qobject_cast<Connection*>(call.Peer)->Subscribe(
                             call.Params));
                 }) &&
        Register(QStringLiteral("bus.unsubscribe"),
                 [](const rpc::Call& call) {
                     return rpc::Ready(
                         qobject_cast<Connection*>(call.Peer)->Unsubscribe(
                             call.Params));
                 }) &&
        Register(QStringLiteral("bus.publish"), [this](const rpc::Call& call) {
            const QJsonObject params = call.Params.toObject();
            const QJsonValue name = params.value(QStringLiteral("name"));
            const QJsonValue given = params.value(QStringLiteral("payload"));
            const QJsonValue payload =
                given.isUndefined() ? QJsonValue() : given;
            if (!name.isString() || !EventBus::IsValidName(name.toString())) {
                return rpc::Ready(InvalidParams(QStringLiteral(
                    "bus.publish takes {name, payload}: a dot-separated event "
                    "name and any JSON value")));
            }
            // Refused here rather than dropping the subscribers it would not
            // reach.
            if (!EventFitsAFrame(name.toString(), payload)) {
                return rpc::Ready(InvalidParams(QStringLiteral(
                    "bus.publish: the event does not fit a frame")));
            }
            Bus_.Publish(name.toString(), payload);
            return rpc::Ready(QJsonValue());
        });
    Q_ASSERT(registered);
    Q_UNUSED(registered);
}

}  // namespace roost

#include "server.moc"
