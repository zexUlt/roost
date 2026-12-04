// The native library of the notifications plugin as the window loads it: the
// real libnotifications, opened through src/sdk_host in a process with no
// application bundle, over a window of the real code (the window's own methods
// over a Quick window) and the real roostd with the real backend of the plugin.
// What is checked is that the library does what the core did before it moved:
// it is initialized, it takes part in the choice of the window that shows
// (shell.windowFocused), a notification the backend asks for reaches the
// notifier the library made, and shutdown ends it, and that all of this is
// there again after a second init. The notifier of the platform is real, and
// without a bundle (macOS) or a session bus (Linux, made unreachable here) it
// shows nothing and says so once: that warning, from the Objective-C++ or
// D-Bus code in the loaded image, is what is seen.

#include <QDir>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickWindow>
#include <QStringList>
#include <QTest>
#include <QWindow>
#include <QtLogging>

#include <expected>
#include <memory>

#include "api/api.hpp"
#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "roost/window_methods.hpp"
#include "sdk_host/native_plugins.hpp"

using namespace roost;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString PLUGIN = QStringLiteral("notifications");

// The category of the log of the plugin (PluginLogCategory): what a line that
// the library wrote through its host has, and a line it wrote to Qt straight
// does not.
const QString CATEGORY = QStringLiteral("roost.plugin.notifications");

#ifdef Q_OS_MACOS
// UNUserNotificationCenter needs roost.app: this process has none.
const QString NO_NOTIFICATIONS =
    CATEGORY + QStringLiteral(": desktop notifications need roost.app");
#else
const QString NO_NOTIFICATIONS =
    CATEGORY + QStringLiteral(": no desktop notifications: no session bus");
#endif

// The warnings of the library in the process ("<category>: <text>"), in order,
// whoever says them: the lines of the category of the plugin, and the lines
// that start with "roost: ", as those of the library did before they went
// through its host. The warnings of Qt or of the platform are not what the
// test is about. The rest goes on to the handler of QTest.
QStringList WARNINGS;
QtMessageHandler PREVIOUS_HANDLER = nullptr;

void Capture(QtMsgType type, const QMessageLogContext& context,
             const QString& message) {
    if (type == QtWarningMsg &&
        (message.startsWith(QStringLiteral("roost: ")) ||
         QLatin1String(context.category) == CATEGORY)) {
        WARNINGS.append(QLatin1String(context.category) + QStringLiteral(": ") +
                        message);
        return;
    }
    PREVIOUS_HANDLER(type, context, message);
}

// The error to show when an expected value is missing: QVERIFY2 computes its
// message before the check, so it must not call error() on a value.
QString Why(const std::expected<void, QString>& result) {
    return result ? QString() : result.error();
}

bool WaitFor(const QFuture<rpc::Result>& future) {
    return QTest::qWaitFor([&] { return future.isFinished(); }, TIMEOUT_MS);
}

}  // namespace

class NotificationsPluginLoadTest : public QObject {
    Q_OBJECT

private:
    // The native key of the manifest the build laid out next to the library.
    sdk_host::NativeSpec Spec() const {
        QFile file(QStringLiteral(NOTIFICATIONS_PLUGIN_DIR "/plugin.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            return {};
        }
        const QJsonObject native = QJsonDocument::fromJson(file.readAll())
                                       .object()
                                       .value("native")
                                       .toObject();
        return {.Library = native.value("library").toString(),
                .Sdk = native.value("sdk").toString(),
                .Qt = native.value("qt").toString()};
    }

    // roostd with the real plugin, and a window on it that has the focus.
    void Start() {
        Roostd_ = std::make_unique<RoostdProcess>();
        QVERIFY(Roostd_->IsValid());
        QVERIFY(QDir().mkpath(Roostd_->PluginsPath()));
        QVERIFY(QFile::link(QStringLiteral(NOTIFICATIONS_PLUGIN_DIR),
                            Roostd_->PluginsPath() + "/notifications"));
        QVERIFY(Roostd_->Start(ROOSTD_PATH));
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        QVERIFY(WaitFor(hello) && hello.result());
        Api_ = std::make_unique<api::Api>();
        Surface_ = std::make_unique<QQuickWindow>();
        Surface_->resize(200, 100);
        Methods_ = std::make_unique<WindowMethods>(*Api_, *Surface_);
        Natives_ = std::make_unique<sdk_host::NativePlugins>(*Api_);
        // The windows that the library says it is, in order.
        QVERIFY(Api_->Dispatch()
                    .Subscribe(
                        "shell.windowFocused", Surface_.get(),
                        [this](const QString&, const QJsonValue& payload) {
                            Focused_.append(
                                payload.toObject().value("window").toString());
                        })
                    .has_value());
        Api_->Connect(Roostd_->SocketPath());
        Surface_->show();
        QVERIFY(QTest::qWaitForWindowExposed(Surface_.get()));
        Surface_->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(Surface_.get()));
        QVERIFY(
            QTest::qWaitFor([&] { return Api_->IsConnected(); }, TIMEOUT_MS));
    }

