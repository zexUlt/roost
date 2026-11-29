// The sample samples/session-stats: a native plugin on the SDK, built outside
// the tree against the installed SDK and the Qt of this build, loaded by the
// real roostd (with the fixture backend as the agent) and the window's loader.
// The library counts the sessions by state (sessions.list,
// session.stateChanged, session.removed, a new list after
// session.adapterStarted and after the connection to roostd is back) and the
// panel shows the counts through the QML type SessionStats of its module.
//
// The test installs the `sdk` component, configures and builds the sample with
// the compiler and the generator of this build, installs the plugin and copies
// it into the plugins directory of roostd (sdk_qt_tier_test pattern). A process
// takes a QML module once, so the one case here is the one engine of this
// process. The plugin is not built with sanitizers: UBSan, which modules cannot
// load (#452), is not in it.

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTest>

#include <functional>
#include <memory>
#include <optional>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/program_run.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"
#include "roost/window_methods.hpp"

using namespace roost;
using namespace roost::api_test;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr int BUILD_TIMEOUT_MS = 180000;

const QString PLUGIN = QStringLiteral("session-stats");
const QString PANEL = QStringLiteral("session-stats.stats");
// The plugin of the fixture backend, and the agent it declares.
const QString FIXTURE = QStringLiteral("fixture");
const QString AGENT = QStringLiteral("fixture-agent");

using roost::testing::Result;
using roost::testing::Run;

bool CopyTree(const QString& from, const QString& to) {
    QDirIterator files(from, QDir::Files, QDirIterator::Subdirectories);
    const QDir source(from);
    while (files.hasNext()) {
        const QString path = files.next();
        const QString target = to + u'/' + source.relativeFilePath(path);
        if (!QDir().mkpath(QFileInfo(target).absolutePath()) ||
            !QFile::copy(path, target)) {
            return false;
        }
    }
    return true;
}

// The window of the shell's kind, with the properties Shell writes.
QByteArray WindowQml() {
    return QByteArray(R"(
import QtQuick
Window {
    property string connection: "connecting"
    property string connectionMessage: ""
    property var problems: []
    signal retryRequested
    width: 400
    height: 300
    visible: true
}
)");
}

// What the fixture backend sends roostd as the change of a session.
QJsonObject Changed(const QString& id, const QString& state) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params", QJsonObject{{"agent", AGENT},
                               {"session", QJsonObject{{"id", id},
                                                       {"title", id},
                                                       {"cwd", ""},
                                                       {"state", state}}}}}};
}

QJsonObject Removed(const QString& id) {
    return {{"jsonrpc", "2.0"},
            {"method", "session.removed"},
            {"params", QJsonObject{{"agent", AGENT}, {"session", id}}}};
}

// The row of a session in the answer of the backend to agent.listSessions.
QJsonObject Row(const QString& id, const QString& state) {
    return {{"id", id}, {"state", state}};
}

// What the backend answers to the list from now on (it reads agent.json anew
// for each request): the rows, held until the file `gate` exists if it is
// given.
QJsonObject Rows(const QJsonArray& rows, const QString& gate = {}) {
    QJsonObject answer{{"result", rows}};
    if (!gate.isEmpty()) {
        answer.insert("holdUntilFile", gate);
    }
    return answer;
}

// The agent does not answer the list: roostd names it in `unavailable`.
QJsonObject Fails() {
    return {{"error", QJsonObject{{"code", -32000}, {"message", "down"}}}};
}

// The text of each visible item of the panel with this objectName, in order.
void TextsOf(const QQuickItem* item, const QString& name, QStringList* texts) {
    for (const QQuickItem* child : item->childItems()) {
        if (!child->isVisible()) {
            continue;
        }
        if (child->objectName() == name) {
            texts->append(child->property("text").toString());
        }
        TextsOf(child, name, texts);
    }
}

}  // namespace

