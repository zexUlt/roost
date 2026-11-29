// The sample samples/session-stats: a native plugin on the SDK, built outside
// the tree against the installed SDK and the Qt of this build, loaded by the
// real roostd (with the fixture backend as the agent) and the window's loader.
// The library counts the sessions by state (sessions.list,
// session.stateChanged, session.removed) and the panel shows the counts through
// the QML type SessionStats of its module.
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
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/program_run.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"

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

}  // namespace

class SessionStatsSampleTest : public QObject {
    Q_OBJECT

private:
    bool Boot() {
        if (!Daemon_->IsValid() ||
            !Daemon_->AddFixturePlugin(FIXTURE, FIXTURE_BACKEND_PATH) ||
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
        Natives_ = std::make_unique<sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ = std::make_unique<Shell>(*Window_, *Loader_, *Api_,
                                         Daemon_->SocketPath());
        Api_->Connect(Daemon_->SocketPath());
        return true;
    }

    // Has the backend send these to roostd, which publishes them.
    bool Notify(const QJsonArray& messages) {
        const QFuture<rpc::Result> sent =
            Api_->Commands().Run("fixture.notify", messages);
        return WaitFor(sent) && sent.result();
    }

    QVariantMap Counts() const { return Panel_->property("counts").toMap(); }
    int Total() const { return Panel_->property("total").toInt(); }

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
        Window_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Api_.reset();
        Daemon_.reset();
    }

    // The agent lists one idle session: the panel shows it. A change of state
    // moves the count, a new session adds one, a removed session lowers it.
    void ThePanelCountsTheSessionsByState() {
        QVERIFY(Boot());
        QTRY_VERIFY_WITH_TIMEOUT(Natives_->IsLoaded(PLUGIN), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Loader_->PanelTypes().contains(PANEL),
                                 TIMEOUT_MS);
        Panel_ = Loader_->CreatePanel(PANEL);
        QVERIFY(Panel_ != nullptr);

        // sessions.list: the session s1 of the fixture agent.
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"idle", 1}}),
                                  TIMEOUT_MS);
        QCOMPARE(Total(), 1);

        // session.stateChanged moves a session from one count to another.
        QVERIFY(Notify({Changed("s1", "working")}));
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"working", 1}}),
                                  TIMEOUT_MS);
        QCOMPARE(Total(), 1);

        // A session no listing had: one more.
        QVERIFY(Notify({Changed("s2", "idle")}));
        QTRY_COMPARE_WITH_TIMEOUT(
            Counts(), (QVariantMap{{"idle", 1}, {"working", 1}}), TIMEOUT_MS);
        QCOMPARE(Total(), 2);

        // session.removed lowers the count of the state the session was in.
        QVERIFY(Notify({Removed("s1")}));
        QTRY_COMPARE_WITH_TIMEOUT(Counts(), (QVariantMap{{"idle", 1}}),
                                  TIMEOUT_MS);
        QCOMPARE(Total(), 1);
        QVERIFY(Notify({Removed("s2")}));
        QTRY_COMPARE_WITH_TIMEOUT(Total(), 0, TIMEOUT_MS);
        QVERIFY(Counts().isEmpty());
    }

private:
    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<QQuickWindow> Window_;
    // Before the loader: it goes after it.
    std::unique_ptr<sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    QPointer<QQuickItem> Panel_;
};

QTEST_MAIN(SessionStatsSampleTest)
#include "session_stats_sample_test.moc"
