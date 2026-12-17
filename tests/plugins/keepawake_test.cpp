// The keep-awake plugin (M8): the real roostd with the real plugin and a
// fixture agent backend that reports the changes of state of its sessions. The
// hold is a fake caffeinate and a fake systemd-inhibit first in PATH, never the
// real one: each records its pid and arguments in files of the test's own
// directory and waits until it is killed.

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QProcess>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <signal.h>

#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "keepawake/backend/keep_awake.hpp"

using namespace roost;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString AGENT = QStringLiteral("fix-agent");
const QString PLUGIN = QStringLiteral("keepawake");

bool WaitFor(const QFuture<rpc::Result>& future) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<rpc::Result> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

QString MessageOf(const rpc::Result& result) {
    return result ? QString() : result.error().Message;
}

// What the fixture backend sends roostd as the change of a session.
QJsonObject Report(const QString& id, const QString& state) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params", QJsonObject{{"agent", AGENT},
                               {"session", QJsonObject{{"id", id},
                                                       {"title", ""},
                                                       {"cwd", ""},
                                                       {"state", state}}}}}};
}

// The parent of a process: the backend, for a hold.
qint64 ParentOf(qint64 pid) {
    QProcess ps;
    ps.start("ps", {"-o", "ppid=", "-p", QString::number(pid)});
    return ps.waitForFinished(TIMEOUT_MS)
               ? ps.readAllStandardOutput().trimmed().toLongLong()
               : 0;
}

bool IsRunning(qint64 pid) {
    QProcess ps;
    ps.start("ps", {"-o", "stat=", "-p", QString::number(pid)});
    if (!ps.waitForFinished(TIMEOUT_MS)) {
        return true;
    }
    const QByteArray state = ps.readAllStandardOutput().trimmed();
    // A zombie of a process nobody reaps is gone for this purpose.
    return !state.isEmpty() && !state.startsWith('Z');
}

}  // namespace

class KeepAwakeTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& name) const { return Work_->filePath(name); }

    QStringList Lines(const QString& name) const {
        QFile file(Path(name));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QString::fromUtf8(file.readAll())
            .split(u'\n', Qt::SkipEmptyParts);
    }

    // The pids the fakes have recorded, one for each hold that was started.
    QList<qint64> Holds() const {
        QList<qint64> pids;
        for (const QString& line : Lines("hold.pids")) {
            pids.append(line.toLongLong());
        }
        return pids;
    }

    // The fakes of both platforms: the one that is not run is no harm. Each
    // records "$$" (the pid stays, exec) and its arguments, then waits; or, if
    // the file die.once is there, deletes it and ends at once.
    bool PutFakes() {
        const QString bin = Path("bin");
        if (!QDir().mkpath(bin)) {
            return false;
        }
        for (const QString& program : {"caffeinate", "systemd-inhibit"}) {
            QFile file(bin + "/" + program);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return false;
            }
            const QString script =
                QStringLiteral(
                    "#!/bin/sh\n"
                    "echo \"$$\" >> '%1'\n"
                    "echo \"%3 $*\" >> '%2'\n"
                    "[ -e '%4' ] && { rm -f '%4'; exit 0; }\n"
                    "exec sleep 100000\n")
                    .arg(Path("hold.pids"), Path("hold.args"), program,
                         Path("die.once"));
            if (file.write(script.toUtf8()) < 0 ||
                !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                     QFile::ExeOwner)) {
                return false;
            }
        }
        return true;
    }

    // What roostd and its backends wrote to stderr (roostd --log).
    QString Log() const {
        QFile file(Path("roostd.log"));
        return file.open(QIODevice::ReadOnly)
                   ? QString::fromUtf8(file.readAll())
                   : QString();
    }

    // How many times the backend has taken stock (a line of its log for each
    // event it has handled, written only under ROOST_TEST_KEEPAWAKE_TRACE): a
    // barrier, whether it started a hold or not.
    qsizetype Evaluations() const { return Log().count("keepawake: enabled="); }

    bool Start() {
        Roostd_ = std::make_unique<RoostdProcess>();
        if (!Roostd_->IsValid() ||
            !Roostd_->AddFixturePlugin("fix", FIXTURE_BACKEND_PATH) ||
            !QFile::link(KEEPAWAKE_PLUGIN_DIR,
                         Roostd_->PluginsPath() + "/keepawake") ||
            !Roostd_->Start(ROOSTD_PATH, {"--log", Path("roostd.log")})) {
            return false;
        }
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        // The backend has taken stock of the first document: it is started,
        // subscribed, and has read the switch.
        return WaitFor(hello) && hello.result() &&
               QTest::qWaitFor([this] { return Evaluations() > 0; },
                               TIMEOUT_MS);
    }

    rpc::Result Call(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    void Reports(const QJsonArray& messages) {
        const rpc::Result sent = Call(
            "commands.run",
            QJsonObject{{"command", "fixture.notify"}, {"args", messages}});
        QVERIFY2(sent, qPrintable(MessageOf(sent)));
    }

    // The agent now lists these sessions ({id: state}), and tells roostd of a
    // change, which is what the backend takes stock on. The fixture agent
    // answers sessions.list from agent.json, not from the reports.
    void SessionsAre(const QMap<QString, QString>& states) {
        QJsonArray listed;
        for (auto it = states.begin(); it != states.end(); ++it) {
            listed.append(QJsonObject{{"id", it.key()}, {"state", it.value()}});
        }
        AgentAnswers(QJsonObject{{"result", listed}});
        Reports({Report(states.firstKey(), states.first())});
    }

    // What the fixture agent answers to sessions.list from now on: {"result":
    // ...} or {"error": ...}, see fixture_backend.cpp.
    void AgentAnswers(const QJsonObject& answer) {
        QFile file(Roostd_->PluginsPath() + "/fix/agent.json");
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write(
                    QJsonDocument(QJsonObject{{"agent.listSessions",
                                               QJsonObject{{AGENT, answer}}}})
                        .toJson()) > 0);
    }

    void SetSwitch(bool enabled) {
        const rpc::Result patched = Call(
            "store.patch",
            QJsonObject{
                {"plugin", PLUGIN},
                {"patch", QJsonObject{{"settings",
                                       QJsonObject{{"enabled", enabled}}}}}});
        QVERIFY2(patched, qPrintable(MessageOf(patched)));
    }

    // `state.holding` of the document, what the mark of the window shows.
    bool Holding() {
        const rpc::Result got =
            Call("store.get", QJsonObject{{"plugin", PLUGIN}});
        return got && got->toObject()
                          .value("document")
                          .toObject()
                          .value("state")
                          .toObject()
                          .value("holding")
                          .toBool();
    }

    // `state.error` of the document, what the settings page shows.
    QString StateError() {
        const rpc::Result got =
            Call("store.get", QJsonObject{{"plugin", PLUGIN}});
        return got ? got->toObject()
                         .value("document")
                         .toObject()
                         .value("state")
                         .toObject()
                         .value("error")
                         .toString()
                   : QString();
    }

    // The backend in this process, its messages to roostd caught, the switch
    // on: the tests answer its sessions.list themselves.
    struct Local {
        QList<QJsonObject> Sent;
        std::unique_ptr<keepawake::KeepAwake> Awake;

        Local() {
            Awake = std::make_unique<keepawake::KeepAwake>(
                [this](const QByteArray& message) {
                    Sent.append(QJsonDocument::fromJson(message).object());
                });
            Awake->Start();
            Answer(
                "store.get",
                {{"document",
                  QJsonObject{{"settings", QJsonObject{{"enabled", true}}}}}});
        }

        // Answers the last request of the method.
        void Answer(const QString& method, const QJsonObject& result) {
            for (auto it = Sent.crbegin(); it != Sent.crend(); ++it) {
                if (it->value("method").toString() == method) {
                    Awake->Handle(
                        QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                                  {"id", it->value("id")},
                                                  {"result", result}})
                            .toJson(QJsonDocument::Compact));
                    return;
                }
            }
            QFAIL("no such request");
        }

        // A session changed; sessions.list answers with these sessions
        // ({agent: state}) and these unavailable agents.
        void Sessions(const QMap<QString, QString>& states,
                      const QStringList& unavailable) {
            Awake->Handle(
                QJsonDocument(
                    QJsonObject{
                        {"jsonrpc", "2.0"},
                        {"method", "bus.event"},
                        {"params", QJsonObject{{"name", "session.stateChanged"},
                                               {"payload", QJsonObject{}}}}})
                    .toJson(QJsonDocument::Compact));
            QJsonArray sessions;
            for (auto it = states.begin(); it != states.end(); ++it) {
                sessions.append(QJsonObject{{"agent", it.key()},
                                            {"id", it.key() + "-1"},
                                            {"state", it.value()}});
            }
            QJsonArray down;
            for (const QString& agent : unavailable) {
                down.append(QJsonObject{{"agent", agent}, {"reason", "down"}});
            }
            Answer("sessions.list",
                   {{"sessions", sessions}, {"unavailable", down}});
        }
    };

    std::unique_ptr<ScopedEnv> Path_;
    // Makes the backend print a line for each stock-taking: the barrier.
    std::unique_ptr<ScopedEnv> Trace_;
    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void init() {
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        QVERIFY(PutFakes());
        Trace_ = std::make_unique<ScopedEnv>("ROOST_TEST_KEEPAWAKE_TRACE", "1");
        Path_ = std::make_unique<ScopedEnv>(
            "PATH", Path("bin").toUtf8() + ":" + qgetenv("PATH"));
    }

    void cleanup() {
        Client_.reset();
        Roostd_.reset();
        Path_.reset();
        Trace_.reset();
        // A hold that a test left behind is not left running.
        for (const qint64 pid : Holds()) {
            ::kill(static_cast<pid_t>(pid), SIGKILL);
        }
    }

    void NothingStartsWhileTheSwitchIsOff() {
        QVERIFY(Start());
        const qsizetype before = Evaluations();
        SessionsAre({{"s1", "working"}});
        // The backend took stock of the event: whatever it would have started
        // is started by now.
        QTRY_VERIFY_WITH_TIMEOUT(Evaluations() > before, TIMEOUT_MS);
        QVERIFY(Holds().isEmpty());
        QVERIFY(!Holding());
    }

    void TheHoldLivesWhileASessionWorks() {
        QVERIFY(Start());
        SetSwitch(true);
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Holding(), TIMEOUT_MS);
        const qint64 first = Holds().first();
        QVERIFY(IsRunning(first));
