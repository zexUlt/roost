// The pulls plugin: the real roostd with the real backend, a fixture agent that
// lists sessions (with the urls of their pull requests) and reports their
// changes, and a fake `gh` script first in PATH. Nothing here runs
// the real `gh` or touches the network: every test puts its own PATH, in which
// the fake is the only `gh` (and in the test of a missing `gh` there is none).

#include <QDateTime>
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
#include <QTimeZone>
#include <QTimer>

#include <memory>

#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "pulls/backend/pull_info.hpp"
#include "pulls/backend/pulls.hpp"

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

QString UrlOf(int number) {
    return QString("https://github.com/o/r/pull/%1").arg(number);
}

QJsonArray Urls(const QStringList& prs) {
    return QJsonArray::fromStringList(prs);
}

// What the fixture backend sends roostd as the change of a session.
QJsonObject Report(const QString& id, const QString& state,
                   const QStringList& prs) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params", QJsonObject{{"agent", AGENT},
                               {"session", QJsonObject{{"id", id},
                                                       {"title", id},
                                                       {"cwd", "/"},
                                                       {"prs", Urls(prs)},
                                                       {"state", state}}}}}};
}

QJsonObject Removal(const QString& id) {
    return {{"jsonrpc", "2.0"},
            {"method", "session.removed"},
            {"params", QJsonObject{{"agent", AGENT}, {"session", id}}}};
}

