// The Claude adapter: the parsing of `claude agents --json --all`, then the
// real claude-adapter binary over stdio with a fake `claude` first on PATH.
// With ROOST_REAL_CLAUDE=1 it also lists the sessions of the real one.

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QSaveFile>
#include <QSet>
#include <QTemporaryDir>
#include <QTest>

#include <algorithm>
#include <csignal>

#include <cstddef>
#include <memory>
#include <optional>

#include "claude/backend/agents.hpp"

using namespace roost::claude;

namespace {

constexpr int TIMEOUT_MS = 10000;

QByteArray ReadFixture() {
    QFile file(QStringLiteral(FIXTURES_DIR "/claude_agents.json"));
    return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

QByteArray Agents(const QJsonArray& entries) {
    return QJsonDocument(entries).toJson(QJsonDocument::Compact);
}

QJsonObject Entry(const QString& id, const QString& state) {
    // With a pid: the listing of a live session names its process.
    return {
        {"id", id}, {"kind", "background"}, {"state", state}, {"pid", 4242}};
}

QJsonObject Request(qint64 id, const QString& method,
                    const QJsonObject& params) {
    return {
        {"jsonrpc", "2.0"}, {"id", id}, {"method", method}, {"params", params}};
}

// A fake `claude`, steered by files next to it:
//   agents.json  what it prints
//   stderr       what it prints to stderr
//   exit         its exit code
//   sleep        seconds to take
//   hang         if present, writes its pid to pid and sleeps for good
// Each run adds its working directory to cwd.
// Each run adds "start <args>" and "end" lines to calls.
constexpr const char* FAKE_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
echo "start $*" >> "$dir/calls"
pwd -P >> "$dir/cwd"
if [ -f "$dir/sigpipe" ]; then ( yes 2>/dev/null; echo $? > "$dir/yes" ) | true; fi
if [ -f "$dir/hang" ]; then
  sleep 600 & echo $! >> "$dir/pids"; echo $$ >> "$dir/pids"; exec sleep 600
fi
if [ -f "$dir/sleep" ]; then sleep "$(cat "$dir/sleep")"; fi
if [ -f "$dir/stderr" ]; then cat "$dir/stderr" >&2; fi
if [ -f "$dir/agents.json" ]; then cat "$dir/agents.json"; fi
echo end >> "$dir/calls"
exit "$(cat "$dir/exit" 2>/dev/null || echo 0)"
)sh";

}  // namespace

class ClaudeAdapterTest : public QObject {
    Q_OBJECT

private:
    QString FakePath(const QString& name) const {
        return Dir_->filePath("bin/" + name);
    }

    void Put(const QString& name, const QByteArray& content) {
        QFile file(FakePath(name));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QCOMPARE(file.write(content), content.size());
    }