class SessionStatsSampleTest : public QObject {
    Q_OBJECT

private:
    // What the fixture agent answers to the list: see Rows and Fails. The
    // first list is asked when the plugin loads, so a test that wants it held
    // or failed says so here.
    bool SetList(const QJsonObject& answer) {
        const QJsonObject answers{
            {"agent.listSessions", QJsonObject{{AGENT, answer}}}};
        QSaveFile file(Daemon_->PluginsPath() + u'/' + FIXTURE + "/agent.json");
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(answers).toJson()) >= 0 &&
               file.commit();
    }

    bool Boot(const std::optional<QJsonObject>& list = std::nullopt) {
        if (!Daemon_->IsValid() ||
            !Daemon_->AddFixturePlugin(FIXTURE, FIXTURE_BACKEND_PATH) ||
            (list && !SetList(*list)) ||
            !CopyTree(Plugins_.path() + "/roost-plugins/" + PLUGIN,
                      Daemon_->PluginsPath() + "/" + PLUGIN) ||
            !Daemon_->Start(ROOSTD_PATH)) {
            return false;
        }
        Api_ = std::make_unique<api::Api>();
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        if (Singleton_ == nullptr) {
            return false;
        }
        Singleton_->setApi(*Api_);
        QQmlComponent window(Engine_.get());
        window.setData(WindowQml(), QUrl());
        Window_.reset(qobject_cast<QQuickWindow*>(window.create()));
        if (!Window_) {
            qWarning("%s", qPrintable(window.errorString()));
            return false;
        }
        // The window's own events: window.changed says the connection is lost
        // and back.
        Methods_ = std::make_unique<WindowMethods>(*Api_, *Window_);
        Natives_ = std::make_unique<sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ = std::make_unique<Shell>(*Window_, *Loader_, *Api_,
                                         Daemon_->SocketPath());
        Api_->Connect(Daemon_->SocketPath());
        return true;
    }

    // Loads the plugin and makes its panel.
    bool OpenPanel() {
        if (!QTest::qWaitFor([this] { return Natives_->IsLoaded(PLUGIN); },
                             TIMEOUT_MS) ||
            !QTest::qWaitFor(
                [this] { return Loader_->PanelTypes().contains(PANEL); },
                TIMEOUT_MS)) {
            return false;
        }
        Panel_ = Loader_->CreatePanel(PANEL);
        return Panel_ != nullptr;
    }

    // Has roostd publish this itself, as it does for session.adapterStarted
    // and for events no backend is asked for.
    bool Publish(const QString& name, const QJsonObject& payload) {
        const QFuture<rpc::Result> sent = Api_->Dispatch().Call(
            "bus.publish", QJsonObject{{"name", name}, {"payload", payload}},
            Api_.get());
        return WaitFor(sent) && sent.result();
    }

    // Has the backend send these to roostd, which publishes them.
    bool Notify(const QJsonArray& messages) {
        const QFuture<rpc::Result> sent =
            Api_->Commands().Run("fixture.notify", messages);
        return WaitFor(sent) && sent.result();
    }

    QVariantMap Counts() const { return Panel_->property("counts").toMap(); }
    int Total() const { return Panel_->property("total").toInt(); }
    bool Loaded() const { return Panel_->property("loaded").toBool(); }
    // What the panel says: the line of the total, the lines of the states, the
    // line of the agents with no answer (empty: it is not shown).
    QString TotalText() const {
        QStringList texts;
        TextsOf(Panel_, "totalText", &texts);
        return texts.value(0);
    }
    QStringList StateRows() const {
        QStringList texts;
        TextsOf(Panel_, "stateRow", &texts);
        return texts;
    }
    QString UnavailableText() const {
        QStringList texts;
        TextsOf(Panel_, "unavailableText", &texts);
        return texts.value(0);
    }

    QTemporaryDir Work_;
    // The install of `sdk`, where the sample finds RoostSdk.
    QTemporaryDir Sdk_;
    // The install of the plugin: roost-plugins/session-stats.
    QTemporaryDir Plugins_;

