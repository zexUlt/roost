// The notifications plugin (M8): the real roostd with the real plugin and a
// fixture agent backend that reports the changes of state of its sessions. The
// commands of the user are small bash lines that write what they got into files
// of the test's own directory.

#include <QDateTime>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <signal.h>

#include <cerrno>
#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"

using namespace roost;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString AGENT = QStringLiteral("fix-agent");
const QString PLUGIN = QStringLiteral("notifications");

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
QJsonObject Report(const QString& id, const QString& state,
                   const QString& title = {}, const QString& cwd = {},
                   const QString& detail = {}) {
    QJsonObject session{
        {"id", id}, {"title", title}, {"cwd", cwd}, {"state", state}};
    if (!detail.isEmpty()) {
        session.insert("detail", detail);
    }
    return {{"jsonrpc", "2.0"},
            {"method", "session.stateChanged"},
            {"params", QJsonObject{{"agent", AGENT}, {"session", session}}}};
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

// Is there no process left in the group? The group of a leader that has been
// reaped lives on while any member does. kill(-group, 0) also reports the
// group alive while an unreaped zombie is in it, so the test needs the
// orphans reaped by init or systemd, as on the runners of CI.
bool GroupIsGone(qint64 group) {
    return ::kill(-static_cast<pid_t>(group), 0) == -1 && errno == ESRCH;
}

// The watchdog of a command: the child of its shell that runs the binary of
// the backend (it is a fork of it), 0 if there is none.
qint64 WatchdogOf(qint64 shell) {
    QProcess ps;
    ps.start("ps", {"-A", "-o", "pid=,ppid=,command="});
    if (!ps.waitForFinished(TIMEOUT_MS)) {
        return 0;
    }
    const QStringList lines =
        QString::fromUtf8(ps.readAllStandardOutput()).split(u'\n');
    for (const QString& line : lines) {
        const QStringList fields =
            line.trimmed().split(u' ', Qt::SkipEmptyParts);
        if (fields.size() >= 3 && fields[1].toLongLong() == shell &&
            line.contains("notifications-backend")) {
            return fields[0].toLongLong();
        }
    }
    return 0;
}

// How many descriptors does the process hold? -1 if they cannot be read.
int OpenDescriptors(qint64 pid) {
    const QDir proc(QStringLiteral("/proc/%1/fd").arg(pid));
    if (proc.exists()) {
        return static_cast<int>(
            proc.entryList(QDir::NoDotAndDotDot | QDir::AllEntries).size());
    }
    QProcess lsof;
    lsof.start("lsof", {"-n", "-P", "-F", "f", "-p", QString::number(pid)});
    if (!lsof.waitForFinished(TIMEOUT_MS) ||
        lsof.exitStatus() != QProcess::NormalExit) {
        return -1;
    }
    int count = 0;
    for (const QByteArray& line : lsof.readAllStandardOutput().split('\n')) {
        // "f<number>" is a descriptor, "fcwd" or "ftxt" are not.
        bool number = false;
        if (line.startsWith('f')) {
            line.mid(1).toInt(&number);
        }
        count += number ? 1 : 0;
    }
    return count;
}

}  // namespace

class NotificationsTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& name) const { return Work_->filePath(name); }

    // The text of a command that appends "<event>:<session>" to <name>.log.
    QString LogCommand(const QString& name) const {
        return QStringLiteral("echo \"$ROOST_EVENT:$ROOST_SESSION_ID\" >> '%1'")
            .arg(Path(name + ".log"));
    }

    QJsonObject Command(const QString& name, const QJsonArray& events = {},
                        const QJsonValue& enabled = QJsonValue::Undefined) {
        QJsonObject command{{"name", name}, {"run", LogCommand(name)}};
        if (!events.isEmpty()) {
            command.insert("events", events);
        }
        if (!enabled.isUndefined()) {
            command.insert("enabled", enabled);
        }
        return command;
    }

    // The lines of a file, sorted: commands of different events run side by
    // side and finish in any order.
    QStringList Lines(const QString& name) const {
        QFile file(Path(name));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QStringList lines =
            QString::fromUtf8(file.readAll()).split(u'\n', Qt::SkipEmptyParts);
        lines.sort();
        return lines;
    }

    QByteArray Content(const QString& name) const {
        QFile file(Path(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // The players of the sound of the platform of the test: stubs put first in
    // PATH, so that the real afplay or canberra-gtk-play is never run. Each
    // appends "<player> <event>:<session> <arguments>" to player.log and exits
    // with `exitCode`, saying `complaint` on stderr if there is one.
    bool PutPlayers(int exitCode = 0, const QString& complaint = {}) {
        const QString bin = Path("bin");
        if (!QDir().mkpath(bin)) {
            return false;
        }
        for (const QString& player : {"afplay", "canberra-gtk-play"}) {
            QFile file(bin + "/" + player);
            if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                return false;
            }
            const QString script =
                QStringLiteral(
                    "#!/bin/sh\n"
                    "echo \"%1 $ROOST_EVENT:$ROOST_SESSION_ID $*\""
                    " >> '%2'\n"
                    "%3exit %4\n")
                    .arg(player, Path("player.log"),
                         complaint.isEmpty() ? QString()
                                             : "echo '" + complaint + "' >&2\n",
                         QString::number(exitCode));
            if (file.write(script.toUtf8()) < 0 ||
                !file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                     QFile::ExeOwner)) {
                return false;
            }
        }
        return true;
    }

    // The line the stub of this platform writes for a run of the sound.
    static QString Played(const QString& event, const QString& session) {
#ifdef Q_OS_MACOS
        return QStringLiteral("afplay %1:%2 /System/Library/Sounds/Glass.aiff")
            .arg(event, session);
#else
        return QStringLiteral("canberra-gtk-play %1:%2 -i message")
            .arg(event, session);
#endif
    }

    // What roostd and its backends wrote to stderr (roostd --log).
    QString Stderr() const { return QString::fromUtf8(Content("roostd.log")); }

    // What the fixture agent answers to agent.listSessions, if `listed` has
    // sessions: the file agent.json of the plugin "fix" is rewritten.
    bool PutListing(const QJsonArray& listed) {
        if (listed.isEmpty()) {
            return true;
        }
        QFile file(Roostd_->PluginsPath() + "/fix/agent.json");
        const QJsonObject answers{
            {"agent.listSessions",
             QJsonObject{{AGENT, QJsonObject{{"result", listed}}}}}};
        return file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
               file.write(QJsonDocument(answers).toJson()) > 0;
    }

    // The real roostd, the plugin as built and the fixture agent.
    // `withSessions`: the plugin `sessions` is loaded too, whose document
    // holds the names the user gave the sessions (a stub: roostd reads only
    // the document, nothing of the plugin runs).
    // `listed`: the sessions of the fixture agent as the agent lists them
    // before the notifier starts (null: the default s1, idle): its baseline.
    bool Start(bool withSessions = false, const QJsonArray& listed = {}) {
        Roostd_ = std::make_unique<RoostdProcess>();
        if (withSessions) {
            const QString directory = Roostd_->PluginsPath() + "/sessions";
            QFile manifest(directory + "/plugin.json");
            if (!QDir().mkpath(directory) ||
                !manifest.open(QIODevice::WriteOnly) ||
                manifest.write(
                    R"({"id":"sessions","version":"1","api":"0"})") <= 0) {
                return false;
            }
            manifest.close();
        }
        if (!Roostd_->IsValid() ||
            !Roostd_->AddFixturePlugin("fix", FIXTURE_BACKEND_PATH) ||
            !QFile::link(NOTIFICATIONS_PLUGIN_DIR,
                         Roostd_->PluginsPath() + "/notifications") ||
            !PutListing(listed) ||
            !Roostd_->Start(ROOSTD_PATH, {"--log", Path("roostd.log")})) {
            return false;
        }
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        if (!WaitFor(hello) || !hello.result()) {
            return false;
        }
        // roostd has read what the backend asked for at its start, in order,
        // before it answers anything else the backend says: from now on the
        // backend is subscribed, and a state it is told is seen. The answer
        // with the sessions comes later (see WaitForTheBaseline).
        bool answered = false;
        for (int i = 0; i < 100 && !answered; ++i) {
            answered = Test().has_value();
            if (!answered) {
                QTest::qWait(50);
            }
        }
        return answered;
    }

    // The backend has read the answer to its sessions.list: the baseline is
    // in. roostd answers that request apart from the others, so it may come
    // after what the backend is told next.
    bool WaitForTheBaseline() {
        for (int i = 0; i < TIMEOUT_MS / 20; ++i) {
            if (Stderr().contains("read the baseline of")) {
                return true;
            }
            QTest::qWait(20);
        }
        return false;
    }

    rpc::Result Call(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // notifications.test, with the name of a command or for all.
    rpc::Result Test(const QString& name = {}) {
        QJsonObject params{{"command", "notifications.test"}};
        if (!name.isEmpty()) {
            params.insert("args", QJsonObject{{"name", name}});
        }
        return Call("commands.run", params);
    }

    // Has the fixture backend report these, in order. roostd has published
    // them when this returns.
    void Reports(const QJsonArray& messages) {
        const rpc::Result sent = Call(
            "commands.run",
            QJsonObject{{"command", "fixture.notify"}, {"args", messages}});
        QVERIFY2(sent, qPrintable(MessageOf(sent)));
    }

    // Has the fixture backend die, and waits until roostd has started it again
    // and it answers: roostd has announced the restart by then.
    void RestartAdapter() {
        // The backend exits without answering: an error, or nothing.
        Call("commands.run", QJsonObject{{"command", "fixture.crash"}});
        QTRY_VERIFY_WITH_TIMEOUT(
            Call("commands.run", QJsonObject{{"command", "fixture.notify"},
                                             {"args", QJsonArray{}}})
                .has_value(),
            TIMEOUT_MS);
    }

    // Replaces `settings` and leaves `results` alone, as the settings page.
    void PutSettings(const QJsonObject& settings) {
        const rpc::Result patched =
            Call("store.patch",
                 QJsonObject{{"plugin", PLUGIN},
                             {"patch", QJsonObject{{"settings", settings}}}});
        QVERIFY2(patched, qPrintable(MessageOf(patched)));
    }

    QJsonObject Document() {
        const rpc::Result got =
            Call("store.get", QJsonObject{{"plugin", PLUGIN}});
        return got ? got->toObject().value("document").toObject()
                   : QJsonObject();
    }

    QJsonObject Results() { return Document().value("results").toObject(); }

    // One command at a time, in the order they were queued: a command added
    // last is a barrier that runs after all before it, so that "nothing ran"
    // is checked after the runs that could have been wrong.
    std::unique_ptr<ScopedEnv> OneAtATime_;
    std::unique_ptr<ScopedEnv> Path_;
    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void init() {
        OneAtATime_ = std::make_unique<ScopedEnv>(
            "ROOST_NOTIFICATIONS_TEST_MAX_RUNNING", "1");
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        // Whatever a test sets, a player that is run is a stub.
        QVERIFY(PutPlayers());
        Path_ = std::make_unique<ScopedEnv>(
            "PATH", Path("bin").toUtf8() + ":" + qgetenv("PATH"));
    }

    void cleanup() {
        Client_.reset();
        Roostd_.reset();
        Path_.reset();
        OneAtATime_.reset();
    }

    void ABlockedSessionRunsTheCommandOnceWithTheEnvironmentAndStdin() {
        QVERIFY(Start());
        // One file of each kind for each session: two sessions run it.
        const QString run = QStringLiteral(
            "echo \"$ROOST_SESSION_ID\" >> '%1'; for v in ROOST_NOTIFY_VERSION "
            "ROOST_EVENT ROOST_AGENT ROOST_SESSION_ID ROOST_SESSION_TITLE "
            "ROOST_SESSION_CWD ROOST_STATE ROOST_MESSAGE ROOST_DETAIL; do "
            "printf '%s=%s\\n' "
            "\"$v\" \"${!v}\"; done > '%2/env.'\"$ROOST_SESSION_ID\"; cat > "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"'.tmp' && mv "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"'.tmp' "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"");
        PutSettings({{"commands",
                      QJsonArray{QJsonObject{{"name", "rec"},
                                             {"run", run.arg(Path("runs"),
                                                             Work_->path())},
                                             {"events", QJsonArray{"blocked"}}},
                                 QJsonObject{{"name", "fail"},
                                             {"run", "echo oops >&2; exit 3"},
                                             {"events", QJsonArray{"blocked"}}},
                                 Command("barrier", {"failed"})}}});

        // The adapters send only changes, so a session first reported as
        // blocked is a change: it runs, as s1 does when it turns blocked. The
        // same state again runs nothing.
        Reports({Report("born-blocked", "blocked", "Fresh"),
                 Report("s1", "working", "Fix the build", "/work/tree"),
                 Report("s1", "blocked", "Fix the build", "/work/tree"),
                 Report("s1", "blocked", "Fix the build", "/work/tree")});
        // The barrier runs after every run the events before it caused, and
        // so does its result.
        Reports({Report("b", "working"), Report("b", "failed")});
        QTRY_VERIFY_WITH_TIMEOUT(Results().contains("barrier") &&
                                     Results().contains("rec") &&
                                     Results().contains("fail"),
                                 TIMEOUT_MS);

        QCOMPARE(Lines("runs"), (QStringList{"born-blocked", "s1"}));
        QStringList env{"ROOST_NOTIFY_VERSION=1",
                        "ROOST_EVENT=blocked",
                        "ROOST_AGENT=" + AGENT,
                        "ROOST_SESSION_ID=s1",
                        "ROOST_SESSION_TITLE=Fix the build",
                        "ROOST_SESSION_CWD=/work/tree",
                        "ROOST_STATE=blocked",
                        "ROOST_MESSAGE=Fix the build needs you",
                        "ROOST_DETAIL="};
        env.sort();
        QCOMPARE(Lines("env.s1"), env);
        QCOMPARE(QJsonDocument::fromJson(Content("stdin.s1")).object(),
                 (QJsonObject{{"version", 1},
                              {"event", "blocked"},
                              {"agent", AGENT},
                              {"sessionId", "s1"},
                              {"title", "Fix the build"},
                              {"cwd", "/work/tree"},
                              {"state", "blocked"},
                              {"message", "Fix the build needs you"},
                              {"detail", ""}}));
        QCOMPARE(QJsonDocument::fromJson(Content("stdin.born-blocked"))
                     .object()
                     .value("message")
                     .toString(),
                 "Fresh needs you");

        // What the settings page shows: the last result of each command.
        const QJsonObject results = Results();
        const QJsonObject rec = results.value("rec").toObject();
        QCOMPARE(rec.value("exitCode").toInt(-1), 0);
        QVERIFY(!rec.contains("error"));
        QCOMPARE(rec.value("event").toString(), "blocked");
        QVERIFY(rec.value("at").toDouble() > 1e12);
        const QJsonObject fail = results.value("fail").toObject();
        QCOMPARE(fail.value("exitCode").toInt(-1), 3);
        QCOMPARE(fail.value("stderr").toString(), "oops\n");
        // The results did not touch what the user wrote.
        QCOMPARE(Document()
                     .value("settings")
                     .toObject()
                     .value("commands")
                     .toArray()
                     .size(),
                 3);
    }

    // The detail of a session is in the body of the desktop notification
    // (cut to 200 characters), whole in the environment and stdin of a
    // command, and ROOST_MESSAGE stays as it was.
    void TheDetailOfASessionIsInTheBodyTheEnvironmentAndStdin() {
        QVERIFY(Start());
        const rpc::Result subscribed = Call(
            "bus.subscribe", QJsonObject{{"pattern", "notifications.show"}});
        QVERIFY2(subscribed, qPrintable(MessageOf(subscribed)));
        QSignalSpy notified(Client_.get(), &RpcClient::NotificationReceived);
        const QString run = QStringLiteral(
            "printf '%s' \"$ROOST_DETAIL\" > "
            "'%1/detail.'\"$ROOST_SESSION_ID\"; "
            "printf '%s' \"$ROOST_MESSAGE\" > "
            "'%1/message.'\"$ROOST_SESSION_ID\"; "
            "cat > '%1/stdin.'\"$ROOST_SESSION_ID\"'.tmp' && mv "
            "'%1/stdin.'\"$ROOST_SESSION_ID\"'.tmp' "
            "'%1/stdin.'\"$ROOST_SESSION_ID\"");
        PutSettings({{"events", QJsonArray{"blocked", "done", "failed"}},
                     {"commands",
                      QJsonArray{QJsonObject{
                          {"name", "rec"}, {"run", run.arg(Work_->path())}}}}});
        const QString longDetail = QString(250, u'x');
        Reports({Report("d1", "working", "T1"),
                 Report("d1", "blocked", "T1", "/w",
                        "plan drafted, awaiting decision"),
                 Report("d2", "working", "T2"),
                 Report("d2", "done", "T2", "/w", longDetail),
                 Report("d3", "working", "T3"), Report("d3", "failed", "T3")});
        // The commands run one at a time in order: the last one is d3.
        QTRY_COMPARE_WITH_TIMEOUT(
            Results().value("rec").toObject().value("event").toString(),
            "failed", TIMEOUT_MS);

        // The events come on their own connection: wait for all three.
        const auto bodiesOf = [&notified] {
            QMap<QString, QString> bodies;
            for (const QList<QVariant>& arguments : notified) {
                const QJsonObject event =
                    arguments.at(1).value<QJsonValue>().toObject();
                if (event.value("name").toString() == "notifications.show") {
                    const QJsonObject payload =
                        event.value("payload").toObject();
                    bodies.insert(payload.value("session").toString(),
                                  payload.value("body").toString());
                }
            }
            return bodies;
        };
        QTRY_COMPARE_WITH_TIMEOUT(bodiesOf().size(), 3, TIMEOUT_MS);
        const QMap<QString, QString> bodies = bodiesOf();
        QCOMPARE(bodies.value("d1"),
                 "needs you: plan drafted, awaiting decision");
        QCOMPARE(bodies.value("d2"),
                 "is done: " + QString(200, u'x') + QString(u'\u2026'));
        QCOMPARE(bodies.value("d3"), "failed");

        QCOMPARE(Content("detail.d1"), "plan drafted, awaiting decision");
        QCOMPARE(Content("message.d1"), "T1 needs you");
        QCOMPARE(QJsonDocument::fromJson(Content("stdin.d1"))
                     .object()
                     .value("detail")
                     .toString(),
                 "plan drafted, awaiting decision");
        // Whole, not cut.
        QCOMPARE(Content("detail.d2"), longDetail.toUtf8());
        QCOMPARE(QJsonDocument::fromJson(Content("stdin.d2"))
                     .object()
                     .value("detail")
                     .toString(),
                 longDetail);
        QCOMPARE(Content("message.d2"), "T2 is done");
        // None: empty, as before.
        QCOMPARE(Content("detail.d3"), "");
        QVERIFY(QJsonDocument::fromJson(Content("stdin.d3"))
                    .object()
                    .contains("detail"));
    }

    // The list gives a session a name: roostd serves it as the title, so the
    // desktop notification, ROOST_SESSION_TITLE and ROOST_MESSAGE have it, and
    // the agent's title is back when the name is cleared.
    void ASessionNamedInTheListIsNotifiedUnderTheName() {
        QVERIFY(Start(true));
        const QString run = QStringLiteral(
            "echo \"$ROOST_SESSION_TITLE|$ROOST_MESSAGE\" >> '%1'");
        PutSettings({{"desktop", true},
                     {"commands",
                      QJsonArray{QJsonObject{{"name", "rec"},
                                             {"run", run.arg(Path("rec"))},
                                             {"events", QJsonArray{"blocked"}}},
                                 Command("barrier", {"failed"})}}});
        QSignalSpy notified(Client_.get(), &RpcClient::NotificationReceived);
        const QFuture<rpc::Result> subscribed = Client_->Request(
            "bus.subscribe", QJsonObject{{"pattern", "notifications.show"}});
        QVERIFY(WaitFor(subscribed) && subscribed.result());

        const auto name = [&](const QString& given) {
            QJsonObject names;
            if (!given.isEmpty()) {
                names.insert(AGENT + "/s1", given);
            }
            const rpc::Result set =
                Call("store.set",
                     QJsonObject{{"plugin", "sessions"},
                                 {"document", QJsonObject{{"names", names}}}});
            QVERIFY2(set, qPrintable(MessageOf(set)));
        };
        // The titles that the desktop notifications had, in order.
        const auto shown = [&] {
            QStringList titles;
            for (const QList<QVariant>& call : notified) {
                if (call[0].toString() == "bus.event") {
                    titles.append(call[1]
                                      .toJsonValue()
                                      .toObject()
                                      .value("payload")
                                      .toObject()
                                      .value("title")
                                      .toString());
                }
            }
            return titles;
        };

        name("Given name");
        Reports({Report("s1", "working", "Agent title"),
                 Report("s1", "blocked", "Agent title")});
        QTRY_COMPARE_WITH_TIMEOUT(shown(), QStringList{"Given name"},
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Lines("rec"), QStringList{"Given name|Given name needs you"},
            TIMEOUT_MS);

        // Cleared: the agent's title again.
        name(QString());
        Reports({Report("s1", "working", "Agent title"),
                 Report("s1", "blocked", "Agent title")});
        QTRY_COMPARE_WITH_TIMEOUT(
            shown(), (QStringList{"Given name", "Agent title"}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Lines("rec"),
            (QStringList{"Agent title|Agent title needs you",
                         "Given name|Given name needs you"}),
            TIMEOUT_MS);
    }

    // A session that sat in blocked before the notifier started, then got a
    // name: roostd tells its state again for the new title, which is no change.
    // A session that is new after the baseline and blocked still notifies.
    void ARenameOfASessionKnownInTheBaselineNotifiesNothing() {
        QVERIFY(Start(
            true, QJsonArray{QJsonObject{{"id", "s1"}, {"state", "blocked"}}}));
        QVERIFY(WaitForTheBaseline());
        const QString run =
            QStringLiteral("echo \"$ROOST_SESSION_ID\" >> '%1'");
        PutSettings({{"commands",
                      QJsonArray{QJsonObject{{"name", "rec"},
                                             {"run", run.arg(Path("rec"))},
                                             {"events", QJsonArray{"blocked"}}},
                                 Command("barrier", {"failed"})}}});
        QSignalSpy notified(Client_.get(), &RpcClient::NotificationReceived);
        const QFuture<rpc::Result> subscribed = Client_->Request(
            "bus.subscribe", QJsonObject{{"pattern", "session.stateChanged"}});
        QVERIFY(WaitFor(subscribed) && subscribed.result());

        const rpc::Result set = Call(
            "store.set",
            QJsonObject{
                {"plugin", "sessions"},
                {"document", QJsonObject{{"names", QJsonObject{{AGENT + "/s1",
                                                                "Given"}}}}}});
        QVERIFY2(set, qPrintable(MessageOf(set)));
        // roostd has told the rename, before the backend tells anything.
        QTRY_VERIFY_WITH_TIMEOUT(notified.size() >= 1, TIMEOUT_MS);

        Reports({Report("fresh", "blocked", "Fresh")});
        Reports({Report("b", "working"), Report("b", "failed")});
        QTRY_VERIFY_WITH_TIMEOUT(
            Results().contains("barrier") && Results().contains("rec"),
            TIMEOUT_MS);
        QCOMPARE(Lines("rec"), (QStringList{"fresh"}));
    }

    void NothingOfASessionIsRunAsShell() {
        QVERIFY(Start());
        const QString pwned = Path("pwned");
        // All the quotes at once, to arrive intact; then each way to run
        // something from a title that a command line that took it would.
        const QString nasty = QStringLiteral("a\"b'c`d` $HOME \\ \n x");
        const QString cwd =
            QStringLiteral("/tmp/it's \"x\"/$(touch %1)").arg(pwned);
        const QString run = QStringLiteral(
            "printf '%s\\n' \"$ROOST_SESSION_ID\" >> '%1'; printf '%s' "
            "\"$ROOST_SESSION_TITLE\" > '%2/title.'\"$ROOST_SESSION_ID\"; "
            "printf '%s' \"$ROOST_SESSION_CWD\" > '%2/cwd'; printf '%s' "
            "\"$ROOST_MESSAGE\" > '%2/message.'\"$ROOST_SESSION_ID\"; cat > "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"'.tmp' && mv "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"'.tmp' "
            "'%2/stdin.'\"$ROOST_SESSION_ID\"");
        PutSettings({{"commands",
                      QJsonArray{QJsonObject{{"name", "rec"},
                                             {"run", run.arg(Path("ids"),
                                                             Work_->path())},
                                             {"events", QJsonArray{"blocked"}}},
                                 Command("barrier", {"failed"})}}});
        const QMap<QString, QString> titles{
            {"nasty", nasty},
            {"subst", QStringLiteral("$(touch %1)").arg(pwned)},
            {"backtick", QStringLiteral("`touch %1`").arg(pwned)},
            {"chain", QStringLiteral("\"; touch %1; echo \"").arg(pwned)},
            {"single", QStringLiteral("'; touch %1; echo '").arg(pwned)}};
        QJsonArray reports;
        for (auto it = titles.begin(); it != titles.end(); ++it) {
            reports.append(Report(it.key(), "working", it.value(), cwd));
            reports.append(Report(it.key(), "blocked", it.value(), cwd));
        }
        Reports(reports);
        Reports({Report("b", "working"), Report("b", "failed")});
        QTRY_VERIFY_WITH_TIMEOUT(Results().contains("barrier") &&
                                     Lines("ids").size() == titles.size(),
                                 TIMEOUT_MS);
        // Every run is over: reading its stdin to the end is the last thing it
        // does, and the file is whole JSON then.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QString& id : titles.keys()) {
                    if (QJsonDocument::fromJson(Content("stdin." + id))
                            .isNull()) {
                        return false;
                    }
                }
                return true;
            }(),
            TIMEOUT_MS);

        QVERIFY(!QFile::exists(pwned));
        for (auto it = titles.begin(); it != titles.end(); ++it) {
            const QString& id = it.key();
            QCOMPARE(QString::fromUtf8(Content("title." + id)), it.value());
            QCOMPARE(QString::fromUtf8(Content("message." + id)),
                     it.value() + " needs you");
            const QJsonObject input =
                QJsonDocument::fromJson(Content("stdin." + id)).object();
            QCOMPARE(input.value("title").toString(), it.value());
            QCOMPARE(input.value("cwd").toString(), cwd);
            QCOMPARE(input.value("message").toString(),
                     it.value() + " needs you");
        }
        QCOMPARE(QString::fromUtf8(Content("cwd")), cwd);
    }

    void ACommandThatRunsPastTheTimeoutIsKilledWithItsGroup() {
        // The 10 s of a command are too long for a test.
        const ScopedEnv timeout("ROOST_NOTIFICATIONS_TEST_TIMEOUT_MS", "5000");
        QVERIFY(Start());
        PutSettings(
            {{"commands",
              QJsonArray{QJsonObject{
                  {"name", "hang"},
                  {"run",
                   QStringLiteral("sleep 600 & echo $! > '%1'; echo $$ > "
                                  "'%2'; wait")
                       .arg(Path("child.pid"), Path("shell.pid"))},
                  {"events", QJsonArray{"blocked"}}}}}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_VERIFY_WITH_TIMEOUT(
            !Lines("child.pid").isEmpty() && !Lines("shell.pid").isEmpty(),
            TIMEOUT_MS);
        const qint64 child = Lines("child.pid").first().toLongLong();
        const qint64 shell = Lines("shell.pid").first().toLongLong();
        QVERIFY(child > 1 && shell > 1);
        QVERIFY(IsRunning(child));

        QTRY_VERIFY_WITH_TIMEOUT(Results().contains("hang"), 3 * TIMEOUT_MS);
        const QJsonObject hang = Results().value("hang").toObject();
        QCOMPARE(hang.value("error").toString(), "timeout");
        QVERIFY(!hang.contains("exitCode"));
        QCOMPARE(hang.value("event").toString(), "blocked");
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(child) && !IsRunning(shell),
                                 TIMEOUT_MS);
    }

    void ACommandDiesWithTheBackendThatIsKilled() {
        // The timeout is far away: only the backend's end can explain the
        // death of the command.
        const ScopedEnv timeout("ROOST_NOTIFICATIONS_TEST_TIMEOUT_MS", "60000");
        QVERIFY(Start());
        PutSettings(
            {{"commands",
              QJsonArray{QJsonObject{
                  {"name", "hang"},
                  {"run",
                   QStringLiteral("sleep 600 & echo $! > '%1'; echo $$ > '%2'; "
                                  "echo $PPID > '%3'; wait")
                       .arg(Path("child.pid"), Path("shell.pid"),
                            Path("backend.pid"))},
                  {"events", QJsonArray{"blocked"}}}}}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_VERIFY_WITH_TIMEOUT(!Lines("child.pid").isEmpty() &&
                                     !Lines("shell.pid").isEmpty() &&
                                     !Lines("backend.pid").isEmpty(),
                                 TIMEOUT_MS);
        const qint64 child = Lines("child.pid").first().toLongLong();
        const qint64 shell = Lines("shell.pid").first().toLongLong();
        const qint64 backend = Lines("backend.pid").first().toLongLong();
        QVERIFY(child > 1 && shell > 1 && backend > 1);
        QVERIFY(IsRunning(child));

        // The process is the backend roostd started: the parent of the shell
        // is a child of this roostd and runs the plugin's binary.
        QProcess ps;
        ps.start("ps",
                 {"-o", "ppid=,command=", "-p", QString::number(backend)});
        QVERIFY(ps.waitForFinished(TIMEOUT_MS));
        const QString line = QString::fromUtf8(ps.readAllStandardOutput());
        QVERIFY2(line.trimmed().startsWith(
                     QString::number(Roostd_->ProcessId()) + " "),
                 qPrintable(line));
        QVERIFY2(line.contains("notifications-backend"), qPrintable(line));

        QCOMPARE(::kill(static_cast<pid_t>(backend), SIGKILL), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !IsRunning(child) && !IsRunning(shell) && GroupIsGone(shell), 2000);
    }

    void TwoCommandsRunningAtOnceDieWithTheBackendThatIsKilled() {
        // The watchdog of the second command is forked from a backend that
        // holds the lifeline of the first: the copy it inherits must not keep
        // that pipe open.
        const ScopedEnv timeout("ROOST_NOTIFICATIONS_TEST_TIMEOUT_MS", "60000");
        // Side by side, not one after the other as in the other cases.
        const ScopedEnv together("ROOST_NOTIFICATIONS_TEST_MAX_RUNNING", "2");
        QVERIFY(Start());
        QJsonArray commands;
        for (const QString name : {"first", "second"}) {
            commands.append(QJsonObject{
                {"name", name},
                {"run",
                 QStringLiteral("sleep 600 & echo $! > '%1'; "
                                "echo $$ > '%2'; echo $PPID > '%3'; "
                                "wait")
                     .arg(Path(name + "-child.pid"), Path(name + "-shell.pid"),
                          Path("backend.pid"))},
                {"events", QJsonArray{"blocked"}}});
        }
        PutSettings({{"commands", commands}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_VERIFY_WITH_TIMEOUT(!Lines("first-child.pid").isEmpty() &&
                                     !Lines("first-shell.pid").isEmpty() &&
                                     !Lines("second-child.pid").isEmpty() &&
                                     !Lines("second-shell.pid").isEmpty() &&
                                     !Lines("backend.pid").isEmpty(),
                                 TIMEOUT_MS);
        const qint64 backend = Lines("backend.pid").first().toLongLong();
        QVERIFY(backend > 1);
        QList<qint64> children;
        QList<qint64> shells;
        for (const QString name : {"first", "second"}) {
            children.append(Lines(name + "-child.pid").first().toLongLong());
            shells.append(Lines(name + "-shell.pid").first().toLongLong());
        }
        for (const qint64 pid : children + shells) {
            QVERIFY(pid > 1);
            QVERIFY(IsRunning(pid));
        }

        // The second watchdog came from a backend that held the lifeline of
        // the first, and has only its own: with a copy of the other, the first
        // command would live until the second watchdog is gone.
        for (const qint64 shell : shells) {
            const qint64 watchdog = WatchdogOf(shell);
            QVERIFY(watchdog > 1);
            const int held = OpenDescriptors(watchdog);
            QVERIFY2(held >= 0, "descriptors cannot be read");
            QCOMPARE(held, 1);
        }

        QCOMPARE(::kill(static_cast<pid_t>(backend), SIGKILL), 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            !IsRunning(children[0]) && !IsRunning(children[1]) &&
                !IsRunning(shells[0]) && !IsRunning(shells[1]) &&
                GroupIsGone(shells[0]) && GroupIsGone(shells[1]),
            2000);
    }

    void ACommandThatEndsLeavesNoProcessOfItsGroupBehind() {
        QVERIFY(Start());
        PutSettings({{"commands", QJsonArray{QJsonObject{
                                      {"name", "quick"},
                                      {"run", QStringLiteral("echo $$ > '%1'")
                                                  .arg(Path("shell.pid"))},
                                      {"events", QJsonArray{"blocked"}}}}}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_VERIFY_WITH_TIMEOUT(Results().contains("quick"), TIMEOUT_MS);
        QVERIFY(!Lines("shell.pid").isEmpty());
        const qint64 shell = Lines("shell.pid").first().toLongLong();
        QVERIFY(shell > 1);
        // The watchdog has seen the end of the command and left.
        QTRY_VERIFY_WITH_TIMEOUT(GroupIsGone(shell), 1000);
    }

    void TheEventsOfTheSettingsAndOfACommandFilterTheRuns() {
        QVERIFY(Start());
        PutSettings(
            {{"events", QJsonArray{"blocked", "done"}},
             {"commands",
              QJsonArray{
                  Command("all"), Command("blocked-only", {"blocked"}),
                  // The settings leave failed out, whatever it says.
                  Command("failed-too", {"blocked", "done", "failed"}, true),
                  Command("failed-only", {"failed"}), Command("off", {}, false),
                  // Last in the order of a run: it runs after the others for
                  // the last event, so that all that could run has run.
                  Command("barrier", {"done"})}}});
        Reports({Report("s", "working"), Report("s", "blocked"),
                 Report("s", "done"), Report("s", "failed"),
                 Report("barrier", "working"), Report("barrier", "done")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("barrier.log"),
                                  (QStringList{"done:barrier", "done:s"}),
                                  TIMEOUT_MS);

        const QStringList all{"blocked:s", "done:barrier", "done:s"};
        QCOMPARE(Lines("all.log"), all);
        QCOMPARE(Lines("failed-too.log"), all);
        QCOMPARE(Lines("blocked-only.log"), QStringList{"blocked:s"});
        QVERIFY(!QFile::exists(Path("failed-only.log")));
        QVERIFY(!QFile::exists(Path("off.log")));
    }

    void TheTestCommandRunsOneCommandOrEveryEnabledOne() {
        QVERIFY(Start());
        const rpc::Result none = Test();
        QVERIFY2(none, qPrintable(MessageOf(none)));
        QCOMPARE(none->toObject().value("ran").toArray(), QJsonArray{});

        const QString run = QStringLiteral(
            "echo \"$ROOST_EVENT|$ROOST_MESSAGE|$ROOST_SESSION_ID\" >> '%1'; "
            "cat > '%2.tmp' && mv '%2.tmp' '%2'");
        PutSettings({{"commands",
                      QJsonArray{QJsonObject{{"name", "a"},
                                             {"run", run.arg(Path("a.log"),
                                                             Path("a.stdin"))},
                                             // The filters are not asked.
                                             {"events", QJsonArray{"done"}}},
                                 Command("off", {}, false), Command("b")}}});

        const rpc::Result named = Test("a");
        QVERIFY2(named, qPrintable(MessageOf(named)));
        QCOMPARE(named->toObject().value("ran").toArray(), QJsonArray{"a"});
        QTRY_COMPARE_WITH_TIMEOUT(
            Lines("a.log"), QStringList{"test|Test notification from roost|"},
            TIMEOUT_MS);
        // The command writes a.log first and its stdin to a.stdin last: the
        // file is whole JSON only once the run is over.
        QTRY_VERIFY_WITH_TIMEOUT(
            !QJsonDocument::fromJson(Content("a.stdin")).isNull(), TIMEOUT_MS);
        const QJsonObject input =
            QJsonDocument::fromJson(Content("a.stdin")).object();
        QCOMPARE(input.value("event").toString(), "test");
        QCOMPARE(input.value("message").toString(),
                 "Test notification from roost");

        const rpc::Result every = Test();
        QVERIFY2(every, qPrintable(MessageOf(every)));
        QCOMPARE(every->toObject().value("ran").toArray(),
                 (QJsonArray{"a", "b"}));
        // One at a time, in the order of the settings: when b, the last, has
        // run, off would have.
        QTRY_VERIFY_WITH_TIMEOUT(Lines("b.log") == QStringList{"test:"},
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Lines("a.log").size(), 2, TIMEOUT_MS);
        QVERIFY(!QFile::exists(Path("off.log")));

        // A disabled command is run when it is asked for by name.
        const rpc::Result off = Test("off");
        QVERIFY2(off, qPrintable(MessageOf(off)));
        QCOMPARE(off->toObject().value("ran").toArray(), QJsonArray{"off"});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("off.log"), QStringList{"test:"},
                                  TIMEOUT_MS);

        const rpc::Result unknown = Test("nope");
        QVERIFY(!unknown);
        QCOMPARE(unknown.error().Code,
                 static_cast<int>(rpc::EErrorCode::InvalidParams));
        QVERIFY(unknown.error().Message.contains("nope"));
        const rpc::Result other = Call(
            "commands.run", QJsonObject{{"command", "notifications.nothing"}});
        QVERIFY(!other);
    }

    // The sound is played by the runner, after the commands of the event, one
    // at a time here: a run of a later event is a barrier for the sound of an
    // earlier one.
    void TheSoundPlaysThePlatformPlayerForTheEventsOfTheSettings() {
        QVERIFY(Start());
        PutSettings(
            {{"sound", true},
             {"events", QJsonArray{"blocked", "done"}},
             {"commands", QJsonArray{Command("barrier", {"blocked"})}}});
        // failed is not in the events: no sound.
        Reports({Report("s", "working"), Report("s", "blocked"),
                 Report("t", "failed"), Report("u", "working"),
                 Report("u", "done")});
        Reports({Report("w", "blocked")});
        QStringList played{Played("blocked", "s"), Played("blocked", "w"),
                           Played("done", "u")};
        played.sort();
        QTRY_COMPARE_WITH_TIMEOUT(Lines("player.log"), played, TIMEOUT_MS);

        // The sound is no command of the user: it leaves no result and is no
        // entry of the settings. The barrier of one more event starts after
        // the sound of w and its result.
        // The result of this run is the one stamped after its report: the
        // earlier runs ended before their sounds were logged.
        const qint64 reported = QDateTime::currentMSecsSinceEpoch();
        Reports({Report("x", "working"), Report("x", "blocked")});
        QTRY_VERIFY_WITH_TIMEOUT(
            Results().value("barrier").toObject().value("at").toDouble() >=
                static_cast<double>(reported),
            TIMEOUT_MS);
        QCOMPARE(Lines("barrier.log").size(), 3);
        QCOMPARE(Results().keys(), QStringList{"barrier"});
        QCOMPARE(Document()
                     .value("settings")
                     .toObject()
                     .value("commands")
                     .toArray()
                     .size(),
                 1);
    }

    void TheSoundIsOffByDefaultAndForAValueThatIsNoBoolean() {
        QVERIFY(Start());
        PutSettings({{"commands", QJsonArray{Command("c", {"blocked"})}}});
        Reports({Report("s", "working"), Report("s", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log"), QStringList{"blocked:s"},
                                  TIMEOUT_MS);
        PutSettings({{"sound", "yes"},
                     {"commands", QJsonArray{Command("c", {"blocked"})}}});
        Reports({Report("t", "working"), Report("t", "blocked")});
        // The command of the second event starts after what the first event
        // would have played.
        Reports({Report("u", "working"), Report("u", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log").size(), 3, TIMEOUT_MS);
        QVERIFY(!QFile::exists(Path("player.log")));
    }

    void AFailingPlayerLeavesNoResultAndDoesNotStopTheRest() {
        QVERIFY(PutPlayers(127, "player: command not found"));
        QVERIFY(Start());
        PutSettings({{"sound", true},
                     {"commands", QJsonArray{Command("c", {"blocked"})}}});
        // The command of the third event starts after the failed sound of the
        // second.
        Reports({Report("s", "working"), Report("s", "blocked")});
        Reports({Report("t", "working"), Report("t", "blocked")});
        Reports({Report("u", "working"), Report("u", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log").size(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Lines("player.log").size() >= 2, TIMEOUT_MS);
        QCOMPARE(Results().keys(), QStringList{"c"});
        // The missing player is one warning of the backend, not one for each
        // event: three events have run it by now. It comes through roostd's
        // pipe, so it may lag behind the logs of the commands.
        // A warning of the plugin in roostd.log, with no prefix left in it.
        QTRY_VERIFY_WITH_TIMEOUT(
            Stderr().contains(QRegularExpression(
                R"( W roost\.plugin\.notifications: notifications: the sound )"
                R"(player \()")),
            TIMEOUT_MS);
        QCOMPARE(Stderr().count("the sound player ("), 1);
        QTRY_VERIFY_WITH_TIMEOUT(Stderr().contains("player: command not found"),
                                 TIMEOUT_MS);
        QVERIFY(!Stderr().contains("<4>"));
    }

    void NoCommandRunsWithCustomOffAndTheyStayInTheDocument() {
        QVERIFY(Start());
        // The sound runs after the commands of an event: it is the barrier.
        PutSettings({{"sound", true},
                     {"custom", false},
                     {"commands", QJsonArray{Command("c", {"blocked"})}}});
        Reports({Report("s", "working"), Report("s", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("player.log"),
                                  QStringList{Played("blocked", "s")},
                                  TIMEOUT_MS);
        QVERIFY(!QFile::exists(Path("c.log")));
        QCOMPARE(Document()
                     .value("settings")
                     .toObject()
                     .value("commands")
                     .toArray()
                     .size(),
                 1);

        PutSettings({{"sound", true},
                     {"custom", true},
                     {"commands", QJsonArray{Command("c", {"blocked"})}}});
        Reports({Report("t", "working"), Report("t", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log"), QStringList{"blocked:t"},
                                  TIMEOUT_MS);
    }

    void TheTestPlaysTheSoundWhenItIsOnAndRunsNoCommandWithCustomOff() {
        QVERIFY(Start());
        PutSettings({{"sound", true},
                     {"custom", false},
                     {"commands", QJsonArray{Command("c")}}});
        const rpc::Result all = Test();
        QVERIFY2(all, qPrintable(MessageOf(all)));
        QCOMPARE(all->toObject().value("ran").toArray(), QJsonArray{});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("player.log"),
                                  QStringList{Played("test", "")}, TIMEOUT_MS);
        // A command asked for by name is not run either, but the name is
        // still checked.
        const rpc::Result named = Test("c");
        QVERIFY2(named, qPrintable(MessageOf(named)));
        QCOMPARE(named->toObject().value("ran").toArray(), QJsonArray{});
        QVERIFY(!Test("nope"));
        QTRY_COMPARE_WITH_TIMEOUT(Lines("player.log").size(), 2, TIMEOUT_MS);

        // Sound off, commands on: the command runs, the sound does not. The
        // second Test is a barrier: its command starts after the sound of
        // the first would have played.
        PutSettings({{"sound", false},
                     {"custom", true},
                     {"commands", QJsonArray{Command("c")}}});
        QVERIFY(Test("c"));
        QVERIFY(Test("c"));
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log").size(), 2, TIMEOUT_MS);
        QCOMPARE(Lines("player.log").size(), 2);
    }

    void ASettingsChangeIsSeenWithoutARestart() {
        QVERIFY(Start());
        PutSettings({{"commands", QJsonArray{Command("one", {"blocked"})}}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("one.log"), QStringList{"blocked:s1"},
                                  TIMEOUT_MS);

        // Through the socket, as the settings page: another command, and the
        // events of the whole.
        PutSettings({{"events", QJsonArray{"done"}},
                     {"commands", QJsonArray{Command("two", {"done"})}}});
        Reports({Report("s2", "working"), Report("s2", "blocked"),
                 Report("s2", "done")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("two.log"), QStringList{"done:s2"},
                                  TIMEOUT_MS);
        // one is gone, and blocked is out.
        QCOMPARE(Lines("one.log"), QStringList{"blocked:s1"});
        // The result of a command that is gone goes with it.
        QTRY_VERIFY_WITH_TIMEOUT(
            !Results().contains("one") && Results().contains("two"),
            TIMEOUT_MS);
    }

    void TheResultOfACommandThatEndsAfterItsRemovalIsDropped() {
        // Two at a time: "two" must run while "one" is held.
        const ScopedEnv together("ROOST_NOTIFICATIONS_TEST_MAX_RUNNING", "2");
        QVERIFY(Start());
        // A command that logs, then holds until its gate is opened.
        const QString gateOne = Path("gate-one");
        const QString gateTwo = Path("gate-two");
        const auto held = [this](const QString& name, const QString& gate) {
            QJsonObject command = Command(name, {"blocked"});
            command.insert("run",
                           LogCommand(name) +
                               QStringLiteral("; while [ ! -e '%1' ]; do sleep "
                                              "0.05; done")
                                   .arg(gate));
            return command;
        };
        const auto open = [](const QString& gate) {
            static_cast<void>(QFile(gate).open(QIODevice::WriteOnly));
        };
        // A test that fails early must not leave the loops running.
        const QScopeGuard gates([&] {
            open(gateOne);
            open(gateTwo);
        });

        PutSettings({{"commands", QJsonArray{held("one", gateOne)}}});
        Reports({Report("s1", "working"), Report("s1", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("one.log"), QStringList{"blocked:s1"},
                                  TIMEOUT_MS);

        // The command is gone while it runs. "two" runs only under the new
        // settings, so its line in two.log is the sign that the change is
        // applied: "one" is held until then, else its result could come before
        // the change and be dropped by the change alone, without the fix. The
        // run of "two" for s3 waits in the queue behind both.
        PutSettings({{"commands", QJsonArray{held("two", gateTwo)}}});
        Reports({Report("s2", "working"), Report("s2", "blocked"),
                 Report("s3", "working"), Report("s3", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("two.log"), QStringList{"blocked:s2"},
                                  TIMEOUT_MS);

        // The run of s3 starts when "one" ends, and the runner hands the
        // result of "one" to the notifier in the same call: the line of s3 is
        // after the result of "one" is taken. The result of "two" is written
        // only when its gate is open, so after it. Both go to the store in
        // that order, and "nothing more of one" is checked after them.
        open(gateOne);
        QTRY_COMPARE_WITH_TIMEOUT(Lines("two.log"),
                                  (QStringList{"blocked:s2", "blocked:s3"}),
                                  TIMEOUT_MS);
        open(gateTwo);
        QTRY_VERIFY_WITH_TIMEOUT(Results().contains("two"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Results().contains("one"), TIMEOUT_MS);
    }

    void ABadFieldIsSkippedAndTheRestWorks() {
        QVERIFY(Start());
        PutSettings(
            {{"desktop", "yes"},
             // Not booleans: the sound stays off and the commands on.
             {"sound", "yes"},
             {"custom", "no"},
             {"events", "blocked"},
             {"commands",
              QJsonArray{QJsonObject{{"name", ""}, {"run", "true"}},
                         QJsonObject{{"name", "no-run"}}, QJsonValue(5),
                         Command("good", QJsonArray{"blocked", "bogus"}),
                         Command("good", {"blocked"}),
                         QJsonObject{{"name", "bad-enabled"},
                                     {"run", LogCommand("bad-enabled")},
                                     {"enabled", "no"}}}}});
        Reports({Report("s", "working"), Report("s", "blocked")});
        // The defaults of `events` hold: blocked is in them.
        QTRY_VERIFY_WITH_TIMEOUT(Lines("bad-enabled.log").size() == 1 &&
                                     Lines("good.log").size() == 1,
                                 TIMEOUT_MS);
        QCOMPARE(Lines("good.log"), QStringList{"blocked:s"});
    }

    void ARemovedSessionIsForgotten() {
        QVERIFY(Start());
        PutSettings({{"commands", QJsonArray{Command("c", {"blocked"}),
                                             Command("barrier", {"failed"})}}});
        Reports({Report("s", "working"), Report("s", "blocked"),
                 QJsonObject{{"jsonrpc", "2.0"},
                             {"method", "session.removed"},
                             {"params",
                              QJsonObject{{"agent", AGENT}, {"session", "s"}}}},
                 // The same id again is a new session: blocked is its first
                 // state, a change, and runs again. Without the removal it
                 // would be the same state.
                 Report("s", "blocked"), Report("s", "blocked")});
        Reports({Report("b", "working"), Report("b", "failed")});
        QTRY_VERIFY_WITH_TIMEOUT(Lines("barrier.log").size() == 1, TIMEOUT_MS);
        QCOMPARE(Lines("c.log"), (QStringList{"blocked:s", "blocked:s"}));
    }

    void ARestartOfTheAdapterForgetsTheStatesOfItsAgents() {
        QVERIFY(Start());
        PutSettings({{"commands", QJsonArray{Command("c", {"blocked"}),
                                             Command("barrier", {"failed"})}}});
        Reports({Report("s", "working"), Report("s", "blocked")});
        QTRY_COMPARE_WITH_TIMEOUT(Lines("c.log"), QStringList{"blocked:s"},
                                  TIMEOUT_MS);

        // The adapter does not tell what changed while it was down: the
        // session may have worked and been blocked again. Its next report of
        // blocked is a change, not a repeat.
        RestartAdapter();
        Reports({Report("s", "blocked")});
        Reports({Report("b", "working"), Report("b", "failed")});
        QTRY_VERIFY_WITH_TIMEOUT(Lines("barrier.log").size() == 1, TIMEOUT_MS);
        QCOMPARE(Lines("c.log"), (QStringList{"blocked:s", "blocked:s"}));
    }
};

QTEST_GUILESS_MAIN(NotificationsTest)
#include "notifications_test.moc"
