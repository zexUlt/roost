// The built-in plugins with `"window": {"preload": true}` (05-plugins.md): the
// window loads them before roostd answers plugins.list, so a plugin such as the
// log panel works while roostd is down. The real window (Main.qml), the real
// loader and roost::StatusItems over an Api that cannot reach its roostd (the
// socket is in a temporary directory and nobody listens), and then the real
// roostd started on that socket. The fixture plugins are in temporary
// directories that ROOST_PLUGINS_PATH names, as it names the built-in ones; the
// roostd of the case searches the same directory, or another for the case that
// needs it. ROOST_CONFIG is roostd's own temporary tree, so the real settings
// of the user are never read.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <memory>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/window_teardown.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/controls_style.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace roost::api_test;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

// An item named by `tag`, so that a test tells the instance of one directory
// from another's.
QByteArray ItemQml(const QString& tag) {
    return QStringLiteral(R"(
import QtQuick
import QtQuick.Controls
Item {
    property string pluginId
    objectName: "item-%1"
    implicitWidth: label.implicitWidth
    Label {
        id: label
        anchors.verticalCenter: parent.verticalCenter
        text: "%1"
    }
}
)")
        .arg(tag)
        .toUtf8();
}

QQuickItem* FindByName(QQuickItem* root, const QString& name) {
    if (root->objectName() == name) {
        return root;
    }
    for (QQuickItem* child : root->childItems()) {
        if (QQuickItem* found = FindByName(child, name)) {
            return found;
        }
    }
    return nullptr;
}

// A plugin directory <root>/<id> with one status item whose item is named
// "item-<tag>", and `window` and `backend` in the manifest when they are not
// undefined.
bool AddPlugin(const QString& root, const QString& id, const QString& tag,
               const QJsonValue& window = QJsonValue::Undefined,
               const QJsonValue& backend = QJsonValue::Undefined) {
    QJsonObject manifest{
        {"id", id},
        {"version", "0.1.0"},
        {"api", "0"},
        {"contributes",
         QJsonObject{
             {"statusItems",
              QJsonArray{QJsonObject{{"id", "it"}, {"qml", "qml/it.qml"}}}}}}};
    if (!window.isUndefined()) {
        manifest.insert("window", window);
    }
    if (!backend.isUndefined()) {
        manifest.insert("backend", backend);
    }
    const QString directory = root + u'/' + id;
    return WriteFile(directory + "/qml/it.qml", ItemQml(tag)) &&
           WriteFile(directory + "/plugin.json",
                     QJsonDocument(manifest).toJson());
}

const QJsonObject PRELOAD{{"preload", true}};

}  // namespace

// One window of roost over an Api that retries a roostd that is not there: its
// own engine, loader and the controller of the status items.
struct PreloadWindow {
    std::unique_ptr<api::Api> Api;
    std::unique_ptr<QQmlApplicationEngine> Engine =
        std::make_unique<QQmlApplicationEngine>();
    RoostSingleton* Singleton = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives;
    std::unique_ptr<PluginLoader> Loader;
    std::unique_ptr<StatusItems> Items;

    ~PreloadWindow() {
        // As main() does: the controller and the loader before the engine.
        Items.reset();
        Loader.reset();
        Natives.reset();
        testing::QuiesceWindows(Engine->rootObjects());
        Engine.reset();
        Api.reset();
    }

    QObject* Root() const { return Engine->rootObjects().first(); }
    QQuickWindow* Window() const { return qobject_cast<QQuickWindow*>(Root()); }
    QQuickItem* Item(const QString& tag) const {
        return FindByName(Window()->contentItem(), "item-" + tag);
    }
};

