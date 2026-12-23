#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>

#include <chrono>
#include <memory>
#include <type_traits>

#include "core/frame.hpp"
#include "core/protocol.hpp"
#include "core/rpc_client.hpp"
#include "core/store.hpp"
#include "roostd/adapter_bridge.hpp"
#include "roostd/backend.hpp"
#include "roostd/plugins.hpp"
#include "roostd/server.hpp"
#include "roostd/store_service.hpp"

using namespace roost;
using namespace std::chrono_literals;

namespace {

constexpr int TIMEOUT_MS = 10000;

template <typename TValue>
bool WaitFor(const QFuture<TValue>& future, int timeoutMs = TIMEOUT_MS) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<TValue> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(timeoutMs, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

// The error to show when an expected value is missing. QVERIFY2 computes its
// message before the check, so it must not call error() on a value.
template <typename TExpected>
QString Why(const TExpected& expected) {
    if constexpr (std::is_same_v<typename TExpected::error_type, QString>) {
        return expected ? QString() : expected.error();
    } else {
        return expected ? QString() : expected.error().Message;
    }
}

constexpr int UNAVAILABLE =
    static_cast<int>(protocol::EErrorCode::BackendUnavailable);

BackendOptions Fast() {
    return BackendOptions{
        .FirstRestartDelay = 10ms,
        .MaxRestartDelay = 10ms,
        .MaxRestarts = 5,
        .StableRun = 60s,
        .StopTimeout = 1s,
    };
}

QJsonObject Result(const QJsonValue& value) { return {{"result", value}}; }

QJsonObject Session(const QString& id, const QString& state) {
    return {{"id", id}, {"state", state}};
}

QJsonObject Notification(const QString& method, const QJsonValue& params) {
    return {{"jsonrpc", "2.0"}, {"method", method}, {"params", params}};
}

}  // namespace

class AgentsTest : public QObject {
    Q_OBJECT

private:
    QString PluginsPath() const { return Dir_->filePath("plugins"); }

    // A plugin whose backend is the fixture and serves these agents.
    void AddPlugin(const QString& id, const QStringList& agents) {
        const QDir directory(PluginsPath() + u'/' + id);
        QVERIFY(directory.mkpath("."));
        QVERIFY(
            QFile::link(FIXTURE_BACKEND_PATH, directory.filePath("backend")));
        QJsonArray declared;
        for (const QString& agent : agents) {
            declared.append(
                QJsonObject{{"id", agent},
                            {"capabilities", QJsonArray{"nativeTuiAttach"}}});
        }
        const QJsonObject manifest{
            {"id", id},
            {"version", "1"},
            {"api", PLUGIN_API},
            {"backend", QJsonObject{{"command", QJsonArray{"backend"}}}},
            {"contributes", QJsonObject{{"agents", declared}}},
        };
        QFile file(directory.filePath("plugin.json"));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QJsonDocument(manifest).toJson());
    }

    // What the backend of the plugin answers to agent methods; see
    // tests/helpers/fixture_backend.cpp.
    void SetAnswers(const QString& pluginId, const QJsonObject& answers) {
        QFile file(PluginsPath() + u'/' + pluginId + "/agent.json");
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(QJsonDocument(answers).toJson());
    }

