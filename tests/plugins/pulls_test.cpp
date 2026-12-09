// The pulls plugin: the real roostd with the real backend, a fixture agent that
// lists sessions and reports their changes, a real git repository in a
// temporary directory and a fake `gh` script first in PATH. Nothing here runs
// the real `gh` or touches the network: every test puts its own PATH, in which
// the fake is the only `gh` (and in the test of a missing `gh` there is none).

#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "pulls/backend/pull_info.hpp"

using namespace roost;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString AGENT = QStringLiteral("fix-agent");
const QString PLUGIN = QStringLiteral("pulls");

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
                   const QString& cwd) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params", QJsonObject{{"agent", AGENT},
                               {"session", QJsonObject{{"id", id},
                                                       {"title", id},
                                                       {"cwd", cwd},
                                                       {"state", state}}}}}};
}

QJsonObject Removal(const QString& id) {
    return {{"jsonrpc", "2.0"},
            {"method", "session.removed"},
            {"params", QJsonObject{{"agent", AGENT}, {"session", id}}}};
}

QJsonObject Session(const QString& id, const QString& cwd) {
    return {{"id", id}, {"title", id}, {"cwd", cwd}, {"state", "idle"}};
}

bool WriteFile(const QString& path, const QByteArray& content,
               bool executable = false) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate) ||
        file.write(content) < 0) {
        return false;
    }
    file.close();
    return !executable ||
           file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                               QFile::ExeOwner);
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

// What `gh pr view --json` prints for a pull request of the number, in the
// state, with the checks and the review decision.
QByteArray PullJson(int number, const QString& state, const QJsonArray& checks,
                    const QString& review = {}) {
    return QJsonDocument(
               QJsonObject{
                   {"number", number},
                   {"state", state},
                   {"url",
                    QString("https://github.com/o/r/pull/%1").arg(number)},
                   {"reviewDecision", review},
                   {"statusCheckRollup", checks}})
        .toJson(QJsonDocument::Compact);
}

QJsonObject Run(const QString& status, const QString& conclusion) {
    return {{"__typename", "CheckRun"},
            {"status", status},
            {"conclusion", conclusion}};
}

QJsonObject Context(const QString& state) {
    return {{"__typename", "StatusContext"}, {"state", state}};
}

// The fake `gh` (tests/fixtures/pulls_fake_gh.sh): `gh pr view <branch> --json
// <fields>`, the only call the plugin makes. What it does is told by files of
// $GH_FAKE_DIR:
//   pr.<branch>.json   printed, exit 0
//   fail.<branch>      its text on stderr, exit 4
//   hang.<branch>      never ends (its pid in hang.pid)
//   none of them       "no pull requests found", exit 1, as gh says
// gh.log gets "+<branch> <directory> <fields>" when a run starts and
// "-<branch>" when it ends, so that runs that overlap show.
QByteArray FakeGh() {
    QFile file(QStringLiteral(FAKE_GH_PATH));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

}  // namespace

class PullsTest : public QObject {
    Q_OBJECT

private:
    QString Path(const QString& name) const { return Work_->filePath(name); }

    QByteArray Content(const QString& name) const {
        QFile file(Path(name));
        return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
    }

    // What roostd and its backends wrote to stderr (roostd --log).
    QString Log() const { return QString::fromUtf8(Content("roostd.log")); }

    // The lines of gh.log, as the fake wrote them.
    QStringList GhLog() const {
        return QString::fromUtf8(Content("gh/gh.log"))
            .split(u'\n', Qt::SkipEmptyParts);
    }

    // How many times gh was run for the branch.
    qsizetype GhRuns(const QString& branch) const {
        return GhLog().filter(QRegularExpression("^\\+" + branch + " ")).size();
    }

    // A real git repository in `name` of the test directory, on `branch`, with
    // one commit and a directory `sub`. Its path as git says it.
    QString MakeRepo(const QString& name, const QString& branch) {
        const QString dir = Path(name);
        if (!QDir().mkpath(dir + "/sub")) {
            return {};
        }
        for (const QStringList& arguments :
             {QStringList{"init", "-q"},
              QStringList{"checkout", "-q", "-b", branch},
              QStringList{"-c", "user.name=t", "-c", "user.email=t@t", "commit",
                          "-q", "--allow-empty", "-m", "x"}}) {
            QProcess git;
            git.setWorkingDirectory(dir);
            git.start(RealGit_, arguments);
            if (!git.waitForFinished(TIMEOUT_MS) || git.exitCode() != 0) {
                qWarning() << "git" << arguments << git.readAllStandardError();
                return {};
            }
        }
        return QFileInfo(dir).canonicalFilePath();
    }

