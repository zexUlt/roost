#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QElapsedTimer>
#include <QFuture>
#include <QHash>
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
// `state` is written here, by store.patch: {"holding": bool, "error": string},
// whether the hold is running, for the mark in the window, and why it cannot
// be, for the settings page; it is written at the start and at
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
// warning on stderr and is started again after a delay that doubles while it
// keeps ending at once. A hold that cannot be started (no program, a refusal)
// is not tried again before the next event; `state.error` of the document
// says why, until a hold runs or the switch goes off.
//
// The count is kept for each agent. A sessions.list answer with an
// `unavailable` agent (an adapter that is restarting) leaves the count of that
// agent as it was (0 if there was none); the other agents are counted anew.
class KeepAwake : public QObject {
    Q_OBJECT

public:
    // Sends one compact JSON-RPC message to roostd.
    using Send = std::function<void(const QByteArray&)>;

    explicit KeepAwake(Send send, QObject* parent = nullptr);
    ~KeepAwake() override;

    KeepAwake(const KeepAwake&) = delete;
    KeepAwake& operator=(const KeepAwake&) = delete;

    // The first and the most delay of the restart of a hold that ended by
    // itself, and how long a hold must have lived to be healthy (0: always).
    // For a test; the defaults are 500 ms, 30 s and 10 s.
    void SetRestartDelays(int firstMs, int maxMs) {
        FirstRestartMs_ = firstMs;
        MaxRestartMs_ = maxMs;
        RestartDelayMs_ = firstMs;
    }
    void SetHealthyMs(qint64 healthyMs) { HealthyMs_ = healthyMs; }
    // The delay the next restart will wait.
    int RestartDelayMs() const { return RestartDelayMs_; }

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
    QHash<QString, int> WorkingByAgent_;
    // The number of the last sessions.list sent.
    int ListGeneration_ = 0;
    // The hold: null while there is none.
    std::unique_ptr<QProcess> Hold_;
    plugin::ChildLifeline Lifeline_;
    // The hold could not be started since the last event.
    bool Failed_ = false;
    // A hold that ended by itself waits for its timer to be started again.
    bool Retrying_ = false;
    int FirstRestartMs_ = 500;
    int MaxRestartMs_ = 30000;
    qint64 HealthyMs_ = 10000;
    int RestartDelayMs_ = 500;
    // Since the start of the current hold was asked: the hold's age, known
    // at once, not only after QProcess::started has been delivered.
    QElapsedTimer Started_;
    // Why the hold cannot be started, for the document; empty when it can.
    QString Error_;
    // The `holding` and `error` last written to the document.
    std::optional<bool> Published_;
    QString PublishedError_;
};

}  // namespace roost::keepawake
