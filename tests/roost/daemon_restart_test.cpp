// The "Restart roostd" button of the banner (design.md §4): the window of a
// newer package meets an older roostd. The old one is a helper process
// (refusing_daemon) that holds `<socket>.lock` as roostd does and refuses every
// hello with VersionMismatch; the window is the real shell with a real launcher
// and Api, and the new roostd is the real binary, detached (stopped through its
// lock by DetachedDaemons). Nothing is killed without the click, and on the
// click only the process that refused the window, if the lock names it.

#include <QDir>
#include <QFile>
#include <QProcess>
#include <QProcessEnvironment>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <unistd.h>

#include <chrono>
#include <memory>
#include <optional>
#include <vector>

#include "api/api.hpp"
#include "helpers/detached_daemons.hpp"
#include "helpers/refusing_server.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "roost/controls_style.hpp"
#include "roost/daemon_launcher.hpp"
#include "roost/login_environment.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"

using namespace roost;
using namespace std::chrono_literals;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {
constexpr int TIMEOUT_MS = 20000;
// How long "nothing happens" is watched for.
constexpr int QUIET_MS = 700;
}  // namespace

class DaemonRestartTest : public QObject {
    Q_OBJECT

private:
    QString Socket() const { return Dir_->filePath("run/roostd.sock"); }
    QString Lock() const { return Socket() + ".lock"; }
    QString Marker() const { return Dir_->filePath("sigterm.marker"); }

    // The old roostd: the helper, with the lock as roostd takes it.
    // The lock carries the name of the executable, so the helper runs as
    // `<name>` in the directory of the case: a hard link, else a copy.
    QString Helper(const QString& name) {
        const QString path = Dir_->filePath("bin/" + name);
        if (!QFile::exists(path) &&
            ::link(REFUSING_DAEMON_PATH, qPrintable(path)) != 0) {
            if (!QFile::copy(REFUSING_DAEMON_PATH, path)) {
                qFatal("cannot make the helper %s", qPrintable(path));
            }
        }
        return path;
    }