    void PutGh(const QString& branch, const QByteArray& json) {
        QVERIFY(WriteFile(Path("gh/pr." + branch + ".json"), json));
    }

    // The fixture agent lists these from now on.
    void SetSessions(const QJsonArray& sessions) {
        const QJsonObject answers{
            {"agent.listSessions",
             QJsonObject{{AGENT, QJsonObject{{"result", sessions}}}}}};
        QVERIFY(WriteFile(Roostd_->PluginsPath() + "/fix/agent.json",
                          QJsonDocument(answers).toJson()));
    }

    // The real roostd, the fixture agent with `sessions` and the plugin as
    // built, with `flags` added to the command of its backend (as a user
    // edits plugin.json).
    bool Start(const QJsonArray& sessions, const QStringList& flags = {}) {
        Roostd_ = std::make_unique<RoostdProcess>();
        if (!Roostd_->IsValid() ||
            !Roostd_->AddFixturePlugin("fix", FIXTURE_BACKEND_PATH)) {
            return false;
        }
        SetSessions(sessions);
        const QString plugin = Roostd_->PluginsPath() + "/pulls";
        QFile manifest(QString(PULLS_PLUGIN_DIR) + "/plugin.json");
        if (!QDir().mkpath(plugin) || !manifest.open(QIODevice::ReadOnly) ||
            !QFile::link(QString(PULLS_PLUGIN_DIR) + "/backend",
                         plugin + "/backend")) {
            return false;
        }
        QJsonObject json = QJsonDocument::fromJson(manifest.readAll()).object();
        QJsonArray command =
            json.value("backend").toObject().value("command").toArray();
        for (const QString& flag : flags) {
            command.append(flag);
        }
        json["backend"] = QJsonObject{{"command", command}};
        if (!WriteFile(plugin + "/plugin.json", QJsonDocument(json).toJson())) {
            return false;
        }
        if (!Roostd_->Start(ROOSTD_PATH, {"--log", Path("roostd.log")})) {
            return false;
        }
        Client_ = std::make_unique<RpcClient>();
        connect(Client_.get(), &RpcClient::NotificationReceived, this,
                [this](const QString& method, const QJsonValue& params) {
                    if (method == "bus.event") {
                        Events_.append(params.toObject());
                    }
                });
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        if (!WaitFor(hello) || !hello.result()) {
            return false;
        }
        return Call("bus.subscribe", QJsonObject{{"pattern", "pulls.*"}})
            .has_value();
    }