#ifdef Q_OS_MACOS
        // The fake writes its pid first and its arguments after: the pid
        // being there does not mean the arguments are.
        QTRY_COMPARE_WITH_TIMEOUT(
            Lines("hold.args"),
            (QStringList{QStringLiteral("caffeinate -i -w %1")
                             .arg(Roostd_->ProcessId())}),
            TIMEOUT_MS);
#else
        QTRY_COMPARE_WITH_TIMEOUT(
            Lines("hold.args"),
            (QStringList{"systemd-inhibit --what=sleep "
                         "--why=roost: sessions working sleep infinity"}),
            TIMEOUT_MS);
#endif

        // A second session works, the first stops: one hold goes on.
        const qsizetype before = Evaluations();
        SessionsAre({{"s1", "idle"}, {"s2", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Evaluations() > before, TIMEOUT_MS);
        QCOMPARE(Holds().size(), 1);
        QVERIFY(IsRunning(first));

        // The last one stops: the hold goes.
        SessionsAre({{"s1", "idle"}, {"s2", "idle"}});
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(first), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Holding(), TIMEOUT_MS);

        // Work again: a new hold.
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 2, TIMEOUT_MS);
        QVERIFY(IsRunning(Holds().last()));
    }

    void SwitchingOffReleasesTheHold() {
        QVERIFY(Start());
        SetSwitch(true);
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1 && Holding(), TIMEOUT_MS);
        const qint64 pid = Holds().first();

        SetSwitch(false);
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Holding(), TIMEOUT_MS);
    }

    // The hold is a child of the backend. A backend that is killed cannot stop
    // its hold itself; the watchdog of the lifeline does. A hold that outlives
    // it keeps the computer awake for good.
    void NoHoldOutlivesItsBackend() {
        QVERIFY(Start());
        SetSwitch(true);
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1, TIMEOUT_MS);
        const qint64 pid = Holds().first();
        QVERIFY(IsRunning(pid));

        const qint64 backend = ParentOf(pid);
        QVERIFY(backend > 1);
        QCOMPARE(::kill(static_cast<pid_t>(backend), SIGKILL), 0);
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
    }

    // A caffeinate that is killed, or a systemd-inhibit that exits, must not
    // leave the computer free to sleep while the session goes on working: no
    // further event may come for hours.
    void AHoldThatEndsByItselfComesBack() {
        QVERIFY(Start());
        SetSwitch(true);
        QVERIFY(QFile(Path("die.once")).open(QIODevice::WriteOnly));
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 2, TIMEOUT_MS);
        QVERIFY(!IsRunning(Holds().first()));
        QTRY_VERIFY_WITH_TIMEOUT(IsRunning(Holds().last()), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Holding(), TIMEOUT_MS);
    }

    // No program to hold with (nothing but an empty directory in PATH, so that
    // the real one is out of reach): the user is told in the document.
    void AHoldThatCannotStartIsInTheDocument() {
        Path_.reset();
        QVERIFY(QFile::remove(Path("bin/caffeinate")));
        QVERIFY(QFile::remove(Path("bin/systemd-inhibit")));
        Path_ = std::make_unique<ScopedEnv>("PATH", Path("bin").toUtf8());
        QVERIFY(Start());
        SetSwitch(true);
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(StateError().endsWith("not found") ||
                                     StateError().contains("not found."),
                                 TIMEOUT_MS);
        QVERIFY(!Holding());

        // The switch off takes the message away.
        SetSwitch(false);
        QTRY_VERIFY_WITH_TIMEOUT(StateError().isEmpty(), TIMEOUT_MS);
    }

    // An adapter that is restarting is not in the list, and its sessions
    // are not gone: the hold stays.
    void AnUnavailableAdapterDoesNotDropTheHold() {
        QVERIFY(Start());
        SetSwitch(true);
        SessionsAre({{"s1", "working"}});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1 && Holding(), TIMEOUT_MS);
        const qint64 pid = Holds().first();

        const qsizetype before = Evaluations();
        AgentAnswers(QJsonObject{
            {"error", QJsonObject{{"code", -32000}, {"message", "down"}}}});
        Reports({Report("s1", "working")});
        QTRY_VERIFY_WITH_TIMEOUT(Evaluations() > before, TIMEOUT_MS);
        QVERIFY(IsRunning(pid));
        QVERIFY(Holding());
        QCOMPARE(Holds().size(), 1);
    }

    // One adapter that is always down must not freeze the count of the others.
    void AnUnavailableAgentDoesNotFreezeTheOthers() {
        Local local;
        local.Sessions({{"a", "working"}}, {});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1, TIMEOUT_MS);
        const qint64 pid = Holds().first();
        QVERIFY(IsRunning(pid));

        // `a` goes idle while `b` is down: `b` had no working session.
        local.Sessions({{"a", "idle"}}, {"b"});
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
    }

    // `b` is down from the first answer: `a` working still holds.
    void AnAgentThatIsDownFromTheStartDoesNotPreventTheHold() {
        Local local;
        local.Sessions({{"a", "working"}}, {"b"});
        QTRY_VERIFY_WITH_TIMEOUT(Holds().size() == 1, TIMEOUT_MS);
        QVERIFY(IsRunning(Holds().first()));
    }

    // The delay of the restart doubles up to the most while a hold dies at
    // once, and goes back to the first when a healthy hold is stopped.
    void TheRestartDelayDoublesAndGoesBackAfterAHealthyHold() {
        const auto putFake = [this](const QString& body) {
            for (const QString& program : {"caffeinate", "systemd-inhibit"}) {
                // Renamed into place: a restart that execs the file while it
                // is rewritten would see it empty (Exec format error).
                QSaveFile file(Path("bin/" + program));
                QVERIFY(file.open(QIODevice::WriteOnly));
                QVERIFY(file.write(("#!/bin/sh\necho \"$$\" >> '" +
                                    Path("hold.pids") + "'\n" + body)
                                       .toUtf8()) > 0);
                // An existing target keeps its mode, the exec bit with it.
                QVERIFY(file.commit());
            }
        };
        putFake("exit 0\n");
        Local local;
        local.Awake->SetRestartDelays(1, 8);
        local.Awake->SetHealthyMs(1000000);
        local.Sessions({{"a", "working"}}, {});
        QTRY_COMPARE_WITH_TIMEOUT(local.Awake->RestartDelayMs(), 8, TIMEOUT_MS);

        // A hold that lives: the next restart starts it.
        putFake("touch '" + Path("live") + "'\nexec sleep 100000\n");
        local.Awake->SetHealthyMs(0);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Path("live")), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(IsRunning(Holds().last()), TIMEOUT_MS);
        const qint64 pid = Holds().last();

        local.Sessions({{"a", "idle"}}, {});
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
        QCOMPARE(local.Awake->RestartDelayMs(), 1);
    }

    // The backend in this process, its messages to roostd caught: two
    // sessions.list are asked, and the answers come in the order that would
    // let a stale one decide. The first says `working`, the last `idle`; no
    // hold may start, which the document would tell with `holding: true`.
    void OnlyTheLatestAnswerCounts() {
        QList<QJsonObject> sent;
        keepawake::KeepAwake awake([&sent](const QByteArray& message) {
            sent.append(QJsonDocument::fromJson(message).object());
        });
        const auto idOf = [&sent](const QString& method, int nth) {
            int seen = 0;
            for (const QJsonObject& message : sent) {
                if (message.value("method").toString() == method &&
                    seen++ == nth) {
                    return message.value("id");
                }
            }
            return QJsonValue();
        };
        const auto answer = [&awake](const QJsonValue& id,
                                     const QJsonObject& result) {
            awake.Handle(QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                                   {"id", id},
                                                   {"result", result}})
                             .toJson(QJsonDocument::Compact));
        };
        awake.Start();
        answer(idOf("store.get", 0),
               {{"document",
                 QJsonObject{{"settings", QJsonObject{{"enabled", true}}}}}});
        // The first list is asked by the switch, the second by an event.
        const QJsonValue first = idOf("sessions.list", 0);
        QVERIFY(first.isDouble());
        awake.Handle(
            QJsonDocument(
                QJsonObject{
                    {"jsonrpc", "2.0"},
                    {"method", "bus.event"},
                    {"params", QJsonObject{{"name", "session.stateChanged"},
                                           {"payload", QJsonObject{}}}}})
                .toJson(QJsonDocument::Compact));
        const QJsonValue last = idOf("sessions.list", 1);
        QVERIFY(last.isDouble());
        answer(first, {{"sessions", QJsonArray{QJsonObject{
                                        {"id", "s1"}, {"state", "working"}}}},
                       {"unavailable", QJsonArray{}}});
        answer(last,
               {{"sessions", QJsonArray{}}, {"unavailable", QJsonArray{}}});
        for (const QJsonObject& message : sent) {
            QVERIFY(!message.value("params")
                         .toObject()
                         .value("patch")
                         .toObject()
                         .value("state")
                         .toObject()
                         .value("holding")
                         .toBool());
        }
    }
};

QTEST_MAIN(KeepAwakeTest)
#include "keepawake_test.moc"
