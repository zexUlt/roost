// A plugin that appears or goes on disk reaches the window without a restart
// of roostd or of the window: roostd answers plugins.reload and publishes
// plugins.changed, the window reads the list again (PluginService), and the
// status items, the palette and the plugin list follow it. The window is the
// real one (Main.qml, the shell, the Api, StatusItems), the launcher is the
// real one and starts the real roostd, detached, in the temporary tree of the
// case; a second Api, of another client, asks roostd to reload.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <memory>
#include <vector>

#include "api/api.hpp"
#include "helpers/detached_daemons.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/controls_style.hpp"
#include "roost/daemon_launcher.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"
#include "roost/status_items.hpp"

using namespace roost;
using namespace std::chrono_literals;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr int TIMEOUT_MS = 20000;

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

const QByteArray ITEM_QML = R"(
import QtQuick
Item {
    property string pluginId
    implicitWidth: 20
}
)";

}  // namespace

class PluginsLiveReloadTest : public QObject {
    Q_OBJECT

private:
    QString Socket() const { return Dir_->filePath("r/d.sock"); }
    QString Lock() const { return Socket() + ".lock"; }
    QString PluginDir(const QString& id) const {
        return Dir_->filePath("plugins/" + id);
    }

    // A plugin on disk: a manifest with a command and a status item.
    bool WritePlugin(const QString& id) {
        const QJsonObject item{{"id", "mark"}, {"qml", "item.qml"}};
        const QJsonObject contributes{
            {"commands",
             QJsonArray{QJsonObject{{"id", id + ".hello"},
                                    {"title", "Hello from " + id}}}},
            {"statusItems", QJsonArray{item}}};
        return WriteFile(PluginDir(id) + "/item.qml", ITEM_QML) &&
               WriteFile(
                   PluginDir(id) + "/plugin.json",
                   QJsonDocument(QJsonObject{{"id", id},
                                             {"name", id},
                                             {"version", "0.1.0"},
                                             {"api", "0"},
                                             {"contributes", contributes}})
                       .toJson());
    }

    DaemonLauncher::Command RoostdCommand() const {
        return {QStringLiteral(ROOSTD_PATH),
                {"--log", Dir_->filePath("r/roostd.log")},
                Dir_->filePath("r/roostd.start.log")};
    }

    // The window of Main.qml over the real launcher and roostd, connected,
    // with the list read.
    void Boot() {
        Api_ = std::make_unique<api::Api>(api::ApiOptions{
            .FirstReconnectDelay = 20ms, .MaxReconnectDelay = 40ms});
        Launcher_ = std::make_unique<DaemonLauncher>(
            *Api_, RoostdCommand(), 15s,
            [](const DaemonLauncher::Command& toStart)
                -> std::expected<void, QString> {
                return DaemonLauncher::StartDetached(toStart);
            });
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(Singleton_ != nullptr);
        Singleton_->setApi(*Api_);
        Engine_->loadFromModule("Roost.Shell", "Main");
        QVERIFY(!Engine_->rootObjects().isEmpty());
        Natives_ = std::make_unique<roost::sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ =
            std::make_unique<Shell>(*Engine_->rootObjects().first(), *Loader_,
                                    *Api_, Socket(), Launcher_.get());
        Items_ = std::make_unique<StatusItems>(*Engine_->rootObjects().first(),
                                               *Loader_);
        Api_->Connect(Socket());
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("connected"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Api_->Plugins().IsLoaded(), TIMEOUT_MS);
    }

    // Another client of the same roostd.
    void BootOther() {
        Other_ = std::make_unique<api::Api>();
        Other_->Connect(Socket());
        QTRY_VERIFY_WITH_TIMEOUT(Other_->IsConnected(), TIMEOUT_MS);
    }

    // plugins.reload by the other client, answered.
    void OtherReloads() {
        const QFuture<rpc::Result> answer = Other_->Plugins().Reload();
        QVERIFY(
            QTest::qWaitFor([&] { return answer.isFinished(); }, TIMEOUT_MS));
        QVERIFY(answer.result().has_value());
    }

    QObject* Root() { return Engine_->rootObjects().first(); }
    QQuickWindow* Window() { return qobject_cast<QQuickWindow*>(Root()); }

    bool Listed(const QString& id) {
        for (const QJsonValue& plugin :
             Api_->Plugins().Plugins().value("plugins").toArray()) {
            if (plugin.toObject().value("id").toString() == id) {
                return true;
            }
        }
        return false;
    }
    bool HasItem(const QString& plugin) {
        return Items_->Ids().contains(plugin + "/mark");
    }
    QAbstractItemModel* Model() {
        return Root()->findChild<QAbstractItemModel*>("paletteModel");
    }
    QStringList Shown() {
        QStringList ids;
        const int role = Model()->roleNames().key("commandId");
        for (int row = 0; row < Model()->rowCount(); ++row) {
            ids.append(Model()->data(Model()->index(row, 0), role).toString());
        }
        return ids;
    }

