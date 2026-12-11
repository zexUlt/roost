#include "terminal/io_thread.hpp"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonObject>
#include <QMetaObject>
#include <QPromise>
#include <QtLogging>

#include <limits>
#include <optional>
#include <unordered_set>
#include <utility>

#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "core/vt_terminal.hpp"

namespace roost {

namespace {

// The agent of the shells of shell.spawn (session_channels.hpp).
const QString SHELL_AGENT = QStringLiteral("shell");

template <typename TResult>
using SharedPromise = std::shared_ptr<QPromise<TResult>>;

template <typename TResult>
SharedPromise<TResult> NewPromise() {
    auto promise = std::make_shared<QPromise<TResult>>();
    promise->start();
    return promise;
}

template <typename TResult>
void Settle(QPromise<TResult>& promise, TResult result) {
    promise.addResult(std::move(result));
    promise.finish();
}

rpc::Error Lost(const QString& reason) {
    return protocol::MakeError(protocol::EErrorCode::ConnectionLost, reason);
}

rpc::Error Internal(QString message) {
    return rpc::Error::FromCode(rpc::EErrorCode::InternalError,
                                std::move(message));
}

}  // namespace

// Lives in the IO thread and owns everything that is touched there: the
// client, the sessions and the channels waiting for their snapshot. Its
// methods run only in that thread.
class IoThread::Worker : public QObject {
public:
    explicit Worker(IoThread& owner) : Owner_(owner) {}

    void Connect(const SharedPromise<rpc::Result>& promise,
                 const QString& socketPath) {
        Reset(QStringLiteral("reconnecting"));
        Rpc_ = std::make_unique<RpcClient>();
        connect(Rpc_.get(), &RpcClient::OutputReceived, this,
                &Worker::OnOutput);
        connect(Rpc_.get(), &RpcClient::SnapshotReceived, this,
                &Worker::OnSnapshot);
        connect(Rpc_.get(), &RpcClient::NotificationReceived, this,
                &Worker::OnNotification);
        connect(Rpc_.get(), &RpcClient::Disconnected, this,
                &Worker::OnDisconnected);
        // The future finishes inside the socket handler of the client, which
        // is why a continuation without a context is used: it runs there and
        // then, not later through the event loop.
        Rpc_->Connect(socketPath).then([this, promise](rpc::Result hello) {
            Deliver(promise, std::move(hello));
        });
    }

    void Open(const SharedPromise<OpenResult>& promise, const QString& agent,
              const QString& session, std::optional<OpenSize> size) {
        if (!Rpc_) {
            Deliver(promise, OpenResult(std::unexpected(NotConnected())));
            return;
        }
        // The answer {channel} is processed at once, in the same pass over
        // the socket as the snapshot frame behind it (design.md §4), so the
        // channel is registered before its snapshot is read.
        QJsonObject params{{QStringLiteral("agent"), agent},
                           {QStringLiteral("session"), session}};
        if (size) {
            params.insert(QStringLiteral("columns"), size->first);
            params.insert(QStringLiteral("rows"), size->second);
        }
        Rpc_->Request(QStringLiteral("session.open"), params)
            .then([this, promise,
                   shell = agent == SHELL_AGENT](rpc::Result answer) {
                OnOpenAnswer(promise, answer, shell);
            });
    }

    void SetShellScrollback(std::size_t lines) {
        ShellScrollback_ = lines;
        for (const auto& [channel, entry] : Sessions_) {
            if (ShellChannels_.contains(channel)) {
                ApplyScrollback(channel, *entry.Session, lines);
                MarkUpdated(channel, entry);
            }
        }
    }

    void SendInput(std::uint32_t channel, const QByteArray& bytes) {
        if (Rpc_) {
            Rpc_->SendInput(channel, bytes);
        }
    }