class PluginPreloadTest : public QObject {
    Q_OBJECT

private:
    // The window made as main() makes it: the loader is made with no list
    // from roostd, preloads from `bundled` (ROOST_PLUGINS_PATH decides if it is
    // set), and the controller of the items is made after.
    std::unique_ptr<PreloadWindow> OpenWindow(
        const QString& bundled = QString()) {
        auto window = std::make_unique<PreloadWindow>();
        using namespace std::chrono_literals;
        window->Api = std::make_unique<api::Api>(
            api::ApiOptions{.FirstReconnectDelay = 50ms,
                            .MaxReconnectDelay = 200ms,
                            .FirstRelistDelay = 50ms,
                            .MaxRelistDelay = 200ms});
        window->Singleton = window->Engine->singletonInstance<RoostSingleton*>(
            "Roost.Api", "Roost");
        if (window->Singleton == nullptr) {
            return nullptr;
        }
        window->Singleton->setApi(*window->Api);
        window->Api->Connect(Daemon_->SocketPath());
        window->Engine->loadFromModule("Roost.Shell", "Main");
        if (window->Engine->rootObjects().isEmpty() ||
            window->Window() == nullptr ||
            !QTest::qWaitForWindowExposed(window->Window())) {
            return nullptr;
        }
        window->Natives =
            std::make_unique<roost::sdk_host::NativePlugins>(*window->Api);
        window->Loader = std::make_unique<PluginLoader>(
            *window->Engine, window->Api->Plugins(), *window->Singleton,
            *window->Natives);
        window->Loader->Preload(bundled);
        window->Items =
            std::make_unique<StatusItems>(*window->Root(), *window->Loader);
        return window;
    }

    // Starts roostd on the socket the window retries and waits for the list
    // that the loader has then applied.
    bool StartDaemonAndWaitForTheList(PreloadWindow& window) {
        return Daemon_->Start(ROOSTD_PATH) &&
               QTest::qWaitFor([&] { return window.Api->Plugins().IsLoaded(); },
                               TIMEOUT_MS * 2);
    }