    // The palette as a person uses it: open, type, the row is the only one,
    // Enter.
    void RunFromPalette(const QString& text, const QString& command) {
        QVERIFY(QTest::qWaitForWindowExposed(Window()));
        QVERIFY(QMetaObject::invokeMethod(Root(), "openPalette"));
        auto* field = Root()->findChild<QQuickItem*>("paletteField");
        QTRY_VERIFY_WITH_TIMEOUT(field != nullptr && field->hasActiveFocus(),
                                 TIMEOUT_MS);
        field->setProperty("text", ">" + text);
        QTRY_COMPARE_WITH_TIMEOUT(Shown(), QStringList{command}, TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Return);
    }

    QObject* Dialog() {
        return Root()->findChild<QObject*>("paletteRestartDialog");
    }

    QTemporaryDir* Dir_ = nullptr;
    std::unique_ptr<QTemporaryDir> Owned_;
    std::unique_ptr<testing::DetachedDaemons> Daemons_;
    std::vector<std::unique_ptr<testing::ScopedEnv>> Env_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<api::Api> Other_;
    std::unique_ptr<DaemonLauncher> Launcher_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    std::unique_ptr<StatusItems> Items_;

private slots:
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Owned_ = std::make_unique<QTemporaryDir>();
        Dir_ = Owned_.get();
        QVERIFY(Dir_->isValid());
        for (const char* name : {"r", "home", "config"}) {
            QVERIFY(QDir(Dir_->path()).mkpath(name));
        }
        // roostd refuses a socket directory that is open to other users.
        QVERIFY(QFile::setPermissions(
            Dir_->filePath("r"),
            QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner));
        // The shell plugin: the commands of the window.
        const QJsonObject contributes{
            {"commands", QJsonArray{QJsonObject{{"id", "shell.reloadPlugins"},
                                                {"title", "Reload plugins"}},
                                    QJsonObject{{"id", "shell.restartDaemon"},
                                                {"title", "Restart roostd"}}}}};
        QVERIFY(
            WriteFile(PluginDir("shell") + "/plugin.json",
                      QJsonDocument(QJsonObject{{"id", "shell"},
                                                {"name", "Shell"},
                                                {"version", "0.1.0"},
                                                {"api", "0"},
                                                {"contributes", contributes}})
                          .toJson()));
        QVERIFY(WriteFile(Dir_->filePath("config/settings.json"), "{}"));
        Env_.clear();
        for (const auto& [name, value] :
             {std::pair{"ROOST_SOCKET", Socket()},
              std::pair{"ROOST_CONFIG", Dir_->filePath("config")},
              std::pair{"ROOST_PLUGINS_PATH", Dir_->filePath("plugins")},
              std::pair{"HOME", Dir_->filePath("home")}}) {
            Env_.push_back(
                std::make_unique<testing::ScopedEnv>(name, value.toUtf8()));
        }
        Daemons_ =
            std::make_unique<testing::DetachedDaemons>(QStringList{Lock()});
    }

    void cleanup() {
        Items_.reset();
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Other_.reset();
        Launcher_.reset();
        Api_.reset();
        Daemons_.reset();
        Env_.clear();
        Owned_.reset();
    }

    // A plugin directory made while the window runs: after the reload its
    // status item is in the bar and its command in the list, with no restart.
    void ANewPluginsStatusItemAppearsWithoutARestart() {
        Boot();
        BootOther();
        QVERIFY(!Listed("gamma"));
        QVERIFY(!HasItem("gamma"));
        const qint64 pid = testing::DetachedDaemons::PidOf(Lock());

        QVERIFY(WritePlugin("gamma"));
        OtherReloads();

        QTRY_VERIFY_WITH_TIMEOUT(Listed("gamma"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasItem("gamma"), TIMEOUT_MS);
        QCOMPARE(testing::DetachedDaemons::PidOf(Lock()), pid);
    }

    // A plugin directory removed: its status item and its commands go.
    void ARemovedPluginsStatusItemGoes() {
        QVERIFY(WritePlugin("gamma"));
        Boot();
        BootOther();
        QTRY_VERIFY_WITH_TIMEOUT(HasItem("gamma"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Shown().contains("gamma.hello"), TIMEOUT_MS);

        QVERIFY(QDir(PluginDir("gamma")).removeRecursively());
        OtherReloads();

        QTRY_VERIFY_WITH_TIMEOUT(!Listed("gamma"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!HasItem("gamma"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!Shown().contains("gamma.hello"), TIMEOUT_MS);
    }

    // The command of the palette asks roostd for a rescan: a directory added
    // before the command is in the list after it.
    void ReloadPluginsInThePaletteRescans() {
        Boot();
        QVERIFY(!Listed("gamma"));
        QVERIFY(WritePlugin("gamma"));
        // Nobody has asked roostd yet: the window does not know of it.
        QVERIFY(!Listed("gamma"));

        RunFromPalette("reload plugins", "shell.reloadPlugins");

        QTRY_VERIFY_WITH_TIMEOUT(Listed("gamma"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasItem("gamma"), TIMEOUT_MS);
    }

    // "Restart roostd" asks first: the question is open and roostd is alive
    // while it is; No leaves it so, Yes replaces it.
    void RestartRoostdAsksFirst() {
        Boot();
        const qint64 pid = testing::DetachedDaemons::PidOf(Lock());
        QVERIFY(pid > 1);

        RunFromPalette("restart roostd", "shell.restartDaemon");
        QTRY_VERIFY_WITH_TIMEOUT(
            Dialog() != nullptr && Dialog()->property("visible").toBool(),
            TIMEOUT_MS);
        QCOMPARE(Dialog()->property("title").toString(),
                 QString("Restart roostd?"));
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
        QVERIFY(Api_->IsConnected());

        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        QVERIFY(QMetaObject::invokeMethod(Dialog(), "reject"));
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);
        // Barrier: the restart is asynchronous, so a round trip on the same
        // connection after the question closed is answered by the same roostd
        // only if nothing replaced it meanwhile.
        QSignalSpy changed(&Api_->Plugins(), &api::PluginService::Changed);
        Api_->Plugins().Fetch();
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, TIMEOUT_MS);
        QCOMPARE(restarts.count(), 0);
        QVERIFY(Api_->IsConnected());
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
        QCOMPARE(testing::DetachedDaemons::PidOf(Lock()), pid);

        RunFromPalette("restart roostd", "shell.restartDaemon");
        QTRY_VERIFY_WITH_TIMEOUT(Dialog()->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(
            Dialog()->findChild<QObject*>("confirmButton"), "click"));
        QTRY_VERIFY_WITH_TIMEOUT(!testing::DetachedDaemons::IsAlive(pid),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            testing::DetachedDaemons::PidOf(Lock()) > 1 &&
                testing::DetachedDaemons::PidOf(Lock()) != pid,
            TIMEOUT_MS);
    }

    // While the list of disabled plugins is being written (the settings
    // window has it pending) the palette does not ask for the restart.
    void RestartRoostdWaitsForThePendingDisabledList() {
        Boot();
        auto* settings = Root()->findChild<QObject*>("settingsWindow");
        QVERIFY(settings != nullptr);
        QVERIFY(settings->setProperty("pendingDisabled",
                                      QVariant::fromValue(QStringList{"x"})));
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());

        RunFromPalette("restart roostd", "shell.restartDaemon");
        // Barrier: a round trip after the command ran.
        QSignalSpy changed(&Api_->Plugins(), &api::PluginService::Changed);
        Api_->Plugins().Fetch();
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 1, TIMEOUT_MS);
        QVERIFY(Dialog() == nullptr || !Dialog()->property("visible").toBool());
        QCOMPARE(restarts.count(), 0);
    }

    // A fetch that is asked for while one is in flight is not lost: two calls
    // in a row make two lists.
    void AFetchAskedInFlightIsNotLost() {
        Boot();
        QSignalSpy changed(&Api_->Plugins(), &api::PluginService::Changed);
        Api_->Plugins().Fetch();
        Api_->Plugins().Fetch();
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 2, TIMEOUT_MS);
    }

    // Two changes in a row: the window ends with the list of the second.
    void TwoChangesInARowTheSecondListWins() {
        Boot();
        BootOther();
        QVERIFY(WritePlugin("gamma"));
        OtherReloads();
        QVERIFY(QDir(PluginDir("gamma")).removeRecursively());
        QVERIFY(WritePlugin("delta"));
        OtherReloads();

        QTRY_VERIFY_WITH_TIMEOUT(Listed("delta") && !Listed("gamma"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(HasItem("delta") && !HasItem("gamma"),
                                 TIMEOUT_MS);
    }
};

QTEST_MAIN(PluginsLiveReloadTest)
#include "plugins_live_reload_test.moc"
