// The native library of a plugin and its QML (05-plugins.md, "Загрузка и
// рукопожатие"): the window opens the library before any panel of the plugin
// and calls shutdown after the panels are gone. The plugins are the fixtures of
// tests/sdk_host (real libraries, built by roost_add_plugin) copied into the
// plugins directory of the real roostd, with a panel added; the window is the
// Shell with the real PluginLoader. What a plugin did is read from its own log
// (roost.plugin.<id>) and, for a library that must not be opened, from a file
// its static initializer writes.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QtLogging>

#include <memory>

#define ROOST_SDK_UNSTABLE_API
#include <roost/plugin.h>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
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

const QString SDK = QStringLiteral("%1.%2")
                        .arg(ROOST_SDK_VERSION_MAJOR)
                        .arg(ROOST_SDK_VERSION_MINOR);

#ifdef Q_OS_MACOS
const QString SUFFIX = QStringLiteral(".dylib");
#else
const QString SUFFIX = QStringLiteral(".so");
#endif

// The id of the panel of every plugin of this test, relative to the plugin.
const QString PANEL_NAME = QStringLiteral("hello");

// What happened, in order: the lines of the logs of the plugins ("init ok #1",
// "shutdown ok") and the marks of the window ("panel destroyed ok"). One list,
// so that the order of the two kinds is the order they came in.
QStringList EVENTS;
QtMessageHandler PREVIOUS_HANDLER = nullptr;

void Capture(QtMsgType type, const QMessageLogContext& context,
             const QString& message) {
    if (context.category != nullptr &&
        QByteArrayView(context.category).startsWith("roost.plugin.")) {
        EVENTS.append(message);
        return;
    }
    PREVIOUS_HANDLER(type, context, message);
}

QByteArray WindowFor(const QString& panel) {
    return QByteArray(R"(
import QtQuick
import Roost.Shell
Window {
    property string connection: "connecting"
    property string connectionMessage: ""
    property var problems: []
    signal retryRequested
    width: 400
    height: 300
    visible: true
    PanelSlot {
        objectName: "panelSlot"
        panelType: "@PANEL@"
        anchors.fill: parent
    }
}
)")
        .replace("@PANEL@", panel.toUtf8());
}

QByteArray PanelQml() {
    return QByteArray(R"(
import QtQuick
Item {
    property string pluginId
}
)");
}

QString LibraryOf(const QString& id) {
    return QDir(QStringLiteral(SDK_HOST_FIXTURES_DIR))
        .filePath(id + QStringLiteral("/lib/lib") + id + SUFFIX);
}

QString ProblemsOf(const QList<PluginLoader::PanelProblem>& problems) {
    QStringList lines;
    for (const auto& problem : problems) {
        lines.append(problem.Plugin + QStringLiteral(": ") + problem.Message);
    }
    return lines.join('\n');
}

}  // namespace

class NativePluginTest : public QObject {
    Q_OBJECT

private:
    // A plugin with one panel and the library of the fixture of the same id.
    // `sdk` is what the manifest says the library was built with.
    bool AddPlugin(const QString& id, const QString& sdk = SDK,
                   const QString& version = QStringLiteral("1.0.0")) {
        return Daemon_->AddQmlPlugin(
                   id,
                   QJsonArray{QJsonObject{{"id", PANEL_NAME},
                                          {"qml", "Hello.qml"},
                                          {"inputs", QJsonObject{}},
                                          {"outputs", QJsonObject{}}}},
                   {{"Hello.qml", PanelQml()}}, version,
                   QJsonObject{{"library", "lib/lib" + id}, {"sdk", sdk}}) &&
               Daemon_->AddNativeLibrary(id, LibraryOf(id));
    }

    bool Boot(const QString& panel) {
        if (!Daemon_->IsValid() || !Daemon_->Start(ROOSTD_PATH)) {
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
        window.setData(WindowFor(panel), QUrl());
        Window_.reset(qobject_cast<QQuickWindow*>(window.create()));
        if (!Window_) {
            qWarning("%s", qPrintable(window.errorString()));
            return false;
        }
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, Natives_);
        // Direct: the item is alive in the slot, as it is when the plugin's
        // QML goes.
        connect(
            Loader_.get(), &PluginLoader::PanelAboutToBeDestroyed, this,
            [](QQuickItem* item) {
                EVENTS.append("panel destroyed " +
                              item->property("pluginId").toString());
            },
            Qt::DirectConnection);
        Shell_ = std::make_unique<Shell>(*Window_, *Loader_, *Api_,
                                         Daemon_->SocketPath());
        Api_->Connect(Daemon_->SocketPath());
        return true;
    }

    QQuickItem* Slot() { return Window_->findChild<QQuickItem*>("panelSlot"); }

    QQuickItem* Panel() {
        return Slot()->property("panel").value<QQuickItem*>();
    }

    // The problems roostd lists, one string each.
    QString DaemonProblems() {
        QStringList lines;
        for (const QJsonValue problem :
             Api_->Plugins().Plugins()["problems"].toArray()) {
            lines.append(problem.toString());
        }
        return lines.join('\n');
    }

private slots:
    void initTestCase() { PREVIOUS_HANDLER = qInstallMessageHandler(Capture); }

    void cleanupTestCase() { qInstallMessageHandler(PREVIOUS_HANDLER); }

    void init() {
        EVENTS.clear();
        Daemon_ = std::make_unique<roost::testing::RoostdProcess>();
    }

    void cleanup() {
        // Before the engine, as documented; the Api outlives the engine.
        Shell_.reset();
        Loader_.reset();
        Window_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Api_.reset();
        Daemon_.reset();
        qunsetenv("ROOST_FIXTURE_LOADED_FILE");
    }