    bool Start() {
        Server_ = std::make_unique<Server>();
        if (!Server_->Listen(Dir_->filePath("roostd.sock"))) {
            return false;
        }
        Host_ = std::make_unique<PluginHost>(*Server_, Fast());
        Host_->SetClock([this] { return NowMs_; });
        Host_->Load({PluginsPath()});
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Dir_->filePath("roostd.sock"));
        return WaitFor(hello) && hello.result();
    }

    rpc::Result ListSessions() {
        const QFuture<rpc::Result> future =
            Client_->Request("sessions.list", QJsonObject{});
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // The lines of the file, 0 if it is not there. The file is opened anew on
    // every call: the fixture creates it before it writes the line, so a poll
    // may see it empty, and a file kept open from that poll would not open
    // again.
    static qsizetype LinesIn(const QString& path) {
        QFile file(path);
        return file.open(QIODevice::ReadOnly) ? file.readAll().count('\n') : 0;
    }

    // The backend has taken `count` agent requests (the fixture records each in
    // agent.calls), and roostd has taken the answer to the last: a command sent
    // after the count answers behind it on the same pipe.
    bool WaitForAgentCalls(const QString& pluginId, int count) {
        const QString path = PluginsPath() + u'/' + pluginId + "/agent.calls";
        const bool taken =
            QTest::qWaitFor([&] { return LinesIn(path) >= count; }, TIMEOUT_MS);
        if (!taken) {
            return false;
        }
        const QFuture<rpc::Result> echoed = Host_->BackendOf(pluginId)->Request(
            "commands.run", QJsonObject{{"command", "fixture.echo"}});
        return WaitFor(echoed) && echoed.result();
    }

    // Has the backend of the plugin send these notifications.
    void Notify(const QString& pluginId, const QJsonArray& messages) {
        const QFuture<rpc::Result> sent = Host_->BackendOf(pluginId)->Request(
            "commands.run",
            QJsonObject{{"command", "fixture.notify"}, {"args", messages}});
        QVERIFY(WaitFor(sent));
        QVERIFY(sent.result());
    }

    // Has the backend of the plugin exit, as a crash.
    void Crash(const QString& pluginId) {
        const QFuture<rpc::Result> crashed =
            Host_->BackendOf(pluginId)->Request(
                "commands.run", QJsonObject{{"command", "fixture.crash"}});
        QVERIFY(WaitFor(crashed));
        QVERIFY(!crashed.result());
    }

    // The names the user gave sessions are the `names` of the document of the
    // plugin `sessions`, which the store service hands to the host.
    QString ConfigPath() const { return Dir_->filePath("config"); }

    bool StartWithStore() {
        if (!Start()) {
            return false;
        }
        Service_ = std::make_unique<StoreService>(Store(ConfigPath()), *Server_,
                                                  *Host_);
        return true;
    }

    // What the user's list does to the document: writes the document with
    // `names`.
    void SetNames(const QJsonObject& names) {
        const QFuture<rpc::Result> set = Client_->Request(
            "store.set",
            QJsonObject{{"plugin", "sessions"},
                        {"document", QJsonObject{{"names", names}}}});
        QVERIFY(WaitFor(set));
        QVERIFY(set.result().has_value());
    }

    // The sessions that sessions.list gives, by id.
    QMap<QString, QJsonObject> ListedById() {
        QMap<QString, QJsonObject> byId;
        const rpc::Result listed = ListSessions();
        if (listed) {
            for (const QJsonValue& session :
                 listed->toObject().value("sessions").toArray()) {
                byId.insert(session.toObject().value("id").toString(),
                            session.toObject());
            }
        }
        return byId;
    }

    // The clock of the host, ms since the epoch: a test moves it.
    qint64 NowMs_ = 1000;
    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<Server> Server_;
    std::unique_ptr<PluginHost> Host_;
    std::unique_ptr<StoreService> Service_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void init() {
        Dir_ = std::make_unique<QTemporaryDir>();
        QVERIFY(Dir_->isValid());
    }

    void cleanup() {
        Client_.reset();
        Service_.reset();
        Host_.reset();
        Server_.reset();
    }

    void ASessionIsReadFromWhatAnAdapterSends() {
        const auto session = SessionFromJson(
            "claude", QJsonObject{{"id", "s1"},
                                  {"state", "blocked"},
                                  {"title", "fix the build"},
                                  {"cwd", "/src/roost"},
                                  {"startedAt", qint64{1790153871692}},
                                  {"pid", 77}});
        QVERIFY2(session, qPrintable(Why(session)));
        QCOMPARE(*session, (AgentSession{.Agent = "claude",
                                         .Id = "s1",
                                         .Title = "fix the build",
                                         .WorkingDirectory = "/src/roost",
                                         .State = EAgentState::Blocked,
                                         .StartedAt = 1790153871692,
                                         .Detail = "",
                                         .Prs = {}}));
    }

    void ASessionNeedsOnlyAnIdAndAState() {
        const auto session = SessionFromJson("claude", Session("s1", "done"));
        QVERIFY2(session, qPrintable(Why(session)));
        QCOMPARE(*session, (AgentSession{.Agent = "claude",
                                         .Id = "s1",
                                         .Title = "",
                                         .WorkingDirectory = "",
                                         .State = EAgentState::Done,
                                         .StartedAt = 0,
                                         .Detail = "",
                                         .Prs = {}}));
    }

    void EveryStateIsKnown_data() {
        QTest::addColumn<QString>("name");
        QTest::addColumn<EAgentState>("state");
        QTest::newRow("working") << "working" << EAgentState::Working;
        QTest::newRow("blocked") << "blocked" << EAgentState::Blocked;
        QTest::newRow("idle") << "idle" << EAgentState::Idle;
        QTest::newRow("done") << "done" << EAgentState::Done;
        QTest::newRow("failed") << "failed" << EAgentState::Failed;
    }

    void EveryStateIsKnown() {
        QFETCH(QString, name);
        QFETCH(EAgentState, state);
        const auto session = SessionFromJson("claude", Session("s1", name));
        QVERIFY2(session, qPrintable(Why(session)));
        QCOMPARE(session->State, state);
        QCOMPARE(ToJson(*session).value("state").toString(), name);
    }

    void ASessionGoesToJsonAndBack() {
        const AgentSession session{.Agent = "claude",
                                   .Id = "s1",
                                   .Title = "t",
                                   .WorkingDirectory = "/w",
                                   .State = EAgentState::Working,
                                   .StartedAt = 5,
                                   .Detail = "",
                                   .Prs = {}};
        QCOMPARE(ToJson(session), (QJsonObject{{"agent", "claude"},
                                               {"id", "s1"},
                                               {"title", "t"},
                                               {"cwd", "/w"},
                                               {"state", "working"},
                                               {"startedAt", 5}}));
        QCOMPARE(SessionFromJson("claude", ToJson(session)).value(), session);
        AgentSession unknownStart = session;
        unknownStart.StartedAt = 0;
        QVERIFY(!ToJson(unknownStart).contains("startedAt"));
    }

    void AnActiveAtGoesToJsonAndBackAndNotWithoutOne() {
        AgentSession session{.Agent = "claude",
                             .Id = "s1",
                             .Title = "",
                             .WorkingDirectory = "",
                             .State = EAgentState::Working,
                             .StartedAt = 5,
                             .ActiveAt = 9,
                             .Detail = "",
                             .Prs = {}};
        QCOMPARE(ToJson(session).value("activeAt"), QJsonValue(9));
        QCOMPARE(SessionFromJson("claude", ToJson(session)).value(), session);
        session.ActiveAt = 0;
        QVERIFY(!ToJson(session).contains("activeAt"));
        QVERIFY(!SessionFromJson("claude", Session("s1", "idle"))->ActiveAt);
        for (const QJsonValue& bad : {QJsonValue(0), QJsonValue(-3),
                                      QJsonValue("now"), QJsonValue(1.5)}) {
            QJsonObject object = Session("s1", "idle");
            object.insert("activeAt", bad);
            QVERIFY2(!SessionFromJson("claude", object),
                     qPrintable(QJsonDocument(QJsonArray{bad}).toJson()));
        }
    }

    void AnEndedGoesToJsonAndBackAndNotWithoutOne() {
        QJsonObject object = Session("s1", "blocked");
        QVERIFY(!SessionFromJson("claude", object)->Ended);
        object.insert("ended", true);
        const auto session = SessionFromJson("claude", object);
        QVERIFY(session && session->Ended);
        QCOMPARE(ToJson(*session).value("ended"), QJsonValue(true));
        object.insert("ended", false);
        QVERIFY(!ToJson(*SessionFromJson("claude", object)).contains("ended"));
        for (const QJsonValue& bad : {QJsonValue(0), QJsonValue("true"),
                                      QJsonValue(QJsonValue::Null)}) {
            object.insert("ended", bad);
            QVERIFY2(!SessionFromJson("claude", object),
                     qPrintable(QJsonDocument(QJsonArray{bad}).toJson()));
        }
    }

    void ADetailGoesToJsonAndBackAndNotWithoutOne() {
        AgentSession session{.Agent = "claude",
                             .Id = "s1",
                             .Title = "",
                             .WorkingDirectory = "",
                             .State = EAgentState::Blocked,
                             .StartedAt = 0,
                             .Detail = "awaiting decision",
                             .Prs = {}};
        QCOMPARE(ToJson(session).value("detail"),
                 QJsonValue("awaiting decision"));
        QCOMPARE(SessionFromJson("claude", ToJson(session)).value(), session);
        session.Detail.clear();
        QVERIFY(!ToJson(session).contains("detail"));
    }

    void ThePullRequestsGoToJsonAndBackAndNotWithoutAny() {
        AgentSession session{.Agent = "claude",
                             .Id = "s1",
                             .Title = "",
                             .WorkingDirectory = "",
                             .State = EAgentState::Working,
                             .StartedAt = 0,
                             .Detail = "",
                             .Prs = {"https://github.com/o/r/pull/7",
                                     "https://github.com/o/r/pull/9"}};
        QCOMPARE(ToJson(session).value("prs"),
                 QJsonValue(QJsonArray{"https://github.com/o/r/pull/7",
                                       "https://github.com/o/r/pull/9"}));
        QCOMPARE(SessionFromJson("claude", ToJson(session)).value(), session);
        session.Prs.clear();
        QVERIFY(!ToJson(session).contains("prs"));
    }

    void BadSessionsAreRefused_data() {
        QTest::addColumn<QJsonValue>("json");
        QTest::addColumn<QString>("error");
        const auto with = [](const QString& key, const QJsonValue& value) {
            QJsonObject session = Session("s1", "idle");
            session.insert(key, value);
            return QJsonValue(session);
        };
        QTest::newRow("array") << QJsonValue(QJsonArray{}) << "not an object";
        QTest::newRow("no id")
            << QJsonValue(QJsonObject{{"state", "idle"}}) << "has no id";
        QTest::newRow("empty id") << with("id", "") << "has no id";
        QTest::newRow("id as number") << with("id", 1) << "has no id";
        QTest::newRow("no state")
            << QJsonValue(QJsonObject{{"id", "s1"}}) << "has no state";
        QTest::newRow("unknown state")
            << with("state", "waiting") << "has no state";
        QTest::newRow("state in capitals")
            << with("state", "Idle") << "has no state";
        QTest::newRow("title as number")
            << with("title", 1) << "must be strings";
        QTest::newRow("cwd as null")
            << with("cwd", QJsonValue()) << "must be strings";
        QTest::newRow("startedAt as string")
            << with("startedAt", "1790153871692") << "startedAt";
        QTest::newRow("startedAt zero") << with("startedAt", 0) << "startedAt";
        QTest::newRow("startedAt negative")
            << with("startedAt", -5) << "startedAt";
        QTest::newRow("startedAt fractional")
            << with("startedAt", 1.5) << "startedAt";
        QTest::newRow("detail as number") << with("detail", 5) << "detail";
        QTest::newRow("prs as string") << with("prs", "x") << "prs";
        QTest::newRow("a pr as number") << with("prs", QJsonArray{1}) << "prs";
    }

    void BadSessionsAreRefused() {
        QFETCH(QJsonValue, json);
        QFETCH(QString, error);
        const auto session = SessionFromJson("claude", json);
        QVERIFY(!session);
        QVERIFY2(session.error().contains(error), qPrintable(session.error()));
    }

    void AnAttachCommandIsReadFromWhatAnAdapterSends() {
        const auto spec = AttachCommandFromJson(
            QJsonObject{{"program", "claude"},
                        {"args", QJsonArray{"attach", "s1"}},
                        {"cwd", "/src/roost"},
                        {"env", QJsonObject{{"A", "1"}, {"B", ""}}}});
        QVERIFY2(spec, qPrintable(Why(spec)));
        QVERIFY(spec->has_value());
        const PtySpec& command = **spec;
        QCOMPARE(command.Program, QString("claude"));
        QCOMPARE(command.Arguments, (QStringList{"attach", "s1"}));
        QCOMPARE(command.WorkingDirectory, QString("/src/roost"));
        QCOMPARE(command.Environment, (QStringList{"A=1", "B="}));
    }

    void AnAttachCommandNeedsOnlyAProgram() {
        const auto spec =
            AttachCommandFromJson(QJsonObject{{"program", "/bin/sh"}});
        QVERIFY2(spec, qPrintable(Why(spec)));
        QVERIFY(spec->has_value());
        QCOMPARE((*spec)->Program, QString("/bin/sh"));
        QVERIFY((*spec)->Arguments.isEmpty());
        QVERIFY((*spec)->WorkingDirectory.isEmpty());
        QVERIFY((*spec)->Environment.isEmpty());
    }

    void NullMeansNoAttaching() {
        const auto spec = AttachCommandFromJson(QJsonValue());
        QVERIFY2(spec, qPrintable(Why(spec)));
        QVERIFY(!spec->has_value());
    }

    void BadAttachCommandsAreRefused_data() {
        QTest::addColumn<QJsonValue>("json");
        QTest::addColumn<QString>("error");
        const auto with = [](const QString& key, const QJsonValue& value) {
            QJsonObject command{{"program", "claude"}};
            command.insert(key, value);
            return QJsonValue(command);
        };
        QTest::newRow("string") << QJsonValue("claude") << "is null or";
        QTest::newRow("absent")
            << QJsonValue(QJsonValue::Undefined) << "is null or";
        QTest::newRow("no program")
            << QJsonValue(QJsonObject{{"args", QJsonArray{}}}) << "is null or";
        QTest::newRow("empty program") << with("program", "") << "is null or";
        QTest::newRow("program as array")
            << with("program", QJsonArray{"claude"}) << "is null or";
        QTest::newRow("args as string")
            << with("args", "attach s1") << "args must be an array";
        QTest::newRow("arg as number")
            << with("args", QJsonArray{"attach", 1}) << "args must be strings";
        QTest::newRow("cwd as number")
            << with("cwd", 1) << "cwd must be a string";
        QTest::newRow("env as array")
            << with("env", QJsonArray{"A=1"}) << "env must be an object";
        QTest::newRow("env value as number")
            << with("env", QJsonObject{{"A", 1}}) << "env must map";
        QTest::newRow("env name with =")
            << with("env", QJsonObject{{"A=B", "1"}}) << "env must map";
        QTest::newRow("env name empty")
            << with("env", QJsonObject{{"", "1"}}) << "env must map";
    }

    void BadAttachCommandsAreRefused() {
        QFETCH(QJsonValue, json);
        QFETCH(QString, error);
        const auto spec = AttachCommandFromJson(json);
        QVERIFY(!spec);
        QVERIFY2(spec.error().contains(error), qPrintable(spec.error()));
    }

    void ListsTheSessionsOfEveryAgent() {
        AddPlugin("one", {"alpha", "beta"});
        AddPlugin("two", {"gamma"});
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{
                                {"alpha", Result(QJsonArray{
                                              Session("a1", "working"),
                                              Session("a2", "blocked"),
                                          })},
                                {"beta", Result(QJsonArray{})},
                            }}});
        SetAnswers("two", {{"agent.listSessions",
                            QJsonObject{{"gamma", Result(QJsonArray{Session(
                                                      "g1", "done")})}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        QCOMPARE(*listed, QJsonValue(QJsonObject{
                              {"sessions",
                               QJsonArray{
                                   QJsonObject{{"agent", "alpha"},
                                               {"id", "a1"},
                                               {"title", ""},
                                               {"agentTitle", ""},
                                               {"cwd", ""},
                                               {"state", "working"}},
                                   QJsonObject{{"agent", "alpha"},
                                               {"id", "a2"},
                                               {"title", ""},
                                               {"agentTitle", ""},
                                               {"cwd", ""},
                                               {"state", "blocked"},
                                               {"waitingSince", NowMs_}},
                                   QJsonObject{{"agent", "gamma"},
                                               {"id", "g1"},
                                               {"title", ""},
                                               {"agentTitle", ""},
                                               {"cwd", ""},
                                               {"state", "done"}},
                               }},
                              {"unavailable", QJsonArray{}},
                          }));
    }

    void WithoutAgentsThereAreNoSessions() {
        AddPlugin("one", {});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        QCOMPARE(*listed, QJsonValue(QJsonObject{
                              {"sessions", QJsonArray{}},
                              {"unavailable", QJsonArray{}},
                          }));
    }

    void AFailingAdapterIsUnavailable() {
        AddPlugin("one", {"alpha", "beta", "delta"});
        AddPlugin("two", {"gamma"});
        SetAnswers(
            "one",
            {{"agent.listSessions",
              QJsonObject{
                  {"alpha",
                   QJsonObject{{"error",
                                QJsonObject{{"code", 1},
                                            {"message", "claude not found"}}}}},
                  {"beta", Result(QJsonObject{})},
                  {"delta", Result(QJsonArray{Session("d1", "idle"),
                                              Session("d1", "done")})},
              }}});
        SetAnswers("two",
                   {{"agent.listSessions", QJsonObject{{"gamma", "crash"}}}});
        // The other agents are listed; this one is fine.
        AddPlugin("three", {"epsilon"});
        SetAnswers("three", {{"agent.listSessions",
                              QJsonObject{{"epsilon", Result(QJsonArray{Session(
                                                          "e1", "idle")})}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        const QJsonArray sessions =
            listed->toObject().value("sessions").toArray();
        QCOMPARE(sessions.size(), 1);
        QCOMPARE(sessions[0].toObject().value("id").toString(), QString("e1"));
        const QJsonArray unavailable =
            listed->toObject().value("unavailable").toArray();
        QCOMPARE(unavailable.size(), 4);
        const auto reason = [&](qsizetype i) {
            return unavailable[i].toObject().value("reason").toString();
        };
        QCOMPARE(unavailable[0].toObject().value("agent").toString(),
                 QString("alpha"));
        QCOMPARE(reason(0), QString("claude not found"));
        QCOMPARE(unavailable[1].toObject().value("agent").toString(),
                 QString("beta"));
        QCOMPARE(reason(1),
                 QString("the adapter of beta answered agent.listSessions "
                         "badly: not an array"));
        QCOMPARE(unavailable[2].toObject().value("agent").toString(),
                 QString("delta"));
        QVERIFY2(reason(2).endsWith("session d1 is listed twice"),
                 qPrintable(reason(2)));
        QCOMPARE(unavailable[3].toObject().value("agent").toString(),
                 QString("gamma"));
        QVERIFY2(reason(3).contains("exited with code 3"),
                 qPrintable(reason(3)));
    }

    void AnAgentStaysWithTheFirstPluginToServeIt() {
        AddPlugin("one", {"claude"});
        AddPlugin("two", {"claude", "codex"});
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "mine", "idle")})}}}});
        SetAnswers(
            "two",
            {{"agent.listSessions",
              QJsonObject{
                  {"claude", Result(QJsonArray{Session("theirs", "idle")})},
                  {"codex", Result(QJsonArray{})},
              }}});
        QVERIFY(Start());
        QVERIFY(Host_->BridgeOf("claude"));
        QVERIFY(Host_->BridgeOf("codex"));
        QVERIFY(!Host_->BridgeOf("gemini"));
        QCOMPARE(Host_->BridgeOf("claude")->Capabilities(),
                 QStringList{"nativeTuiAttach"});
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        const QJsonArray sessions =
            listed->toObject().value("sessions").toArray();
        QCOMPARE(sessions.size(), 1);
        QCOMPARE(sessions[0].toObject().value("id").toString(),
                 QString("mine"));
    }

    void AnAgentDeclaredTwiceGetsOneBridge() {
        AddPlugin("one", {"claude", "claude"});
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "s1", "idle")})}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        QCOMPARE(listed->toObject().value("sessions").toArray().size(), 1);
    }

    void TheListFollowsTheLoadOrder() {
        // Plugins load by directory name; agent names sort the other way.
        AddPlugin("a", {"zeta"});
        AddPlugin("b", {"alpha"});
        AddPlugin("c", {"omega"});
        AddPlugin("d", {"beta"});
        SetAnswers(
            "a", {{"agent.listSessions",
                   QJsonObject{
                       {"zeta", Result(QJsonArray{Session("z1", "idle")})}}}});
        SetAnswers(
            "b", {{"agent.listSessions",
                   QJsonObject{
                       {"alpha", Result(QJsonArray{Session("a1", "idle")})}}}});
        SetAnswers("c", {{"agent.listSessions",
                          QJsonObject{{"omega", Result(QJsonObject{})}}}});
        SetAnswers("d", {{"agent.listSessions",
                          QJsonObject{{"beta", Result(QJsonValue())}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        const QJsonArray sessions =
            listed->toObject().value("sessions").toArray();
        QCOMPARE(sessions.size(), 2);
        QCOMPARE(sessions[0].toObject().value("id").toString(), QString("z1"));
        QCOMPARE(sessions[1].toObject().value("id").toString(), QString("a1"));
        const QJsonArray unavailable =
            listed->toObject().value("unavailable").toArray();
        QCOMPARE(unavailable.size(), 2);
        QCOMPARE(unavailable[0].toObject().value("agent").toString(),
                 QString("omega"));
        QCOMPARE(unavailable[1].toObject().value("agent").toString(),
                 QString("beta"));
    }

    void AnErrorWithoutAMessageGivesItsCode() {
        AddPlugin("one", {"claude"});
        SetAnswers("one",
                   {{"agent.listSessions",
                     QJsonObject{
                         {"claude",
                          QJsonObject{{"error", QJsonObject{{"code", 7}}}}}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY2(listed, qPrintable(Why(listed)));
        QCOMPARE(listed->toObject().value("unavailable"),
                 QJsonValue(QJsonArray{
                     QJsonObject{{"agent", "claude"}, {"reason", "error 7"}}}));
    }

    void AListTooBigForAFrameIsRefused() {
        AddPlugin("one", {"alpha", "beta"});
        // Each answer fits a line from the backend; the two together do not
        // fit a frame.
        QJsonArray sessions;
        for (int i = 0; i < 9; ++i) {
            QJsonObject session = Session(QString::number(i), "idle");
            session.insert("title", QString(1024 * 1024, u'x'));
            sessions.append(session);
        }
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"alpha", Result(sessions)},
                                        {"beta", Result(sessions)}}}});
        QVERIFY(Start());
        const rpc::Result listed = ListSessions();
        QVERIFY(!listed);
        QCOMPARE(listed.error().Code,
                 static_cast<int>(rpc::EErrorCode::InternalError));
        QCOMPARE(listed.error().Message,
                 QString("the session list does not fit a frame"));
    }

    void AdaptersAreAskedAtOnce() {
        AddPlugin("one", {"alpha"});
        AddPlugin("two", {"beta"});
        SetAnswers("one",
                   {{"agent.listSessions", QJsonObject{{"alpha", "hang"}}}});
        SetAnswers("two",
                   {{"agent.listSessions", QJsonObject{{"beta", "crash"}}}});
        QVERIFY(Start());
        QSignalSpy crashed(Host_->BackendOf("two"), &Backend::Crashed);
        const QFuture<rpc::Result> future =
            Client_->Request("sessions.list", QJsonObject{});
        // beta is asked although alpha, loaded first, has not answered.
        QTRY_VERIFY(!crashed.isEmpty());
        QVERIFY(!future.isFinished());
    }

    void TheAttachCommandComesFromTheAdapter() {
        AddPlugin("one", {"claude"});
        SetAnswers(
            "one",
            {{"agent.attachCommand",
              QJsonObject{
                  {"claude/s1",
                   Result(QJsonObject{{"program", "claude"},
                                      {"args", QJsonArray{"attach", "s1"}}})},
                  {"claude", Result(QJsonValue())},
              }}});
        QVERIFY(Start());
        AdapterBridge* bridge = Host_->BridgeOf("claude");
        QVERIFY(bridge);

        const auto attach = bridge->AttachCommand("s1");
        QVERIFY(WaitFor(attach));
        const auto spec = attach.result();
        QVERIFY2(spec, qPrintable(Why(spec)));
        QVERIFY(spec->has_value());
        QCOMPARE((*spec)->Program, QString("claude"));
        QCOMPARE((*spec)->Arguments, (QStringList{"attach", "s1"}));

        const auto other = bridge->AttachCommand("s2");
        QVERIFY(WaitFor(other));
        QVERIFY2(other.result(), qPrintable(Why(other.result())));
        QVERIFY(!other.result()->has_value());
    }

    void ABadAttachCommandFails() {
        AddPlugin("one", {"claude"});
        SetAnswers(
            "one",
            {{"agent.attachCommand",
              QJsonObject{{"claude", Result(QJsonObject{{"args", 1}})}}}});
        QVERIFY(Start());
        const auto attach = Host_->BridgeOf("claude")->AttachCommand("s1");
        QVERIFY(WaitFor(attach));
        QVERIFY(!attach.result());
        QCOMPARE(attach.result().error().Code,
                 static_cast<int>(rpc::EErrorCode::InternalError));
        QVERIFY2(attach.result().error().Message.startsWith(
                     "the adapter of claude answered agent.attachCommand "
                     "badly: "),
                 qPrintable(attach.result().error().Message));
    }

    void AStateChangeIsPublished() {
        AddPlugin("one", {"claude"});
        AddPlugin("two", {"codex"});
        QVERIFY(Start());
        QList<QJsonValue> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue& payload) {
                events.append(
                    QJsonObject{{"name", name}, {"payload", payload}});
            }));
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told the state of "
                             "agent \"codex\", which it does not serve; the "
                             "state is dropped");
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told the state of "
                             "agent \"\", which it does not serve; the state "
                             "is dropped");
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told a bad session "
                             "state: session s1 has no state of working, "
                             "blocked, idle, done or failed; the state is "
                             "dropped");
        Notify(
            "one",
            {
                Notification(
                    "session.stateChanged",
                    QJsonObject{{"agent", "claude"},
                                {"session", QJsonObject{{"id", "s1"},
                                                        {"state", "blocked"},
                                                        {"title", "t"}}}}),
                // Not its agent.
                Notification("session.stateChanged",
                             QJsonObject{{"agent", "codex"},
                                         {"session", Session("c1", "done")}}),
                Notification("session.stateChanged",
                             QJsonObject{{"session", Session("s1", "done")}}),
                Notification("session.stateChanged",
                             QJsonObject{{"agent", "claude"},
                                         {"session", Session("s1", "gone")}}),
                // Only session.stateChanged tells a state.
                Notification("session.titleChanged",
                             QJsonObject{{"agent", "claude"},
                                         {"session", Session("s1", "done")}}),
            });
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told a session "
                             "state too big for a frame; the state is dropped");
        // The line from the backend fits; the event, a little longer, does
        // not.
        const QJsonObject huge{
            {"agent", "claude"},
            {"session",
             QJsonObject{{"id", "s2"},
                         {"state", "idle"},
                         {"title", QString(MAX_FRAME_LENGTH - 140, u'x')}}}};
        QVERIFY(QJsonDocument(Notification("session.stateChanged", huge))
                    .toJson(QJsonDocument::Compact)
                    .size() < Backend::MAX_LINE_LENGTH);
        Notify("one", {Notification("session.stateChanged", huge)});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0],
                 QJsonValue(QJsonObject{
                     {"name", "session.stateChanged"},
                     {"payload", QJsonObject{{"agent", "claude"},
                                             {"id", "s1"},
                                             {"title", "t"},
                                             {"agentTitle", "t"},
                                             {"cwd", ""},
                                             {"state", "blocked"},
                                             {"waitingSince", 1000}}},
                 }));
    }

    void AWaitingSessionCarriesWhenRoostdFirstSawIt() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        // The listing of the start is answered with an error: nothing is seen.
        QVERIFY(WaitForAgentCalls("one", 1));
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        const auto state = [](const QString& value) {
            return Notification("session.stateChanged",
                                QJsonObject{{"agent", "claude"},
                                            {"session", Session("s1", value)}});
        };
        NowMs_ = 1000;
        Notify("one", {state("blocked")});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0].value("waitingSince").toInteger(), qint64{1000});

        // A listing later says the same session blocked: still the first time.
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "s1", "blocked")})}}}});
        NowMs_ = 2000;
        QCOMPARE(ListedById().value("s1").value("waitingSince").toInteger(),
                 qint64{1000});

        NowMs_ = 3000;
        Notify("one", {state("working")});
        QCOMPARE(events.size(), 2);
        QVERIFY(!events[1].contains("waitingSince"));

        NowMs_ = 4000;
        Notify("one", {state("blocked")});
        QCOMPARE(events.size(), 3);
        QCOMPARE(events[2].value("waitingSince").toInteger(), qint64{4000});
    }

    void ThePollOfTheCallsFileSurvivesItBeingEmptyAtFirst() {
        QVERIFY(Dir_->isValid());
        const QString path = Dir_->filePath("agent.calls");
        // The fixture has created the file and not written the line yet.
        QFile file(path);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Append));
        QCOMPARE(LinesIn(path), qsizetype{0});
        QVERIFY(file.write("{}\n") == 3);
        QVERIFY(file.flush());
        QCOMPARE(LinesIn(path), qsizetype{1});
    }

    void AWaitEndedByAStateThatCameBeforeTheLastListIsNotStartedAgain() {
        AddPlugin("one", {"claude"});
        AddPlugin("two", {"codex"});
        QVERIFY(Start());
        QVERIFY(WaitForAgentCalls("one", 1));
        QVERIFY(WaitForAgentCalls("two", 1));
        // The second agent answers when the test says so.
        const QString gate = Dir_->filePath("gate");
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "s1", "blocked")})}}}});
        SetAnswers(
            "two",
            {{"agent.listSessions",
              QJsonObject{{"codex", QJsonObject{{"result", QJsonArray()},
                                                {"holdUntilFile", gate}}}}}});
        NowMs_ = 1000;
        const QFuture<rpc::Result> listing =
            Client_->Request("sessions.list", QJsonObject{});
        // The first agent has answered, and roostd has taken the answer.
        QVERIFY(WaitForAgentCalls("one", 2));
        NowMs_ = 2000;
        Notify("one", {Notification(
                          "session.stateChanged",
                          QJsonObject{{"agent", "claude"},
                                      {"session", Session("s1", "working")}})});
        QFile released(gate);
        QVERIFY(released.open(QIODevice::WriteOnly));
        released.close();
        QVERIFY(WaitFor(listing));
        QVERIFY(listing.result().has_value());
        // The session works, so the old row did not start a wait: the wait
        // begins at the blocked that comes now.
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        NowMs_ = 3000;
        Notify("one", {Notification(
                          "session.stateChanged",
                          QJsonObject{{"agent", "claude"},
                                      {"session", Session("s1", "blocked")}})});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0].value("waitingSince").toInteger(), qint64{3000});
    }

    // The process of a waiting session ends and comes back between two
    // listings, as after `claude attach`: the wait goes on and stays that of an
    // ended session, in the list and in the event alike.
    void TheWaitGoesOnWhenTheSessionEndsAndComesBack() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        QVERIFY(WaitForAgentCalls("one", 1));
        const auto list = [this](bool ended) {
            QJsonObject session = Session("s1", "blocked");
            if (ended) {
                session.insert("ended", true);
            }
            SetAnswers(
                "one",
                {{"agent.listSessions",
                  QJsonObject{{"claude", Result(QJsonArray{session})}}}});
            return ListedById().value("s1");
        };
        NowMs_ = 1000;
        QCOMPARE(list(false).value("waitingSince").toInteger(), qint64{1000});
        NowMs_ = 2000;
        const QJsonObject ended = list(true);
        QCOMPARE(ended.value("ended"), QJsonValue(true));
        QCOMPARE(ended.value("waitingSince").toInteger(), qint64{1000});
        NowMs_ = 3000;
        const QJsonObject alive = list(false);
        QCOMPARE(alive.value("ended"), QJsonValue(true));
        QCOMPARE(alive.value("waitingSince").toInteger(), qint64{1000});

        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        Notify("one", {Notification(
                          "session.stateChanged",
                          QJsonObject{{"agent", "claude"},
                                      {"session", Session("s1", "blocked")}})});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0], alive);
    }

    // The wait of a session that ended is over once it works: the next one is
    // that of a live session.
    void ANewWaitAfterAnEndedOneIsThatOfALiveSession() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        QVERIFY(WaitForAgentCalls("one", 1));
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        const auto tell = [this](const QString& state, bool ended) {
            QJsonObject session = Session("s1", state);
            if (ended) {
                session.insert("ended", true);
            }
            Notify("one", {Notification("session.stateChanged",
                                        QJsonObject{{"agent", "claude"},
                                                    {"session", session}})});
        };
        NowMs_ = 1000;
        tell("blocked", true);
        NowMs_ = 2000;
        tell("blocked", false);
        QCOMPARE(events.size(), 2);
        QCOMPARE(events[1].value("ended"), QJsonValue(true));
        NowMs_ = 3000;
        tell("working", false);
        NowMs_ = 4000;
        tell("blocked", false);
        QCOMPARE(events.size(), 4);
        QVERIFY(!events[2].contains("ended"));
        QVERIFY(!events[3].contains("ended"));
        QCOMPARE(events[3].value("waitingSince").toInteger(), qint64{4000});
    }

    void TheWaitIsTheSameForANewConnection() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        QVERIFY(WaitForAgentCalls("one", 1));
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "s1", "blocked")})}}}});
        NowMs_ = 1000;
        QCOMPARE(ListedById().value("s1").value("waitingSince").toInteger(),
                 qint64{1000});
        // The window goes and another comes.
        Client_.reset();
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Dir_->filePath("roostd.sock"));
        QVERIFY(WaitFor(hello) && hello.result());
        NowMs_ = 9000;
        QCOMPARE(ListedById().value("s1").value("waitingSince").toInteger(),
                 qint64{1000});
    }

    void ASessionWaitingWhenItsAdapterStartsIsStampedAtTheStart() {
        AddPlugin("one", {"claude"});
        SetAnswers("one",
                   {{"agent.listSessions",
                     QJsonObject{{"claude", Result(QJsonArray{
                                                Session("s1", "blocked"),
                                                Session("s2", "idle")})}}}});
        NowMs_ = 1000;
        QVERIFY(Start());
        // The fixture has answered the listing of the start, and roostd has
        // taken the answer.
        QVERIFY(WaitForAgentCalls("one", 1));
        NowMs_ = 5000;
        const auto listed = ListedById();
        QCOMPARE(listed.value("s1").value("waitingSince").toInteger(),
                 qint64{1000});
        QVERIFY(!listed.value("s2").contains("waitingSince"));
    }

    void ARemovedSessionForgetsItsWait() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        QVERIFY(WaitForAgentCalls("one", 1));
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        const QJsonObject blocked =
            Notification("session.stateChanged",
                         QJsonObject{{"agent", "claude"},
                                     {"session", Session("s1", "blocked")}});
        NowMs_ = 1000;
        Notify("one", {blocked});
        Notify("one", {Notification("session.removed",
                                    QJsonObject{{"agent", "claude"},
                                                {"session", "s1"}})});
        NowMs_ = 2000;
        Notify("one", {blocked});
        QCOMPARE(events.size(), 2);
        QCOMPARE(events[0].value("waitingSince").toInteger(), qint64{1000});
        QCOMPARE(events[1].value("waitingSince").toInteger(), qint64{2000});
    }

    void ARemovalIsPublished() {
        AddPlugin("one", {"claude"});
        AddPlugin("two", {"codex"});
        QVERIFY(Start());
        QList<QJsonValue> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue& payload) {
                events.append(
                    QJsonObject{{"name", name}, {"payload", payload}});
            }));
        QTest::ignoreMessage(
            QtWarningMsg,
            "roostd: the backend of one told the removal of a session of "
            "agent \"codex\", which it does not serve; the removal is "
            "dropped");
        QTest::ignoreMessage(
            QtWarningMsg,
            "roostd: the backend of one told the removal of a session of "
            "agent \"\", which it does not serve; the removal is dropped");
        for (int i = 0; i < 3; ++i) {
            QTest::ignoreMessage(QtWarningMsg,
                                 "roostd: the backend of one told a removal "
                                 "without a session id; the removal is "
                                 "dropped");
        }
        Notify(
            "one",
            {
                Notification("session.removed", QJsonObject{{"agent", "claude"},
                                                            {"session", "s1"}}),
                // Not its agent.
                Notification("session.removed", QJsonObject{{"agent", "codex"},
                                                            {"session", "c1"}}),
                Notification("session.removed", QJsonObject{{"session", "s1"}}),
                // The session must be a non-empty string.
                Notification("session.removed",
                             QJsonObject{{"agent", "claude"}, {"session", ""}}),
                Notification("session.removed",
                             QJsonObject{{"agent", "claude"}}),
                Notification(
                    "session.removed",
                    QJsonObject{{"agent", "claude"},
                                {"session", QJsonObject{{"id", "s1"}}}}),
            });
        QTest::ignoreMessage(
            QtWarningMsg,
            "roostd: the backend of one told a removal too big for a frame; "
            "the removal is dropped");
        // The event is {agent, id} in a frame with the longest request id; the
        // backend's line is {jsonrpc, method, params: {agent, session}}, a
        // little shorter. Bisection on the server's own check finds the
        // shortest id the event does not fit with; the backend's line must
        // still fit its limit at that length.
        const auto eventOf = [](qsizetype length) {
            return QJsonObject{{"agent", "claude"},
                               {"id", QString(length, u'x')}};
        };
        qsizetype fits = 0;
        qsizetype tooBig = qsizetype{MAX_FRAME_LENGTH};
        QVERIFY(Server::EventFitsAFrame("session.removed", eventOf(fits)));
        QVERIFY(!Server::EventFitsAFrame("session.removed", eventOf(tooBig)));
        while (tooBig - fits > 1) {
            const qsizetype middle = fits + (tooBig - fits) / 2;
            if (Server::EventFitsAFrame("session.removed", eventOf(middle))) {
                fits = middle;
            } else {
                tooBig = middle;
            }
        }
        const QJsonObject huge{{"agent", "claude"},
                               {"session", QString(tooBig, u'x')}};
        QVERIFY(QJsonDocument(Notification("session.removed", huge))
                    .toJson(QJsonDocument::Compact)
                    .size() < Backend::MAX_LINE_LENGTH);
        Notify("one", {Notification("session.removed", huge)});
        QCOMPARE(events.size(), 1);
        QCOMPARE(
            events[0],
            QJsonValue(QJsonObject{
                {"name", "session.removed"},
                {"payload", QJsonObject{{"agent", "claude"}, {"id", "s1"}}},
            }));
    }

    void TheEndOfAListingIsPublishedAfterTheChangesOfIt() {
        AddPlugin("one", {"claude"});
        AddPlugin("two", {"codex"});
        QVERIFY(Start());
        QList<QJsonValue> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue& payload) {
                events.append(
                    QJsonObject{{"name", name}, {"payload", payload}});
            }));
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told the end of a "
                             "listing of agent \"codex\", which it does not "
                             "serve; the end is dropped");
        QTest::ignoreMessage(QtWarningMsg,
                             "roostd: the backend of one told the end of a "
                             "listing of agent \"\", which it does not "
                             "serve; the end is dropped");
        Notify(
            "one",
            {
                Notification("session.stateChanged",
                             QJsonObject{{"agent", "claude"},
                                         {"session", Session("s1", "done")}}),
                Notification("session.listed",
                             QJsonObject{{"agent", "claude"}}),
                // Not its agent.
                Notification("session.listed", QJsonObject{{"agent", "codex"}}),
                Notification("session.listed", QJsonObject{}),
            });
        QCOMPARE(events.size(), 2);
        QCOMPARE(events[0].toObject().value("name"),
                 QJsonValue("session.stateChanged"));
        QCOMPARE(events[1], QJsonValue(QJsonObject{
                                {"name", "session.listed"},
                                {"payload", QJsonObject{{"agent", "claude"}}},
                            }));
    }

    void ARestartIsAnnouncedAfterWhatTheOldBackendSaid() {
        AddPlugin("one", {"claude", "codex"});
        AddPlugin("two", {"gemini"});
        QVERIFY(Start());
        QList<QJsonValue> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue& payload) {
                events.append(
                    QJsonObject{{"name", name}, {"payload", payload}});
            }));
        Notify("one",
               {Notification("session.stateChanged",
                             QJsonObject{{"agent", "claude"},
                                         {"session", Session("s1", "done")}})});
        Crash("one");
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 2, TIMEOUT_MS);
        // Nothing more follows.
        QTest::qWait(100);
        QCOMPARE(events.size(), 2);
        QCOMPARE(events[0].toObject().value("name"),
                 QJsonValue("session.stateChanged"));
        QCOMPARE(events[1],
                 QJsonValue(QJsonObject{
                     {"name", "session.adapterStarted"},
                     {"payload",
                      QJsonObject{{"plugin", "one"},
                                  {"agents", QJsonArray{"claude", "codex"}}}},
                 }));
    }

    void ARestartAfterAFailedFirstLaunchIsAnnounced() {
        AddPlugin("one", {"claude"});
        // The command does not exist yet: the first launch fails to start.
        QVERIFY(QFile::remove(PluginsPath() + "/one/backend"));
        Server server;
        PluginHost host(server, Fast());
        QList<QJsonValue> events;
        QVERIFY(server.Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue& payload) {
                events.append(
                    QJsonObject{{"name", name}, {"payload", payload}});
            }));
        int failures = 0;
        QVERIFY(server.Bus().Subscribe(
            "plugin.backendCrashed", [&](const QString&, const QJsonValue&) {
                // The retry finds the backend.
                if (failures++ == 0) {
                    QVERIFY(QFile::link(FIXTURE_BACKEND_PATH,
                                        PluginsPath() + "/one/backend"));
                }
            }));
        host.Load({PluginsPath()});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 1, TIMEOUT_MS);
        // Nothing more follows.
        QTest::qWait(100);
        QCOMPARE(failures, 1);
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0],
                 QJsonValue(QJsonObject{
                     {"name", "session.adapterStarted"},
                     {"payload", QJsonObject{{"plugin", "one"},
                                             {"agents", QJsonArray{"claude"}}}},
                 }));
    }

    void AnnouncedAgentsAreTheOnesThePluginOwnsEachOnce() {
        AddPlugin("one", {"claude"});
        // claude was lost to "one"; codex is declared twice.
        AddPlugin("two", {"claude", "codex", "codex"});
        QVERIFY(Start());
        QList<QJsonValue> announced;
        QVERIFY(Server_->Bus().Subscribe(
            "session.adapterStarted",
            [&](const QString&, const QJsonValue& payload) {
                announced.append(payload);
            }));
        Crash("two");
        QTRY_COMPARE_WITH_TIMEOUT(announced.size(), 1, TIMEOUT_MS);
        QTest::qWait(100);
        QCOMPARE(announced.size(), 1);
        QCOMPARE(announced[0],
                 QJsonValue(QJsonObject{{"plugin", "two"},
                                        {"agents", QJsonArray{"codex"}}}));
    }

    void TheAnnouncedAdapterAnswersTheList() {
        AddPlugin("one", {"claude"});
        SetAnswers("one", {{"agent.listSessions",
                            QJsonObject{{"claude", Result(QJsonArray{Session(
                                                       "s1", "working")})}}}});
        QVERIFY(Start());
        QList<QFuture<AdapterBridge::Answer<std::vector<AgentSession>>>> listed;
        QVERIFY(Server_->Bus().Subscribe(
            "session.adapterStarted", [&](const QString&, const QJsonValue&) {
                listed.append(Host_->BridgeOf("claude")->ListSessions());
            }));
        Crash("one");
        QTRY_COMPARE_WITH_TIMEOUT(listed.size(), 1, TIMEOUT_MS);
        QVERIFY(WaitFor(listed[0]));
        const auto answer = listed[0].result();
        QVERIFY2(answer, qPrintable(Why(answer)));
        QCOMPARE(answer->size(), size_t{1});
        QCOMPARE(answer->front().Id, QString("s1"));
    }

    void TheFirstStartIsNotAnnounced() {
        AddPlugin("one", {"claude"});
        Server server;
        PluginHost host(server, Fast());
        QList<QString> events;
        QVERIFY(server.Bus().Subscribe(
            "session.*", [&](const QString& name, const QJsonValue&) {
                events.append(name);
            }));
        host.Load({PluginsPath()});
        // The backend runs and answers; it was started once.
        const QFuture<rpc::Result> answered = host.BackendOf("one")->Request(
            "commands.run", QJsonObject{{"command", "fixture.pid"}});
        QVERIFY(WaitFor(answered));
        QVERIFY(answered.result());
        QTest::qWait(50);
        QVERIFY2(events.isEmpty(), qPrintable(events.join(", ")));
    }

    void AHangingAdapterHoldsTheListUntilItsBackendStops() {
        AddPlugin("one", {"claude"});
        SetAnswers("one",
                   {{"agent.listSessions", QJsonObject{{"claude", "hang"}}}});
        QVERIFY(Start());
        const QFuture<rpc::Result> future =
            Client_->Request("sessions.list", QJsonObject{});
        QVERIFY(!WaitFor(future, 200));
        // A backend stopped while the server runs on, as when plugins are
        // unloaded, ends the wait. roostd stopping drops the connection
        // instead (design.md §4).
        Host_.reset();
        QVERIFY(WaitFor(future));
        const rpc::Result listed = future.result();
        QVERIFY2(listed, qPrintable(Why(listed)));
        const QJsonArray unavailable =
            listed->toObject().value("unavailable").toArray();
        QCOMPARE(unavailable.size(), 1);
        QCOMPARE(unavailable[0].toObject().value("reason").toString(),
                 QString("roostd stopped the backend of one"));
    }

    // The agent's title of "a1" is "Agent title", of "a2" "Other".
    void AddNamedAgent() {
        AddPlugin("sessions", {});
        AddPlugin("one", {"alpha"});
        SetAnswers(
            "one",
            {{"agent.listSessions",
              QJsonObject{{"alpha", Result(QJsonArray{
                                        QJsonObject{{"id", "a1"},
                                                    {"state", "working"},
                                                    {"title", "Agent title"}},
                                        QJsonObject{{"id", "a2"},
                                                    {"state", "idle"},
                                                    {"title", "Other"}},
                                    })}}}});
    }

    void TheListCarriesTheNameAndTheAgentsTitle() {
        AddNamedAgent();
        // The document is there before roostd starts.
        QVERIFY(Store(ConfigPath())
                    .Save("sessions",
                          {{"names", QJsonObject{{"alpha/a1", "Given"}}}}));
        QVERIFY(StartWithStore());
        const QMap<QString, QJsonObject> listed = ListedById();
        QCOMPARE(listed.value("a1").value("title").toString(), "Given");
        QCOMPARE(listed.value("a1").value("agentTitle").toString(),
                 "Agent title");
        // A session without a name has the agent's title as both.
        QCOMPARE(listed.value("a2").value("title").toString(), "Other");
        QCOMPARE(listed.value("a2").value("agentTitle").toString(), "Other");
    }

    void ARenameAndItsResetAreEventsOfTheSession() {
        AddNamedAgent();
        QVERIFY(StartWithStore());
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));

        SetNames({{"alpha/a1", "Given"}});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 1, TIMEOUT_MS);
        QCOMPARE(events[0].value("id").toString(), "a1");
        QCOMPARE(events[0].value("title").toString(), "Given");
        QCOMPARE(events[0].value("agentTitle").toString(), "Agent title");
        QCOMPARE(events[0].value("state").toString(), "working");
        QCOMPARE(ListedById().value("a1").value("title").toString(), "Given");

        // A change of the name.
        SetNames({{"alpha/a1", "Second"}});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 2, TIMEOUT_MS);
        QCOMPARE(events[1].value("title").toString(), "Second");

        // Clearing the name gives the agent's title back.
        SetNames({});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 3, TIMEOUT_MS);
        QCOMPARE(events[2].value("title").toString(), "Agent title");
        QCOMPARE(events[2].value("agentTitle").toString(), "Agent title");
        QCOMPARE(ListedById().value("a1").value("title").toString(),
                 "Agent title");

        // The same names of a served session again, and a name of a session
        // no agent serves, tell no one: the next event is the barrier.
        SetNames({{"alpha/a1", "Again"}});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 4, TIMEOUT_MS);
        QCOMPARE(events[3].value("title").toString(), "Again");
        SetNames({{"alpha/a1", "Again"}});
        SetNames({{"alpha/a1", "Again"}, {"nobody/x", "Ghost"}});
        SetNames({{"alpha/a1", "Again"}, {"alpha/a2", "Barrier"}});
        QTRY_COMPARE_WITH_TIMEOUT(events.size(), 5, TIMEOUT_MS);
        QCOMPARE(events[4].value("id").toString(), "a2");
    }

    void TheStateTheAdapterTellsCarriesTheName() {
        AddNamedAgent();
        QVERIFY(Store(ConfigPath())
                    .Save("sessions",
                          {{"names", QJsonObject{{"alpha/a1", "Given"}}}}));
        QVERIFY(StartWithStore());
        QList<QJsonObject> events;
        QVERIFY(Server_->Bus().Subscribe(
            "session.stateChanged",
            [&](const QString&, const QJsonValue& payload) {
                events.append(payload.toObject());
            }));
        Notify("one",
               {Notification(
                   "session.stateChanged",
                   QJsonObject{{"agent", "alpha"},
                               {"session", QJsonObject{{"id", "a1"},
                                                       {"state", "blocked"},
                                                       {"title", "New"}}}})});
        QCOMPARE(events.size(), 1);
        QCOMPARE(events[0].value("title").toString(), "Given");
        QCOMPARE(events[0].value("agentTitle").toString(), "New");
    }

    void WithoutTheHostThereIsNoList() {
        AddPlugin("one", {"claude"});
        QVERIFY(Start());
        Host_.reset();
        const rpc::Result listed = ListSessions();
        QVERIFY(!listed);
        QCOMPARE(listed.error().Code, UNAVAILABLE);
    }
};

QTEST_GUILESS_MAIN(AgentsTest)
#include "agents_test.moc"