private slots:
    void initTestCase() {
        QVERIFY(Work_.isValid());
        QVERIFY(Sdk_.isValid());
        QVERIFY(Plugins_.isValid());
        const Result sdk = Run(CMAKE_COMMAND,
                               {"--install", BUILD_DIR, "--prefix", Sdk_.path(),
                                "--component", "sdk"},
                               BUILD_TIMEOUT_MS);
        QVERIFY2(sdk.Ok, qPrintable(sdk.Output));
        // The compilers, the generator, the make program and the build type of
        // this build, and its Qt (Qt6_DIR). The SDK is found at the prefix of
        // the install and nowhere else: no package registry, no
        // CMAKE_PREFIX_PATH from the environment.
        const QString buildDir = Work_.path() + "/sample-build";
        QStringList arguments{"-S",
                              SAMPLE_SOURCE_DIR,
                              "-B",
                              buildDir,
                              "-G",
                              CMAKE_GENERATOR_NAME,
                              "-DCMAKE_C_COMPILER=" C_COMPILER,
                              "-DCMAKE_CXX_COMPILER=" CXX_COMPILER,
                              "-DCMAKE_MAKE_PROGRAM=" MAKE_PROGRAM,
                              "-DCMAKE_PREFIX_PATH=" + Sdk_.path(),
                              "-DQt6_DIR=" QT6_DIR,
                              "-DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF",
                              "-DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF"};
        for (const auto& [name, value] :
             {std::pair<const char*, const char*>{"CMAKE_BUILD_TYPE",
                                                  BUILD_TYPE},
              {"CMAKE_OSX_ARCHITECTURES", OSX_ARCHITECTURES},
              {"CMAKE_OSX_DEPLOYMENT_TARGET", OSX_DEPLOYMENT_TARGET}}) {
            if (qstrlen(value) != 0) {
                arguments.append(QStringLiteral("-D%1=%2").arg(
                    QLatin1String(name), QLatin1String(value)));
            }
        }
        const roost::testing::ScopedEnv noPrefixPath("CMAKE_PREFIX_PATH",
                                                     std::nullopt);
        const Result configure =
            Run(CMAKE_COMMAND, arguments, BUILD_TIMEOUT_MS);
        QVERIFY2(configure.Ok, qPrintable(configure.Output));
        const Result build =
            Run(CMAKE_COMMAND, {"--build", buildDir}, BUILD_TIMEOUT_MS);
        QVERIFY2(build.Ok, qPrintable(build.Output));
        const Result install =
            Run(CMAKE_COMMAND,
                {"--install", buildDir, "--prefix", Plugins_.path(),
                 "--component", "roost-plugin"},
                BUILD_TIMEOUT_MS);
        QVERIFY2(install.Ok, qPrintable(install.Output));
    }

    void init() { Daemon_ = std::make_unique<roost::testing::RoostdProcess>(); }

    void cleanup() {
        if (Panel_ && Loader_) {
            Loader_->DestroyPanel(Panel_);
        }
        Panel_ = nullptr;
        // Before the engine, as documented; the Api outlives the engine.
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        Methods_.reset();
        Window_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Api_.reset();
        Daemon_.reset();
    }

    // One case in the one engine of this process, in the phases below, each
    // from what the one before left: the agent holds the first list, then the
    // counts follow the events, a restarted adapter and an agent that does not
    // answer are read from lists, and roostd is lost and comes back.
    void ThePanelCountsTheSessionsByState() {
        const QString gate = Work_.filePath("gate");
        QVERIFY(Boot(Rows({Row("s1", "idle")}, gate)));
        QVERIFY(OpenPanel());

        // A phase that failed leaves what the next one starts from unknown.
        for (const std::function<void()>& phase :
             {std::function<void()>(
                  [&] { AnEventAfterTheRequestWinsOverTheAnswer(gate); }),
              std::function<void()>([&] { EventsMoveTheCounts(); }),
              std::function<void()>(
                  [&] { AnAdapterStartedReadsTheListAgain(); }),
              std::function<void()>(
                  [&] { ASilentAgentIsNamedAndTheListIsAskedAgain(); }),
              std::function<void()>(
                  [&] { TheListIsReadAgainWhenTheConnectionIsBack(); })}) {
            phase();
            if (QTest::currentTestFailed()) {
                return;
            }
        }
    }