    void SetColors(const TerminalColors& colors) {
        Colors_ = colors;
        for (const auto& [channel, entry] : Sessions_) {
            {
                const auto lock = entry.Session->Lock();
                if (const auto set = entry.Session->SetColors(lock, colors);
                    !set) {
                    qWarning(
                        "channel %u: cannot set the colours: %s; the terminal "
                        "keeps its colours",
                        channel, qPrintable(set.error()));
                }
            }
            MarkUpdated(channel, entry);
        }
    }

    void Resize(const SharedPromise<rpc::Result>& promise,
                std::uint32_t channel, quint16 columns, quint16 rows) {
        if (!Rpc_) {
            Deliver(promise, rpc::Result(std::unexpected(NotConnected())));
            return;
        }
        // The same bounds as the terminals; checked first, so that roostd's
        // PTY and the local terminal never end up at different sizes.
        if (columns < 1 || rows < 1 || columns > VtTerminal::MAX_SIZE ||
            rows > VtTerminal::MAX_SIZE) {
            Deliver(promise,
                    rpc::Result(std::unexpected(rpc::Error::FromCode(
                        rpc::EErrorCode::InvalidParams,
                        QStringLiteral(
                            "the size must be from 1 to %1 columns and rows")
                            .arg(VtTerminal::MAX_SIZE)))));
            return;
        }
        Rpc_->Request(QStringLiteral("session.resize"),
                      QJsonObject{{QStringLiteral("channel"),
                                   static_cast<qint64>(channel)},
                                  {QStringLiteral("columns"), columns},
                                  {QStringLiteral("rows"), rows}})
            .then([this, promise, channel, columns, rows](rpc::Result answer) {
                if (answer) {
                    const auto it = Sessions_.find(channel);
                    if (it != Sessions_.end()) {
                        const auto resized = Resized(it->second, columns, rows);
                        if (!resized) {
                            Deliver(promise, rpc::Result(std::unexpected(
                                                 Internal(resized.error()))));
                            return;
                        }
                        MarkUpdated(channel, it->second);
                    }
                }
                Deliver(promise, std::move(answer));
            });
    }

    void Close(const SharedPromise<rpc::Result>& promise,
               std::uint32_t channel) {
        if (!Rpc_) {
            Deliver(promise, rpc::Result(std::unexpected(NotConnected())));
            return;
        }
        Rpc_->Request(QStringLiteral("session.close"),
                      QJsonObject{{QStringLiteral("channel"),
                                   static_cast<qint64>(channel)}})
            .then([this, promise, channel](rpc::Result answer) {
                // Whatever roostd said, the channel is not used any more.
                Forget(channel);
                Deliver(promise, std::move(answer));
            });
    }

    void Request(const SharedPromise<rpc::Result>& promise,
                 const QString& method, const QJsonValue& params) {
        if (!Rpc_) {
            Deliver(promise, rpc::Result(std::unexpected(NotConnected())));
            return;
        }
        Rpc_->Request(method, params).then([this, promise](rpc::Result answer) {
            Deliver(promise, std::move(answer));
        });
    }

    // Closes the connection and fails everything that waits for it.
    void Reset(const QString& reason) {
        if (!Rpc_) {
            return;
        }
        // Nobody hears the client from here on, but its futures still finish.
        Rpc_->disconnect(this);
        Rpc_->Disconnect();
        FailAll(reason);
        Rpc_.reset();
    }

private:
    // Finishes the future in the GUI thread, through the same queue that
    // carries the signals: an event heard before the answer is delivered
    // before a continuation of the future runs. Called in the IO thread.
    template <typename TResult>
    void Deliver(const SharedPromise<TResult>& promise, TResult result) {
        QMetaObject::invokeMethod(
            &Owner_,
            [promise, result = std::move(result)]() mutable {
                Settle(*promise, std::move(result));
            },
            Qt::QueuedConnection);
    }

    struct Entry {
        std::shared_ptr<TerminalSession> Session;
        // Set while an Updated is in flight; see IoThread::AcknowledgeUpdate.
        std::shared_ptr<std::atomic<bool>> UpdatePending;
    };

    static rpc::Error NotConnected() {
        return Lost(QStringLiteral("not connected to roostd"));
    }