    std::unique_ptr<testing::RoostdProcess> Daemon_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    std::unique_ptr<testing::ScopedEnv> PluginsPath_;

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Daemon_ = std::make_unique<testing::RoostdProcess>();
        QVERIFY(Daemon_->IsValid());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Daemon_->ConfigPath().toUtf8());
        // The window preloads from where the roostd of the case looks.
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", Daemon_->PluginsPath().toUtf8());
    }

    void cleanup() {
        Daemon_.reset();
        Config_.reset();
        PluginsPath_.reset();
    }

    // roostd is not there: the status item of the plugin that asks for it is
    // shown, with its plugin id, and the one that does not ask is not. Nobody
    // answered, so nothing else is loaded.
    void APreloadedPluginShowsItsItemWithoutRoostd() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "plain", "plain"));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "off", "off",
                          QJsonObject{{"preload", false}}));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(!window->Api->Plugins().IsLoaded());
        QQuickItem* item = window->Item("pre");
        QVERIFY(item != nullptr);
        QCOMPARE(item->property("pluginId").toString(), QString("pre"));
        QVERIFY(item->isVisible());
        QCOMPARE(window->Items->Ids(), QStringList{"pre/it"});
        QVERIFY(window->Item("plain") == nullptr);
        QVERIFY(window->Item("off") == nullptr);
        QCOMPARE(
            window->Loader->PluginDirectories(),
            (QMap<QString, QString>{{"pre", Daemon_->PluginsPath() + "/pre"}}));
        QVERIFY(window->Loader->Problems().isEmpty());
    }

    // roostd starts and lists the same directory: the plugin that was
    // preloaded is the same instance, not loaded again, and the plugin that
    // does not preload comes with the list.
    void TheListKeepsThePreloadedPluginAsItIs() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "plain", "plain"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> before = window->Item("pre");
        QVERIFY(!before.isNull());
        QVERIFY(window->Item("plain") == nullptr);
        QSignalSpy plugins(window->Loader.get(), &PluginLoader::PluginsChanged);
        QSignalSpy destroyed(window->Loader.get(),
                             &PluginLoader::PanelAboutToBeDestroyed);

        QVERIFY(StartDaemonAndWaitForTheList(*window));
        QCOMPARE(
            window->Api->Plugins().Plugins().value("plugins").toArray().size(),
            2);

        // The list brought `plain` and left `pre` alone: one change of the
        // set, and nothing of `pre` was destroyed.
        QCOMPARE(plugins.count(), 1);
        QCOMPARE(destroyed.count(), 0);
        QVERIFY(!before.isNull());
        QCOMPARE(window->Item("pre"), before.data());
        QVERIFY(window->Item("plain") != nullptr);
        QCOMPARE(window->Items->Ids(), (QStringList{"plain/it", "pre/it"}));
        QVERIFY(window->Loader->Problems().isEmpty());
    }

    // The list does not have the plugin (the settings disable it): it is
    // unloaded with its item.
    void ADisabledPluginIsUnloadedWhenTheListComes() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "other", "other", PRELOAD));
        QVERIFY(WriteFile(
            Daemon_->ConfigPath() + "/settings.json",
            QJsonDocument(
                QJsonObject{
                    {"plugins", QJsonObject{{"disabled", QJsonArray{"pre"}}}}})
                .toJson()));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> disabled = window->Item("pre");
        QPointer<QQuickItem> other = window->Item("other");
        QVERIFY(!disabled.isNull());
        QVERIFY(!other.isNull());

        QVERIFY(StartDaemonAndWaitForTheList(*window));

        QVERIFY(disabled.isNull());
        QVERIFY(window->Item("pre") == nullptr);
        QCOMPARE(window->Item("other"), other.data());
        QCOMPARE(window->Items->Ids(), QStringList{"other/it"});
        QCOMPARE(window->Loader->PluginDirectories().keys(),
                 QStringList{"other"});
    }

    // The same id from another directory: the one of roostd's list replaces
    // the preloaded one.
    void APluginFromAnotherDirectoryIsReplacedByRoostds() {
        QTemporaryDir builtIn;
        QVERIFY(builtIn.isValid());
        QVERIFY(AddPlugin(builtIn.path(), "same", "preloaded", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "same", "from-roostd"));
        // The window's built-in directory is this one; roostd's is its own.
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", builtIn.path().toUtf8());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> old = window->Item("preloaded");
        QVERIFY(!old.isNull());
        QCOMPARE(window->Loader->PluginDirectories().value("same"),
                 builtIn.path() + "/same");

        QVERIFY(StartDaemonAndWaitForTheList(*window));

        QVERIFY(old.isNull());
        QVERIFY(window->Item("preloaded") == nullptr);
        QVERIFY(window->Item("from-roostd") != nullptr);
        QCOMPARE(window->Loader->PluginDirectories().value("same"),
                 Daemon_->PluginsPath() + "/same");
        QCOMPARE(window->Items->Ids(), QStringList{"same/it"});
    }

    // A plugin with a backend cannot ask for preload: the manifest is refused,
    // the window does not preload it (a warning), and roostd reports the same
    // in the problems of its list.
    void PreloadWithABackendIsAProblemAndNotPreloaded() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "backed", "backed", PRELOAD,
                          QJsonObject{{"command", QJsonArray{"run"}}}));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "fine", "fine", PRELOAD));
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(
                "^roost: preload: .*backed/plugin.json: \"window.preload\" is "
                "not allowed in a plugin with a backend"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(window->Item("backed") == nullptr);
        QVERIFY(window->Item("fine") != nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"fine/it"});

        QVERIFY(StartDaemonAndWaitForTheList(*window));
        bool reported = false;
        for (const QJsonValue& problem :
             window->Api->Plugins().Plugins().value("problems").toArray()) {
            const QString text = problem.toString();
            if (text.contains("backed/plugin.json") &&
                text.contains("\"window.preload\" is not allowed")) {
                reported = true;
            }
        }
        QVERIFY(reported);
        QVERIFY(window->Item("backed") == nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"fine/it"});
    }

    // The directory of the user's plugins is not preloaded from, whatever the
    // manifest says; the bundled directory is, when the variable is not set.
    void TheUsersPluginDirectoryIsNeverPreloaded() {
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", std::nullopt);
        QVERIFY(AddPlugin(Daemon_->ConfigPath() + "/plugins", "mine", "mine",
                          PRELOAD));
        QTemporaryDir bundled;
        QVERIFY(bundled.isValid());
        QVERIFY(AddPlugin(bundled.path(), "shipped", "shipped", PRELOAD));
        auto window = OpenWindow(bundled.path());
        QVERIFY(window != nullptr);

        QVERIFY(window->Item("mine") == nullptr);
        QVERIFY(window->Item("shipped") != nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"shipped/it"});
    }

    // Nothing to preload, and a window with no list from roostd: no plugin.
    void NothingIsPreloadedWithoutTheKeyOrTheDirectory() {
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", std::nullopt);
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QVERIFY(window->Loader->PluginDirectories().isEmpty());
        QVERIFY(window->Items->Ids().isEmpty());
    }
};

QTEST_MAIN(PluginPreloadTest)
#include "plugin_preload_test.moc"
