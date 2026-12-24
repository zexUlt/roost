#pragma once

#include <QByteArray>
#include <QFuture>
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUuid>

#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <optional>

#include "core/login_shell.hpp"
#include "roostd/server.hpp"
#include "roostd/warm_pool.hpp"

namespace roost {

class PluginHost;

// The session channels of design.md §4, over the warm pool of §3. It adds to
// the server:
//
//   session.open {agent, session, columns?, rows?}  {channel}
//     Opens a channel of the session of the agent, attaching to it if it is
//     not warm. columns and rows are from 1 to VtTerminal::MAX_SIZE, given
//     both or neither; without them a cold session starts at 80x24 and a
//     warm one keeps its size. A size given for a warm session resizes it if
//     it differs. The client gets the answer, then a snapshot
//     frame of the terminal, then the output frames that follow it, without a
//     gap or a repeat between the snapshot and the output. InvalidParams if no
//     plugin serves the agent, the adapter says the session cannot be attached
//     to or the parameters are bad; an error of the adapter comes through as it
//     is; InternalError if the program does not start, or the session or the
//     connection is gone before the channel opens.
//   session.resize {channel, columns, rows}         null
//     InvalidParams for a bad size or an unknown channel; InternalError if the
//     session or its PTY cannot be resized.
//   session.close {channel}                         null
//     The channel only: the session stays warm and nothing is notified.
//   sessions.warm                                   {sessions}
//     The warm sessions, the one viewed most recently first, each {agent,
//     id}. Params are ignored, as for sessions.list. Nothing is touched: the
//     list does not change the order it reports.
//   session.view {channel}                          null
//     Marks the session of the channel as viewed now, for the pool's
//     eviction order; InvalidParams for an unknown channel. Nobody is
//     notified and the size does not change.
//
//   session.send {agent, session, paste?, keys?, whenShown?}    null
//     Types into the session's PTY without a channel (design.md §4), for the
//     socket and, for the agents of its own plugin, a backend. A session that
//     is not warm is attached to first, as session.open does, only if there is
//     a paste; the answer waits for the program to turn bracketed paste on,
//     PasteReadyTimeout at most. keys, from Enter and Escape, are written
//     after the paste. Requests for one session are answered and written in
//     the order they came: one that waits holds back those after it, and a
//     session that closes answers all of them with an error. InvalidParams for
//     bad params, the agent "shell" or an agent of another plugin;
//     InternalError "session is not running" for keys alone to a cold session
//     and "session is not ready for input" when the program did not turn the
//     mode on, with nothing written. whenShown {text, keys}, in place of
//     paste and keys: the keys are written only if a row of the screen shows
//     the text at that moment (VtTerminal::ScreenShows), else InternalError
//     with data {notShown: true} and nothing written.
//
// and, as notification session.closed {channel, reason}, tells the client of
// a channel that its session has closed: the program exited, or the pool
// evicted it (WarmSession::Closed); the channel is gone then. The reason is
// "evicted" for the least recently viewed session and "removed" when the
// daemon's bus announced session.removed {agent, id} for it.
//
// Shells (design.md §3) are sessions of the agent "shell", outside the pool:
//
//   shell.spawn {command?, cwd?, columns?, rows?}   {id}
//     Starts a shell of the calling connection: command is an array of the
//     program and its arguments (default: the passwd shell, else $SHELL, else
//     /bin/sh), cwd the working directory, columns and rows as for session.open
//     (default 80x24). InvalidParams for bad params; InternalError if it does
//     not start. With settings.shellIntegration on, a zsh, bash or fish (the
//     default, or the program of command, with no arguments but -l and -i)
//     is started with scripts that report its directory and prompt marks
//     (shell_integration.hpp); the setting is read at each spawn.
//   shell.kill {id}                                 null
//     Hangs the shell up; its channels get session.closed with the reason
//     "killed". InvalidParams if the connection has no such shell.
//   shells.list                                     {shells}
//     The shells of the calling connection, each {id}.
//
// session.open {agent: "shell", session: id} opens a channel of the shell of
// the calling connection; nothing else is different. A shell is never listed
// by sessions.warm and never evicted. It ends when it is killed, when its
// program exits (session.closed with the reason "exited with code N"), and
// when its connection closes. The agent name "shell" is reserved.
//
// The size belongs to the session, not to a channel: a size given by
// session.open or session.resize is the size of the session for all of its
// channels, and the other channels are not told.
//
// A channel belongs to the connection that opened it and is named by a number
// counted from 1 per connection, never reused; another connection's number
// is unknown. Input frames of a channel go to its session; input for an
// unknown channel is dropped. A connection's channels end with it.
//
// The server and the plugin host must outlive it: after it is gone, its
// methods fail with InternalError.
class SessionChannels : public QObject {
    Q_OBJECT

public:
    SessionChannels(Server& server, PluginHost& plugins,
                    WarmPoolOptions options = {}, QObject* parent = nullptr);