    static std::expected<void, QString> Resized(const Entry& entry,
                                                quint16 columns, quint16 rows) {
        const auto lock = entry.Session->Lock();
        return entry.Session->Resize(lock, columns, rows);
    }

    static void ApplyScrollback(std::uint32_t channel, TerminalSession& session,
                                std::size_t lines) {
        const auto lock = session.Lock();
        if (const auto set = session.SetScrollbackLines(lock, lines); !set) {
            qWarning(
                "channel %u: cannot set the scrollback: %s; the terminal "
                "keeps its limit",
                channel, qPrintable(set.error()));
        }
    }

    void OnOpenAnswer(const SharedPromise<OpenResult>& promise,
                      const rpc::Result& answer, bool shell) {
        if (!answer) {
            Deliver(promise, OpenResult(std::unexpected(answer.error())));
            return;
        }
        const auto channel =
            rpc::ToInteger(answer->toObject().value(QStringLiteral("channel")));
        if (!channel || *channel <= 0 ||
            *channel > std::numeric_limits<std::uint32_t>::max()) {
            Deliver(promise, OpenResult(std::unexpected(Internal(QStringLiteral(
                                 "session.open answered no channel")))));
            return;
        }
        Opening_.insert_or_assign(static_cast<std::uint32_t>(*channel),
                                  promise);
        if (shell) {
            ShellChannels_.insert(static_cast<std::uint32_t>(*channel));
        }
    }

    void OnSnapshot(std::uint32_t channel, const QByteArray& bytes) {
        const auto opening = Opening_.find(channel);
        if (opening == Opening_.end()) {
            qWarning(
                "snapshot for channel %u, which is not being opened; the "
                "snapshot is dropped",
                channel);
            return;
        }
        const SharedPromise<OpenResult> promise = std::move(opening->second);
        Opening_.erase(opening);

        auto session = TerminalSession::FromSnapshot(bytes);
        if (!session) {
            Deliver(promise,
                    OpenResult(std::unexpected(Internal(
                        QStringLiteral("cannot restore the snapshot: ") +
                        session.error()))));
            // roostd would go on streaming into a channel nobody reads.
            Rpc_->Request(QStringLiteral("session.close"),
                          QJsonObject{{QStringLiteral("channel"),
                                       static_cast<qint64>(channel)}});
            return;
        }
        if (Colors_) {
            const auto lock = (*session)->Lock();
            if (const auto set = (*session)->SetColors(lock, *Colors_); !set) {
                qWarning(
                    "channel %u: cannot set the colors: %s; the terminal keeps "
                    "its colors",
                    channel, qPrintable(set.error()));
            }
        }
        if (ShellScrollback_ && ShellChannels_.contains(channel)) {
            ApplyScrollback(channel, **session, *ShellScrollback_);
        }
        Entry entry{
            .Session = std::shared_ptr<TerminalSession>(std::move(*session)),
            // Pending from the start: no Updated until the opener's first
            // AcknowledgeUpdate, so the GUI never hears of a channel it has
            // not yet been given.
            .UpdatePending = std::make_shared<std::atomic<bool>>(true),
        };
        {
            const std::scoped_lock lock(Owner_.AckMutex_);
            Owner_.Acks_.insert_or_assign(channel, entry.UpdatePending);
        }
        Sessions_.insert_or_assign(channel, entry);
        Deliver(promise, OpenResult(OpenedSession{
                             .Channel = channel,
                             .Session = entry.Session,
                         }));
    }

    void OnOutput(std::uint32_t channel, const QByteArray& bytes) {
        const auto it = Sessions_.find(channel);
        if (it == Sessions_.end()) {
            // roostd sends the snapshot of a channel before any of its output
            // (design.md §4), and the answer that makes the channel known is
            // processed before both. Output for an unknown channel is a
            // protocol violation, or the tail of a channel that was closed or
            // ended: there is no terminal to give it to, so it is dropped. Not
            // a failure that needs action: a debug line.
            qDebug("output for channel %u, which has no session", channel);
            return;
        }
        {
            const auto lock = it->second.Session->Lock();
            it->second.Session->Write(lock, bytes);
        }
        MarkUpdated(channel, it->second);
    }

