#pragma once

#include <QByteArray>
#include <QElapsedTimer>
#include <QFuture>
#include <QJsonValue>
#include <QObject>
#include <QPromise>
#include <QString>
#include <QStringList>
#include <QTimer>

#include <chrono>
#include <functional>
#include <unordered_map>

#include "core/rpc.hpp"

class QProcess;

namespace roost {

class BackendStderr;

struct BackendOptions {
    std::chrono::milliseconds FirstRestartDelay{500};
    std::chrono::milliseconds MaxRestartDelay{30'000};
    // Crashes in a row before the backend is left down.
    int MaxRestarts = 5;
    // A run at least this long ends a row of crashes.
    std::chrono::milliseconds StableRun{60'000};
    // How long the backend has to exit after its stdin closes.
    std::chrono::milliseconds StopTimeout{1'000};
};

// A plugin backend (design.md §5): a child process that speaks JSON-RPC 2.0
// over stdio, one compact message per line. roostd sends requests and the
// backend answers them; the backend's notifications come out as Notified, and
// a request from it is answered by the request handler, with MethodNotFound if
// there is none or it knows no such method. Its stderr is read line by line
// and logged as records of the category roost.plugin.<id> (BackendStderr). Its
// stdin closing means it should exit.
//
// A backend that exits on its own, fails to start or breaks the protocol has
// crashed: its pending requests fail with BackendUnavailable, Crashed is
// emitted and it starts again after a delay that doubles with each crash in
// a row. After MaxRestarts crashes in a row it stays down and GaveUp is
// emitted instead.
//
// Signals and continuations of requests run inside the backend's own code: a
// Backend is not deleted from them, only through deleteLater().
class Backend : public QObject {
    Q_OBJECT

public:
    static constexpr qsizetype MAX_LINE_LENGTH = 16LL * 1024 * 1024;
    // Not read by the backend, and more than this waits to be written: the
    // backend is broken, as a socket peer is closed (Server::MAX_UNSENT_BYTES).
    static constexpr qint64 MAX_UNSENT_BYTES = 64LL * 1024 * 1024;

    // command: the program, then its arguments.
    Backend(QString name, QStringList command, QString workingDirectory,
            BackendOptions options = {}, QObject* parent = nullptr);
    // Closes stdin, waits up to StopTimeout for the process, then kills it.
    ~Backend() override;

    Backend(const Backend&) = delete;
    Backend& operator=(const Backend&) = delete;

    void Start();

    // Starts what the destructor does and does not wait: fails the requests
    // that wait for an answer, stops the restarts and closes stdin. For many
    // backends to be deleted, call it for each first, so their waits overlap;
    // the backend is not used after it.
    void RequestStop();

    // Fails at once with BackendUnavailable while the backend is down.
    // There is no timeout.
    QFuture<rpc::Result> Request(
        const QString& method,
        const QJsonValue& params = QJsonValue::Undefined);

    // Sends the backend a notification. False, and nothing sent, while it is
    // down.
    bool Notify(const QString& method,
                const QJsonValue& params = QJsonValue::Undefined);

    // Answers the requests of the backend, from inside the read of its output:
    // it must not block, and it must not delete the backend. The answer is
    // written when the future is ready, at once if it is ready already. An
    // error with the code MethodNotFound is the answer to a method it does not
    // serve. Once, before Start().
    using RequestHandler = std::function<QFuture<rpc::Result>(
        const QString& method, const QJsonValue& params)>;
    void SetRequestHandler(RequestHandler handler);

    bool IsRunning() const;
    qint64 ProcessId() const;

signals:
    void Started();
    void Crashed(const QString& reason, qint64 restartInMs);
    void GaveUp(const QString& reason);
    // params is Undefined if the notification has none.
    void Notified(const QString& method, const QJsonValue& params);

private:
    void Launch();
    void Read();
    void ReadStderr();
    void Dispatch(const QByteArray& line);
    void Answer(const QJsonValue& id, const QString& method,
                const QJsonValue& params);
    // Kills the process; its exit then counts as a crash for this reason.
    void Break(const QString& reason);
    // Every write to the process goes through it.
    void Respond(const QJsonValue& id, const rpc::Result& result);
    void Write(const QByteArray& line);
    void OnStopped(const QString& reason);
    void FailPending(const QString& reason);

    QString Name_;
    QStringList Command_;
    QString WorkingDirectory_;
    BackendOptions Options_;

    QProcess* Process_ = nullptr;
    BackendStderr* Stderr_ = nullptr;
    QTimer RestartTimer_;
    QElapsedTimer Uptime_;
    QByteArray Buffer_;
    RequestHandler RequestHandler_;
    QString BreakReason_;
    int CrashesInARow_ = 0;
    bool Stopping_ = false;

    std::unordered_map<qint64, QPromise<rpc::Result>> Pending_;
    qint64 NextId_ = 1;
    // Counts the starts of the process; tells an answer to the process that
    // asked from one that comes after a restart.
    quint64 Launches_ = 0;
};

}  // namespace roost