    // The state.json of a session, written whole, so that no run reads half.
    void PutState(const QString& id, const QByteArray& content) {
        QVERIFY(QDir(Dir_->path()).mkpath("jobs/" + id));
        QSaveFile file(Dir_->filePath("jobs/" + id + "/state.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(content);
        QVERIFY(file.commit());
    }

    // A state.json as Claude Code writes it: the keys the adapter reads among
    // others it does not.
    static QByteArray StateJson(const QJsonValue& detail,
                                const QJsonValue& result) {
        return QJsonDocument(
                   QJsonObject{{"state", "blocked"},
                               {"detail", detail},
                               {"tempo", "idle"},
                               {"output", QJsonObject{{"result", result}}},
                               {"name", "n"}})
            .toJson(QJsonDocument::Compact);
    }

    // The row of agent.listSessions with this id.
    QJsonObject Row(const QString& id) {
        for (const QJsonValue& row : ListSessions().toArray()) {
            if (row.toObject().value("id").toString() == id) {
                return row.toObject();
            }
        }
        return {};
    }

    QStringList Calls() const {
        QFile file(FakePath("calls"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        return QString::fromUtf8(file.readAll())
            .split(u'\n', Qt::SkipEmptyParts);
    }

    // The pids the hanging fake claude wrote: its sleep child and itself.
    QList<pid_t> Pids() const {
        QFile file(FakePath("pids"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        QList<pid_t> pids;
        for (const QByteArray& line : file.readAll().split('\n')) {
            if (const pid_t pid = line.toInt(); pid > 0) {
                pids.append(pid);
            }
        }
        return pids;
    }

    enum class EClaude { Fake, None, Real };

    // Starts the adapter with the fake claude first on PATH, with no claude
    // at all or with the real one.
    void StartAdapter(const QStringList& args = {},
                      EClaude claude = EClaude::Fake) {
        QProcessEnvironment environment =
            QProcessEnvironment::systemEnvironment();
        environment.insert("HOME", Dir_->filePath("home"));
        // The adapter looks for transcripts in $CLAUDE_CONFIG_DIR first.
        environment.remove("CLAUDE_CONFIG_DIR");
        if (claude == EClaude::Fake) {
            environment.insert("PATH", Dir_->filePath("bin") + u':' +
                                           environment.value("PATH"));
        } else if (claude == EClaude::None) {
            environment.insert("PATH", Dir_->filePath("empty"));
        }
        Adapter_ = std::make_unique<QProcess>();
        Adapter_->setProcessEnvironment(environment);
        Adapter_->setProcessChannelMode(QProcess::ForwardedErrorChannel);
        // Never the real ~/.claude/jobs.
        QStringList all{"--poll-ms", "20", "--jobs-dir",
                        Dir_->filePath("jobs")};
        all.append(args);
        Adapter_->start(CLAUDE_ADAPTER_PATH, all);
        QVERIFY(Adapter_->waitForStarted(TIMEOUT_MS));
    }

    void Write(const QJsonObject& message) {
        Adapter_->write(QJsonDocument(message).toJson(QJsonDocument::Compact) +
                        '\n');
    }

    // Reads whatever full lines the adapter has sent.
    void Drain() {
        Buffer_.append(Adapter_->readAllStandardOutput());
        for (qsizetype end = Buffer_.indexOf('\n'); end >= 0;
             end = Buffer_.indexOf('\n')) {
            Received_.append(QJsonDocument::fromJson(Buffer_.first(end)));
            Buffer_.remove(0, end + 1);
        }
    }

    std::optional<QJsonObject> Response(qint64 id) {
        Drain();
        for (const QJsonDocument& message : std::as_const(Received_)) {
            if (message.object().value("id") == QJsonValue(id)) {
                return message.object();
            }
        }
        return std::nullopt;
    }

    QJsonObject Ask(const QString& method, const QJsonObject& params) {
        const qint64 id = NextId_++;
        Write(Request(id, method, params));
        std::optional<QJsonObject> response;
        const bool answered = QTest::qWaitFor(
            [&] {
                Adapter_->waitForReadyRead(10);
                response = Response(id);
                return response.has_value();
            },
            TIMEOUT_MS);
        return answered ? *response : QJsonObject{{"timeout", true}};
    }

    QJsonValue ListSessions() {
        const QJsonObject response =
            Ask("agent.listSessions", {{"agent", "claude"}});
        return response.contains("result") ? response.value("result")
                                           : response.value("error");
    }

    // The changes the adapter told: session.stateChanged and session.removed.
    QList<QJsonObject> Notifications() {
        QList<QJsonObject> found;
        for (const QJsonObject& message : Methods()) {
            if (message.value("method") != QJsonValue("session.listed")) {
                found.append(message);
            }
        }
        return found;
    }

    // Every notification, the ends of the listings included, in the order sent.
    QList<QJsonObject> Methods() {
        Drain();
        QList<QJsonObject> found;
        for (const QJsonDocument& message : std::as_const(Received_)) {
            if (message.object().contains("method")) {
                found.append(message.object());
            }
        }
        return found;
    }

    qsizetype Listed() {
        const QList<QJsonObject> all = Methods();
        return std::ranges::count_if(all, [](const QJsonObject& message) {
            return message.value("method") == QJsonValue("session.listed");
        });
    }

    // The removals among the notifications, as {agent, session} lines.
    static QStringList Removals(const QList<QJsonObject>& sent) {
        QStringList removed;
        for (const QJsonObject& message : sent) {
            if (message.value("method") == QJsonValue("session.removed")) {
                const QJsonObject params = message.value("params").toObject();
                removed.append(params.value("agent").toString() + u'/' +
                               params.value("session").toString());
            }
        }
        return removed;
    }

    // Waits until the fake has finished this many runs since the call.
    bool WaitForRuns(int runs) {
        const qsizetype before = Calls().count("end");
        return QTest::qWaitFor(
            [&] {
                Adapter_->waitForReadyRead(10);
                return Calls().count("end") >= before + runs;
            },
            TIMEOUT_MS);
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<QProcess> Adapter_;
    QByteArray Buffer_;
    QList<QJsonDocument> Received_;
    qint64 NextId_ = 1;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
        QVERIFY(QDir(Dir_->path()).mkpath("bin"));
        QVERIFY(QDir(Dir_->path()).mkpath("empty"));
        QVERIFY(QDir(Dir_->path()).mkpath("home"));
        Put("claude", FAKE_CLAUDE);
        QVERIFY(QFile::setPermissions(
            FakePath("claude"),
            QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        Buffer_.clear();
        Received_.clear();
        NextId_ = 1;
    }

    void cleanup() {
        // A red run leaves the hanging fake and its sleep behind.
        for (const pid_t pid : Pids()) {
            ::kill(pid, SIGKILL);
        }
        if (Adapter_) {
            // Let it stop its run of claude; a killed adapter leaves it.
            Adapter_->closeWriteChannel();
            if (!Adapter_->waitForFinished(TIMEOUT_MS)) {
                Adapter_->kill();
                Adapter_->waitForFinished(TIMEOUT_MS);
            }
            Adapter_.reset();
        }
    }

    // --- Parsing ---

    void TheFixtureIsReadIntoBackgroundSessions() {
        const auto listing = ParseAgents(ReadFixture());
        QVERIFY2(listing, qPrintable(listing ? QString() : listing.error()));
        QCOMPARE(listing->Warnings, QStringList());
        const std::vector<Session> expected{
            {.Id = "bg-0a1b2c3d",
             .Title = "Fix the flaky test",
             .WorkingDirectory = "/work/alpha",
             .State = "working",
             .StartedAt = 1790150000000,
             .ActiveAt = 1790150000000,
             .Detail = "",
             .Prs = {},
             .TranscriptId = {},
             .WaitingFor = {},
             .Status = {}},
            {.Id = "bg-1b2c3d4e",
             .Title = "Review the PR",
             .WorkingDirectory = "/work/beta",
             .State = "blocked",
             .StartedAt = 1790150100000,
             .ActiveAt = 1790150100000,
             .Detail = "",
             .Prs = {},
             .TranscriptId = {},
             .WaitingFor = {},
             .Status = {}},
            // No name: the id is the title.
            {.Id = "bg-2c3d4e5f",
             .Title = "bg-2c3d4e5f",
             .WorkingDirectory = "/work/gamma",
             .State = "done",
             .StartedAt = 1790150200000,
             .ActiveAt = 1790150200000,
             .Detail = "",
             .Ended = true,
             .Prs = {},
             .TranscriptId = {},
             .WaitingFor = {},
             .Status = {}},
            // Done, but busy with a new turn.
            {.Id = "bg-3d4e5f60",
             .Title = "Answer a question",
             .WorkingDirectory = "/work/delta",
             .State = "working",
             .StartedAt = 1790150300000,
             .ActiveAt = 1790150300000,
             .Detail = "",
             .Prs = {},
             .TranscriptId = {},
             .WaitingFor = {},
             .Status = {}},
        };
        QCOMPARE(listing->Sessions, expected);
    }

    // Records of a real Claude Code 2.1.346 (`claude --bg`, a Bash command
    // awaiting approval; probe of 2026-12-22), made anonymous: ids, pids,
    // times, cwd and names are made up, state, status and waitingFor are as
    // printed. In the first the PermissionRequest hook gave no answer, in the
    // second it held the request while the chat card was unanswered.
    void AWaitForAPermissionPromptIsBlocked_data() {
        QTest::addColumn<QString>("id");
        QTest::newRow("no hook answer") << "bg-5f607182";
        QTest::newRow("the hook holds the request") << "bg-60718293";
    }

    void AWaitForAPermissionPromptIsBlocked() {
        QFETCH(QString, id);
        QFile file(QStringLiteral(FIXTURES_DIR "/claude_agents_waiting.json"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const auto listing = ParseAgents(file.readAll());
        QVERIFY2(listing, qPrintable(listing ? QString() : listing.error()));
        QCOMPARE(listing->Warnings, QStringList());
        const auto found =
            std::ranges::find(listing->Sessions, id, &Session::Id);
        QVERIFY(found != listing->Sessions.end());
        QCOMPARE(found->State, QStringLiteral("blocked"));
        QCOMPARE(found->WaitingFor, QStringLiteral("permission prompt"));
    }

    // claude_agents.json: gamma alone has no `pid`, its process is gone. A
    // process that ends or comes back is in the next listing.
    void ASessionWithNoPidIsEnded() {
        const QString gamma = "bg-2c3d4e5f";
        const QString beta = "bg-1b2c3d4e";
        Put("agents.json", ReadFixture());
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QCOMPARE(Row(gamma).value("ended"), QJsonValue(true));
        QVERIFY(!Row(beta).contains("ended"));

        QJsonArray entries = QJsonDocument::fromJson(ReadFixture()).array();
        QJsonObject gone = entries[1].toObject();
        gone.remove("pid");
        gone.remove("status");
        entries[1] = gone;
        Put("agents.json", Agents(entries));
        QTRY_COMPARE_WITH_TIMEOUT(Row(beta).value("ended"), QJsonValue(true),
                                  TIMEOUT_MS);
        Put("agents.json", ReadFixture());
        QTRY_VERIFY_WITH_TIMEOUT(!Row(beta).contains("ended"), TIMEOUT_MS);
    }

    void StatesAreMapped_data() {
        QTest::addColumn<QString>("state");
        QTest::addColumn<QString>("status");
        QTest::addColumn<QString>("mapped");
        QTest::addColumn<bool>("warned");
        QTest::newRow("working") << "working" << "" << "working" << false;
        QTest::newRow("blocked") << "blocked" << "" << "blocked" << false;
        QTest::newRow("idle") << "idle" << "" << "idle" << false;
        QTest::newRow("failed") << "failed" << "" << "failed" << false;
        QTest::newRow("needs_input")
            << "needs_input" << "" << "blocked" << false;
        QTest::newRow("done") << "done" << "" << "done" << false;
        QTest::newRow("done, idle") << "done" << "idle" << "done" << false;
        QTest::newRow("done, busy") << "done" << "busy" << "working" << false;
        // Esc on a question: an empty prompt until the next turn.
        QTest::newRow("working, idle")
            << "working" << "idle" << "idle" << false;
        // The turn ended, a background subagent still works.
        QTest::newRow("working, busy")
            << "working" << "busy" << "working" << false;
        QTest::newRow("unknown") << "pondering" << "" << "idle" << true;
        QTest::newRow("none") << "" << "" << "idle" << true;
    }

    void StatesAreMapped() {
        QFETCH(QString, state);
        QFETCH(QString, status);
        QFETCH(QString, mapped);
        QFETCH(bool, warned);
        QJsonObject entry{{"id", "s1"}, {"kind", "background"}};
        if (!state.isEmpty()) {
            entry.insert("state", state);
        }
        if (!status.isEmpty()) {
            entry.insert("status", status);
        }
        const auto listing = ParseAgents(Agents({entry}));
        QVERIFY(listing);
        QCOMPARE(listing->Sessions.size(), std::size_t{1});
        QCOMPARE(listing->Sessions[0].State, mapped);
        QCOMPARE(listing->Warnings.size(), qsizetype{warned ? 1 : 0});
        if (warned) {
            QCOMPARE(listing->Warnings[0],
                     QString("session s1 is in state \"%1\"; it is taken as "
                             "idle")
                         .arg(state));
        }
    }

    void OnlyBackgroundSessionsWithAnIdAreKept() {
        const auto listing = ParseAgents(Agents({
            Entry("a", "working"),
            QJsonObject{{"id", "b"}, {"kind", "interactive"}},
            QJsonObject{{"id", "c"}, {"state", "working"}},
            QJsonObject{{"kind", "background"}, {"state", "working"}},
            QJsonObject{{"id", 7}, {"kind", "background"}},
            QJsonObject{{"id", ""}, {"kind", "background"}},
            "not an object",
            QJsonValue(),
            Entry("d", "blocked"),
            Entry("a", "done"),
        }));
        QVERIFY(listing);
        QCOMPARE(listing->Sessions.size(), std::size_t{2});
        QCOMPARE(listing->Sessions[0].Id, QString("a"));
        QCOMPARE(listing->Sessions[0].State, QString("working"));
        QCOMPARE(listing->Sessions[1].Id, QString("d"));
        QCOMPARE(listing->Warnings,
                 (QStringList{
                     "a background session has no id; it is left out",
                     "a background session has no id; it is left out",
                     "a background session has no id; it is left out",
                     "session a is listed twice; the first one is kept",
                 }));
    }

    void BadFieldsAreLeftOut_data() {
        QTest::addColumn<QJsonValue>("startedAt");
        QTest::addColumn<qint64>("expected");
        QTest::newRow("an integer")
            << QJsonValue(qint64{1790150000000}) << qint64{1790150000000};
        QTest::newRow("a whole double")
            << QJsonValue(1790150000000.0) << qint64{1790150000000};
        QTest::newRow("a fraction") << QJsonValue(1.5) << qint64{0};
        QTest::newRow("zero") << QJsonValue(0) << qint64{0};
        QTest::newRow("negative") << QJsonValue(-5) << qint64{0};
        QTest::newRow("a string") << QJsonValue("1790150000000") << qint64{0};
        QTest::newRow("absent")
            << QJsonValue(QJsonValue::Undefined) << qint64{0};
    }

    void BadFieldsAreLeftOut() {
        QFETCH(QJsonValue, startedAt);
        QFETCH(qint64, expected);
        QJsonObject entry = Entry("s1", "idle");
        entry.insert("startedAt", startedAt);
        entry.insert("name", 3);
        entry.insert("cwd", QJsonArray{"/w"});
        const auto listing = ParseAgents(Agents({entry}));
        QVERIFY(listing);
        QCOMPARE(listing->Sessions[0].StartedAt, expected);
        QCOMPARE(listing->Sessions[0].Title, QString("s1"));
        QCOMPARE(listing->Sessions[0].WorkingDirectory, QString());
    }

    void OutputThatIsNoArrayFails_data() {
        QTest::addColumn<QByteArray>("output");
        QTest::newRow("empty") << QByteArray();
        QTest::newRow("not JSON") << QByteArray("Error: not logged in\n");
        QTest::newRow("an object") << QByteArray(R"({"agents": []})");
        QTest::newRow("cut short") << ReadFixture().first(100);
    }

    void OutputThatIsNoArrayFails() {
        QFETCH(QByteArray, output);
        const auto listing = ParseAgents(output);
        QVERIFY(!listing);
        QCOMPARE(listing.error(),
                 QString("claude agents printed no JSON array"));
    }

    void AnEmptyListIsFine() {
        const auto listing = ParseAgents("[]\n");
        QVERIFY(listing);
        QVERIFY(listing->Sessions.empty());
    }

    void ADetailGoesToJsonOnlyIfThereIsOne() {
        QCOMPARE(ToJson({.Id = "s1",
                         .Title = "",
                         .WorkingDirectory = "",
                         .State = "blocked",
                         .StartedAt = 0,
                         .Detail = "wait",
                         .Prs = {},
                         .TranscriptId = {},
                         .WaitingFor = {},
                         .Status = {}})
                     .value("detail"),
                 QJsonValue("wait"));
        QVERIFY(!ToJson({.Id = "s1",
                         .Title = "",
                         .WorkingDirectory = "",
                         .State = "blocked",
                         .StartedAt = 0,
                         .Detail = "",
                         .Prs = {},
                         .TranscriptId = {},
                         .WaitingFor = {},
                         .Status = {}})
                     .contains("detail"));
    }

    void ReadDetailTakesDetailThenTheResultOfADoneSession_data() {
        QTest::addColumn<QByteArray>("content");
        QTest::addColumn<QString>("state");
        QTest::addColumn<QString>("expected");
        QTest::newRow("detail")
            << StateJson("asks", QJsonValue::Null) << "blocked" << "asks";
        QTest::newRow("detail wins over the result")
            << StateJson("asks", "res") << "done" << "asks";
        QTest::newRow("done without detail takes the result")
            << StateJson("", "res") << "done" << "res";
        QTest::newRow("blocked does not take the result")
            << StateJson("", "res") << "blocked" << "";
        QTest::newRow("failed does not take the result")
            << StateJson(QJsonValue::Null, "res") << "failed" << "";
        QTest::newRow("no keys")
            << QByteArray("{\"state\":\"done\"}") << "done" << "";
        QTest::newRow("output is no object")
            << QByteArray("{\"output\":5}") << "done" << "";
        QTest::newRow("not JSON")
            << QByteArray("{\"detail\": ") << "done" << "";
        QTest::newRow("not an object")
            << QByteArray("[\"detail\"]") << "done" << "";
    }

    void ReadDetailTakesDetailThenTheResultOfADoneSession() {
        QFETCH(QByteArray, content);
        QFETCH(QString, state);
        QFETCH(QString, expected);
        QTemporaryDir jobs;
        QVERIFY(jobs.isValid());
        QVERIFY(QDir(jobs.path()).mkpath("j1"));
        QFile file(jobs.filePath("j1/state.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(content);
        file.close();
        QString problem;
        QCOMPARE(ReadDetail(jobs.path(), "j1", state, problem), expected);
        QCOMPARE(problem.isEmpty(), !expected.isEmpty());
    }

    void ReadDetailGivesNoneForAMissingFileOrAnIdThatIsNoDirectoryName() {
        QTemporaryDir jobs;
        QVERIFY(jobs.isValid());
        QString problem;
        QCOMPARE(ReadDetail(jobs.path(), "none", "done", problem), "");
        QVERIFY(!problem.isEmpty());
        for (const QString& id : {"", "..", "a/b", ".hidden"}) {
            QCOMPARE(ReadDetail(jobs.path(), id, "done", problem), "");
            QVERIFY(!problem.isEmpty());
        }
    }

    void ASessionGoesToJson() {
        QCOMPARE(ToJson({.Id = "s1",
                         .Title = "t",
                         .WorkingDirectory = "/w",
                         .State = "done",
                         .StartedAt = 5,
                         .Detail = "",
                         .Prs = {},
                         .TranscriptId = {},
                         .WaitingFor = {},
                         .Status = {}}),
                 (QJsonObject{{"id", "s1"},
                              {"state", "done"},
                              {"title", "t"},
                              {"cwd", "/w"},
                              {"startedAt", 5}}));
        QCOMPARE(ToJson({.Id = "s1",
                         .Title = "s1",
                         .WorkingDirectory = "",
                         .State = "idle",
                         .StartedAt = 0,
                         .Detail = "",
                         .Prs = {},
                         .TranscriptId = {},
                         .WaitingFor = {},
                         .Status = {}}),
                 (QJsonObject{{"id", "s1"},
                              {"state", "idle"},
                              {"title", "s1"},
                              {"cwd", ""}}));
    }

    // --- The adapter over stdio ---

    void ListsWhatClaudeAgentsPrints() {
        Put("agents.json", ReadFixture());
        StartAdapter();
        const QJsonValue listed = ListSessions();
        const auto listing = ParseAgents(ReadFixture());
        QVERIFY(listing);
        QJsonArray expected;
        for (const Session& session : listing->Sessions) {
            expected.append(ToJson(session));
        }
        QCOMPARE(listed, QJsonValue(expected));
        QCOMPARE(Calls().value(0), QString("start agents --json --all"));
    }

    // Not the plugin directory the backend starts in, where claude would take
    // the installed package for a project.
    void ClaudeAgentsRunsInTheHomeDirectory() {
        Put("agents.json", Agents({Entry("s1", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        QFile file(FakePath("cwd"));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QStringList runs =
            QString::fromUtf8(file.readAll()).split(u'\n', Qt::SkipEmptyParts);
        QVERIFY(runs.size() >= 2);
        const QString home = QDir(Dir_->filePath("home")).canonicalPath();
        for (const QString& cwd : runs) {
            QCOMPARE(cwd, home);
        }
    }

    // A HOME that is no directory leaves the directory as it was before: the
    // run starts anyway.
    void ClaudeAgentsRunsWhenTheHomeIsNotADirectory_data() {
        QTest::addColumn<bool>("isFile");
        QTest::newRow("missing") << false;
        QTest::newRow("file") << true;
    }

    void ClaudeAgentsRunsWhenTheHomeIsNotADirectory() {
        QFETCH(bool, isFile);
        QVERIFY(QDir(Dir_->filePath("home")).removeRecursively());
        if (isFile) {
            QFile file(Dir_->filePath("home"));
            QVERIFY(file.open(QIODevice::WriteOnly));
        }
        Put("agents.json", Agents({Entry("s1", "working")}));
        StartAdapter();
        const QJsonValue sessions = ListSessions();
        QVERIFY2(sessions.isArray(),
                 QJsonDocument(sessions.toObject()).toJson().constData());
        QCOMPARE(sessions.toArray().size(), 1);
    }

    void ARequestWaitsForTheFirstRun() {
        Put("agents.json", Agents({Entry("s1", "idle")}));
        Put("sleep", "0.5");
        StartAdapter();
        QCOMPARE(ListSessions(),
                 QJsonValue(QJsonArray{ToJson({.Id = "s1",
                                               .Title = "s1",
                                               .WorkingDirectory = "",
                                               .State = "idle",
                                               .StartedAt = 0,
                                               .Detail = "",
                                               .Prs = {},
                                               .TranscriptId = {},
                                               .WaitingFor = {},
                                               .Status = {}})}));
    }

    void AttachRunsClaudeAttach() {
        Put("agents.json", ReadFixture());
        StartAdapter();
        QCOMPARE(Ask("agent.attachCommand",
                     {{"agent", "claude"}, {"session", "bg-1b2c3d4e"}})
                     .value("result"),
                 QJsonValue(QJsonObject{
                     {"program", "claude"},
                     {"args", QJsonArray{"attach", "bg-1b2c3d4e"}}}));
        // Not a background session, or not listed at all.
        QCOMPARE(Ask("agent.attachCommand",
                     {{"agent", "claude"}, {"session", "fg-4e5f6071"}}),
                 (QJsonObject{{"jsonrpc", "2.0"},
                              {"id", NextId_ - 1},
                              {"result", QJsonValue()}}));
        QCOMPARE(Ask("agent.attachCommand",
                     {{"agent", "claude"}, {"session", "nobody"}})
                     .value("result"),
                 QJsonValue());
    }

    void BadParamsAreRefused_data() {
        QTest::addColumn<QString>("method");
        QTest::addColumn<QJsonObject>("params");
        QTest::newRow("list, another agent")
            << "agent.listSessions" << QJsonObject{{"agent", "codex"}};
        QTest::newRow("list, no agent")
            << "agent.listSessions" << QJsonObject{};
        QTest::newRow("attach, another agent")
            << "agent.attachCommand"
            << QJsonObject{{"agent", "codex"}, {"session", "bg-0a1b2c3d"}};
        QTest::newRow("attach, no session")
            << "agent.attachCommand" << QJsonObject{{"agent", "claude"}};
        QTest::newRow("attach, an empty session")
            << "agent.attachCommand"
            << QJsonObject{{"agent", "claude"}, {"session", ""}};
        QTest::newRow("attach, a session that is no string")
            << "agent.attachCommand"
            << QJsonObject{{"agent", "claude"}, {"session", 1}};
    }

    void BadParamsAreRefused() {
        QFETCH(QString, method);
        QFETCH(QJsonObject, params);
        Put("agents.json", ReadFixture());
        // The answer does not wait for a run.
        Put("hang", "");
        StartAdapter();
        const QJsonObject response = Ask(method, params);
        QCOMPARE(response.value("error").toObject().value("code").toInt(),
                 -32602);
    }

    void AnUnknownMethodIsNotFound() {
        Put("agents.json", ReadFixture());
        StartAdapter();
        QCOMPARE(Ask("agent.start", {{"agent", "claude"}})
                     .value("error")
                     .toObject()
                     .value("code")
                     .toInt(),
                 -32601);
    }

    // claude agents has its own session, so nothing but the lifeline ends it
    // when the adapter is killed. The pids file is the barrier: the fake
    // writes it once it runs, and the wait is for the death of both pids.
    void ClaudeDiesWithTheAdapterThatIsKilled() {
        Put("hang", "");
        StartAdapter();
        QTRY_VERIFY_WITH_TIMEOUT(Pids().size() == 2, TIMEOUT_MS);
        const QList<pid_t> pids = Pids();
        for (const pid_t pid : pids) {
            QVERIFY(::kill(pid, 0) == 0);
        }
        QCOMPARE(::kill(static_cast<pid_t>(Adapter_->processId()), SIGKILL), 0);
        for (const pid_t pid : pids) {
            QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) == -1 && errno == ESRCH,
                                     TIMEOUT_MS);
        }
    }

    void ChangesAreSentAfterTheFirstRun() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        // The first run tells nothing: roostd lists what there is.
        QCOMPARE(Notifications().size(), 0);

        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "needs_input"),
                    Entry("s3", "working")}));
        QVERIFY(WaitForRuns(3));
        const QList<QJsonObject> sent = Notifications();
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent[0], (QJsonObject{
                              {"jsonrpc", "2.0"},
                              {"method", "session.stateChanged"},
                              {"params", QJsonObject{{"agent", "claude"},
                                                     {"session",
                                                      QJsonObject{
                                                          {"id", "s2"},
                                                          {"state", "blocked"},
                                                          {"title", "s2"},
                                                          {"cwd", ""},
                                                      }}}},
                          }));
        QCOMPARE(sent[1]
                     .value("params")
                     .toObject()
                     .value("session")
                     .toObject()
                     .value("id"),
                 QJsonValue("s3"));
    }

    // The detail comes from state.json of a session that is blocked, done or
    // failed, read when it came into that state: in the change and in the
    // list, and not again while the state stays.
    void TheDetailOfAChangedSessionIsReadFromItsStateJson() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working"),
                    Entry("s3", "working"), Entry("s4", "working"),
                    Entry("s5", "working")}));
        // A working session has none, even if its file says one.
        PutState("s1", StateJson("stale", QJsonValue::Null));
        PutState("s2", StateJson("migration plan drafted, awaiting decision",
                                 QJsonValue::Null));
        PutState("s3", StateJson("", "all 12 tests pass"));
        PutState("s4", QByteArray("{broken"));
        // s5 has no file.
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        QVERIFY(!Row("s1").contains("detail"));

        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "needs_input"),
                    Entry("s3", "done"), Entry("s4", "failed"),
                    Entry("s5", "done")}));
        QVERIFY(WaitForRuns(3));
        QCOMPARE(Row("s2").value("detail"),
                 QJsonValue("migration plan drafted, awaiting decision"));
        QCOMPARE(Row("s3").value("detail"), QJsonValue("all 12 tests pass"));
        for (const QString& id : {"s1", "s4", "s5"}) {
            QVERIFY2(!Row(id).contains("detail"), qPrintable(id));
        }
        QJsonObject sentS2;
        for (const QJsonObject& message : Notifications()) {
            const QJsonObject session =
                message.value("params").toObject().value("session").toObject();
            if (session.value("id") == QJsonValue("s2")) {
                sentS2 = session;
            }
        }
        QCOMPARE(sentS2.value("detail"),
                 QJsonValue("migration plan drafted, awaiting decision"));

        // A detail that was read is kept while the state stays, even if the
        // file changes. A session that had none (no file, broken file) is read
        // again on the next polls, so a file that turns up later is picked up.
        PutState("s2", StateJson("something else", QJsonValue::Null));
        PutState("s4", StateJson("late", QJsonValue::Null));
        PutState("s5", StateJson("", "finished late"));
        QTRY_COMPARE_WITH_TIMEOUT(Row("s4").value("detail"), QJsonValue("late"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Row("s5").value("detail"),
                                  QJsonValue("finished late"), TIMEOUT_MS);
        QCOMPARE(Row("s2").value("detail"),
                 QJsonValue("migration plan drafted, awaiting decision"));

        // A new state is a new read.
        Put("agents.json", Agents({Entry("s1", "working"), Entry("s2", "done"),
                                   Entry("s3", "done"), Entry("s4", "failed"),
                                   Entry("s5", "done")}));
        QVERIFY(WaitForRuns(3));
        QCOMPARE(Row("s2").value("detail"), QJsonValue("something else"));
    }

    // The pull requests come from "children" of state.json, whatever the state
    // of the session: those of kind pr with an https href, in the order of the
    // file; a change of them is one session.stateChanged.
    void ThePullRequestsOfASessionAreReadFromTheChildrenOfItsStateJson() {
        const auto children = [](const QJsonArray& list) {
            return QJsonDocument(
                       QJsonObject{{"state", "working"}, {"children", list}})
                .toJson(QJsonDocument::Compact);
        };
        const auto child = [](const QString& kind, const QString& href) {
            return QJsonObject{{"id", "1"}, {"href", href}, {"kind", kind}};
        };
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working"),
                    Entry("s3", "working"), Entry("s4", "working")}));
        PutState("s1",
                 children({child("pr", "https://github.com/o/r/pull/7"),
                           child("branch", "https://github.com/o/r/tree/x"),
                           child("pr", "http://github.com/o/r/pull/8"),
                           child("pr", "file:///etc/passwd"),
                           child("pr", "https://github.com/o/r/pull/3"),
                           child("pr", "https://github.com/o/r/pull/7")}));
        PutState("s2", QByteArray("{broken"));
        PutState("s3", QByteArray("{\"children\": \"no\"}"));
        // s4 has no file.
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QCOMPARE(Row("s1").value("prs"),
                 QJsonValue(QJsonArray{"https://github.com/o/r/pull/7",
                                       "https://github.com/o/r/pull/3"}));
        for (const QString& id : {"s2", "s3", "s4"}) {
            QVERIFY2(!Row(id).contains("prs"), qPrintable(id));
        }

        // A new one is told with the whole row; a listing that repeats it is
        // not.
        PutState("s1",
                 children({child("pr", "https://github.com/o/r/pull/7"),
                           child("pr", "https://github.com/o/r/pull/9")}));
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                for (const QJsonObject& message : Notifications()) {
                    const QJsonObject session = message.value("params")
                                                    .toObject()
                                                    .value("session")
                                                    .toObject();
                    if (session.value("id") == QJsonValue("s1") &&
                        session.value("prs").toArray().size() == 2 &&
                        session.value("prs").toArray().at(1) ==
                            QJsonValue("https://github.com/o/r/pull/9")) {
                        return true;
                    }
                }
                return false;
            }(),
            TIMEOUT_MS);
    }

    // A transcript as Claude Code keeps it, projects/<folder>/<id>.jsonl in the
    // config directory (HOME/.claude here), with the mtime the test says.
    void PutTranscript(const QString& folder, const QString& id,
                       qint64 mtimeMs) {
        QVERIFY(QDir(Dir_->path()).mkpath("home/.claude/projects/" + folder));
        QFile file(Dir_->filePath("home/.claude/projects/" + folder + "/" + id +
                                  ".jsonl"));
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        QVERIFY(file.write("{}\n") > 0 && file.flush());
        QVERIFY(file.setFileTime(QDateTime::fromMSecsSinceEpoch(mtimeMs),
                                 QFileDevice::FileModificationTime));
        file.close();
    }

    static QJsonObject Started(const QString& id, const QString& cwd,
                               qint64 startedAt) {
        QJsonObject entry = Entry(id, "working");
        entry.insert("cwd", cwd);
        entry.insert("startedAt", startedAt);
        entry.insert("sessionId", "tr-" + id);
        return entry;
    }

    // activeAt of a row is the mtime of its transcript, else its startedAt.
    // The transcript is found in the folder of its cwd, else in another folder
    // of projects/; a new mtime is in the next listing.
    void ActiveAtIsTheMtimeOfTheTranscriptElseStartedAt() {
        constexpr qint64 started = 1790150000000;
        constexpr qint64 first = 1790160000000;
        constexpr qint64 second = 1790170000000;
        constexpr qint64 elsewhere = 1790180000000;
        Put("agents.json", Agents({Started("a", "/work/alpha", started),
                                   Started("b", "/work/beta", started + 1),
                                   Started("c", "/work/gamma", started + 2)}));
        PutTranscript("-work-alpha", "tr-a", first);
        // b has no transcript; c's is in a folder that is not its cwd's.
        PutTranscript("-somewhere-else", "tr-c", elsewhere);
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QCOMPARE(Row("a").value("activeAt").toInteger(), first);
        QCOMPARE(Row("b").value("activeAt").toInteger(), started + 1);
        QCOMPARE(Row("c").value("activeAt").toInteger(), elsewhere);
        QCOMPARE(Row("a").value("startedAt").toInteger(), started);

        PutTranscript("-work-alpha", "tr-a", second);
        QTRY_COMPARE_WITH_TIMEOUT(Row("a").value("activeAt").toInteger(),
                                  second, TIMEOUT_MS);
        // A transcript that appears later is taken in the next listing.
        PutTranscript("-work-beta", "tr-b", second + 1);
        QTRY_COMPARE_WITH_TIMEOUT(Row("b").value("activeAt").toInteger(),
                                  second + 1, TIMEOUT_MS);
    }

    // A state.json that cannot be parsed after the pull requests were listed
    // does not drop them. The end of the next listings is the barrier.
    void ABrokenStateJsonKeepsThePullRequestsListedBefore() {
        const QJsonValue prs(QJsonArray{"https://github.com/o/r/pull/7"});
        Put("agents.json", Agents({Entry("s1", "working")}));
        PutState(
            "s1",
            QJsonDocument(
                QJsonObject{{"children",
                             QJsonArray{QJsonObject{
                                 {"kind", "pr"},
                                 {"href", "https://github.com/o/r/pull/7"}}}}})
                .toJson(QJsonDocument::Compact));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QCOMPARE(Row("s1").value("prs"), prs);
        const qsizetype listed = Listed();
        PutState("s1", QByteArray("{broken"));
        QTRY_VERIFY_WITH_TIMEOUT(Listed() >= listed + 2, TIMEOUT_MS);
        QCOMPARE(Row("s1").value("prs"), prs);
    }

    // A change of the title or the cwd with the same state is one
    // session.stateChanged with the whole new row (design.md §7); a listing
    // that repeats the row sends nothing. The end of the next listing is the
    // barrier: it follows the changes of its run in the same stream.
    void ATitleOrACwdThatChangesIsSentWithTheWholeRow_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<QString>("cwd");
        QTest::newRow("a rename") << "Renamed" << "/work/one";
        QTest::newRow("a new cwd") << "First" << "/work/two";
        QTest::newRow("both") << "Renamed" << "/work/two";
    }

    void ATitleOrACwdThatChangesIsSentWithTheWholeRow() {
        QFETCH(QString, name);
        QFETCH(QString, cwd);
        const auto entry = [](const QString& title, const QString& where) {
            QJsonObject json = Entry("s1", "working");
            json.insert("name", title);
            json.insert("cwd", where);
            return json;
        };
        Put("agents.json", Agents({entry("First", "/work/one")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QTRY_VERIFY_WITH_TIMEOUT(Listed() >= 2, TIMEOUT_MS);
        QCOMPARE(Notifications().size(), 0);

        Put("agents.json", Agents({entry(name, cwd)}));
        QTRY_COMPARE_WITH_TIMEOUT(Notifications().size(), 1, TIMEOUT_MS);
        QCOMPARE(Notifications()[0],
                 (QJsonObject{
                     {"jsonrpc", "2.0"},
                     {"method", "session.stateChanged"},
                     {"params", QJsonObject{{"agent", "claude"},
                                            {"session",
                                             QJsonObject{
                                                 {"id", "s1"},
                                                 {"state", "working"},
                                                 {"title", name},
                                                 {"cwd", cwd},
                                             }}}},
                 }));

        // The same listing again: two ends of listings after the change, and
        // still the one event.
        const qsizetype listed = Listed();
        QTRY_VERIFY_WITH_TIMEOUT(Listed() >= listed + 2, TIMEOUT_MS);
        QCOMPARE(Notifications().size(), 1);
    }

    // design.md §7: the end of a listing follows its changes, so a
    // window that hears it has the whole listing.
    void TheEndOfAListingIsSentAfterItsChanges() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        // The first run sends no change, but it is a listing.
        QTRY_VERIFY_WITH_TIMEOUT(Listed() >= 1, TIMEOUT_MS);
        QCOMPARE(Methods().first(),
                 (QJsonObject{{"jsonrpc", "2.0"},
                              {"method", "session.listed"},
                              {"params", QJsonObject{{"agent", "claude"}}}}));

        Put("agents.json",
            Agents({Entry("s1", "done"), Entry("s3", "working")}));
        const auto methods = [&] {
            QStringList names;
            for (const QJsonObject& message : Methods()) {
                const QString name = message.value("method").toString();
                // The runs that change nothing end with the marker alone.
                if (names.isEmpty() || name != names.last() ||
                    name != "session.listed") {
                    names.append(name);
                }
            }
            return names;
        };
        const QStringList expected{"session.listed", "session.stateChanged",
                                   "session.stateChanged", "session.removed",
                                   "session.listed"};
        QTRY_COMPARE_WITH_TIMEOUT(methods(), expected, TIMEOUT_MS);
    }

    void AFailedRunSendsNoEndOfAListing() {
        Put("agents.json", Agents({Entry("s1", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QTRY_VERIFY_WITH_TIMEOUT(Listed() >= 1, TIMEOUT_MS);
        Put("exit", "1");
        QVERIFY(WaitForRuns(2));
        // The runs are one at a time: once a failed one is answered, every
        // run before it has said what it had to.
        QVERIFY(ListSessions().isObject());
        const qsizetype before = Listed();
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Listed(), before);
    }

    void AFailedRunFailsRequestsUntilOneSucceeds() {
        Put("stderr", "Error: not logged in\nRun claude login\n");
        Put("exit", "2");
        StartAdapter();
        QCOMPARE(ListSessions(),
                 QJsonValue(QJsonObject{
                     {"code", -32603},
                     {"message",
                      "claude agents exited with code 2: Error: not logged "
                      "in"}}));
        QCOMPARE(
            Ask("agent.attachCommand", {{"agent", "claude"}, {"session", "s1"}})
                .value("error")
                .toObject()
                .value("code")
                .toInt(),
            -32603);

        QVERIFY(QFile::remove(FakePath("exit")));
        QVERIFY(QFile::remove(FakePath("stderr")));
        Put("agents.json", Agents({Entry("s1", "idle")}));
        QVERIFY(WaitForRuns(2));
        QCOMPARE(ListSessions().toArray().size(), 1);
        // The first run that succeeds tells nothing either.
        QCOMPARE(Notifications().size(), 0);
    }

    void AChangeDuringFailedRunsIsSent() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        Put("exit", "1");
        QVERIFY(WaitForRuns(2));
        QVERIFY(ListSessions().isObject());
        Put("agents.json",
            Agents({Entry("s1", "done"), Entry("s2", "working")}));
        QVERIFY(QFile::remove(FakePath("exit")));
        QVERIFY(WaitForRuns(2));
        // Compared with the last run that succeeded: s2 is as it was.
        const QList<QJsonObject> sent = Notifications();
        QCOMPARE(sent.size(), 1);
        QCOMPARE(sent[0]
                     .value("params")
                     .toObject()
                     .value("session")
                     .toObject()
                     .value("state"),
                 QJsonValue("done"));
    }

    void ASessionNoLongerListedIsSentAsRemoved() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working"),
                    Entry("s3", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Notifications().size(), 0);

        Put("agents.json", Agents({Entry("s2", "working")}));
        QVERIFY(WaitForRuns(3));
        // In the order of the previous listing.
        QList<QJsonObject> sent = Notifications();
        QCOMPARE(sent.size(), 2);
        QCOMPARE(
            sent[0],
            (QJsonObject{
                {"jsonrpc", "2.0"},
                {"method", "session.removed"},
                {"params", QJsonObject{{"agent", "claude"}, {"session", "s1"}}},
            }));
        QCOMPARE(Removals(sent), (QStringList{"claude/s1", "claude/s3"}));

        // Said once: more runs of the same listing add nothing.
        QVERIFY(WaitForRuns(3));
        QCOMPARE(Notifications().size(), 2);

        // A session that comes back is a change, not a removal.
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        QVERIFY(WaitForRuns(3));
        sent = Notifications();
        QCOMPARE(sent.size(), 3);
        QCOMPARE(sent[2].value("method"), QJsonValue("session.stateChanged"));
        QCOMPARE(sent[2]
                     .value("params")
                     .toObject()
                     .value("session")
                     .toObject()
                     .value("id"),
                 QJsonValue("s1"));
    }

    void ARemovalDuringFailedRunsIsSentOnce() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        Put("exit", "1");
        QVERIFY(WaitForRuns(2));
        QVERIFY(ListSessions().isObject());
        // A failed run is no empty listing: nothing is removed by it.
        QCOMPARE(Notifications().size(), 0);
        Put("agents.json", Agents({Entry("s2", "working")}));
        QVERIFY(QFile::remove(FakePath("exit")));
        QVERIFY(WaitForRuns(3));
        QCOMPARE(Removals(Notifications()), (QStringList{"claude/s1"}));
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Notifications().size(), 1);
    }

    // One run with a change and a removal: the change goes first.
    void AChangeIsSentBeforeARemovalOfTheSameRun() {
        Put("agents.json",
            Agents({Entry("s1", "working"), Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Notifications().size(), 0);

        Put("agents.json", Agents({Entry("s1", "done")}));
        QVERIFY(WaitForRuns(3));
        const QList<QJsonObject> sent = Notifications();
        QCOMPARE(sent.size(), 2);
        QCOMPARE(sent[0].value("method"), QJsonValue("session.stateChanged"));
        QCOMPARE(sent[0]
                     .value("params")
                     .toObject()
                     .value("session")
                     .toObject()
                     .value("id"),
                 QJsonValue("s1"));
        QCOMPARE(sent[1].value("method"), QJsonValue("session.removed"));
        QCOMPARE(Removals(sent), (QStringList{"claude/s2"}));
    }

    // An empty list that the run printed is an answer: all of them are gone,
    // in the order of the last listing (not sorted).
    void AnEmptyListingAfterANonEmptyOneRemovesAll() {
        Put("agents.json",
            Agents({Entry("s3", "working"), Entry("s1", "working"),
                    Entry("s2", "working")}));
        StartAdapter();
        QVERIFY(ListSessions().isArray());
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Notifications().size(), 0);

        Put("agents.json", Agents({}));
        QVERIFY(WaitForRuns(3));
        QCOMPARE(Removals(Notifications()),
                 (QStringList{"claude/s3", "claude/s1", "claude/s2"}));
        QVERIFY(WaitForRuns(2));
        QCOMPARE(Notifications().size(), 3);
    }

    void BlankLinesAreSkipped() {
        Put("agents.json", Agents({}));
        StartAdapter();
        Adapter_->write("\n  \n\t\n");
        QCOMPARE(ListSessions(), QJsonValue(QJsonArray{}));
        // Only the answer and the end of the listing came back: no error for
        // the blank lines.
        QCOMPARE(Received_.size() - Listed(), 1);
    }

    void OutputThatIsNoArrayFailsTheRun() {
        Put("agents.json", "Claude Code is updating\n");
        StartAdapter();
        QCOMPARE(ListSessions(),
                 QJsonValue(QJsonObject{
                     {"code", -32603},
                     {"message", "claude agents printed no JSON array"}}));
    }

    void WithoutClaudeTheRunFails() {
        StartAdapter({}, EClaude::None);
        const QString message =
            ListSessions().toObject().value("message").toString();
        QVERIFY2(message.startsWith("cannot run claude agents: "),
                 qPrintable(message));
    }

    void ARunThatHangsIsKilled() {
        Put("hang", "");
        // Long enough for sh to start under load and note its pids.
        StartAdapter({"--timeout-ms", "1500", "--poll-ms", "200"});
        QCOMPARE(ListSessions(),
                 QJsonValue(QJsonObject{
                     {"code", -32603},
                     {"message", "claude agents did not finish in 1500 ms"}}));
        // The first run: what claude started, then claude.
        QFile pidFile(FakePath("pids"));
        QVERIFY(pidFile.open(QIODevice::ReadOnly));
        const QList<QByteArray> pids = pidFile.readAll().split('\n');
        QVERIFY2(pids.size() >= 2, pids.join(' ').constData());
        for (const QByteArray& line : pids.first(2)) {
            const pid_t pid = line.toInt();
            QVERIFY(pid > 0);
            QTRY_VERIFY_WITH_TIMEOUT(::kill(pid, 0) != 0, TIMEOUT_MS);
        }
        // And runs again.
        QVERIFY(QTest::qWaitFor(
            [&] { return Calls().count("start agents --json --all") >= 2; },
            TIMEOUT_MS));
    }

    void AnExitWithoutStderrSaysOnlyTheCode() {
        Put("exit", "3");
        StartAdapter();
        QCOMPARE(ListSessions(),
                 QJsonValue(QJsonObject{
                     {"code", -32603},
                     {"message", "claude agents exited with code 3"}}));
    }

    void ClaudeGetsDefaultSignalHandlers() {
        // The adapter ignores SIGPIPE; claude must not. yes dies of SIGPIPE
        // with 141, and exits with 1 if it is ignored.
        Put("sigpipe", "");
        Put("agents.json", Agents({}));
        StartAdapter();
        QVERIFY(QTest::qWaitFor(
            [&] {
                QFile yes(FakePath("yes"));
                return yes.open(QIODevice::ReadOnly) &&
                       yes.readAll().trimmed() == "141";
            },
            TIMEOUT_MS));
    }

    void RunsOneAtATime() {
        Put("agents.json", Agents({}));
        Put("sleep", "0.1");
        StartAdapter({"--poll-ms", "1"});
        QVERIFY(WaitForRuns(4));
        const QStringList calls = Calls();
        // A run that started has ended before the next one starts.
        for (qsizetype i = 0; i + 1 < calls.size(); ++i) {
            QVERIFY2(calls[i].startsWith("start") !=
                         calls[i + 1].startsWith("start"),
                     qPrintable(calls.join(" | ")));
        }
    }

    void ExitsWhenItsStdinCloses() {
        Put("hang", "");
        StartAdapter();
        Write(Request(1, "agent.listSessions", {{"agent", "claude"}}));
        QVERIFY(QTest::qWaitFor([&] { return QFile::exists(FakePath("pids")); },
                                TIMEOUT_MS));
        Adapter_->closeWriteChannel();
        QVERIFY(Adapter_->waitForFinished(TIMEOUT_MS));
        QCOMPARE(Adapter_->exitStatus(), QProcess::NormalExit);
        QCOMPARE(Adapter_->exitCode(), 0);
        // The request still gets its answer on the way out.
        QCOMPARE(Response(1).value_or(QJsonObject{}).value("error"),
                 QJsonValue(QJsonObject{
                     {"code", -32603},
                     {"message",
                      "the adapter stopped before claude agents answered"}}));
    }

    void ATooLongLineEndsIt() {
        Put("agents.json", Agents({}));
        StartAdapter();
        Adapter_->write(QByteArray(17 * 1024 * 1024, 'x'));
        QVERIFY(Adapter_->waitForFinished(TIMEOUT_MS));
        QCOMPARE(Adapter_->exitCode(), 1);
    }

    void TheRealClaudeIsListed() {
        if (qgetenv("ROOST_REAL_CLAUDE") != "1") {
            QSKIP("set ROOST_REAL_CLAUDE=1 to list the real claude agents");
        }
        QProcess claude;
        claude.start("claude", {"agents", "--json", "--all"});
        QVERIFY(claude.waitForFinished(20'000));
        QSet<QString> expected;
        for (const QJsonValue& entry :
             QJsonDocument::fromJson(claude.readAllStandardOutput()).array()) {
            if (entry.toObject().value("kind") == QJsonValue("background")) {
                expected.insert(entry.toObject().value("id").toString());
            }
        }
        StartAdapter({"--poll-ms", "3000"}, EClaude::Real);
        const QJsonObject response =
            Ask("agent.listSessions", {{"agent", "claude"}});
        QVERIFY2(response.contains("result"),
                 QJsonDocument(response).toJson().constData());
        QSet<QString> listed;
        for (const QJsonValue& session : response.value("result").toArray()) {
            listed.insert(session.toObject().value("id").toString());
        }
        QCOMPARE(listed, expected);
    }
};

QTEST_GUILESS_MAIN(ClaudeAdapterTest)
#include "claude_adapter_test.moc"
