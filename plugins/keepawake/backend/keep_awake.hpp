#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QFuture>
#include <QJsonObject>
#include <QJsonValue>
#include <QObject>
#include <QProcess>
#include <QString>

#include <functional>
#include <map>
#include <memory>
#include <optional>

#include "common/child_lifeline.hpp"
#include "common/json_rpc.hpp"

namespace roost::keepawake {

// The backend of the keep-awake plugin: while at least one session is
// `working` and the switch is on, one process holds the computer awake (the
// display may still sleep); when no session works, or the switch goes off, the
// process is stopped.
//
// It asks roostd, as the backend of a plugin (design.md §5), for the events
// `session.*` and `store.changed` (bus.subscribe) and for its own document
// (store.get). The document has two keys. `settings` is written by the user
// and read here: {"enabled": false}, off when it is missing or no boolean.
// `state` is written here, by store.patch: {"holding": bool}, whether the hold
// is running, for the mark in the window; it is written at the start and at
// each change.
//
// Each session.stateChanged, session.removed and session.adapterStarted, and
// the switch going on, ask sessions.list and count the sessions in the state
// `working`; only the answer to the last request counts, so that no stale
// answer decides. With the switch off nothing is asked.
//
// The hold is macOS `caffeinate -i -w <pid of roostd>` (idle sleep, not display
// sleep) and Linux `systemd-inhibit --what=sleep --why="roost: sessions
// working" sleep infinity`. It runs in a session of its own, with a watchdog
// (plugin::ChildLifeline) that kills its group when this backend ends however
// it ends, so that no hold outlives roostd. A hold that ends by itself is one
// warning on stderr and is not started again before the next event.
class KeepAwake : public QObject {
    Q_OBJECT

public:
    // Sends one compact JSON-RPC message to roostd.
    using Send = std::function<void(const QByteArray&)>;

    explicit KeepAwake(Send send, QObject* parent = nullptr);
    ~KeepAwake() override;

    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;

    // Subscribes and reads the document.
    void Start();

    // One message from roostd. The future yields the response body, or an
    // empty array if none is due.
    QFuture<QByteArray> Handle(QByteArrayView message);

private:
    using Answer = std::function<void(const QJsonObject& response)>;

    void SendRequest(const QString& method, const QJsonValue& params,
                     Answer answer);
    void OnBusEvent(const QJsonObject& params);
    void ApplyDocument(const QJsonObject& document);
    // Asks how many sessions work, then Evaluate.
    void Refresh();
    // Starts or stops the hold as Enabled_ and Working_ say, and tells the
    // document.
    void Evaluate();
    void StartHold();
    void StopHold();

    Send Send_;
    plugin::jsonrpc::Dispatcher Dispatcher_;
    qint64 NextId_ = 1;
    std::map<qint64, Answer> Pending_;
    bool Enabled_ = false;
    int Working_ = 0;
    // The number of the last sessions.list sent.
    int ListGeneration_ = 0;
    // The hold: null while there is none.
    std::unique_ptr<QProcess> Hold_;
    plugin::ChildLifeline Lifeline_;
    // The hold ended by itself since the last event.
    bool Failed_ = false;
    // The `holding` last written to the document.
    std::optional<bool> Published_;
};

}  // namespace roost::keepawake