    ~SessionChannels() override;

    SessionChannels(const SessionChannels&) = delete;
    SessionChannels& operator=(const SessionChannels&) = delete;

    WarmPool& Pool() { return Pool_; }

    // Test seam: where the passwd shell comes from (getpwuid by default; a
    // test does not depend on the shell of the real account).
    void SetPasswdShell(std::function<QString()> lookup) {
        PasswdShell_ = std::move(lookup);
    }

    // The channels of all connections.
    qsizetype ChannelCount() const;

    // How long session.send waits for mode 2004; 10 s unless a test says
    // otherwise.
    void SetPasteReadyTimeout(std::chrono::milliseconds timeout) {
        PasteReadyTimeout_ = timeout;
    }

private:
    struct PendingOpen;
    struct SendRequest;
    struct PendingSend;

    struct Channel {
        QPointer<WarmSession> Session;
        QMetaObject::Connection OutputLink;
        QMetaObject::Connection ClosedLink;
    };

    struct Shell {
        QPointer<WarmSession> Session;
        Server::ConnectionId Owner;
    };

    struct ConnectionChannels {
        std::uint32_t Last = 0;
        QHash<std::uint32_t, Channel> ByNumber;
    };

    QFuture<rpc::Result> Open(const rpc::Call& call);
    QFuture<rpc::Result> Resize(const rpc::Call& call);
    QFuture<rpc::Result> Close(const rpc::Call& call);
    QFuture<rpc::Result> View(const rpc::Call& call);
    QFuture<rpc::Result> Warm(const rpc::Call& call);
    QFuture<rpc::Result> SpawnShell(const rpc::Call& call);
    QFuture<rpc::Result> KillShell(const rpc::Call& call);
    QFuture<rpc::Result> ListShells(const rpc::Call& call);
    // session.send; `plugin` is the id of the backend that asks, null for the
    // socket.
    QFuture<rpc::Result> Send(const QJsonValue& params, const QString* plugin);
    // Starts the request at the head of its session's queue.
    void StartSend(const std::shared_ptr<PendingSend>& send);
    // Answers the head of the queue and starts the next; with failQueue,
    // answers all that wait behind it the same.
    void FinishSend(const std::shared_ptr<PendingSend>& send,
                    rpc::Result result, bool failQueue = false);
    // Waits for mode 2004 if there is a paste, then writes.
    void Deliver(const std::shared_ptr<PendingSend>& send,
                 WarmSession* session);
    // The paste, then the keys; counts as a view.
    rpc::Result WriteSend(const SendRequest& request, WarmSession* session);

    // The warm session of the key, or the shell if the agent is "shell".
    WarmSession* FindSession(const WarmSessionKey& key) const;

    // The last step of Open, always from the event loop: the answer reaches
    // the client only once the dispatcher is waiting for it.
    void Complete(const std::shared_ptr<PendingOpen>& open);
    std::uint32_t AddChannel(Server::ConnectionId connection,
                             WarmSession* session);
    // False if there was no such channel.
    bool RemoveChannel(Server::ConnectionId connection, std::uint32_t number);
    WarmSession* SessionOf(Server::ConnectionId connection,
                           std::uint32_t number) const;
    // Reads the session's output only while no connection with a channel on
    // it is congested.
    void UpdatePause(WarmSession* session);
    void OnInput(Server::ConnectionId connection, std::uint32_t number,
                 const QByteArray& bytes);
    void OnSessionClosed(Server::ConnectionId connection, std::uint32_t number,
                         const QString& reason);
    void OnConnectionClosed(Server::ConnectionId connection);
    // The bus event session.removed {agent, id}: the session is gone from its
    // agent, so the warm one is evicted with the reason "removed".
    void OnSessionRemoved(const QJsonValue& payload);

    std::chrono::milliseconds PasteReadyTimeout_ = std::chrono::seconds(10);
    Server& Server_;
    PluginHost& Plugins_;
    WarmPool Pool_;
    QHash<Server::ConnectionId, ConnectionChannels> Connections_;
    QHash<QString, Shell> Shells_;
    // The session.send requests that wait, per session; the first is in work.
    QHash<WarmSessionKey, std::deque<std::shared_ptr<PendingSend>>> SendQueues_;
    quint64 LastShell_ = 0;
    std::function<QString()> PasswdShell_ = SystemPasswdShell;
    // The missing scripts are logged once, not at every shell.
    bool LoggedNoScripts_ = false;
    // Part of every shell id: a window that holds an id of an earlier roostd
    // run does not open a new shell that got the same number.
    QString ShellToken_ = QUuid::createUuid().toString(QUuid::Id128).left(8);
    std::optional<EventBus::SubscriptionId> RemovedSubscription_;
};

}  // namespace roost
