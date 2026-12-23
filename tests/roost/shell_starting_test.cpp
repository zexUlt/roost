// The banner of the window's shell while the launcher has a roostd coming up:
// "Starting roostd…" and nothing else changes. The launcher here counts the
// starts and starts no process.

#include <QDir>
#include <QFile>
#include <QQmlApplicationEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

#include <chrono>
#include <memory>
#include <optional>

#include "api/api.hpp"
#include "helpers/detached_daemons.hpp"
#include "helpers/refusing_server.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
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
constexpr int TIMEOUT_MS = 10000;

// The dark theme for the pictures: the test theme lays these tokens over the
// default ones.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "overlayBackground": "#f21a2129",
    "text": "#e6edf3", "textStrong": "#e6edf3",
    "textSecondary": "#a9b6c3", "textMuted": "#93a1b0",
    "accent": "#7fb0ff", "accentTint": "#1c2f4d",
    "selection": "#2a4a7a", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "warning": "#e0b36a",
    "error": "#ff7b80", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4", "bannerBackground": "#2a2416",
    "bannerText": "#e0b36a"
})";
}  // namespace

class ShellStartingTest : public QObject {
    Q_OBJECT

private:
    // With `spawn` the launcher starts `command` for real, else it only counts
    // the starts.
    void Boot(const QString& socket, std::chrono::milliseconds startTimeout,
              const DaemonLauncher::Command& command = {}, bool spawn = false) {
        Api_ = std::make_unique<api::Api>(api::ApiOptions{
            .FirstReconnectDelay = 20ms, .MaxReconnectDelay = 40ms});
        Launcher_ = std::make_unique<DaemonLauncher>(
            *Api_, command, startTimeout,
            [this, spawn](const DaemonLauncher::Command& toStart)
                -> std::expected<void, QString> {
                ++Starts_;
                if (!spawn) {
                    return {};
                }
                return DaemonLauncher::StartDetached(toStart);
            });
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Singleton_ =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(Singleton_ != nullptr);
        Singleton_->setApi(*Api_);
        Api_->Connect(socket);
        Engine_->loadFromModule("Roost.Shell", "Main");
        QVERIFY(!Engine_->rootObjects().isEmpty());
        Natives_ = std::make_unique<roost::sdk_host::NativePlugins>(*Api_);
        Loader_ = std::make_unique<PluginLoader>(*Engine_, Api_->Plugins(),
                                                 *Singleton_, *Natives_);
        Shell_ =
            std::make_unique<Shell>(*Engine_->rootObjects().first(), *Loader_,
                                    *Api_, socket, Launcher_.get());
    }

    QObject* Root() { return Engine_->rootObjects().first(); }
    QString Connection() { return Root()->property("connection").toString(); }
    QString BannerText() {
        return Root()
            ->findChild<QQuickItem*>("connectionText")
            ->property("text")
            .toString();
    }

    QTemporaryDir Dir_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<DaemonLauncher> Launcher_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    int Starts_ = 0;

private slots:
    // The style of the window, as main() selects it, before the first engine.
    void initTestCase() { roost::SelectControlsStyle(); }

    void cleanup() {
        // The shell before the loader, the loader before the engine.
        Shell_.reset();
        Loader_.reset();
        Natives_.reset();
        Engine_.reset();
        Singleton_ = nullptr;
        Launcher_.reset();
        Api_.reset();
        Starts_ = 0;
    }