    void OnNotification(const QString& method, const QJsonValue& params,
                        const QByteArray& frame) {
        if (method != QStringLiteral("session.closed")) {
            emit Owner_.Notified(method, params, frame);
            return;
        }
        const QJsonObject object = params.toObject();
        const auto channel =
            rpc::ToInteger(object.value(QStringLiteral("channel")));
        if (!channel || *channel <= 0 ||
            *channel > std::numeric_limits<std::uint32_t>::max()) {
            qWarning("session.closed without a channel; the event is dropped");
            return;
        }
        const auto number = static_cast<std::uint32_t>(*channel);
        const QString reason =
            object.value(QStringLiteral("reason")).toString();
        const auto opening = Opening_.find(number);
        if (opening != Opening_.end()) {
            const SharedPromise<OpenResult> promise =
                std::move(opening->second);
            Opening_.erase(opening);
            Deliver(promise,
                    OpenResult(std::unexpected(Internal(
                        QStringLiteral("the session closed: ") + reason))));
        }
        // A channel that never reached the GUI (still opening, or failed to
        // open) is not announced.
        if (Sessions_.contains(number)) {
            Forget(number);
            emit Owner_.Closed(number, reason);
        }
    }

    void OnDisconnected(const QString& reason) {
        FailAll(reason);
        emit Owner_.Disconnected(reason);
    }

    // At most one Updated in flight per channel.
    void MarkUpdated(std::uint32_t channel, const Entry& entry) {
        if (!entry.UpdatePending->exchange(true)) {
            emit Owner_.Updated(channel);
        }
    }

    void Forget(std::uint32_t channel) {
        Sessions_.erase(channel);
        ShellChannels_.erase(channel);
        const std::scoped_lock lock(Owner_.AckMutex_);
        Owner_.Acks_.erase(channel);
    }

    void FailAll(const QString& reason) {
        auto opening = std::exchange(Opening_, {});
        for (auto& [channel, promise] : opening) {
            Deliver(promise, OpenResult(std::unexpected(Lost(reason))));
        }
        Sessions_.clear();
        ShellChannels_.clear();
        const std::scoped_lock lock(Owner_.AckMutex_);
        Owner_.Acks_.clear();
    }

