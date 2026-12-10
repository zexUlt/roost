// The callout of the Plugins page of the settings window (SettingsWindow.qml)
// for a plugin switch that waits for a restart of roostd, and its Restart
// roostd button. The window is the real one (Main.qml, the shell, the Api), the
// launcher is the real one and starts the real roostd, detached, in the
// temporary tree of the case (ROOST_SOCKET, ROOST_CONFIG, ROOST_PLUGINS_PATH
// and HOME are temporary); the roostd that the button stops is that one, found
// by the lock (DetachedDaemons), never another.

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
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QVariantMap>

#include <signal.h>

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

#include "api/api.hpp"
#include "helpers/detached_daemons.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "helpers/tab_focus_text_controls.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/controls_style.hpp"
#include "roost/daemon_launcher.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"

using namespace roost;
using namespace std::chrono_literals;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr int TIMEOUT_MS = 20000;

const QString TURNS_OFF =
    QStringLiteral("Alpha turns off when roostd restarts.");
const QString RESTARTING = QStringLiteral("Restarting roostd…");

bool WriteFile(const QString& path, const QByteArray& content) {
    QFile file(path);
    return QDir().mkpath(QFileInfo(path).absolutePath()) &&
           file.open(QIODevice::WriteOnly | QIODevice::Truncate) &&
           file.write(content) == content.size();
}

// The first item under `parent` with the name, null when there is none.
QQuickItem* FindItem(QQuickItem* parent, const QString& name) {
    if (parent == nullptr) {
        return nullptr;
    }
    for (QQuickItem* child : parent->childItems()) {
        if (child->objectName() == name) {
            return child;
        }
        if (QQuickItem* found = FindItem(child, name)) {
            return found;
        }
    }
    return nullptr;
}

// Whether an item under `parent` has a `text` that contains `part`.
bool AnyTextContains(QQuickItem* parent, const QString& part) {
    for (QQuickItem* child : parent->childItems()) {
        if (child->property("text").toString().contains(part) ||
            AnyTextContains(child, part)) {
            return true;
        }
    }
    return false;
}

}  // namespace

// Where the keyboard is the moment the question has closed, before the page
// moves anything (the restart rebuilds it a moment later): connected after the
// handler of the dialog, so it runs after it.
class KeyboardAtClose : public QObject {
    Q_OBJECT
public:
    explicit KeyboardAtClose(QQuickWindow* window) : Window_(window) {}
    QPointer<QQuickItem> Item;
    bool Usable = false;

public slots:
    void OnClosed() {
        Item = Window_->activeFocusItem();
        Usable = Item != nullptr && Item->isVisible() && Item->isEnabled();
    }

private:
    QQuickWindow* Window_;
};

class PluginsRestartTest : public QObject {
    Q_OBJECT

private:
    // Short: the path of a socket is limited (104 bytes on macOS).
    QString Socket() const { return Dir_->filePath("r/d.sock"); }
    QString Lock() const { return Socket() + ".lock"; }

    DaemonLauncher::Command RoostdCommand() const {
        return {QStringLiteral(ROOSTD_PATH),
                {"--log", Dir_->filePath("r/roostd.log")},
                Dir_->filePath("r/roostd.start.log")};
    }

    // The window of Main.qml over the real launcher (none without one), the
    // real Api and the shell; the launcher starts roostd, as the window does
    // when nobody listens. `StartFunction` counts the starts and can hold one
    // or refuse it.
    void Boot(bool withLauncher = true) {
        Api_ = std::make_unique<api::Api>(api::ApiOptions{
            .FirstReconnectDelay = 20ms, .MaxReconnectDelay = 40ms});
        if (withLauncher) {
            Launcher_ = std::make_unique<DaemonLauncher>(
                *Api_, RoostdCommand(), 15s,
                [this](const DaemonLauncher::Command& toStart)
                    -> std::expected<void, QString> {
                    ++Starts_;
                    if (RefuseStart_) {
                        return std::unexpected(
                            QStringLiteral("refused by the test"));
                    }
                    if (HoldStart_) {
                        Held_ = toStart;
                        return {};
                    }
                    return DaemonLauncher::StartDetached(toStart);
                });
        }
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
        Api_->Connect(Socket());
    }