    // While the start is in flight the banner says so (and stays visible and
    // unfocused: it is text); when the attempt is over without a connection it
    // goes back to the state of the connection.
    void TheBannerSaysStartingWhileTheStartIsInFlight() {
        Boot(Dir_.filePath("none.sock"), 3s);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("starting"),
                                  TIMEOUT_MS);
        QCOMPARE(BannerText(), QString("Starting roostd…"));
        QVERIFY(
            Root()->findChild<QQuickItem*>("connectionBanner")->isVisible());
        QVERIFY(!Root()->findChild<QQuickItem*>("retryButton")->isVisible());
        QVERIFY(Starts_ >= 1);
        // The attempt ends unanswered: the banner is the old one again, until
        // the next NoListener starts another (a moment later, so what the
        // banner shows is read when the end is signalled; the shell, connected
        // first, has already reacted).
        QStringList atEnd;
        connect(Launcher_.get(), &DaemonLauncher::StartingChanged, this,
                [this, &atEnd](bool starting) {
                    if (!starting) {
                        atEnd.append(Connection());
                    }
                });
        QTRY_VERIFY_WITH_TIMEOUT(!atEnd.isEmpty(), TIMEOUT_MS);
        QVERIFY2(atEnd.first() != QString("starting"),
                 qPrintable(atEnd.first()));
        QTRY_VERIFY_WITH_TIMEOUT(Starts_ >= 2, TIMEOUT_MS);
    }

    // A roostd that refuses (the directory of the socket is open to others):
    // the banner says why and what to do, roostd is not started in a loop, and
    // after the fix Retry connects.
    void ARefusingRoostdWaitsForRetry_data() {
        QTest::addColumn<bool>("dark");
        QTest::addColumn<bool>("elsewhere");
        QTest::newRow("light, Retry") << false << false;
        QTest::newRow("dark, started by other means") << true << true;
    }

    void ARefusingRoostdWaitsForRetry() {
        QFETCH(bool, dark);
        QFETCH(bool, elsewhere);
        QTemporaryDir dir;
        const QString run = dir.filePath("run");
        QVERIFY(QDir().mkpath(run));
        const auto mine =
            QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner;
        QVERIFY(QFile::setPermissions(
            run, mine | QFile::ReadGroup | QFile::ExeGroup | QFile::ReadOther |
                     QFile::ExeOther));
        const QString socket = run + "/roostd.sock";
        testing::DetachedDaemons daemons({socket + ".lock"});
        // The window goes before the daemons are stopped, or its launcher
        // would start another one.
        const auto closeFirst = qScopeGuard([this] { cleanup(); });
        testing::ScopedEnv socketEnv("ROOST_SOCKET", socket.toUtf8());
        testing::ScopedEnv configEnv("ROOST_CONFIG",
                                     dir.filePath("config").toUtf8());
        testing::ScopedEnv pluginsEnv("ROOST_PLUGINS_PATH",
                                      dir.filePath("plugins").toUtf8());
        std::optional<testing::ScopedEnv> themeFile;
        if (dark) {
            QFile file(dir.filePath("dark.json"));
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write(DARK_THEME);
            file.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              file.fileName().toUtf8());
        }
        const DaemonLauncher::Command command{QStringLiteral(ROOSTD_PATH),
                                              {"--log", run + "/roostd.log"},
                                              run + "/roostd.start.log"};
        Boot(socket, DaemonLauncher::DEFAULT_START_TIMEOUT, command, true);
        if (dark) {
            QCOMPARE(Singleton_->theme()->follow({{"theme", "test"}}),
                     QString("test"));
        }
        QSignalSpy noListener(Api_.get(), &api::Api::NoListener);
        QTRY_VERIFY_WITH_TIMEOUT(Launcher_->GaveUp(), TIMEOUT_MS);
        QCOMPARE(Connection(), QString("startFailed"));
        QVERIFY2(BannerText().contains("chmod 700 it. Then press Retry."),
                 qPrintable(BannerText()));
        QQuickItem* const retry = Root()->findChild<QQuickItem*>("retryButton");
        QVERIFY(retry->isVisible());
        const qsizetype seen = noListener.size();
        QTRY_VERIFY_WITH_TIMEOUT(noListener.size() >= seen + 3, TIMEOUT_MS);
        QCOMPARE(Starts_, 1);
        QVERIFY(testing::SaveSnapshot(qobject_cast<QQuickWindow*>(Root()),
                                      dark ? "dark" : "light"));
        if (!dark) {
            auto* const window = qobject_cast<QQuickWindow*>(Root());
            window->resize(window->minimumWidth(), window->height());
            QVERIFY(testing::SaveSnapshot(window, "narrow"));
        }

        QVERIFY(QFile::setPermissions(run, mine));
        if (elsewhere) {
            QVERIFY(DaemonLauncher::StartDetached(command).has_value());
        } else {
            QVERIFY(QMetaObject::invokeMethod(retry, "clicked"));
        }
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("connected"),
                                  TIMEOUT_MS);
        QCOMPARE(Starts_, elsewhere ? 1 : 2);
        QVERIFY(!retry->isVisible());
    }

    // A program that does not exist: the banner says it could not be started,
    // and stays that way while the retries fail the same.
    void TheBannerSaysWhenTheProgramCannotStart() {
        Boot(Dir_.filePath("none.sock"), 3s,
             {QStringLiteral("/nonexistent/roostd"), {}, QString()}, true);
        QTRY_VERIFY_WITH_TIMEOUT(
            BannerText().startsWith("Could not start roostd: "), TIMEOUT_MS);
        QCOMPARE(Connection(), QString("startFailed"));
        QVERIFY(Starts_ >= 1);
    }

    // A refusing server is not "no listener": the banner is the refusal.
    void ARefusalIsNeverStarting() {
        testing::RefusingServer server;
        QVERIFY(server.Listen(Dir_.filePath("old.sock")));
        Boot(Dir_.filePath("old.sock"), 3s);
        QTRY_COMPARE_WITH_TIMEOUT(Connection(), QString("refused"), TIMEOUT_MS);
        QTest::qWait(200);
        QCOMPARE(Connection(), QString("refused"));
        QCOMPARE(Starts_, 0);
    }
};

QTEST_MAIN(ShellStartingTest)
#include "shell_starting_test.moc"
