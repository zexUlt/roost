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
               const QJsonValue& backend = QJsonValue::Undefined,
               const QString& version = "0.1.0") {
    QJsonObject manifest{
        {"id", id},
        {"version", version},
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
    // set), and the controller of the items is made after. With `preload`
    // false the loader is made and Preload is left to the test.
    std::unique_ptr<PreloadWindow> OpenWindow(
        const QString& bundled = QString(), bool preload = true) {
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
        if (preload) {
            window->Loader->Preload(bundled);
        }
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

    // The window preloads from A and roostd's built-in directory is B, a copy
    // of the same plugin (an AppImage mounts itself anew for every process, so
    // the two directories differ though the plugin is the same): roostd calls
    // it built-in, and the preloaded one is kept as it is, from A.
    void ABuiltInPluginIsKeptWhateverDirectoryRoostdRunsItFrom() {
        QTemporaryDir copyA;
        QVERIFY(copyA.isValid());
        QVERIFY(AddPlugin(copyA.path(), "same", "from-a", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "same", "from-b", PRELOAD));
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", copyA.path().toUtf8());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> before = window->Item("from-a");
        QVERIFY(!before.isNull());
        QSignalSpy destroyed(window->Loader.get(),
                             &PluginLoader::PanelAboutToBeDestroyed);

        QVERIFY(StartDaemonAndWaitForTheList(*window));
        const QJsonObject entry = window->Api->Plugins()
                                      .Plugins()
                                      .value("plugins")
                                      .toArray()
                                      .at(0)
                                      .toObject();
        QCOMPARE(entry.value("directory").toString(),
                 Daemon_->PluginsPath() + "/same");
        QCOMPARE(entry.value("builtIn"), QJsonValue(true));

        QCOMPARE(destroyed.count(), 0);
        QVERIFY(!before.isNull());
        QCOMPARE(window->Item("from-a"), before.data());
        QVERIFY(window->Item("from-b") == nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"same/it"});
        QCOMPARE(window->Loader->PluginDirectories().value("same"),
                 copyA.path() + "/same");
        QVERIFY(window->Loader->Problems().isEmpty());
    }

    // The same plugin in roostd's built-in directory, but of another version:
    // it is not the plugin that was preloaded, and roostd's replaces it, loaded
    // from roostd's directory.
    void ABuiltInPluginOfAnotherVersionIsReloadedFromRoostds() {
        QTemporaryDir copyA;
        QVERIFY(copyA.isValid());
        QVERIFY(AddPlugin(copyA.path(), "same", "from-a", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "same", "from-b", PRELOAD,
                          QJsonValue::Undefined, "0.2.0"));
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", copyA.path().toUtf8());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> old = window->Item("from-a");
        QVERIFY(!old.isNull());

        QVERIFY(StartDaemonAndWaitForTheList(*window));

        QVERIFY(old.isNull());
        QVERIFY(window->Item("from-a") == nullptr);
        QVERIFY(window->Item("from-b") != nullptr);
        QCOMPARE(window->Loader->PluginDirectories().value("same"),
                 Daemon_->PluginsPath() + "/same");
        QCOMPARE(window->Items->Ids(), QStringList{"same/it"});
    }

    // The same id, version and contents in the user's plugin directory of
    // roostd, which is not a built-in one: the preloaded plugin is replaced.
    // The entry has no `builtIn`, which is also what an older roostd sends for
    // every plugin: the directory decides, as before.
    void AUserPluginWithTheSameIdReplacesThePreloadedOne() {
        QTemporaryDir copyA;
        QVERIFY(copyA.isValid());
        QVERIFY(AddPlugin(copyA.path(), "same", "from-a", PRELOAD));
        QVERIFY(AddPlugin(Daemon_->ConfigPath() + "/plugins", "same",
                          "from-user", PRELOAD));
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", copyA.path().toUtf8());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> old = window->Item("from-a");
        QVERIFY(!old.isNull());

        QVERIFY(StartDaemonAndWaitForTheList(*window));
        const QJsonObject entry = window->Api->Plugins()
                                      .Plugins()
                                      .value("plugins")
                                      .toArray()
                                      .at(0)
                                      .toObject();
        QVERIFY(!entry.contains("builtIn"));

        QVERIFY(old.isNull());
        QVERIFY(window->Item("from-a") == nullptr);
        QVERIFY(window->Item("from-user") != nullptr);
        QCOMPARE(window->Loader->PluginDirectories().value("same"),
                 Daemon_->ConfigPath() + "/plugins/same");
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

    // ROOST_PLUGINS_PATH names the user's plugin directory (roostd then
    // searches it as a built-in one): the window drops it from what it
    // preloads from, with a warning, and still preloads from the other entries.
    void TheUsersDirectoryNamedByThePathIsNotPreloadedFrom() {
        const QString user = Daemon_->ConfigPath() + "/plugins";
        QTemporaryDir builtIn;
        QVERIFY(builtIn.isValid());
        QVERIFY(AddPlugin(user, "mine", "mine", PRELOAD));
        QVERIFY(AddPlugin(builtIn.path(), "shipped", "shipped", PRELOAD));
        // Written the way a user may: a trailing slash.
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", (user + "/:" + builtIn.path()).toUtf8());
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("^roost: preload: .*/config/plugins is the "
                               "user's plugin directory"));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Item("mine") == nullptr);
        QVERIFY(window->Item("shipped") != nullptr);
        QCOMPARE(window->Items->Ids(), QStringList{"shipped/it"});
    }

    // A list that came before Preload is the truth: the plugin that the
    // settings disable is not loaded by a Preload that comes late, though the
    // loader has nothing loaded.
    void APreloadAfterTheListLoadsNothing() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        QVERIFY(WriteFile(
            Daemon_->ConfigPath() + "/settings.json",
            QJsonDocument(
                QJsonObject{
                    {"plugins", QJsonObject{{"disabled", QJsonArray{"pre"}}}}})
                .toJson()));
        auto window = OpenWindow(QString(), false);
        QVERIFY(window != nullptr);
        QVERIFY(StartDaemonAndWaitForTheList(*window));
        QVERIFY(window->Loader->PluginDirectories().isEmpty());

        window->Loader->Preload(QString());

        QVERIFY(window->Item("pre") == nullptr);
        QVERIFY(window->Loader->PluginDirectories().isEmpty());
    }

    // An earlier plugin with the id hides a later one, preloaded or not, as in
    // roostd: the plugin that does not preload comes first here, so the later
    // one with the same id and `preload` is not loaded.
    void TheFirstPluginWithAnIdWinsEvenWithoutPreload() {
        QTemporaryDir first;
        QTemporaryDir second;
        QVERIFY(first.isValid());
        QVERIFY(second.isValid());
        QVERIFY(AddPlugin(first.path(), "same", "first"));
        QVERIFY(AddPlugin(second.path(), "same", "second", PRELOAD));
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH",
            (first.path() + ":" + second.path()).toUtf8());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(window->Item("second") == nullptr);
        QVERIFY(window->Item("first") == nullptr);
        QVERIFY(window->Loader->PluginDirectories().isEmpty());
        QVERIFY(window->Items->Ids().isEmpty());
    }

    // roostd never answers: the attempts to connect go on and the preloaded
    // plugin stays the same instance through them. Each attempt that finds
    // nobody says NoListener, so the test waits for the attempts and not for a
    // time.
    void ThePreloadedPluginStaysWhileRoostdDoesNotAnswer() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> item = window->Item("pre");
        QVERIFY(!item.isNull());
        QSignalSpy attempts(window->Api.get(), &api::Api::NoListener);
        QSignalSpy destroyed(window->Loader.get(),
                             &PluginLoader::PanelAboutToBeDestroyed);

        QTRY_VERIFY_WITH_TIMEOUT(attempts.count() >= 5, TIMEOUT_MS);

        QVERIFY(!window->Api->Plugins().IsLoaded());
        QCOMPARE(destroyed.count(), 0);
        QVERIFY(!item.isNull());
        QCOMPARE(window->Item("pre"), item.data());
        QCOMPARE(window->Items->Ids(), QStringList{"pre/it"});
    }

    // roostd goes away after the first list and comes back: the second list is
    // the same as the first, and the preloaded plugin is still the instance
    // that was made before roostd answered.
    void ThePreloadedPluginSurvivesARestartOfRoostd() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> item = window->Item("pre");
        QVERIFY(!item.isNull());
        QVERIFY(StartDaemonAndWaitForTheList(*window));
        QCOMPARE(window->Item("pre"), item.data());
        QSignalSpy lists(&window->Api->Plugins(), &api::PluginService::Changed);
        QSignalSpy destroyed(window->Loader.get(),
                             &PluginLoader::PanelAboutToBeDestroyed);

        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Api->IsConnected(), TIMEOUT_MS);
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_COMPARE_WITH_TIMEOUT(lists.count(), 1, TIMEOUT_MS * 2);

        QCOMPARE(destroyed.count(), 0);
        QVERIFY(!item.isNull());
        QCOMPARE(window->Item("pre"), item.data());
        QCOMPARE(window->Items->Ids(), QStringList{"pre/it"});
    }

    // The AppImage case: every run of the image mounts it anew, so the second
    // roostd answers from another copy of the built-in plugin, in another
    // directory. The preloaded plugin is the same instance after the second
    // list, still loaded from the window's directory, because roostd calls the
    // plugin built-in.
    void ThePreloadedPluginSurvivesARestartOfRoostdFromAnotherMount() {
        QTemporaryDir mountA;
        QTemporaryDir mountB;
        QVERIFY(mountA.isValid());
        QVERIFY(mountB.isValid());
        QVERIFY(AddPlugin(mountA.path(), "pre", "pre", PRELOAD));
        QVERIFY(AddPlugin(mountB.path(), "pre", "pre", PRELOAD));
        PluginsPath_.reset();
        PluginsPath_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_PLUGINS_PATH", mountA.path().toUtf8());
        // The first roostd runs from the window's own mount, so that the first
        // list does not move the plugin whatever the flag says.
        Daemon_->SetSearchPath(mountA.path());
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QPointer<QQuickItem> item = window->Item("pre");
        QVERIFY(!item.isNull());
        QVERIFY(StartDaemonAndWaitForTheList(*window));
        QCOMPARE(window->Item("pre"), item.data());
        QSignalSpy lists(&window->Api->Plugins(), &api::PluginService::Changed);
        QSignalSpy destroyed(window->Loader.get(),
                             &PluginLoader::PanelAboutToBeDestroyed);

        QVERIFY(Daemon_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Api->IsConnected(), TIMEOUT_MS);
        Daemon_->SetSearchPath(mountB.path());
        QVERIFY(Daemon_->Start(ROOSTD_PATH));
        QTRY_COMPARE_WITH_TIMEOUT(lists.count(), 1, TIMEOUT_MS * 2);

        // The second list is from the other mount, and says built-in.
        const QJsonObject entry = window->Api->Plugins()
                                      .Plugins()
                                      .value("plugins")
                                      .toArray()
                                      .at(0)
                                      .toObject();
        QCOMPARE(entry.value("directory").toString(), mountB.path() + "/pre");
        QCOMPARE(entry.value("builtIn"), QJsonValue(true));
        QCOMPARE(destroyed.count(), 0);
        QVERIFY(!item.isNull());
        QCOMPARE(window->Item("pre"), item.data());
        QCOMPARE(window->Items->Ids(), QStringList{"pre/it"});
        QCOMPARE(window->Loader->PluginDirectories().value("pre"),
                 mountA.path() + "/pre");
        QVERIFY(window->Loader->Problems().isEmpty());
    }

    // roostd runs with the user's plugin directory named by ROOST_PLUGINS_PATH:
    // the plugin in it is the user's, and its list entry is not built-in.
    // (manifest_test checks the function; this one that roostd uses it.)
    void RoostdDoesNotCallAPluginOfTheUsersDirectoryBuiltIn() {
        const QString user = Daemon_->ConfigPath() + "/plugins";
        QVERIFY(AddPlugin(user, "mine", "mine"));
        Daemon_->SetSearchPath(user);
        auto window = OpenWindow();
        QVERIFY(window != nullptr);

        QVERIFY(StartDaemonAndWaitForTheList(*window));

        const QJsonArray plugins =
            window->Api->Plugins().Plugins().value("plugins").toArray();
        QCOMPARE(plugins.size(), 1);
        const QJsonObject entry = plugins.at(0).toObject();
        QCOMPARE(entry.value("id").toString(), QString("mine"));
        QVERIFY(!entry.contains("builtIn"));
    }

    // Pins a known limit, not a wish (05-plugins.md): Preload does not read
    // plugins.disabled, so a built-in plugin that the settings disable is
    // shown from the start of the window, stays while roostd does not answer,
    // and is gone when the first list comes without it. If the window learns
    // to read the list, this case changes with the docs.
    void PreloadDoesNotReadTheDisabledListYet() {
        QVERIFY(AddPlugin(Daemon_->PluginsPath(), "pre", "pre", PRELOAD));
        QVERIFY(WriteFile(
            Daemon_->ConfigPath() + "/settings.json",
            QJsonDocument(
                QJsonObject{
                    {"plugins", QJsonObject{{"disabled", QJsonArray{"pre"}}}}})
                .toJson()));
        auto window = OpenWindow();
        QVERIFY(window != nullptr);
        QSignalSpy attempts(window->Api.get(), &api::Api::NoListener);

        QVERIFY(!window->Api->Plugins().IsLoaded());
        QPointer<QQuickItem> item = window->Item("pre");
        QVERIFY(!item.isNull());
        QCOMPARE(window->Items->Ids(), QStringList{"pre/it"});
        QTRY_VERIFY_WITH_TIMEOUT(attempts.count() >= 3, TIMEOUT_MS);
        QVERIFY(!item.isNull());
        QCOMPARE(window->Item("pre"), item.data());

        QVERIFY(StartDaemonAndWaitForTheList(*window));

        QVERIFY(item.isNull());
        QVERIFY(window->Item("pre") == nullptr);
        QVERIFY(window->Items->Ids().isEmpty());
        QVERIFY(window->Loader->PluginDirectories().isEmpty());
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