    // The library is initialized before the panel is made, and the panel is the
    // one of the plugin.
    void ThePanelOpensAfterInit() {
        QVERIFY(Daemon_->IsValid());
        QVERIFY(AddPlugin("ok"));
        QVERIFY(Boot("ok." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QVERIFY2(Loader_->Problems().isEmpty(),
                 qPrintable(ProblemsOf(Loader_->Problems())));
        QVERIFY(Natives_.IsLoaded("ok"));
        QCOMPARE(EVENTS, QStringList{"init ok #1"});
        QCOMPARE(Panel()->property("pluginId").toString(), QString("ok"));
    }

    // The library says it is built with another minor of the SDK than the
    // manifest: the window refuses the plugin, shows the reason and loads
    // none of its QML. The good plugin of the same list is the barrier: when
    // its panel type is there, the list has been applied.
    void ALibraryOfAnotherMinorIsAProblemAndItsPanelIsAbsent() {
        QVERIFY(AddPlugin("ok"));
        QVERIFY(AddPlugin("other_minor"));
        QVERIFY(Boot("ok." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);

        QCOMPARE(Loader_->PanelTypes(), QStringList{"ok." + PANEL_NAME});
        QCOMPARE(Loader_->Problems().size(), 1);
        const auto problem = Loader_->Problems().first();
        QCOMPARE(problem.Plugin, QString("other_minor"));
        QVERIFY(problem.Panel.isEmpty());
        const QString reason =
            QStringLiteral(
                "the library is built with SDK %1.%2, the manifest says %3")
                .arg(ROOST_SDK_VERSION_MAJOR)
                .arg(ROOST_SDK_VERSION_MINOR + 1)
                .arg(SDK);
        QCOMPARE(problem.Message, reason);
        QVERIFY(!Natives_.IsLoaded("other_minor"));
        QVERIFY(!Loader_->CreatePanel("other_minor." + PANEL_NAME));
        // What the user sees: the problem strip of the window.
        QTRY_VERIFY_WITH_TIMEOUT(
            Window_->property("problems")
                .toStringList()
                .contains("plugin other_minor: " + problem.Message),
            TIMEOUT_MS);
        QCOMPARE(EVENTS, QStringList{"init ok #1"});
    }

    // roostd refuses the plugin for its SDK ("1.0"), so the window never opens
    // its library: the static initializer would write the file. The good
    // plugin is the barrier "plugins.list received and applied": the loader
    // has run on that list when its panel type is there.
    void ASdkOfAnotherMajorIsRefusedByTheDaemonAndTheLibraryIsNotOpened() {
        const QTemporaryDir marker;
        QVERIFY(marker.isValid());
        const QString file = marker.filePath("loaded");
        qputenv("ROOST_FIXTURE_LOADED_FILE", file.toUtf8());
        QVERIFY(AddPlugin("ok"));
        QVERIFY(AddPlugin("static_init", "1.0"));
        QVERIFY(Boot("ok." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);

        QVERIFY2(DaemonProblems().contains("static_init"),
                 qPrintable(DaemonProblems()));
        QCOMPARE(Loader_->PanelTypes(), QStringList{"ok." + PANEL_NAME});
        QVERIFY(!QFile::exists(file));
    }

    // The same library of a plugin the daemon accepts is opened, and the file
    // is written: the check above sees what it claims to see.
    void ALibraryOfAnAcceptedPluginIsOpened() {
        const QTemporaryDir marker;
        QVERIFY(marker.isValid());
        const QString file = marker.filePath("loaded");
        qputenv("ROOST_FIXTURE_LOADED_FILE", file.toUtf8());
        QVERIFY(AddPlugin("static_init"));
        QVERIFY(Boot("static_init." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QVERIFY(QFile::exists(file));
        QVERIFY(Natives_.IsLoaded("static_init"));
    }

    // A change of the manifest unloads the plugin: its panel goes first, then
    // shutdown, and the new version starts again with init in the same image.
    void ChangingTheManifestDestroysThePanelBeforeShutdown() {
        QVERIFY(AddPlugin("ok"));
        QVERIFY(Boot("ok." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QCOMPARE(EVENTS, QStringList{"init ok #1"});

        QVERIFY(Daemon_->Stop());
        QVERIFY(AddPlugin("ok", SDK, "1.0.1"));
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_COMPARE_WITH_TIMEOUT(
            EVENTS,
            (QStringList{"init ok #1", "panel destroyed ok", "shutdown ok",
                         "init ok #2"}),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QVERIFY(Natives_.IsLoaded("ok"));
    }

    // At exit the loader is destroyed, and the plugin is shut down after its
    // panel.
    void DestroyingTheLoaderShutsThePluginDown() {
        QVERIFY(AddPlugin("ok"));
        QVERIFY(Boot("ok." + PANEL_NAME));
        QTRY_VERIFY_WITH_TIMEOUT(Panel() != nullptr, TIMEOUT_MS);
        QCOMPARE(EVENTS, QStringList{"init ok #1"});

        Shell_.reset();
        Loader_.reset();
        QCOMPARE(EVENTS, (QStringList{"init ok #1", "panel destroyed ok",
                                      "shutdown ok"}));
        QVERIFY(!Natives_.IsLoaded("ok"));
    }

private:
    std::unique_ptr<roost::testing::RoostdProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<QQuickWindow> Window_;
    // Before the loader: it goes after it.
    sdk_host::NativePlugins Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
};

QTEST_MAIN(NativePluginTest)
#include "native_plugin_test.moc"