    rpc::Result Call(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // Has the fixture backend report these, in order.
    void Reports(const QJsonArray& messages) {
        const rpc::Result sent = Call(
            "commands.run",
            QJsonObject{{"command", "fixture.notify"}, {"args", messages}});
        QVERIFY2(sent, qPrintable(MessageOf(sent)));
    }

    // The `pulls` of the document of the plugin: a key for each session.
    QJsonObject Pulls() {
        const rpc::Result got =
            Call("store.get", QJsonObject{{"plugin", PLUGIN}});
        return got ? got->toObject()
                         .value("document")
                         .toObject()
                         .value("pulls")
                         .toObject()
                   : QJsonObject();
    }

    // The pull request of a session of the fixture agent, or an empty object.
    QJsonObject PullOf(const QString& id) {
        return Pulls().value(AGENT + "/" + id).toObject();
    }

    // The payloads of pulls.changed that came, in order.
    QList<QJsonObject> Changes() const {
        QList<QJsonObject> changes;
        for (const QJsonObject& event : Events_) {
            if (event.value("name").toString() == "pulls.changed") {
                changes.append(event.value("payload").toObject());
            }
        }
        return changes;
    }

    QByteArray RealGit_;
    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<ScopedEnv> Path_;
    std::unique_ptr<ScopedEnv> GhDir_;
    std::unique_ptr<ScopedEnv> GitConfig_;
    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;
    QList<QJsonObject> Events_;

private slots:
    void init() {
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        QVERIFY(QDir().mkpath(Path("gh")));
        QVERIFY(QDir().mkpath(Path("bin")));
        RealGit_ = QStandardPaths::findExecutable("git").toUtf8();
        QVERIFY2(!RealGit_.isEmpty(), "the test needs git");
        // A git of the test's own that nothing of the user's configuration
        // reaches, and a gh that is the fake: the real one is never run.
        QVERIFY(WriteFile(Path("bin/git"),
                          "#!/bin/sh\nexec '" + RealGit_ + "' \"$@\"\n", true));
        QVERIFY(WriteFile(Path("bin/gh"), FakeGh(), true));
        GitConfig_ =
            std::make_unique<ScopedEnv>("GIT_CONFIG_GLOBAL", "/dev/null");
        GhDir_ =
            std::make_unique<ScopedEnv>("GH_FAKE_DIR", Path("gh").toUtf8());
        Path_ = std::make_unique<ScopedEnv>(
            "PATH", Path("bin").toUtf8() + ":" + qgetenv("PATH"));
        QCOMPARE(QStandardPaths::findExecutable("gh"), Path("bin/gh"));
        Events_.clear();
    }

    void cleanup() {
        Client_.reset();
        Roostd_.reset();
        Path_.reset();
        GhDir_.reset();
        GitConfig_.reset();
    }

    // The summary of the checks of gh, over both kinds of entry it has.
    void TheChecksAreSummedUpOverBothKindsOfEntry_data() {
        QTest::addColumn<QJsonArray>("rollup");
        QTest::addColumn<QString>("checks");
        QTest::newRow("none") << QJsonArray{} << "none";
        QTest::newRow("passing")
            << QJsonArray{Run("COMPLETED", "SUCCESS"),
                          Run("COMPLETED", "SKIPPED"),
                          Run("COMPLETED", "NEUTRAL"), Context("SUCCESS")}
            << "passing";
        QTest::newRow("a run in progress")
            << QJsonArray{Run("COMPLETED", "SUCCESS"), Run("IN_PROGRESS", "")}
            << "pending";
        QTest::newRow("a context pending")
            << QJsonArray{Context("SUCCESS"), Context("PENDING")} << "pending";
        QTest::newRow("a run failed")
            << QJsonArray{Run("IN_PROGRESS", ""), Run("COMPLETED", "FAILURE")}
            << "failing";
        QTest::newRow("a run timed out")
            << QJsonArray{Run("COMPLETED", "TIMED_OUT")} << "failing";
        QTest::newRow("a run cancelled")
            << QJsonArray{Run("COMPLETED", "CANCELLED")} << "failing";
        QTest::newRow("a context in error")
            << QJsonArray{Context("ERROR")} << "failing";
    }

    void TheChecksAreSummedUpOverBothKindsOfEntry() {
        QFETCH(QJsonArray, rollup);
        QFETCH(QString, checks);
        const auto pull = pulls::ParsePull(
            PullJson(7, "MERGED", rollup, "CHANGES_REQUESTED"), "feature");
        QVERIFY(pull);
        QCOMPARE(pull->value("checks").toString(), checks);
        QCOMPARE(pull->value("state").toString(), "merged");
        QCOMPARE(pull->value("review").toString(), "changes_requested");
        QVERIFY(!pulls::ParsePull("not json", "feature"));
        QVERIFY(!pulls::ParsePull("{\"number\": 0}", "feature"));
    }

    void ASessionInAWorktreeWithAPullRequestGetsItsMark() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature",
              PullJson(12, "OPEN",
                       {Run("COMPLETED", "SUCCESS"), Context("PENDING")},
                       "APPROVED"));
        // The session never changes state: it is in the first listing only.
        QVERIFY(Start({Session("s1", repo)}));