private:
    // sessions.list is asked when the plugin loads, and the agent holds the
    // answer (s1 idle). The event that comes meanwhile (s1 working) is newer
    // than the answer, though the answer comes later: the panel ends with
    // working, and says nothing of numbers while no answer is in.
    void AnEventAfterTheRequestWinsOverTheAnswer(const QString& gate) {
        QVERIFY(!Loaded());
        QCOMPARE(TotalText(), QString("Sessions: unknown"));
        QVERIFY(
            Publish("session.stateChanged",
                    {{"agent", AGENT}, {"id", "s1"}, {"state", "working"}}));
        // Heard, and no answer yet.
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"working", 1}}),
                                  TIMEOUT_MS);
        QVERIFY(!Loaded());
        QCOMPARE(TotalText(), QString("Sessions: unknown"));
        QVERIFY(StateRows().isEmpty());

        QFile release(gate);
        QVERIFY(release.open(QIODevice::WriteOnly));
        release.close();
        QTRY_VERIFY_WITH_TIMEOUT(Loaded(), TIMEOUT_MS);
        QCOMPARE(Counts(), (QVariantMap{{"working", 1}}));
        QCOMPARE(Total(), 1);
        QCOMPARE(TotalText(), QString("Sessions: 1"));
        QCOMPARE(StateRows(), (QStringList{"working: 1"}));
        QCOMPARE(UnavailableText(), QString());
    }

    // A new session adds a count, a change of state moves it, a removal lowers
    // it; a state the sample does not know is a count of its own and a session
    // removed twice (or never known) is removed once.
    void EventsMoveTheCounts() {
        QVERIFY(Notify({Changed("s2", "idle")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            Counts(), (QVariantMap{{"idle", 1}, {"working", 1}}), TIMEOUT_MS);
        QCOMPARE(Total(), 2);
        QTRY_COMPARE_WITH_TIMEOUT(TotalText(), QString("Sessions: 2"),
                                  TIMEOUT_MS);
        QCOMPARE(StateRows(), (QStringList{"idle: 1", "working: 1"}));

        QVERIFY(Notify({Changed("s2", "working")}));
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"working", 2}}),
                                  TIMEOUT_MS);
        QCOMPARE(Total(), 2);

        // roostd lets a client publish any state; roostd's adapters send only
        // the known ones. These come from one client, so in order.
        QVERIFY(
            Publish("session.stateChanged",
                    {{"agent", AGENT}, {"id", "s3"}, {"state", "mystery"}}));
        for (const QString& id : {"s2", "s2", "s1", "s1", "never-was"}) {
            QVERIFY(Publish("session.removed", {{"agent", AGENT}, {"id", id}}));
        }
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"mystery", 1}}),
                                  TIMEOUT_MS);
        QCOMPARE(Total(), 1);
        QCOMPARE(TotalText(), QString("Sessions: 1"));
        QCOMPARE(StateRows(), (QStringList{"mystery: 1"}));

        QVERIFY(Notify({Removed("s3")}));
        QTRY_COMPARE_WITH_TIMEOUT(Total(), 0, TIMEOUT_MS);
        QVERIFY(Counts().isEmpty());
        QCOMPARE(TotalText(), QString("Sessions: 0"));
        QVERIFY(StateRows().isEmpty());
    }

    // An adapter that was down changed sessions with no event: s2 is gone from
    // the agent and s4 is new there, and the list that session.adapterStarted
    // brings is the news.
    void AnAdapterStartedReadsTheListAgain() {
        QVERIFY(Notify({Changed("s2", "working")}));
        QTRY_COMPARE_WITH_TIMEOUT(Total(), 1, TIMEOUT_MS);

        QVERIFY(SetList(Rows({Row("s1", "idle"), Row("s4", "blocked")})));
        QVERIFY(Publish("session.adapterStarted",
                        {{"plugin", FIXTURE}, {"agents", QJsonArray{AGENT}}}));
        QTRY_COMPARE_WITH_TIMEOUT(
            Counts(), (QVariantMap{{"idle", 1}, {"blocked", 1}}), TIMEOUT_MS);
        QCOMPARE(TotalText(), QString("Sessions: 2"));
        QCOMPARE(StateRows(), (QStringList{"blocked: 1", "idle: 1"}));
    }

    // An agent that gives no list is named, its sessions are not counted as
    // none silently, and the list is asked again until it is whole.
    void ASilentAgentIsNamedAndTheListIsAskedAgain() {
        QVERIFY(SetList(Fails()));
        QVERIFY(Publish("session.adapterStarted",
                        {{"plugin", FIXTURE}, {"agents", QJsonArray{AGENT}}}));
        QTRY_COMPARE_WITH_TIMEOUT(UnavailableText(),
                                  QString("Not counted, no answer: ") + AGENT,
                                  TIMEOUT_MS);
        QCOMPARE(TotalText(), QString("Sessions: 0"));

        // Back: no event says so, the pause between the lists does.
        QVERIFY(SetList(Rows({Row("s1", "idle")})));
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"idle", 1}}),
                                  TIMEOUT_MS);
        QCOMPARE(UnavailableText(), QString());
        QCOMPARE(TotalText(), QString("Sessions: 1"));
    }

    // roostd goes and comes back: the panel does not keep numbers nobody
    // follows, and it reads the list that the new roostd gives.
    void TheListIsReadAgainWhenTheConnectionIsBack() {
        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!Loaded(), TIMEOUT_MS);
        QCOMPARE(TotalText(), QString("Sessions: unknown"));

        QVERIFY(SetList(Rows({Row("s7", "working")})));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"working", 1}}),
                                  TIMEOUT_MS);
        QVERIFY(Loaded());
        QCOMPARE(TotalText(), QString("Sessions: 1"));
    }

    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<QQuickWindow> Window_;
    // Over the window, before the natives: they subscribe window.changed.
    std::unique_ptr<WindowMethods> Methods_;
    // Before the loader: it goes after it.
    std::unique_ptr<sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    QPointer<QQuickItem> Panel_;
};

QTEST_MAIN(SessionStatsSampleTest)
#include "session_stats_sample_test.moc"