    // notifications.test: the backend of the plugin publishes a notification;
    // roostd answers it once the backend has read what it asked for at its
    // start, so the answer is the proof that the backend is subscribed.
    bool RunTest() {
        for (int attempt = 0; attempt < 100; ++attempt) {
            const QFuture<rpc::Result> ran = Client_->Request(
                "commands.run", QJsonObject{{"command", "notifications.test"}});
            if (!WaitFor(ran)) {
                return false;
            }
            if (ran.result()) {
                return true;
            }
            QTest::qWait(50);
        }
        return false;
    }

    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQuickWindow> Surface_;
    std::unique_ptr<WindowMethods> Methods_;
    std::unique_ptr<sdk_host::NativePlugins> Natives_;
    std::unique_ptr<QWindow> Other_;
    QStringList Focused_;

private slots:
    void initTestCase() { PREVIOUS_HANDLER = qInstallMessageHandler(Capture); }
    void cleanupTestCase() { qInstallMessageHandler(PREVIOUS_HANDLER); }

    void init() {
        WARNINGS.clear();
        Focused_.clear();
    }

    void cleanup() {
        Natives_.reset();
        Other_.reset();
        Methods_.reset();
        Surface_.reset();
        Api_.reset();
        Client_.reset();
        Roostd_.reset();
    }

    void TheLibraryTakesPartInTheChoiceAndShowsThroughItsOwnNotifier() {
        // No session bus to reach, whatever the machine has: nothing may pop
        // up.
        const ScopedEnv bus(
            "DBUS_SESSION_BUS_ADDRESS",
            QByteArray("unix:path=/nonexistent/roost-test-bus"));
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto loaded = Natives_->Load(
            PLUGIN, QStringLiteral(NOTIFICATIONS_PLUGIN_DIR), Spec());
        QVERIFY2(loaded.has_value(), qPrintable(Why(loaded)));
        QVERIFY(Natives_->IsLoaded(PLUGIN));

        // The window is focused: the library says it is the one that shows.
        QTRY_VERIFY_WITH_TIMEOUT(!Focused_.isEmpty(), TIMEOUT_MS);
        QVERIFY(!Focused_.first().isEmpty());

        // The backend asks for a notification, and the notifier of the library
        // is the one that is asked: it has nothing to show it with here.
        QVERIFY(RunTest());
        QTRY_COMPARE_WITH_TIMEOUT(WARNINGS, (QStringList{NO_NOTIFICATIONS}),
                                  TIMEOUT_MS);

        // Shutdown, and then the library once more: the same window.
        Natives_->Unload(PLUGIN);
        QVERIFY(!Natives_->IsLoaded(PLUGIN));
        const QString window = Focused_.first();
        Focused_.clear();
        const auto again = Natives_->Load(
            PLUGIN, QStringLiteral(NOTIFICATIONS_PLUGIN_DIR), Spec());
        QVERIFY2(again.has_value(), qPrintable(Why(again)));
        QTRY_VERIFY_WITH_TIMEOUT(!Focused_.isEmpty(), TIMEOUT_MS);
        QCOMPARE(Focused_.first(), window);
        // Nothing else was said, by the library or about it, in all of this.
        QCOMPARE(WARNINGS, (QStringList{NO_NOTIFICATIONS}));
        Natives_->Unload(PLUGIN);
    }

    void ALastFocusedWindowStillShowsAfterTheLibraryIsLoadedAgain() {
        const ScopedEnv bus(
            "DBUS_SESSION_BUS_ADDRESS",
            QByteArray("unix:path=/nonexistent/roost-test-bus"));
        Start();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto loaded = Natives_->Load(
            PLUGIN, QStringLiteral(NOTIFICATIONS_PLUGIN_DIR), Spec());
        QVERIFY2(loaded.has_value(), qPrintable(Why(loaded)));
        QTRY_VERIFY_WITH_TIMEOUT(!Focused_.isEmpty(), TIMEOUT_MS);

        // The focus goes elsewhere: this window is the last that had it, and
        // says nothing more. A listener of the notification keeps the
        // subscription at roostd across the reload.
        Other_ = std::make_unique<QWindow>();
        Other_->resize(100, 100);
        Other_->show();
        QVERIFY(QTest::qWaitForWindowExposed(Other_.get()));
        Other_->requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(Other_.get()));
        QTRY_VERIFY_WITH_TIMEOUT(!Surface_->isActive(), TIMEOUT_MS);
        QVERIFY(Api_->Dispatch()
                    .Subscribe("notifications.show", Surface_.get(),
                               [](const QString&, const QJsonValue&) {})
                    .has_value());

        Natives_->Unload(PLUGIN);
        Focused_.clear();
        const auto again = Natives_->Load(
            PLUGIN, QStringLiteral(NOTIFICATIONS_PLUGIN_DIR), Spec());
        QVERIFY2(again.has_value(), qPrintable(Why(again)));

        // The window was and is the last focused one: the notification reaches
        // its notifier (the new one, which says it has nothing to show it
        // with), though the window did not say it was focused again.
        QVERIFY(RunTest());
        QTRY_COMPARE_WITH_TIMEOUT(WARNINGS, (QStringList{NO_NOTIFICATIONS}),
                                  TIMEOUT_MS);
        QVERIFY(Focused_.isEmpty());
        Natives_->Unload(PLUGIN);
    }
};

QTEST_MAIN(NotificationsPluginLoadTest)
#include "notifications_plugin_load_test.moc"