        const QJsonObject expected{{"number", 12},
                                   {"state", "open"},
                                   {"url", "https://github.com/o/r/pull/12"},
                                   {"checks", "pending"},
                                   {"review", "approved"},
                                   {"branch", "feature"}};
        QTRY_COMPARE_WITH_TIMEOUT(PullOf("s1"), expected, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Changes().isEmpty(), TIMEOUT_MS);
        QCOMPARE(Changes().first(),
                 (QJsonObject{
                     {"agent", AGENT}, {"session", "s1"}, {"pull", expected}}));
        // gh was asked in the worktree, for the branch and the fields of the
        // contract.
        QCOMPARE(GhLog().first(),
                 QString("+feature %1 %2").arg(repo, pulls::GH_FIELDS));
        QVERIFY(!Log().contains("pulls:"));
    }

    void ABranchWithoutAPullRequestAndADirectoryOutsideGitHaveNoMark() {
        const QString repo = MakeRepo("repo", "lonely");
        QVERIFY(!repo.isEmpty());
        QVERIFY(QDir().mkpath(Path("plain")));
        QVERIFY(Start({Session("s1", repo), Session("s2", Path("plain")),
                       Session("s3", Path("missing")), Session("s4", "")},
                      {"--min-age-ms", "1"}));
        // The second run of the branch starts only after the first one is
        // done and was handled (one gh at a time for a branch), so its start
        // is the barrier: asked until it comes.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", repo)});
                return GhRuns("lonely") >= 2;
            }(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(GhLog().contains("-lonely"), TIMEOUT_MS);
        QVERIFY(Pulls().isEmpty());
        QVERIFY(Changes().isEmpty());
        // "No pull request" is no failure, and what is no worktree is no
        // concern: nothing to say.
        QVERIFY(!Log().contains("pulls:"));
        // Only the branch of a worktree was asked about.
        QCOMPARE(GhRuns("lonely"), GhLog().filter("+lonely").size());
        QVERIFY(
            GhLog().filter(QRegularExpression("^\\+(?!lonely )")).isEmpty());
    }

    void WithoutGhThereIsNoMarkAndOneLineOfComplaint() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(3, "OPEN", {}));
        // PATH with git and without any gh.
        QDir().mkpath(Path("nogh"));
        QVERIFY(WriteFile(Path("nogh/git"),
                          "#!/bin/sh\nexec '" + RealGit_ + "' \"$@\"\n", true));
        // What the fake gh runs, for when it is put there.
        for (const QString tool : {"sleep", "cat"}) {
            QVERIFY(QFile::link(QStandardPaths::findExecutable(tool),
                                Path("nogh/" + tool)));
        }
        ScopedEnv onlyGit("PATH", Path("nogh").toUtf8());
        QVERIFY(QStandardPaths::findExecutable("gh").isEmpty());
        QVERIFY(Start({Session("s1", repo)}, {"--min-age-ms", "1"}));

        QTRY_VERIFY_WITH_TIMEOUT(Log().contains("gh is not installed"),
                                 TIMEOUT_MS);
        Reports({Report("s1", "working", repo), Report("s1", "idle", repo)});
        QVERIFY(Pulls().isEmpty());
        // gh is installed: the next look finds the pull request. It is the
        // barrier of the ones before it, which ran without gh or with it, and
        // none of them can have complained again.
        QVERIFY(WriteFile(Path("nogh/gh"), FakeGh(), true));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", repo)});
                return !PullOf("s1").isEmpty();
            }(),
            TIMEOUT_MS);
        QCOMPARE(Log().count("gh is not installed"), 1);
    }

    void AGhThatFailsIsOneLineForEachReasonAndNoMark() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        QVERIFY(WriteFile(Path("gh/fail.feature"),
                          "To get started with GitHub CLI, please run:  gh "
                          "auth login\nsecond line\n"));
        QVERIFY(Start({Session("s1", repo)}, {"--min-age-ms", "1"}));

        // Every look ends with its "-feature" line in gh.log, and the next one
        // starts only after the result of this one was handled.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", repo)});
                return GhRuns("feature") >= 3 &&
                       Log().contains("gh auth login");
            }(),
            TIMEOUT_MS);
        QVERIFY(Pulls().isEmpty());
        QCOMPARE(Log().count("gh pr view failed: To get started"), 1);
        QVERIFY(!Log().contains("second line"));

        // Logged in: the mark comes, and a later failure is told again.
        QFile::remove(Path("gh/fail.feature"));
        PutGh("feature", PullJson(5, "OPEN", {}));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "idle", repo)});
                return PullOf("s1").value("number").toInt() == 5;
            }(),
            TIMEOUT_MS);
    }

    void AGhThatHangsIsKilledAfterTheTimeout() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        QVERIFY(WriteFile(Path("gh/hang.feature"), ""));
        QVERIFY(Start({Session("s1", repo)}, {"--gh-timeout-ms", "600"}));

        QTRY_VERIFY_WITH_TIMEOUT(Log().contains("did not finish in 600 ms"),
                                 TIMEOUT_MS);
        bool read = false;
        const qint64 pid = Content("gh/hang.pid").trimmed().toLongLong(&read);
        QVERIFY(read && pid > 0);
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
        QVERIFY(Pulls().isEmpty());
    }

    void TheSessionsOfOneBranchShareOneGhAndNeverTwoRunAtOnce() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(9, "OPEN", {}));
        QVERIFY(Start({Session("s1", repo), Session("s2", repo + "/sub")},
                      {"--min-age-ms", "1"}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !PullOf("s1").isEmpty() && !PullOf("s2").isEmpty(), TIMEOUT_MS);
        QCOMPARE(PullOf("s2"), PullOf("s1"));

        // A burst of changes of both: a look may be dropped while one runs,
        // none overlaps another of the branch.
        for (int i = 0; i < 5; ++i) {
            Reports({Report("s1", "working", repo),
                     Report("s2", "working", repo + "/sub")});
        }
        QTRY_VERIFY_WITH_TIMEOUT(GhRuns("feature") >= 2, TIMEOUT_MS);
        // Wait for the last started run to end, then read the log.
        QTRY_VERIFY_WITH_TIMEOUT(GhLog().last().startsWith("-"), TIMEOUT_MS);
        int open = 0;
        for (const QString& line : GhLog()) {
            open += line.startsWith("+") ? 1 : -1;
            QVERIFY2(open >= 0 && open <= 1, qPrintable(GhLog().join('\n')));
        }
    }

    void AChangeOfStateAsksAgainAndThePullRequestFollows() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(4, "OPEN", {Run("IN_PROGRESS", "")}));
        // The poll is far away: only the change of state can bring news.
        QVERIFY(Start({Session("s1", repo)}, {"--min-age-ms", "1"}));
        QTRY_COMPARE_WITH_TIMEOUT(PullOf("s1").value("checks").toString(),
                                  "pending", TIMEOUT_MS);

        PutGh("feature", PullJson(4, "OPEN", {Run("COMPLETED", "SUCCESS")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "idle", repo)});
                return PullOf("s1").value("checks").toString();
            }(),
            "passing", TIMEOUT_MS);
        PutGh("feature", PullJson(4, "MERGED", {Run("COMPLETED", "SUCCESS")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", repo)});
                return PullOf("s1").value("state").toString();
            }(),
            "merged", TIMEOUT_MS);
    }

    void ThePollAsksAgainWithoutAnyChange() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", repo)}, {"--interval-ms", "400"}));
        QTRY_COMPARE_WITH_TIMEOUT(PullOf("s1").value("state").toString(),
                                  "open", TIMEOUT_MS);
        PutGh("feature", PullJson(4, "CLOSED", {}));
        QTRY_COMPARE_WITH_TIMEOUT(PullOf("s1").value("state").toString(),
                                  "closed", TIMEOUT_MS);
    }

    void AMovedBranchLosesTheMarkOfTheOldOne() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", repo)}, {"--min-age-ms", "1"}));
        QTRY_VERIFY_WITH_TIMEOUT(!PullOf("s1").isEmpty(), TIMEOUT_MS);

        QProcess git;
        git.setWorkingDirectory(repo);
        git.start(RealGit_, {"checkout", "-q", "-b", "other"});
        QVERIFY(git.waitForFinished(TIMEOUT_MS) && git.exitCode() == 0);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", repo)});
                return PullOf("s1").isEmpty();
            }(),
            TIMEOUT_MS);
    }

    void ASessionThatIsRemovedLosesItsMarkAndAStaleKeyDoesNotSurviveARestart() {
        const QString repo = MakeRepo("repo", "feature");
        QVERIFY(!repo.isEmpty());
        PutGh("feature", PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", repo), Session("s2", repo)}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !PullOf("s1").isEmpty() && !PullOf("s2").isEmpty(), TIMEOUT_MS);

        Reports({Removal("s2")});
        QTRY_VERIFY_WITH_TIMEOUT(PullOf("s2").isEmpty(), TIMEOUT_MS);
        QVERIFY(!PullOf("s1").isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const auto changes = Changes();
                return !changes.isEmpty() &&
                       changes.last().value("session").toString() == "s2" &&
                       changes.last().value("pull").isNull();
            }(),
            TIMEOUT_MS);

        // The daemon restarts and s1 is gone while it was down: the document
        // of the earlier run says it still has a pull request, and the
        // listing says it does not exist.
        Client_.reset();
        QVERIFY(Roostd_->Stop());
        SetSessions({});
        QVERIFY(Roostd_->Start(ROOSTD_PATH, {"--log", Path("roostd.log")}));
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        QVERIFY(WaitFor(hello) && hello.result());
        QTRY_VERIFY_WITH_TIMEOUT(Pulls().isEmpty(), TIMEOUT_MS);
    }
};

QTEST_GUILESS_MAIN(PullsTest)
#include "pulls_test.moc"