    void StartOld(
        const QStringList& extra = {},
        const QString& name = QString(protocol::DAEMON_APPLICATION_NAME)) {
        Old_ = std::make_unique<QProcess>();
        Old_->setProgram(Helper(name));
        Old_->setArguments(QStringList{Socket(), "--marker", Marker()} + extra);
        Old_->start();
        QVERIFY(Old_->waitForStarted(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(Old_->canReadLine(), TIMEOUT_MS);
        QCOMPARE(Old_->readLine().trimmed(), QByteArray("ready"));
        QVERIFY(Old_->processId() > 1);
    }

    bool OldAlive() const {
        return Old_->state() != QProcess::NotRunning &&
               testing::DetachedDaemons::IsAlive(Old_->processId());
    }

    void Boot(
        bool withLauncher = true,
        std::chrono::milliseconds stopTimeout =
            DaemonLauncher::DEFAULT_STOP_TIMEOUT,
        std::optional<LoginEnvironment::Settings> environment = std::nullopt) {
        Api_ = std::make_unique<api::Api>(api::ApiOptions{
            .FirstReconnectDelay = 20ms, .MaxReconnectDelay = 40ms});
        if (withLauncher) {
            const DaemonLauncher::Command command{
                QStringLiteral(ROOSTD_PATH),
                {"--log", Dir_->filePath("run/roostd.log")},
                Dir_->filePath("run/roostd.start.log")};
            Launcher_ = std::make_unique<DaemonLauncher>(
                *Api_, command, 15s,
                [this](const DaemonLauncher::Command& toStart) {
                    ++Starts_;
                    Started_ = toStart.Environment;
                    return DaemonLauncher::StartDetached(toStart);
                },
                std::move(environment), stopTimeout);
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
        // After the shell listens: Connect may say Refused or Connected
        // inside the call, and a shell made later would not see it.
        Api_->Connect(Socket());
    }

    QObject* Root() { return Engine_->rootObjects().first(); }
    QString Connection() { return Root()->property("connection").toString(); }
    QQuickItem* Item(const char* name) {
        return Root()->findChild<QQuickItem*>(name);
    }
    QString BannerText() {
        return Item("connectionText")->property("text").toString();
    }
    bool Visible(const char* name) { return Item(name)->isVisible(); }
    void Click(const char* name) {
        QVERIFY(QMetaObject::invokeMethod(Item(name), "clicked"));
    }

    // The question of the banner (not the one of the settings window, which
    // has the same name and is a child of that window).
    QObject* Dialog() {
        for (QObject* found : Root()->findChildren<QObject*>("restartDialog")) {
            const auto* anchor = found->property("parent").value<QQuickItem*>();
            if (anchor != nullptr && anchor->window() == Window()) {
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
    QQuickWindow* Window() { return qobject_cast<QQuickWindow*>(Root()); }
    static QPoint CenterOf(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }
    // The click of a user on a button of the window.
    void MouseClick(QQuickItem* button) {
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(button->width() > 0 && button->height() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CenterOf(button));
    }
    // The question is open and its buttons are laid out.
    void WaitDialog() {
        QTRY_VERIFY_WITH_TIMEOUT(DialogOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("confirmButton") != nullptr &&
                                     InDialog("cancelButton") != nullptr &&
                                     InDialog("confirmButton")->isVisible(),
                                 TIMEOUT_MS);
    }
    QQuickItem* Focused() { return Window()->activeFocusItem(); }
    static bool InPanelSlot(const QQuickItem* item) {
        for (; item != nullptr; item = item->parentItem()) {
            if (item->objectName() == "panelSlot") {
                return true;
            }
        }
        return false;
    }
    // Tab until the keyboard is on `target`; bounded.
    void TabTo(QQuickItem* target) {
        QVERIFY(target != nullptr);
        for (int step = 0; step < 300 && !target->hasActiveFocus(); ++step) {
            QTest::keyClick(Window(), Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(target->hasActiveFocus(), TIMEOUT_MS);
    }
    // The window is refused and the keyboard opens the question from the
    // button of the banner: Space, the keyboard on Cancel.
    void OpenByKeyboard() {
        StartOld({"--exit-delay", "300"});
        Boot();
        WaitRefused();
        QVERIFY(QTest::qWaitForWindowExposed(Window()));
        TabTo(Item("restartButton"));
        QTest::keyClick(Window(), Qt::Key_Space);
        WaitDialog();
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("cancelButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }
    // Tab to the button, Space asks (the keyboard
    // on Cancel), and Escape or Enter on Cancel send nothing; the keyboard is
    // back on the button.
    void DeclineByKeyboard(Qt::Key key) {
        OpenByKeyboard();
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        QTest::keyClick(Window(), key);
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);
        QCOMPARE(restarts.count(), 0);
        QVERIFY(!QFile::exists(Marker()));
        QVERIFY(OldAlive());
        QCOMPARE(Starts_, 0);
        QTRY_VERIFY_WITH_TIMEOUT(Item("restartButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }
    // The question is closed, the keyboard is somewhere that exists and is
    // not the button that goes away with the restart; Space does nothing
    // there, which the end of the restart (the barrier) shows.
    void CheckKeyboardAfterYes() {
        QQuickItem* focused = Focused();
        QVERIFY(focused != nullptr && focused->isVisible());
        QVERIFY(focused != Item("restartButton"));
        QTest::keyClick(Window(), Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(!DialogOpen());
        QCOMPARE(Starts_, 1);
        QVERIFY(Focused() != nullptr);
    }
    // The button of the banner and the answer to its question: yes.
    void Restart() {
        Click("restartButton");
        WaitDialog();
        MouseClick(InDialog("confirmButton"));
    }

    // The window is up against the old roostd: refused, the banner shown.
    void WaitRefused() {
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
    }

    QTemporaryDir* Dir_ = nullptr;
    std::unique_ptr<QTemporaryDir> Owned_;
    std::unique_ptr<testing::DetachedDaemons> Daemons_;
    std::vector<std::unique_ptr<testing::ScopedEnv>> Env_;
    std::unique_ptr<QProcess> Old_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<DaemonLauncher> Launcher_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    int Starts_ = 0;
    std::optional<QProcessEnvironment> Started_;

private slots:
    // The style of the window, as main() selects it, before the first engine.
    void initTestCase() { roost::SelectControlsStyle(); }

    void init() {
        Owned_ = std::make_unique<QTemporaryDir>();
        Dir_ = Owned_.get();
        QVERIFY(Dir_->isValid());
        for (const char* name : {"run", "plugins", "home", "bin"}) {
            QVERIFY(QDir(Dir_->path()).mkpath(name));
        }
        QFile::setPermissions(Dir_->filePath("run"), QFile::ReadOwner |
                                                         QFile::WriteOwner |
                                                         QFile::ExeOwner);
        // Never the real ~/.config/roost or ~/.claude: the roostd the window
        // starts reads these.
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
        Started_.reset();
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
        if (Old_ && Old_->state() != QProcess::NotRunning) {
            Old_->kill();
            Old_->waitForFinished(TIMEOUT_MS);
        }
        Old_.reset();
        Daemons_.reset();
        Env_.clear();
        Owned_.reset();
    }

    // Both buttons and the text; and nothing is killed or started without the
    // click.
    void TheBannerOffersTheRestartAndNothingMovesWithoutTheClick() {
        StartOld();
        Boot();
        WaitRefused();
        QVERIFY(Visible("connectionBanner"));
        QVERIFY(Visible("retryButton"));
        QVERIFY(Visible("restartButton"));
        QVERIFY2(BannerText().contains("warm terminals"),
                 qPrintable(BannerText()));
        QVERIFY2(BannerText().contains("Claude sessions keep running"),
                 qPrintable(BannerText()));
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QVERIFY(!QFile::exists(Marker()));
        QCOMPARE(Starts_, 0);
        QCOMPARE(Connection(), QString("refused"));
    }

    // Another refusal is not a version mismatch: no button, the old text.
    void NoButtonForAnotherRefusal() {
        testing::RefusingServer server;
        server.SetCode(protocol::EErrorCode::StoreFailed);
        QVERIFY(server.Listen(Socket()));
        Boot();
        WaitRefused();
        QVERIFY(Visible("retryButton"));
        QVERIFY(!Visible("restartButton"));
        QVERIFY2(!BannerText().contains("warm terminals"),
                 qPrintable(BannerText()));
    }

    // --no-spawn: no launcher, so nothing could start the new roostd.
    void NoButtonWithoutALauncher() {
        StartOld();
        Boot(false);
        WaitRefused();
        QVERIFY(Visible("retryButton"));
        QVERIFY(!Visible("restartButton"));
        QVERIFY2(!BannerText().contains("warm terminals"),
                 qPrintable(BannerText()));
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QVERIFY(!QFile::exists(Marker()));
    }

    // The button asks first: the question names the cost, the keyboard is on
    // Cancel, and Cancel closes it with nothing sent to the old roostd (the
    // barrier is the `closed` of the dialog). The mouse did not give the
    // keyboard to the button, so it goes back to the panel that had it.
    void TheButtonAsksAndCancelRestartsNothing() {
        StartOld();
        Boot();
        WaitRefused();
        QVERIFY(QTest::qWaitForWindowExposed(Window()));
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        // The mouse does not give the button the keyboard: a panel has it.
        QQuickItem* before = Focused();
        QVERIFY(before != nullptr);
        QVERIFY(InPanelSlot(before));

        MouseClick(Item("restartButton"));
        WaitDialog();
        QCOMPARE(Dialog()->property("title").toString(),
                 QString("Restart roostd?"));
        QVERIFY2(Dialog()->property("text").toString().contains(
                     "Claude sessions keep running"),
                 qPrintable(Dialog()->property("text").toString()));
        QCOMPARE(InDialog("confirmButton")->property("text").toString(),
                 QString("Restart"));
        QTRY_VERIFY_WITH_TIMEOUT(InDialog("cancelButton")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        MouseClick(InDialog("cancelButton"));
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);

        QCOMPARE(restarts.count(), 0);
        QVERIFY(!QFile::exists(Marker()));
        QVERIFY(OldAlive());
        QCOMPARE(Starts_, 0);
        QVERIFY(Visible("restartButton"));
        // Where it was before the question, not on the button.
        QTRY_COMPARE_WITH_TIMEOUT(Focused(), before, TIMEOUT_MS);
        QVERIFY(!Item("restartButton")->hasActiveFocus());
    }

    // The question of the banner closes itself when the connection comes back:
    // a restart of a healthy roostd is not offered.
    void TheQuestionOfTheBannerClosesWhenTheConnectionIsBack() {
        StartOld();
        Boot();
        WaitRefused();
        QVERIFY(QTest::qWaitForWindowExposed(Window()));
        MouseClick(Item("restartButton"));
        WaitDialog();
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        QVERIFY(Root()->setProperty("connection", "connected"));
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);
        QVERIFY(!DialogOpen());
    }

    // The same with the keyboard (Escape, Enter on Cancel): the keyboard is
    // back on the button it was on.
    void EscapeOnTheQuestionOfTheBannerSendsNothing() {
        DeclineByKeyboard(Qt::Key_Escape);
    }
    void EnterOnCancelOfTheBannerQuestionSendsNothing() {
        DeclineByKeyboard(Qt::Key_Return);
    }

    // Tab from Cancel to Restart and Enter: exactly one restart, and the
    // keyboard is not left on the button that goes away.
    void EnterOnRestartOfTheBannerQuestionRestartsOnce() {
        OpenByKeyboard();
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        TabTo(InDialog("confirmButton"));
        QTest::keyClick(Window(), Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);
        CheckKeyboardAfterYes();
        QCOMPARE(restarts.count(), 1);
    }

    // The answer yes sends one restart, and only that one.
    void TheButtonAsksAndTheMainButtonRestartsOnce() {
        StartOld({"--exit-delay", "300"});
        Boot();
        WaitRefused();
        QVERIFY(QTest::qWaitForWindowExposed(Window()));
        QSignalSpy restarts(Root(), SIGNAL(restartRequested()));
        QVERIFY(restarts.isValid());

        MouseClick(Item("restartButton"));
        WaitDialog();
        QCOMPARE(restarts.count(), 0);
        QVERIFY(!QFile::exists(Marker()));
        QSignalSpy closed(Dialog(), SIGNAL(closed()));
        QVERIFY(closed.isValid());
        MouseClick(InDialog("confirmButton"));
        QTRY_COMPARE_WITH_TIMEOUT(closed.count(), 1, TIMEOUT_MS);

        CheckKeyboardAfterYes();
        QCOMPARE(restarts.count(), 1);
    }

    // The click: SIGTERM to the old one, the lock is released, the real roostd
    // is started and the window connects; the banner goes.
    void TheClickReplacesTheOldRoostd() {
        // Slow to go: the socket and the lock stay a while after SIGTERM, and
        // the new roostd must not be started before they are free.
        StartOld({"--exit-delay", "600"});
        const qint64 oldPid = Old_->processId();
        QCOMPARE(testing::DetachedDaemons::PidOf(Lock()), oldPid);
        Boot();
        WaitRefused();
        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Old_->state(), QProcess::NotRunning,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(!Visible("connectionBanner"));
        QVERIFY(!Visible("restartButton"));
        QVERIFY(Api_->IsConnected());
        // The lock is the new roostd's.
        const qint64 newPid = testing::DetachedDaemons::PidOf(Lock());
        QVERIFY(newPid > 1);
        QVERIFY(newPid != oldPid);
        QVERIFY(testing::DetachedDaemons::IsAlive(newPid));
        QCOMPARE(Starts_, 1);
    }

    // The old roostd answers hello with success but is of another build (an
    // update replaced the app under it): the same banner and the same restart
    // as for a refusal, nothing moves without the click.
    void ADaemonOfAnotherBuildGetsTheBannerAndTheRestart() {
        StartOld({"--exit-delay", "300", "--answer-version",
                  "0.0.1 (libghostty-vt 0.0.0)"});
        const qint64 oldPid = Old_->processId();
        Boot();
        WaitRefused();
        QVERIFY(Visible("restartButton"));
        QVERIFY2(BannerText().contains("0.0.1 (libghostty-vt 0.0.0)"),
                 qPrintable(BannerText()));
        QVERIFY2(BannerText().contains("warm terminals"),
                 qPrintable(BannerText()));
        QCOMPARE(Api_->RefusedPeerPid(), oldPid);
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QVERIFY(!QFile::exists(Marker()));
        QCOMPARE(Starts_, 0);

        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Old_->state(), QProcess::NotRunning,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(!Visible("restartButton"));
        const qint64 newPid = testing::DetachedDaemons::PidOf(Lock());
        QVERIFY(newPid > 1);
        QVERIFY(newPid != oldPid);
        QCOMPARE(Starts_, 1);
    }

    // A roostd that does not tell its version counts as another build.
    void ADaemonWithoutAVersionGetsTheRestartToo() {
        StartOld({"--answer-no-version"});
        Boot();
        WaitRefused();
        QVERIFY(Visible("restartButton"));
        QVERIFY2(BannerText().contains("did not tell its version"),
                 qPrintable(BannerText()));
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QCOMPARE(Starts_, 0);
    }

    // --no-spawn: the text does not repeat "restart roostd".
    void ADaemonOfAnotherBuildWithoutALauncherHasNoButton() {
        StartOld({"--answer-version", "0.0.1 (libghostty-vt 0.0.0)"});
        Boot(false);
        WaitRefused();
        QVERIFY(Visible("retryButton"));
        QVERIFY(!Visible("restartButton"));
        QVERIFY2(BannerText().contains("0.0.1 (libghostty-vt 0.0.0)"),
                 qPrintable(BannerText()));
        QVERIFY2(!BannerText().contains("Restart roostd"),
                 qPrintable(BannerText()));
        QVERIFY(OldAlive());
    }

    // A window from the desktop has not read the login environment when the
    // roostd it meets refuses it: the click reads it, then starts roostd with
    // it.
    void TheClickWaitsForTheLoginEnvironment() {
        // Not the user's shell: runs the command with one variable more, and
        // leaves a file to say it ran.
        const QString ran = Dir_->filePath("shell-ran");
        const QString shell = Dir_->filePath("bin/login-shell");
        QFile file(shell);
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(QStringLiteral("#!/bin/sh\n"
                                  ": > '%1'\n"
                                  "while [ \"$1\" != -c ]; do shift; done\n"
                                  "LOGIN_MARK=1 exec /bin/sh -c \"$2\"\n")
                       .arg(ran)
                       .toUtf8());
        file.close();
        QVERIFY(file.setPermissions(QFile::ReadOwner | QFile::WriteOwner |
                                    QFile::ExeOwner));
        LoginEnvironment::Settings settings;
        settings.Base = QProcessEnvironment::systemEnvironment();
        settings.HasTerminal = false;
        settings.Shell = shell;
        StartOld();
        Boot(true, DaemonLauncher::DEFAULT_STOP_TIMEOUT, settings);
        WaitRefused();
        QVERIFY(!QFile::exists(ran));
        Restart();
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QVERIFY(QFile::exists(ran));
        QCOMPARE(Starts_, 1);
        QVERIFY(Started_.has_value());
        QCOMPARE(Started_->value("LOGIN_MARK"), QString("1"));
    }

    // A lock of another program: nothing is killed, the banner says why.
    void ALockOfAnotherApplicationIsNotSignalled() {
        StartOld({}, "not-roostd");
        Boot();
        WaitRefused();
        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(BannerText().contains("Could not restart"),
                                 TIMEOUT_MS);
        QVERIFY2(BannerText().contains("not-roostd"), qPrintable(BannerText()));
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QVERIFY(!QFile::exists(Marker()));
        QCOMPARE(Starts_, 0);
        // The way back is open: the buttons stay.
        QCOMPARE(Connection(), QString("refused"));
        QVERIFY(Visible("restartButton"));
        QVERIFY(Visible("retryButton"));
    }

    // The lock names a different live roostd (another socket, or a reused
    // pid): the one that refused the window is not the one in the lock, so
    // nothing is signalled, neither of the two.
    void ALockThatNamesAnotherLiveProcessIsNotSignalled() {
        StartOld();
        // The other roostd: its own socket, lock and marker.
        const QString otherSocket = Dir_->filePath("run/other.sock");
        QProcess other;
        other.setProgram(Helper(QString(protocol::DAEMON_APPLICATION_NAME)));
        other.setArguments(
            {otherSocket, "--marker", Dir_->filePath("other.marker")});
        other.start();
        QVERIFY(other.waitForStarted(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(other.canReadLine(), TIMEOUT_MS);
        QCOMPARE(other.readLine().trimmed(), QByteArray("ready"));
        const qint64 otherPid = other.processId();
        QVERIFY(otherPid > 1);
        QVERIFY(otherPid != Old_->processId());
        // The lock of the one that serves the socket now names the other.
        QFile file(Lock());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QList<QByteArray> lines = file.readAll().split('\n');
        file.close();
        QVERIFY(lines.size() >= 3);
        QCOMPARE(lines[0].toLongLong(), Old_->processId());
        lines[0] = QByteArray::number(otherPid);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(lines.join('\n'));
        file.close();
        Boot();
        WaitRefused();
        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(BannerText().contains("Could not restart"),
                                 TIMEOUT_MS);
        QVERIFY2(BannerText().contains(QString::number(otherPid)),
                 qPrintable(BannerText()));
        QTest::qWait(QUIET_MS);
        const bool otherAlive = other.state() != QProcess::NotRunning &&
                                testing::DetachedDaemons::IsAlive(otherPid);
        const bool otherSignalled =
            QFile::exists(Dir_->filePath("other.marker"));
        other.kill();
        other.waitForFinished(TIMEOUT_MS);
        QVERIFY(otherAlive);
        QVERIFY(!otherSignalled);
        QVERIFY(OldAlive());
        QVERIFY(!QFile::exists(Marker()));
        QCOMPARE(Starts_, 0);
        QCOMPARE(Connection(), QString("refused"));
        QVERIFY(Visible("restartButton"));
    }

    // An old roostd that does not leave: after the (short, injected) wait the
    // banner says so; it got SIGTERM and nothing else, and no roostd is started
    // over it.
    void AnOldRoostdThatStaysIsNotKilledTwice() {
        StartOld({"--ignore-term"});
        Boot(true, 400ms);
        WaitRefused();
        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(BannerText().contains("did not exit"),
                                 TIMEOUT_MS);
        QCOMPARE(Connection(), QString("refused"));
        QVERIFY(Visible("restartButton"));
        // The text fits a window that is connected too (the Plugins page has
        // no Retry); the refusal's own text says to press it.
        QVERIFY2(!Launcher_->Failure().contains("Retry"),
                 qPrintable(Launcher_->Failure()));
        QTest::qWait(QUIET_MS);
        QVERIFY(OldAlive());
        QCOMPARE(Starts_, 0);
    }

    // Another roostd takes the lock while the window waits for the old one to
    // go (the second window's restart, an auto-start): the old one is gone, so
    // the restart ends without a failure and nothing is started. The lock is
    // made to name another pid while the helper still holds it, so that the
    // moment between the release and the next poll need not be hit. The other
    // roostd is started and the lock read before the restart: the stop wait
    // (400 ms) runs from the restart, and a helper that is slow to start (asan,
    // a loaded runner) would end it with the failure instead.
    void ARoostdOfAnotherPidTakingTheLockEndsTheRestartQuietly() {
        StartOld({"--ignore-term"});
        Boot(true, 400ms);
        WaitRefused();
        // The other roostd: its own socket, a live process of the test.
        QProcess other;
        other.setProgram(Helper(QString(protocol::DAEMON_APPLICATION_NAME)));
        other.setArguments({Dir_->filePath("run/other.sock")});
        other.start();
        QVERIFY(other.waitForStarted(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(other.canReadLine(), TIMEOUT_MS);
        QCOMPARE(other.readLine().trimmed(), QByteArray("ready"));
        QVERIFY(other.processId() > 1);
        QFile file(Lock());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QList<QByteArray> lines = file.readAll().split('\n');
        file.close();
        QVERIFY(lines.size() >= 3);
        QCOMPARE(lines[0].toLongLong(), Old_->processId());
        QCOMPARE(lines[1], QByteArray(protocol::DAEMON_APPLICATION_NAME));
        lines[0] = QByteArray::number(other.processId());
        const QByteArray otherLock = lines.join('\n');
        QSignalSpy restarted(Launcher_.get(), &DaemonLauncher::Restarted);

        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(otherLock);
        file.close();

        QTRY_VERIFY_WITH_TIMEOUT(!Launcher_->Restarting(), TIMEOUT_MS);
        // The refused window is told to connect to the new roostd: no Retry
        // by hand.
        QCOMPARE(restarted.count(), 1);
        // Past the stop timeout (400 ms): the failure of a roostd that stays
        // does not come.
        QTest::qWait(QUIET_MS);
        QVERIFY2(Launcher_->Failure().isEmpty(),
                 qPrintable(Launcher_->Failure()));
        QVERIFY2(!BannerText().contains("did not exit"),
                 qPrintable(BannerText()));
        QCOMPARE(Starts_, 0);
        other.kill();
        other.waitForFinished(TIMEOUT_MS);
    }

    // The lock names another pid, but of a program that is not roostd (the
    // probe of another window holds it for a moment): the old roostd is not
    // taken for gone, and one that stays still fails the restart. As above,
    // the other process is started and the lock read before the restart, so
    // that the lock names it within the stop wait: else the wait could end
    // before the lock is written, and the test would not see the lock at all.
    void ALockOfAnotherProgramIsNotTakenForTheNewRoostd() {
        StartOld({"--ignore-term"});
        Boot(true, 400ms);
        WaitRefused();
        // A live process the test started: cleanup stops what the lock names,
        // so the lock must not name the test itself.
        QProcess other;
        other.setProgram(Helper(QString(protocol::DAEMON_APPLICATION_NAME)));
        other.setArguments({Dir_->filePath("run/other.sock")});
        other.start();
        QVERIFY(other.waitForStarted(TIMEOUT_MS));
        QTRY_VERIFY_WITH_TIMEOUT(other.canReadLine(), TIMEOUT_MS);
        QCOMPARE(other.readLine().trimmed(), QByteArray("ready"));
        QVERIFY(other.processId() > 1);
        QFile file(Lock());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QList<QByteArray> lines = file.readAll().split('\n');
        file.close();
        QVERIFY(lines.size() >= 3);
        QCOMPARE(lines[0].toLongLong(), Old_->processId());
        lines[0] = QByteArray::number(other.processId());
        // The application name of a window, not of roostd.
        lines[1] = QByteArray("roost");
        const QByteArray otherLock = lines.join('\n');
        QSignalSpy restarted(Launcher_.get(), &DaemonLauncher::Restarted);

        Restart();
        QTRY_VERIFY_WITH_TIMEOUT(QFile::exists(Marker()), TIMEOUT_MS);
        QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
        file.write(otherLock);
        file.close();

        QTRY_VERIFY_WITH_TIMEOUT(Launcher_->Failure().contains("did not exit"),
                                 TIMEOUT_MS);
        QVERIFY(!Launcher_->Restarting());
        QCOMPARE(restarted.count(), 0);
        QCOMPARE(Starts_, 0);
        other.kill();
        other.waitForFinished(TIMEOUT_MS);
    }
};

QTEST_MAIN(DaemonRestartTest)
#include "daemon_restart_test.moc"