QJsonObject Session(const QString& id, const QStringList& prs) {
    return {{"id", id},
            {"title", id},
            {"cwd", "/"},
            {"state", "idle"},
            {"prs", Urls(prs)}};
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

// What `gh pr view --json` prints for the pull request of the number, in the
// state, with the checks and the review decision; `endedAt` is its mergedAt
// and closedAt.
QByteArray PullJson(int number, const QString& state, const QJsonArray& checks,
                    const QString& review = {}, const QString& endedAt = {}) {
    return QJsonDocument(
               QJsonObject{
                   {"number", number},
                   {"title", QString("Title %1").arg(number)},
                   {"state", state},
                   {"isDraft", number % 2 == 0},
                   {"url", UrlOf(number)},
                   {"reviewDecision", review},
                   {"mergedAt",
                    state == "MERGED" ? QJsonValue(endedAt) : QJsonValue()},
                   {"closedAt",
                    endedAt.isEmpty() ? QJsonValue() : QJsonValue(endedAt)},
                   {"statusCheckRollup", checks}})
        .toJson(QJsonDocument::Compact);
}

// An ISO time of GitHub, `ago` milliseconds back.
QString Ago(qint64 ago) {
    return QDateTime::fromMSecsSinceEpoch(
               QDateTime::currentMSecsSinceEpoch() - ago, QTimeZone::utc())
        .toString(Qt::ISODate);
}

QJsonObject Run(const QString& status, const QString& conclusion) {
    return {{"__typename", "CheckRun"},
            {"status", status},
            {"conclusion", conclusion}};
}

QJsonObject Context(const QString& state) {
    return {{"__typename", "StatusContext"}, {"state", state}};
}

// The fake `gh` (tests/fixtures/pulls_fake_gh.sh): `gh pr view <url> --json
// <fields>`, the only call the plugin makes; <n> is the number at the end of
// the url. What it does is told by files of $GH_FAKE_DIR:
//   pr.<n>.json   printed, exit 0
//   fail.<n>      its text on stderr, exit 4
//   hang.<n>      never ends (its pid in hang.pid)
//   none of them  "Could not resolve to a PullRequest", exit 1
// gh.log gets "+<n> <fields>" when a run starts and "-<n>" when it ends, so
// that runs that overlap show.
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

    // How many runs of gh for the pull request of the number have ended.
    qsizetype GhEnds(int number) const {
        return GhLog()
            .filter(QRegularExpression(QString("^-%1$").arg(number)))
            .size();
    }

    // How many times gh was run for the pull request of the number.
    qsizetype GhRuns(int number) const {
        return GhLog()
            .filter(QRegularExpression(QString("^\\+%1 ").arg(number)))
            .size();
    }

    void PutGh(int number, const QByteArray& json) {
        QVERIFY(WriteFile(Path(QString("gh/pr.%1.json").arg(number)), json));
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

    // Everything the document lists for a session of the fixture agent: the
    // answered pull requests (status "ok") and those gh has not answered for.
    QJsonArray ListedOf(const QString& id) {
        return Pulls().value(AGENT + "/" + id).toArray();
    }

    // The pull requests of a session that gh answered for, or an empty list.
    QJsonArray PullsOf(const QString& id) {
        QJsonArray answered;
        for (const QJsonValue& pull : ListedOf(id)) {
            if (pull.toObject().value("status").toString() == "ok") {
                answered.append(pull);
            }
        }
        return answered;
    }

    // The `status` of each listed pull request of a session, by number.
    QMap<int, QString> StatusesOf(const QString& id) {
        QMap<int, QString> statuses;
        for (const QJsonValue& pull : ListedOf(id)) {
            statuses.insert(pull.toObject().value("number").toInt(),
                            pull.toObject().value("status").toString());
        }
        return statuses;
    }

    // The `problem` line of the document of the plugin, empty if none.
    QString Problem() {
        const rpc::Result got =
            Call("store.get", QJsonObject{{"plugin", PLUGIN}});
        return got ? got->toObject()
                         .value("document")
                         .toObject()
                         .value("problem")
                         .toString()
                   : QString();
    }

    // The numbers of PullsOf, in order.
    QList<int> NumbersOf(const QString& id) {
        QList<int> numbers;
        for (const QJsonValue& pull : PullsOf(id)) {
            numbers.append(pull.toObject().value("number").toInt());
        }
        return numbers;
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

    std::unique_ptr<QTemporaryDir> Work_;
    std::unique_ptr<ScopedEnv> Path_;
    std::unique_ptr<ScopedEnv> GhDir_;
    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;
    QList<QJsonObject> Events_;

private slots:
    void init() {
        Work_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Work_->isValid());
        QVERIFY(QDir().mkpath(Path("gh")));
        QVERIFY(QDir().mkpath(Path("bin")));
        // A gh that is the fake: the real one is never run.
        QVERIFY(WriteFile(Path("bin/gh"), FakeGh(), true));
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
        const auto parsed = pulls::ParsePull(PullJson(
            7, "MERGED", rollup, "CHANGES_REQUESTED", "2026-12-09T18:18:00Z"));
        QVERIFY(parsed);
        QCOMPARE(parsed->Pull.value("checks").toString(), checks);
        QCOMPARE(parsed->Pull.value("state").toString(), "merged");
        QCOMPARE(parsed->Pull.value("review").toString(), "changes_requested");
        QCOMPARE(parsed->Pull.value("title").toString(), "Title 7");
        QCOMPARE(parsed->Pull.value("draft").toBool(), false);
        QCOMPARE(parsed->EndedAt,
                 QDateTime(QDate(2026, 12, 9), QTime(18, 18), QTimeZone::utc())
                     .toMSecsSinceEpoch());
        const auto open = pulls::ParsePull(PullJson(8, "OPEN", {}));
        QVERIFY(open);
        QCOMPARE(open->EndedAt, 0);
        QCOMPARE(open->Pull.value("draft").toBool(), true);
        QVERIFY(!pulls::ParsePull("not json"));
        QVERIFY(!pulls::ParsePull("{\"number\": 0}"));
    }

    void ASessionGetsAListOfItsPullRequestsNewestFirst() {
        PutGh(12, PullJson(12, "OPEN",
                           {Run("COMPLETED", "SUCCESS"), Context("PENDING")},
                           "APPROVED"));
        PutGh(30, PullJson(30, "OPEN", {Run("COMPLETED", "FAILURE")}));
        PutGh(7, PullJson(7, "OPEN", {}));
        // The session never changes state: it is in the first listing only.
        QVERIFY(Start({Session("s1", {UrlOf(12), UrlOf(30), UrlOf(7)}),
                       Session("s2", {})}));

        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{30, 12, 7}),
                                  TIMEOUT_MS);
        const QJsonObject second = PullsOf("s1").at(1).toObject();
        QCOMPARE(second, (QJsonObject{{"number", 12},
                                      {"repo", "o/r"},
                                      {"title", "Title 12"},
                                      {"state", "open"},
                                      {"draft", true},
                                      {"url", UrlOf(12)},
                                      {"checks", "pending"},
                                      {"review", "approved"},
                                      {"status", "ok"}}));
        QVERIFY(PullsOf("s2").isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QJsonObject& change : Changes()) {
                    if (change.value("session").toString() == "s1" &&
                        change.value("pulls").toArray().size() == 3) {
                        return change.value("agent").toString() == AGENT;
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
        // gh was asked for the url, with the fields of the contract.
        QVERIFY(GhLog().contains("+30 " + pulls::GH_FIELDS));
        QVERIFY(!Log().contains("pulls:"));
    }

    void APullRequestThatFailsLeavesTheOthersAndIsOneLineOfComplaint() {
        PutGh(5, PullJson(5, "OPEN", {}));
        QVERIFY(WriteFile(Path("gh/fail.6"),
                          "HTTP 502 from the server\nsecond line\n"));
        QVERIFY(Start({Session("s1", {UrlOf(5), UrlOf(6)})},
                      {"--min-age-ms", "1"}));

        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{5}), TIMEOUT_MS);
        // Every look ends with its "-6" line in gh.log, and the next one starts
        // only after the result of this one was handled.
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(5), UrlOf(6)})});
                return GhRuns(6) >= 3 && Log().contains("HTTP 502");
            }(),
            TIMEOUT_MS);
        QCOMPARE(NumbersOf("s1"), (QList<int>{5}));
        QCOMPARE(Log().count("gh pr view failed: HTTP 502"), 1);
        QVERIFY(!Log().contains("second line"));

        // It recovers: the pull request comes, and the last value of a url
        // stays while gh fails.
        QFile::remove(Path("gh/fail.6"));
        PutGh(6, PullJson(6, "OPEN", {}));
        QTRY_COMPARE_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "idle", {UrlOf(5), UrlOf(6)})});
                return NumbersOf("s1");
            }(),
            (QList<int>{6, 5}), TIMEOUT_MS);
        QVERIFY(WriteFile(Path("gh/fail.6"), "HTTP 502 from the server\n"));
        QFile::remove(Path("gh/pr.6.json"));
        const qsizetype before = GhRuns(6);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(5), UrlOf(6)})});
                return GhRuns(6) > before + 1;
            }(),
            TIMEOUT_MS);
        QCOMPARE(NumbersOf("s1"), (QList<int>{6, 5}));
    }

    void WithoutGhThereAreNoPullsAndOneLineOfComplaint() {
        PutGh(3, PullJson(3, "OPEN", {}));
        // A PATH without any gh, with what the fake gh runs for when it is put
        // there.
        QDir().mkpath(Path("nogh"));
        for (const QString tool : {"sleep", "cat"}) {
            QVERIFY(QFile::link(QStandardPaths::findExecutable(tool),
                                Path("nogh/" + tool)));
        }
        ScopedEnv onlyTools("PATH", Path("nogh").toUtf8());
        QVERIFY(QStandardPaths::findExecutable("gh").isEmpty());
        QVERIFY(Start({Session("s1", {UrlOf(3)})}, {"--min-age-ms", "1"}));

        QTRY_VERIFY_WITH_TIMEOUT(Log().contains("gh is not installed"),
                                 TIMEOUT_MS);
        Reports({Report("s1", "working", {UrlOf(3)}),
                 Report("s1", "idle", {UrlOf(3)})});
        // The number and the link are there without gh, and the document says
        // why there is no state.
        QTRY_COMPARE_WITH_TIMEOUT(
            StatusesOf("s1"), (QMap<int, QString>{{3, "nogh"}}), TIMEOUT_MS);
        QCOMPARE(ListedOf("s1").at(0).toObject(),
                 (QJsonObject{{"number", 3},
                              {"repo", "o/r"},
                              {"title", ""},
                              {"state", "unknown"},
                              {"draft", false},
                              {"url", UrlOf(3)},
                              {"checks", "none"},
                              {"review", ""},
                              {"status", "nogh"}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            Problem(), "gh is not installed or not on PATH", TIMEOUT_MS);
        // gh is installed: the next look finds the pull request. It is the
        // barrier of the ones before it, which ran without gh or with it, and
        // none of them can have complained again.
        QVERIFY(WriteFile(Path("nogh/gh"), FakeGh(), true));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(3)})});
                return !PullsOf("s1").isEmpty();
            }(),
            TIMEOUT_MS);
        QCOMPARE(Log().count("gh is not installed"), 1);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
    }

    void AGhThatFailsIsOneLineForEachReasonAndNoPulls() {
        QVERIFY(WriteFile(Path("gh/fail.4"),
                          "To get started with GitHub CLI, please run:  gh "
                          "auth login\nsecond line\n"));
        QVERIFY(Start({Session("s1", {UrlOf(4)})}, {"--min-age-ms", "1"}));

        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(4)})});
                return GhRuns(4) >= 3 && Log().contains("gh auth login");
            }(),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StatusesOf("s1"), (QMap<int, QString>{{4, "error"}}), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Problem(), "gh is not logged in: run gh auth login", TIMEOUT_MS);
        QCOMPARE(Log().count("gh pr view failed: To get started"), 1);
        QVERIFY(!Log().contains("second line"));

        // Logged in: the pull request comes.
        QFile::remove(Path("gh/fail.4"));
        PutGh(4, PullJson(4, "OPEN", {}));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "idle", {UrlOf(4)})});
                return NumbersOf("s1") == QList<int>{4};
            }(),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Problem().isEmpty(), TIMEOUT_MS);
    }

    void AGhThatHangsIsKilledAfterTheTimeout() {
        QVERIFY(WriteFile(Path("gh/hang.4"), ""));
        QVERIFY(Start({Session("s1", {UrlOf(4)})}, {"--gh-timeout-ms", "600"}));

        // The pid is written before gh.log gets its line.
        QTRY_VERIFY_WITH_TIMEOUT(!Content("gh/hang.pid").trimmed().isEmpty(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Log().contains("did not finish in 600 ms"),
                                 TIMEOUT_MS);
        bool read = false;
        const qint64 pid = Content("gh/hang.pid").trimmed().toLongLong(&read);
        QVERIFY(read && pid > 0);
        QTRY_VERIFY_WITH_TIMEOUT(!IsRunning(pid), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            StatusesOf("s1"), (QMap<int, QString>{{4, "error"}}), TIMEOUT_MS);
    }

    void ASlowGhLeavesThePullRequestLoadingUntilItAnswers() {
        PutGh(4, PullJson(4, "OPEN", {Run("COMPLETED", "FAILURE")}));
        PutGh(5, PullJson(5, "OPEN", {}));
        // gh answers for 5 at once and for 4 only when the test lets it.
        QVERIFY(WriteFile(Path("gh/hold.4"), ""));
        QVERIFY(Start({Session("s1", {UrlOf(4), UrlOf(5)})}));

        QTRY_COMPARE_WITH_TIMEOUT(
            StatusesOf("s1"), (QMap<int, QString>{{4, "loading"}, {5, "ok"}}),
            TIMEOUT_MS);
        const QJsonObject loading = ListedOf("s1").at(1).toObject();
        QCOMPARE(loading, (QJsonObject{{"number", 4},
                                       {"repo", "o/r"},
                                       {"title", ""},
                                       {"state", "unknown"},
                                       {"draft", false},
                                       {"url", UrlOf(4)},
                                       {"checks", "none"},
                                       {"review", ""},
                                       {"status", "loading"}}));
        QVERIFY(Problem().isEmpty());

        QVERIFY(QFile::remove(Path("gh/hold.4")));
        QTRY_COMPARE_WITH_TIMEOUT(StatusesOf("s1"),
                                  (QMap<int, QString>{{4, "ok"}, {5, "ok"}}),
                                  TIMEOUT_MS);
        const QJsonObject answered = ListedOf("s1").at(1).toObject();
        QCOMPARE(answered.value("state").toString(), "open");
        QCOMPARE(answered.value("checks").toString(), "failing");
        QCOMPARE(answered.value("title").toString(), "Title 4");
    }

    void TheSessionsOfOnePullRequestShareOneGhAndNeverTwoRunAtOnce() {
        PutGh(9, PullJson(9, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(9)}), Session("s2", {UrlOf(9)})},
                      {"--min-age-ms", "1"}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !PullsOf("s1").isEmpty() && !PullsOf("s2").isEmpty(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(PullsOf("s2"), PullsOf("s1"), TIMEOUT_MS);

        // A burst of changes of both: a look may be dropped while one runs,
        // none overlaps another of the pull request.
        for (int i = 0; i < 5; ++i) {
            Reports({Report("s1", "working", {UrlOf(9)}),
                     Report("s2", "working", {UrlOf(9)})});
        }
        QTRY_VERIFY_WITH_TIMEOUT(GhRuns(9) >= 2, TIMEOUT_MS);
        // Wait for the last started run to end, then read the log.
        QTRY_VERIFY_WITH_TIMEOUT(GhLog().last().startsWith("-"), TIMEOUT_MS);
        int open = 0;
        for (const QString& line : GhLog()) {
            open += line.startsWith("+") ? 1 : -1;
            QVERIFY2(open >= 0 && open <= 1, qPrintable(GhLog().join('\n')));
        }
    }

    void AChangeOfStateAsksAgainAndThePullRequestFollows() {
        PutGh(4, PullJson(4, "OPEN", {Run("IN_PROGRESS", "")}));
        // The poll is far away: only the change of state can bring news.
        QVERIFY(Start({Session("s1", {UrlOf(4)})}, {"--min-age-ms", "1"}));
        QTRY_COMPARE_WITH_TIMEOUT(
            PullsOf("s1").at(0).toObject().value("checks").toString(),
            "pending", TIMEOUT_MS);

        PutGh(4, PullJson(4, "OPEN", {Run("COMPLETED", "SUCCESS")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "idle", {UrlOf(4)})});
                return PullsOf("s1")
                    .at(0)
                    .toObject()
                    .value("checks")
                    .toString();
            }(),
            "passing", TIMEOUT_MS);
    }

    void ThePollAsksAgainWithoutAnyChange() {
        PutGh(4, PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4)})}, {"--interval-ms", "400"}));
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{4}), TIMEOUT_MS);
        PutGh(4, PullJson(4, "OPEN", {Run("COMPLETED", "FAILURE")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            PullsOf("s1").at(0).toObject().value("checks").toString(),
            "failing", TIMEOUT_MS);
    }

    void ASessionThatLosesAPullRequestFromItsListLosesItsMark() {
        PutGh(4, PullJson(4, "OPEN", {}));
        PutGh(5, PullJson(5, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4), UrlOf(5)})}));
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{5, 4}),
                                  TIMEOUT_MS);

        Reports({Report("s1", "working", {UrlOf(4)})});
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{4}), TIMEOUT_MS);
        Reports({Report("s1", "working", {})});
        QTRY_VERIFY_WITH_TIMEOUT(PullsOf("s1").isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Changes().last().value("pulls").toArray().isEmpty(), TIMEOUT_MS);
    }

    void AnAddressNoSessionListsAnyMoreIsForgottenNotKept() {
        PutGh(4, PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4)})}));
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{4}), TIMEOUT_MS);
        QCOMPARE(GhRuns(4), 1);
        Reports({Report("s1", "working", {})});
        QTRY_VERIFY_WITH_TIMEOUT(PullsOf("s1").isEmpty(), TIMEOUT_MS);
        // Listed again at once: a kept answer would be shown without a run
        // of gh, a forgotten one is asked for.
        Reports({Report("s1", "working", {UrlOf(4)})});
        QTRY_COMPARE_WITH_TIMEOUT(GhRuns(4), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{4}), TIMEOUT_MS);
    }

    void AMergedPullRequestIsListedWithinTheGraceNotBeyondItAndNotAskedAgain() {
        // The grace is an hour: one merged just now is within it, one closed
        // two hours ago is beyond it (what a restart of the daemon must not
        // bring back). No time passes in the test.
        PutGh(4, PullJson(4, "MERGED", {}, {}, Ago(100)));
        PutGh(5, PullJson(5, "CLOSED", {}, {}, Ago(7'200'000)));
        PutGh(6, PullJson(6, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4), UrlOf(5), UrlOf(6)})},
                      {"--grace-ms", "3600000", "--min-age-ms", "1"}));
        QTRY_COMPARE_WITH_TIMEOUT(NumbersOf("s1"), (QList<int>{6, 4}),
                                  TIMEOUT_MS);
        QCOMPARE(PullsOf("s1").at(1).toObject().value("state").toString(),
                 "merged");
        // The closed one was answered for and is not listed at all, not even
        // as one that is loading.
        QTRY_COMPARE_WITH_TIMEOUT(GhRuns(5), 1, TIMEOUT_MS);
        // Looks that follow ask for the open one and not for the merged one;
        // the end of a later run of the open one is the barrier after which
        // the merged one would have shown.
        const qsizetype merged = GhRuns(4);
        const qsizetype open = GhEnds(6);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports(
                    {Report("s1", "working", {UrlOf(4), UrlOf(5), UrlOf(6)})});
                return GhEnds(6) > open + 1;
            }(),
            TIMEOUT_MS);
        QCOMPARE(GhRuns(4), merged);
        QCOMPARE(StatusesOf("s1"), (QMap<int, QString>{{4, "ok"}, {6, "ok"}}));
    }

    void AClosedPullRequestBeyondTheGraceIsNotAskedAgainOnEveryEvent() {
        PutGh(5, PullJson(5, "CLOSED", {}, {}, Ago(7'200'000)));
        PutGh(6, PullJson(6, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(5), UrlOf(6)})},
                      {"--grace-ms", "3600000", "--min-age-ms", "1",
                       "--interval-ms", "600000"}));
        QTRY_COMPARE_WITH_TIMEOUT(GhRuns(5), 1, TIMEOUT_MS);
        // The end of a later run of the open one is the barrier after which
        // a run of the closed one would have started.
        const qsizetype open = GhEnds(6);
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(5), UrlOf(6)})});
                return GhEnds(6) > open + 1;
            }(),
            TIMEOUT_MS);
        QCOMPARE(GhRuns(5), 1);
    }

    void AClosedPullRequestThatIsReopenedIsListedAsOpenAgain() {
        PutGh(4, PullJson(4, "CLOSED", {}, {}, Ago(100)));
        QVERIFY(Start({Session("s1", {UrlOf(4)})},
                      {"--grace-ms", "3600000", "--min-age-ms", "1"}));
        QTRY_COMPARE_WITH_TIMEOUT(
            PullsOf("s1").at(0).toObject().value("state").toString(), "closed",
            TIMEOUT_MS);
        PutGh(4, PullJson(4, "OPEN", {}));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                Reports({Report("s1", "working", {UrlOf(4)})});
                return PullsOf("s1").at(0).toObject().value("state") ==
                       QJsonValue("open");
            }(),
            TIMEOUT_MS);
    }

    void AMergedPullRequestDropsOutWhenItsGraceRunsOut() {
        // Whether the first answer finds it within the grace or beyond it, it
        // is gone in the end, with no event of the session.
        PutGh(4, PullJson(4, "MERGED", {}, {}, Ago(0)));
        PutGh(6, PullJson(6, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4), UrlOf(6)})},
                      {"--grace-ms", "1500", "--min-age-ms", "1"}));
        QTRY_COMPARE_WITH_TIMEOUT(StatusesOf("s1"),
                                  (QMap<int, QString>{{6, "ok"}}), TIMEOUT_MS);
    }

    void AListedPullRequestDropsOutWhenTheGraceEndsWhileItIsPublished() {
        // The grace ends between the moment the list is made and the moment
        // the timer of its expiry is set: the timer must be set for the list
        // that was made, or nothing publishes the list again.
        const QString mergedAt = "2026-01-01T00:00:00Z";
        const qint64 ended =
            QDateTime::fromString(mergedAt, Qt::ISODate).toMSecsSinceEpoch();
        PutGh(4, PullJson(4, "MERGED", {}, {}, mergedAt));
        qint64 now = ended + 1499;  // the last millisecond of the grace
        bool listed = false;
        QJsonValue stored;
        std::unique_ptr<pulls::Pulls> backend;
        pulls::PullsOptions options;
        options.MinAge = std::chrono::milliseconds(1);
        options.Grace = std::chrono::milliseconds(1500);
        options.Now = [&now] { return now; };
        const auto answer = [&backend](const QJsonObject& request,
                                       const QJsonValue& result) {
            const QByteArray response =
                QJsonDocument(QJsonObject{{"jsonrpc", "2.0"},
                                          {"id", request.value("id")},
                                          {"result", result}})
                    .toJson(QJsonDocument::Compact);
            QTimer::singleShot(0, backend.get(), [&backend, response] {
                backend->Handle(response);
            });
        };
        backend = std::make_unique<pulls::Pulls>(
            options, [&](const QByteArray& message) {
                const QJsonObject request =
                    QJsonDocument::fromJson(message).object();
                const QString method = request.value("method").toString();
                if (!request.contains("id")) {
                    return;
                }
                if (method == "sessions.list") {
                    QJsonObject session = Session("s1", {UrlOf(4)});
                    session["agent"] = AGENT;
                    answer(request,
                           QJsonObject{{"sessions", QJsonArray{session}}});
                } else if (method == "store.patch") {
                    const QJsonObject patch = request.value("params")
                                                  .toObject()
                                                  .value("patch")
                                                  .toObject();
                    // A patch of the problem line is not of the list.
                    if (patch.contains("pulls")) {
                        stored = patch.value("pulls").toObject().value(AGENT +
                                                                       "/s1");
                    }
                    const QJsonArray list = stored.toArray();
                    // Not the "loading" list that comes before gh answers.
                    if (!list.isEmpty() &&
                        list.first().toObject().value("status") == "ok") {
                        listed = true;
                        now = ended + 5000;  // whatever follows finds it out
                    }
                    answer(request, QJsonObject{});
                } else {
                    answer(request, QJsonObject{{"document", QJsonObject{}}});
                }
            });
        backend->Start();
        QTRY_VERIFY_WITH_TIMEOUT(listed, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(stored.isNull(), TIMEOUT_MS);
    }

    void ASessionThatIsRemovedLosesItsMarkAndAStaleKeyDoesNotSurviveARestart() {
        PutGh(4, PullJson(4, "OPEN", {}));
        QVERIFY(Start({Session("s1", {UrlOf(4)}), Session("s2", {UrlOf(4)})}));
        QTRY_VERIFY_WITH_TIMEOUT(
            !PullsOf("s1").isEmpty() && !PullsOf("s2").isEmpty(), TIMEOUT_MS);

        Reports({Removal("s2")});
        QTRY_VERIFY_WITH_TIMEOUT(PullsOf("s2").isEmpty(), TIMEOUT_MS);
        QVERIFY(!PullsOf("s1").isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const auto changes = Changes();
                return !changes.isEmpty() &&
                       changes.last().value("session").toString() == "s2" &&
                       changes.last().value("pulls").toArray().isEmpty();
            }(),
            TIMEOUT_MS);

        // The daemon restarts and s1 is gone while it was down: the document
        // of the earlier run says it still has pull requests, and the listing
        // says it does not exist.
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