    QObject* Root() { return Engine_->rootObjects().first(); }
    QString Connection() { return Root()->property("connection").toString(); }

    QQuickWindow* SettingsWindow() {
        return qobject_cast<QQuickWindow*>(
            Root()->findChild<QObject*>("settingsWindow"));
    }
    QQuickItem* Find(const QString& name) {
        return FindItem(SettingsWindow()->contentItem(), name);
    }

    // The Plugins page, open, with the rows of the plugins.
    void OpenPluginsPage() {
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        const QVariant target = QVariantMap{{"category", "plugins"}};
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSettings",
                                          Q_ARG(QVariant, target)));
        QVERIFY(QTest::qWaitForWindowExposed(SettingsWindow()));
        QTRY_VERIFY_WITH_TIMEOUT(Find("pluginSwitch") != nullptr, TIMEOUT_MS);
    }

    bool CalloutShown() {
        QQuickItem* callout = Find("pluginsRestartCallout");
        return callout != nullptr && callout->isVisible();
    }
    QString CalloutText() {
        return CalloutShown()
                   ? Find("pluginsRestartText")->property("text").toString()
                   : QString();
    }
    // A line of the callout, empty while it is not shown.
    QString CalloutLine(const char* name) {
        QQuickItem* line = Find(name);
        return CalloutShown() && line->isVisible()
                   ? line->property("text").toString()
                   : QString();
    }
    QQuickItem* RestartButton() { return Find("pluginsRestartButton"); }

    // What a user does with the switch of a plugin: the function that the
    // switch calls.
    void SetPluginOn(const QString& id, bool on) {
        QVERIFY(QMetaObject::invokeMethod(
            Root()->findChild<QObject*>("settingsWindow"), "setPluginOn",
            Q_ARG(QVariant, id), Q_ARG(QVariant, on)));
    }

    // The button is there and not disabled: the change is written, and roostd
    // is not being restarted.
    void WaitRestartable() {
        QTRY_VERIFY_WITH_TIMEOUT(RestartButton() != nullptr &&
                                     RestartButton()->isVisible() &&
                                     RestartButton()->isEnabled(),
                                 TIMEOUT_MS);
    }

    void ClickRestart() {
        QQuickItem* button = RestartButton();
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->width() > 0 && button->height() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(
            SettingsWindow(), Qt::LeftButton, Qt::NoModifier,
            button
                ->mapToScene(QPointF(button->width() / 2, button->height() / 2))
                .toPoint());
    }

    // The question of this window (the main window has one of the same name).
    QObject* Dialog() {
        for (QObject* found : Root()->findChildren<QObject*>("restartDialog")) {
            const auto* anchor = found->property("parent").value<QQuickItem*>();
            if (anchor != nullptr && anchor->window() == SettingsWindow()) {
                return found;
            }
        }
        return nullptr;
    }
    bool DialogOpen() {
        return Dialog() != nullptr && Dialog()->property("visible").toBool();
    }
    QQuickItem* InDialog(const char* name) {
        return Dialog() == nullptr ? nullptr
                                   : Dialog()->findChild<QQuickItem*>(name);
    }
    // The question is open and its buttons are laid out.
    void WaitDialog() {
        QTRY_VERIFY_WITH_TIMEOUT(DialogOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("confirmButton") != nullptr &&
                                     InDialog("cancelButton") != nullptr &&
                                     InDialog("confirmButton")->isVisible() &&
                                     InDialog("confirmButton")->width() > 0,
                                 TIMEOUT_MS);
    }
    // The button and the answer yes, with the mouse.
    void Restart() {
        ClickRestart();
        WaitDialog();
        QQuickItem* yes = InDialog("confirmButton");
        QTest::mouseClick(
            SettingsWindow(), Qt::LeftButton, Qt::NoModifier,
            yes->mapToScene(QPointF(yes->width() / 2, yes->height() / 2))
                .toPoint());
    }
    // Tab (or Shift+Tab) until the keyboard is on `target`; bounded.
    void TabTo(QQuickItem* target,
               Qt::KeyboardModifiers modifiers = Qt::NoModifier) {
        QVERIFY(target != nullptr);
        const Qt::Key key = modifiers.testFlag(Qt::ShiftModifier)
                                ? Qt::Key_Backtab
                                : Qt::Key_Tab;
        for (int step = 0; step < 300 && !target->hasActiveFocus(); ++step) {
            QTest::keyClick(SettingsWindow(), key, modifiers);
        }
        QTRY_VERIFY_WITH_TIMEOUT(target->hasActiveFocus(), TIMEOUT_MS);
    }
    // The callout is up and the keyboard opens the question from the button.
    void OpenTheQuestionByKeyboard() {
        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();
        TabTo(RestartButton());
        QTest::keyClick(SettingsWindow(), Qt::Key_Space);
        WaitDialog();
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("cancelButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        // With the ring of the focus (`visualFocus`), as Tab would give it.
        QVERIFY(InDialog("cancelButton")->property("visualFocus").toBool());
    }
    // The key on Cancel closes the question and restarts nothing; the barrier
    // is the `closed` of the dialog, and the keyboard is back on the button.
    void DeclineWith(Qt::Key key) {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        QSignalSpy restarts(SettingsWindow(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        OpenTheQuestionByKeyboard();
        QCOMPARE(Dialog()->property("title").toString(),
                 QString("Restart roostd?"));
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());

        QTest::keyClick(SettingsWindow(), key);
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);

        QCOMPARE(restarts.count(), 0);
        // Escape closes the question only, not the settings window.
        QVERIFY(SettingsWindow()->isVisible());
        QCOMPARE(Starts_, 1);
        QVERIFY(testing::DetachedDaemons::IsAlive(oldPid));
        QVERIFY(Api_->IsConnected());
        QTRY_VERIFY_WITH_TIMEOUT(RestartButton()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(CalloutShown());
    }

    // The ids that roostd skipped at its start, as `plugins.list` says them.
    QStringList SkippedByRoostd() {
        const QFuture<rpc::Result> list = Api_->Plugins().List();
        if (!QTest::qWaitFor([&] { return list.isFinished(); }, TIMEOUT_MS) ||
            !list.result()) {
            QTest::qFail("plugins.list was not answered", __FILE__, __LINE__);
            return {};
        }
        QStringList ids;
        for (const QJsonValue& id :
             list.result()->toObject().value("disabled").toArray()) {
            ids.append(id.toString());
        }
        return ids;
    }

    bool SwitchIsOn(const QString& id) {
        for (QQuickItem* row : Rows()) {
            if (row->property("modelData").toString() == id) {
                return FindItem(row, "pluginSwitch")
                    ->property("checked")
                    .toBool();
            }
        }
        return false;
    }
    QList<QQuickItem*> Rows() {
        QList<QQuickItem*> rows;
        const std::function<void(QQuickItem*)> walk = [&](QQuickItem* item) {
            for (QQuickItem* child : item->childItems()) {
                if (child->objectName() == "pluginRow") {
                    rows.append(child);
                }
                walk(child);
            }
        };
        walk(SettingsWindow()->contentItem());
        return rows;
    }

    qint64 RoostdPid() { return testing::DetachedDaemons::PidOf(Lock()); }

    // The end of a restart as the page knows it: the document is read again
    // and the new `plugins.list` says that `id` is skipped, with the rows made.
    // The callout is only gone for good after this: before it the page has no
    // rows, and a callout that is not there says nothing.
    void WaitPluginsRead(const QString& id) {
        QTRY_VERIFY_WITH_TIMEOUT(
            SettingsWindow()->property("documentKnown").toBool() &&
                SettingsWindow()
                    ->property("pluginsSkipped")
                    .toStringList()
                    .contains(id) &&
                Find("pluginSwitch") != nullptr,
            TIMEOUT_MS);
    }

    // The text of the strip of the main window ("Starting roostd…" and so on).
    QString StripText() {
        return Root()
            ->findChild<QQuickItem*>("connectionText")
            ->property("text")
            .toString();
    }

    // The lock as another program leaves it: the pid, the application, the
    // host; here the application is not roostd.
    void MakeTheLockForeign(qint64 pid) {
        QFile file(Lock());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QList<QByteArray> lines = file.readAll().split('\n');
        file.close();
        QVERIFY(lines.size() >= 3);
        QCOMPARE(lines[0].toLongLong(), pid);
        lines[1] = "not-roostd";
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(lines.join('\n'));
        file.close();
    }

    QTemporaryDir* Dir_ = nullptr;
    std::unique_ptr<QTemporaryDir> Owned_;
    std::unique_ptr<testing::DetachedDaemons> Daemons_;
    std::vector<std::unique_ptr<testing::ScopedEnv>> Env_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<DaemonLauncher> Launcher_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    int Starts_ = 0;
    bool HoldStart_ = false;
    bool RefuseStart_ = false;
    std::optional<DaemonLauncher::Command> Held_;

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
        // The manifests only: three plugins that roostd loads, `shell` being
        // the one the window cannot do without.
        for (const auto& [id, name] :
             {std::pair{"alpha", "Alpha"}, std::pair{"beta", "Beta"},
              std::pair{"shell", "Shell"}}) {
            QVERIFY(WriteFile(
                Dir_->filePath(QString("plugins/%1/plugin.json").arg(id)),
                QJsonDocument(QJsonObject{{"id", id},
                                          {"name", name},
                                          {"version", "0.1.0"},
                                          {"api", "0"},
                                          {"contributes", QJsonObject{}}})
                    .toJson()));
        }
        QVERIFY(WriteFile(Dir_->filePath("config/settings.json"), "{}"));
        // Never the real ~/.config/roost: the roostd the window starts reads
        // these.
        Env_.clear();
        for (const auto& [name, value] :
             {std::pair{"ROOST_SOCKET", Socket()},
              std::pair{"ROOST_CONFIG", Dir_->filePath("config")},
              std::pair{"ROOST_PLUGINS_PATH", Dir_->filePath("plugins")},
              std::pair{"HOME", Dir_->filePath("home")}}) {
            Env_.push_back(
                std::make_unique<testing::ScopedEnv>(name, value.toUtf8()));
        }
        Starts_ = 0;
        HoldStart_ = false;
        RefuseStart_ = false;
        Held_.reset();
        Daemons_ =
            std::make_unique<testing::DetachedDaemons>(QStringList{Lock()});
    }

    void cleanup() {
        // The shell before the loader, the loader before the engine.
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Launcher_.reset();
        Api_.reset();
        Daemons_.reset();
        Env_.clear();
        Owned_.reset();
    }

    // A switch that waits for roostd: the callout names the plugin, says what a
    // restart costs and has the button; the line of the old note is gone.
    void TurningAPluginOffShowsTheCalloutWithTheButton() {
        Boot();
        OpenPluginsPage();
        QVERIFY(!CalloutShown());

        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        QVERIFY2(CalloutLine("pluginsRestartCost")
                     .contains("Claude sessions keep running"),
                 qPrintable(CalloutLine("pluginsRestartCost")));
        WaitRestartable();
        QCOMPARE(RestartButton()->property("text").toString(),
                 QString("Restart roostd"));
        QVERIFY(CalloutLine("pluginsRestartFailure").isEmpty());
        QVERIFY(CalloutLine("pluginsRestartHint").isEmpty());
        // The warning sign is the picture from the resources, loaded and drawn
        // at its size (QQuickImage::Ready is 1).
        QQuickItem* sign = Find("pluginsRestartSign");
        QVERIFY(sign != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(sign->property("status").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(sign->width(), 24.0);
        QCOMPARE(sign->height(), 24.0);
        // The line that this callout replaces.
        QVERIFY(Find("pluginsRestartNote") == nullptr);
        QVERIFY(!AnyTextContains(SettingsWindow()->contentItem(),
                                 "After roostd restarts"));
        QVERIFY(testing::SaveSnapshot(SettingsWindow(), "callout"));

        // Back to the running set: nothing waits for a restart.
        SetPluginOn("alpha", true);
        QTRY_VERIFY_WITH_TIMEOUT(!CalloutShown(), TIMEOUT_MS);
    }

    // The button restarts the roostd of the window: the old one is gone, the
    // new one runs without the plugin, and the callout goes.
    void TheButtonRestartsRoostdAndThePluginIsOff() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        QCOMPARE(Starts_, 1);
        QVERIFY(SkippedByRoostd().isEmpty());

        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();
        Restart();

        QTRY_VERIFY_WITH_TIMEOUT(!testing::DetachedDaemons::IsAlive(oldPid),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            RoostdPid() > 1 && RoostdPid() != oldPid && Api_->IsConnected(),
            TIMEOUT_MS);
        QCOMPARE(Starts_, 2);
        WaitPluginsRead("alpha");
        QTRY_VERIFY_WITH_TIMEOUT(!SwitchIsOn("alpha") && SwitchIsOn("beta"),
                                 TIMEOUT_MS);
        QVERIFY(!CalloutShown());
        QCOMPARE(SkippedByRoostd(), QStringList{"alpha"});
    }

    // While the old roostd goes and the new one comes up the callout says so,
    // and the button waits: the start is held until the test lets it go.
    void TheCalloutSaysRestartingWhileTheNewRoostdComesUp() {
        Boot();
        OpenPluginsPage();
        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();
        HoldStart_ = true;
        Restart();

        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), RESTARTING, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Held_.has_value(), TIMEOUT_MS);
        QVERIFY(CalloutLine("pluginsRestartCost").isEmpty());
        QVERIFY(!RestartButton()->isEnabled());
        QVERIFY(testing::SaveSnapshot(SettingsWindow(), "restarting"));

        HoldStart_ = false;
        const auto started = DaemonLauncher::StartDetached(*Held_);
        if (!started) {
            QFAIL(qPrintable(started.error()));
        }
        QTRY_VERIFY_WITH_TIMEOUT(Api_->IsConnected(), TIMEOUT_MS);
        WaitPluginsRead("alpha");
        QTRY_VERIFY_WITH_TIMEOUT(!SwitchIsOn("alpha"), TIMEOUT_MS);
        QVERIFY(!CalloutShown());
    }

    // The old roostd goes after the click, and its connection ends meanwhile:
    // the strip of the main window says what happens, not that the window lost
    // roostd.
    void TheStripSaysRestartingWhileTheOldRoostdGoes() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();

        struct Seen {
            bool Restarting;
            QString Connection;
            QString Strip;
        };
        std::vector<Seen> seen;
        QObject context;
        // After the shell's own slot: what the strip shows is read then.
        connect(Api_.get(), &api::Api::Disconnected, &context,
                [&](const QString&) {
                    seen.push_back(
                        {Launcher_->Restarting(), Connection(), StripText()});
                });
        Restart();

        QTRY_VERIFY_WITH_TIMEOUT(!seen.empty(), TIMEOUT_MS);
        QVERIFY(seen.front().Restarting);
        QCOMPARE(seen.front().Connection, QString("restarting"));
        QCOMPARE(seen.front().Strip, RESTARTING);
        QTRY_VERIFY_WITH_TIMEOUT(
            RoostdPid() > 1 && RoostdPid() != oldPid && Api_->IsConnected(),
            TIMEOUT_MS);
    }

    // A roostd that dies and is started again by the window is not a restart
    // that the user asked for: the Plugins page, with nothing pending, shows no
    // callout for it (the strip says "Starting roostd…").
    void AnAutoStartIsNotAnAskedRestart() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        QVERIFY(!CalloutShown());
        HoldStart_ = true;
        QVERIFY(::kill(static_cast<pid_t>(oldPid), SIGTERM) == 0);

        QTRY_VERIFY_WITH_TIMEOUT(Starts_ == 2 && Launcher_->Starting(),
                                 TIMEOUT_MS);
        QCOMPARE(Connection(), QString("starting"));
        QVERIFY(!Root()->property("daemonRestarting").toBool());
        QVERIFY(!CalloutShown());
    }

    // A restart that the launcher refuses (the lock is of another program):
    // the callout says why and keeps the button; roostd is left alone.
    void AFailedRestartShowsItsReason() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        MakeTheLockForeign(oldPid);

        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();
        Restart();

        QTRY_VERIFY_WITH_TIMEOUT(CalloutLine("pluginsRestartFailure")
                                     .contains("Could not restart roostd"),
                                 TIMEOUT_MS);
        QVERIFY2(CalloutLine("pluginsRestartFailure").contains("not-roostd"),
                 qPrintable(CalloutLine("pluginsRestartFailure")));
        QCOMPARE(CalloutText(), TURNS_OFF);
        QVERIFY(RestartButton()->isEnabled());
        QVERIFY(testing::DetachedDaemons::IsAlive(oldPid));
        QVERIFY(Api_->IsConnected());
        QCOMPARE(Starts_, 1);
        QVERIFY(testing::SaveSnapshot(SettingsWindow(), "failed"));
    }

    // The failure of a restart is about that connection: when roostd goes by
    // itself the strip says "Starting roostd…", not "Could not restart", and
    // after the new roostd answers a later callout does not carry the failure.
    void AFailedRestartIsForgottenWhenTheConnectionDrops() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        MakeTheLockForeign(oldPid);
        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        WaitRestartable();
        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(CalloutLine("pluginsRestartFailure")
                                     .contains("Could not restart roostd"),
                                 TIMEOUT_MS);

        HoldStart_ = true;
        QVERIFY(::kill(static_cast<pid_t>(oldPid), SIGTERM) == 0);
        QTRY_VERIFY_WITH_TIMEOUT(Starts_ == 2 && Launcher_->Starting(),
                                 TIMEOUT_MS);
        QCOMPARE(Connection(), QString("starting"));
        QCOMPARE(StripText(), QString("Starting roostd…"));
        QVERIFY2(Launcher_->Failure().isEmpty(),
                 qPrintable(Launcher_->Failure()));
        QVERIFY(Root()->property("daemonFailure").toString().isEmpty());

        HoldStart_ = false;
        const auto started = DaemonLauncher::StartDetached(*Held_);
        if (!started) {
            QFAIL(qPrintable(started.error()));
        }
        QTRY_VERIFY_WITH_TIMEOUT(Api_->IsConnected(), TIMEOUT_MS);
        WaitPluginsRead("alpha");
        // A later callout, for another plugin.
        SetPluginOn("beta", false);
        QTRY_COMPARE_WITH_TIMEOUT(
            CalloutText(), QString("Beta turns off when roostd restarts."),
            TIMEOUT_MS);
        QVERIFY2(CalloutLine("pluginsRestartFailure").isEmpty(),
                 qPrintable(CalloutLine("pluginsRestartFailure")));
    }

    // The button asks first, with the keyboard: Space opens the question on
    // Cancel, Enter there declines.
    void EnterOnCancelOfTheQuestionRestartsNothing() {
        DeclineWith(Qt::Key_Return);
    }

    void EscapeOnTheQuestionRestartsNothing() { DeclineWith(Qt::Key_Escape); }

    // Tab from Cancel to Restart, Space: one restart, once the window has
    // reconnected to the new roostd nothing more has been asked.
    void TheMainButtonOfTheQuestionRestartsOnce() {
        Boot();
        OpenPluginsPage();
        const qint64 oldPid = RoostdPid();
        QVERIFY(oldPid > 1);
        QSignalSpy restarts(SettingsWindow(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        OpenTheQuestionByKeyboard();
        QCOMPARE(restarts.count(), 0);

        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        KeyboardAtClose atClose(SettingsWindow());
        QVERIFY(QObject::connect(Dialog(), SIGNAL(closed()), &atClose,
                                 SLOT(OnClosed())));
        // Tab as on a Mac with Full Keyboard Access off: the dialog chains
        // its buttons itself (issue 736).
        const testing::ScopedTabFocusTextControls textControlsOnly;
        QTest::keyClick(SettingsWindow(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("confirmButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(SettingsWindow(), Qt::Key_Backtab, Qt::ShiftModifier);
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("cancelButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(SettingsWindow(), Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("confirmButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTest::keyClick(SettingsWindow(), Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);

        // The button goes with the restart (it is disabled at once), so the
        // keyboard is on the list of the categories, not left where Qt puts
        // it (the window itself); Space there does not ask again.
        QVERIFY(!atClose.Item.isNull());
        QVERIFY(atClose.Usable);
        QVERIFY(atClose.Item != RestartButton());
        const QQuickItem* const categories = Find("categoryList");
        QVERIFY(categories != nullptr);
        QVERIFY(atClose.Item.data() == categories ||
                categories->isAncestorOf(atClose.Item.data()));
        QTest::keyClick(SettingsWindow(), Qt::Key_Space);

        QTRY_COMPARE_WITH_TIMEOUT(restarts.count(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!testing::DetachedDaemons::IsAlive(oldPid),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            RoostdPid() > 1 && RoostdPid() != oldPid && Api_->IsConnected(),
            TIMEOUT_MS);
        QCOMPARE(restarts.count(), 1);
        QCOMPARE(Starts_, 2);
        QVERIFY(!DialogOpen());
        QVERIFY(SettingsWindow()->activeFocusItem() != nullptr);
    }

    // The switch of a plugin that the window needs (a hand edit switched it
    // off) goes off the keyboard when it is switched on: the keyboard goes to
    // the list of the categories, not to the window.
    void ASwitchThatTurnsDisabledByAKeyGivesTheKeyboardAway() {
        Boot();
        OpenPluginsPage();
        const QFuture<rpc::Result> patch = Api_->Store().Patch(
            QStringLiteral("settings"),
            QJsonObject{
                {"plugins", QJsonObject{{"disabled", QJsonArray{"shell"}}}}});
        QVERIFY(
            QTest::qWaitFor([&] { return patch.isFinished(); }, TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(!SwitchIsOn("shell"), TIMEOUT_MS);
        QQuickItem* shellSwitch = nullptr;
        for (QQuickItem* row : Rows()) {
            if (row->property("modelData").toString() == "shell") {
                shellSwitch = FindItem(row, "pluginSwitch");
            }
        }
        QVERIFY(shellSwitch != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(shellSwitch->isEnabled(), TIMEOUT_MS);
        shellSwitch->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(shellSwitch->hasActiveFocus(), TIMEOUT_MS);

        QTest::keyClick(SettingsWindow(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(!shellSwitch->isEnabled(), TIMEOUT_MS);
        QVERIFY(shellSwitch->property("checked").toBool());
        const QQuickItem* const categories = Find("categoryList");
        QVERIFY(categories != nullptr);
        QQuickItem* const held = SettingsWindow()->activeFocusItem();
        QVERIFY(held != nullptr);
        QVERIFY(held == categories || categories->isAncestorOf(held));
    }

    // --no-spawn: nothing could start the new roostd, so the button is there
    // and disabled, and the callout tells how to restart it by hand.
    void WithoutALauncherTheButtonIsDisabledWithTheHint() {
        const auto started = DaemonLauncher::StartDetached(RoostdCommand());
        if (!started) {
            QFAIL(qPrintable(started.error()));
        }
        Boot(false);
        OpenPluginsPage();
        const qint64 pid = RoostdPid();
        QVERIFY(pid > 1);

        SetPluginOn("alpha", false);
        QTRY_COMPARE_WITH_TIMEOUT(CalloutText(), TURNS_OFF, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            CalloutLine("pluginsRestartHint").contains("--no-spawn"),
            TIMEOUT_MS);
        QVERIFY(RestartButton()->isVisible());
        QVERIFY(!RestartButton()->isEnabled());
        QVERIFY(testing::SaveSnapshot(SettingsWindow(), "no-launcher"));
        QVERIFY(testing::DetachedDaemons::IsAlive(pid));
    }
};

QTEST_MAIN(PluginsRestartTest)
#include "plugins_restart_test.moc"