    IoThread& Owner_;
    std::unique_ptr<RpcClient> Rpc_;
    // Channels that were answered and wait for their snapshot.
    std::unordered_map<std::uint32_t, SharedPromise<OpenResult>> Opening_;
    std::unordered_map<std::uint32_t, Entry> Sessions_;
    // What SetColors was last given; kept over a reconnect.
    std::optional<TerminalColors> Colors_;
    // What SetShellScrollback was last given; kept over a reconnect.
    std::optional<std::size_t> ShellScrollback_;
    // The channels of shells.
    std::unordered_set<std::uint32_t> ShellChannels_;
};

IoThread::IoThread(QObject* parent)
    : QObject(parent), Worker_(std::make_unique<Worker>(*this)) {
    Thread_.setObjectName(QStringLiteral("roost-io"));
    Worker_->moveToThread(&Thread_);
    Thread_.start();
}

IoThread::~IoThread() { Stop(); }

template <typename TFn>
bool IoThread::Post(TFn&& fn) {
    if (!Worker_) {
        return false;
    }
    Worker* worker = Worker_.get();
    QMetaObject::invokeMethod(
        worker, [worker, fn = std::forward<TFn>(fn)]() mutable { fn(*worker); },
        Qt::QueuedConnection);
    return true;
}

QFuture<rpc::Result> IoThread::Connect(const QString& socketPath) {
    auto promise = NewPromise<rpc::Result>();
    const QFuture<rpc::Result> future = promise->future();
    if (!Post([promise, socketPath](Worker& worker) {
            worker.Connect(promise, socketPath);
        })) {
        Settle(*promise, rpc::Result(std::unexpected(Lost(
                             QStringLiteral("the IO thread is stopped")))));
    }
    return future;
}

QFuture<OpenResult> IoThread::Open(const QString& agent, const QString& session,
                                   quint16 columns, quint16 rows) {
    return OpenWith(agent, session, OpenSize{columns, rows});
}

QFuture<OpenResult> IoThread::Open(const QString& agent,
                                   const QString& session) {
    return OpenWith(agent, session, std::nullopt);
}

QFuture<OpenResult> IoThread::OpenWith(const QString& agent,
                                       const QString& session,
                                       std::optional<OpenSize> size) {
    auto promise = NewPromise<OpenResult>();
    const QFuture<OpenResult> future = promise->future();
    if (!Post([promise, agent, session, size](Worker& worker) {
            worker.Open(promise, agent, session, size);
        })) {
        Settle(*promise, OpenResult(std::unexpected(Lost(
                             QStringLiteral("the IO thread is stopped")))));
    }
    return future;
}

void IoThread::SendInput(std::uint32_t channel, const QByteArray& bytes) {
    Post(
        [channel, bytes](Worker& worker) { worker.SendInput(channel, bytes); });
}

void IoThread::SetColors(const TerminalColors& colors) {
    Post([colors](Worker& worker) { worker.SetColors(colors); });
}

void IoThread::SetShellScrollback(std::size_t lines) {
    Post([lines](Worker& worker) { worker.SetShellScrollback(lines); });
}

QFuture<rpc::Result> IoThread::Resize(std::uint32_t channel, quint16 columns,
                                      quint16 rows) {
    auto promise = NewPromise<rpc::Result>();
    const QFuture<rpc::Result> future = promise->future();
    if (!Post([promise, channel, columns, rows](Worker& worker) {
            worker.Resize(promise, channel, columns, rows);
        })) {
        Settle(*promise, rpc::Result(std::unexpected(Lost(
                             QStringLiteral("the IO thread is stopped")))));
    }
    return future;
}

QFuture<rpc::Result> IoThread::Close(std::uint32_t channel) {
    auto promise = NewPromise<rpc::Result>();
    const QFuture<rpc::Result> future = promise->future();
    if (!Post([promise, channel](Worker& worker) {
            worker.Close(promise, channel);
        })) {
        Settle(*promise, rpc::Result(std::unexpected(Lost(
                             QStringLiteral("the IO thread is stopped")))));
    }
    return future;
}

QFuture<rpc::Result> IoThread::Request(const QString& method,
                                       const QJsonValue& params) {
    auto promise = NewPromise<rpc::Result>();
    const QFuture<rpc::Result> future = promise->future();
    if (!Post([promise, method, params](Worker& worker) {
            worker.Request(promise, method, params);
        })) {
        Settle(*promise, rpc::Result(std::unexpected(Lost(
                             QStringLiteral("the IO thread is stopped")))));
    }
    return future;
}

void IoThread::AcknowledgeUpdate(std::uint32_t channel) {
    const std::scoped_lock lock(AckMutex_);
    const auto it = Acks_.find(channel);
    if (it != Acks_.end()) {
        it->second->store(false);
    }
}

void IoThread::Stop() {
    if (!Worker_) {
        return;
    }
    // Queued behind the calls already made, so each of them has been handled
    // when this runs; what it leaves pending it fails.
    QMetaObject::invokeMethod(
        Worker_.get(),
        [worker = Worker_.get()] {
            worker->Reset(QStringLiteral("the IO thread is stopped"));
        },
        Qt::BlockingQueuedConnection);
    Thread_.quit();
    Thread_.wait();
    // The thread is gone: the worker can be destroyed from here, and its
    // queued events with it. First, so that a continuation run later that
    // makes a call fails it at once instead of posting to a dead thread.
    // The answers the thread already posted stay in the GUI queue: the event
    // loop finishes them in order with the other events, or, if this object
    // is destroyed first, they are dropped and their promises cancel the
    // futures, so no continuation runs into an owner being destroyed.
    Worker_.reset();
}

}  // namespace roost
