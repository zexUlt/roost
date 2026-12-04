// The desktop notifications of the window
// (plugins/notifications/window/window_notifications.hpp): the real roostd with
// the real notifications plugin and a fixture agent whose sessions change
// state, and windows of the real controller, each on a connection of its own,
// with a notifier that records what it is asked to show instead of the
// operating system. A window is what the library of the plugin has in the real
// one: the window's own methods (window.*) over a Quick window, the host of the
// plugin over the API (src/sdk_host) and the controller over the wrapper of the
// SDK. What is checked is the decision of the window: whether it shows and
// what, and which of two windows does; and the click: how it reaches the
// window. The notification of the system itself is checked by hand.

#include <QEventLoop>
#include <QFutureWatcher>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointer>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>
#include <QTimer>
#include <QUuid>
#include <QWindow>

#include <memory>
#include <thread>
#include <vector>

#include "api/api.hpp"
#include "core/rpc_client.hpp"
#include "helpers/recording_notifier.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/window_notifications.hpp"
#include "qml_api/terminal_item.hpp"
#include "roost/window_methods.hpp"
#include "sdk_host/host.hpp"

using namespace roost;
using roost::notifications::FocusMemory;
using roost::notifications::WindowNotifications;
using roost::testing::RecordingNotifier;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;
using roost::testing::Shown;

namespace {

constexpr int TIMEOUT_MS = 10000;
const QString AGENT = QStringLiteral("fix-agent");
const QString PLUGIN = QStringLiteral("notifications");
const char* const TOKEN_VARIABLE = "XDG_ACTIVATION_TOKEN";

// The category of the log of the plugin (PluginLogCategory).
const char* const PLUGIN_CATEGORY = "roost.plugin.notifications";

// The warnings of the library, as "<category>: <text>", while it lives: those
// of the category of the plugin, and those that start with "roost: ", as the
// library's did before they went through its host. The warnings of Qt or of
// the platform are not what the test is about.
class WarningCapture {
public:
    WarningCapture() {
        INSTANCE = this;
        PREVIOUS = qInstallMessageHandler(&WarningCapture::Handle);
    }
    ~WarningCapture() {
        qInstallMessageHandler(PREVIOUS);
        INSTANCE = nullptr;
    }
    WarningCapture(const WarningCapture&) = delete;
    WarningCapture& operator=(const WarningCapture&) = delete;

    QStringList Lines;

private:
    static void Handle(QtMsgType type, const QMessageLogContext& context,
                       const QString& message) {
        if (type == QtWarningMsg && INSTANCE != nullptr &&
            (message.startsWith(QStringLiteral("roost: ")) ||
             QLatin1String(context.category) == PLUGIN_CATEGORY)) {
            INSTANCE->Lines.append(QLatin1String(context.category) +
                                   QStringLiteral(": ") + message);
            return;
        }
        PREVIOUS(type, context, message);
    }

    static inline WarningCapture* INSTANCE = nullptr;
    static inline QtMessageHandler PREVIOUS = nullptr;
};

bool WaitFor(const QFuture<rpc::Result>& future) {
    if (future.isFinished()) {
        return true;
    }
    QEventLoop loop;
    QFutureWatcher<rpc::Result> watcher;
    QObject::connect(&watcher, &QFutureWatcherBase::finished, &loop,
                     &QEventLoop::quit);
    QTimer::singleShot(TIMEOUT_MS, &loop, &QEventLoop::quit);
    watcher.setFuture(future);
    loop.exec();
    return future.isFinished();
}

QString MessageOf(const rpc::Result& result) {
    return result ? QString() : result.error().Message;
}

// What the fixture backend sends roostd as the change of a session.
QJsonObject Report(const QString& id, const QString& state,
                   const QString& title = {}) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params", QJsonObject{{"agent", AGENT},
                               {"session", QJsonObject{{"id", id},
                                                       {"title", title},
                                                       {"cwd", ""},
                                                       {"state", state}}}}}};
}

// What a window.raise did to the window: the token the environment held while
// the window was asked for the focus, and the thread it was asked in.
struct Activation {
    QString Token;
    bool InGuiThread = false;
};

// One window of the real code: a connection of its own, a notifier that
// records, and a plain window (the platform of the tests is offscreen) that it
// reacts to the focus of (a Quick window, so that it can hold a terminal). The
// controller is the one of the library of the plugin, over the host of the
// plugin "notifications" and the window's own methods, as in the real window.
struct Window {
    explicit Window(const QString& socket)
        : Api(std::make_unique<api::Api>()),
          Notifier(std::make_unique<RecordingNotifier>()),
          Surface(std::make_unique<QQuickWindow>()),
          Methods(std::make_unique<WindowMethods>(
              *Api, *Surface,
              [this](QQuickWindow& window) {
                  Activations.push_back(
                      {qEnvironmentVariable(TOKEN_VARIABLE),
                       QThread::currentThread() == Api->thread()});
                  window.requestActivate();
              })),
          Host(std::make_unique<sdk_host::Host>(*Api, PLUGIN)),
          Sdk(std::make_unique<sdk::Host>(Host->Table())),
          Id(QUuid::createUuid().toString(QUuid::WithoutBraces)),
          Notifications(std::make_unique<WindowNotifications>(*Sdk, *Notifier,
                                                              Id, Memory)) {
        Surface->resize(200, 100);
        Api->Connect(socket);
    }

    ~Window() {
        Notifications.reset();
        Sdk.reset();
        Host.reset();
        Other.reset();
        Methods.reset();
        Surface.reset();
        Notifier.reset();
        Api.reset();
    }

    // Shows the window and gives it the focus; what it tells the others is
    // seen by `Notifications` through the bus.
    bool Focus() {
        Surface->show();
        return QTest::qWaitForWindowExposed(Surface.get()) &&
               (Surface->requestActivate(),
                QTest::qWaitForWindowActive(Surface.get()));
    }

    // The window shows the session in a terminal, as the terminal panel does.
    void ShowSession(const QString& id) {
        auto* terminal = new TerminalItem(Surface->contentItem());
        terminal->setParentItem(Surface->contentItem());
        terminal->setSize(QSizeF(100, 50));
        terminal->setProperty("session",
                              QVariantMap{{"agent", AGENT}, {"id", id}});
        Terminal = terminal;
    }

    // The focus goes to a window that is not this one (the settings window,
    // another application): this one is not the active window.
    bool LoseFocus() {
        Other = std::make_unique<QWindow>();
        Other->resize(100, 100);
        Other->show();
        return QTest::qWaitForWindowExposed(Other.get()) &&
               (Other->requestActivate(),
                QTest::qWaitForWindowActive(Other.get())) &&
               !Surface->isActive();
    }

    // The plugin is unloaded and loaded again in this process: the controller,
    // the host and the notifier are new, the id and the memory of the choice
    // of the window are the library's and stay (plugin.cpp).
    void Reload() {
        Notifications.reset();
        Sdk.reset();
        Host.reset();
        Notifier = std::make_unique<RecordingNotifier>();
        Host = std::make_unique<sdk_host::Host>(*Api, PLUGIN);
        Sdk = std::make_unique<sdk::Host>(Host->Table());
        Notifications =
            std::make_unique<WindowNotifications>(*Sdk, *Notifier, Id, Memory);
    }

    // The titles of what was shown, in order.
    QStringList Titles() const {
        QStringList titles;
        for (const Shown& shown : Notifier->Calls) {
            titles.append(shown.Title);
        }
        return titles;
    }

    std::unique_ptr<api::Api> Api;
    std::unique_ptr<RecordingNotifier> Notifier;
    std::unique_ptr<QQuickWindow> Surface;
    std::unique_ptr<WindowMethods> Methods;
    std::unique_ptr<sdk_host::Host> Host;
    std::unique_ptr<sdk::Host> Sdk;
    QString Id;
    FocusMemory Memory;
    std::unique_ptr<WindowNotifications> Notifications;
    std::unique_ptr<QWindow> Other;
    QPointer<TerminalItem> Terminal;
    std::vector<Activation> Activations;
};

}  // namespace

class WindowNotificationsTest : public QObject {
    Q_OBJECT

private:
    // The real roostd with the real plugin and the fixture agent.
    bool Start() {
        Roostd_ = std::make_unique<RoostdProcess>();
        if (!Roostd_->IsValid() ||
            !Roostd_->AddFixturePlugin("fix", FIXTURE_BACKEND_PATH) ||
            !QFile::link(NOTIFICATIONS_PLUGIN_DIR,
                         Roostd_->PluginsPath() + "/notifications") ||
            !Roostd_->Start(ROOSTD_PATH)) {
            return false;
        }
        return Handshake();
    }

    // The test's own client of the running roostd, once the plugin answers.
    bool Handshake() {
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        if (!WaitFor(hello) || !hello.result()) {
            return false;
        }
        // roostd has read what the backend asked for at its start, in order,
        // before it answers anything else the backend says: from now on the
        // backend is subscribed, and a state it is told is seen.
        bool answered = false;
        for (int i = 0; i < 100 && !answered; ++i) {
            answered = Test().has_value();
            if (!answered) {
                QTest::qWait(50);
            }
        }
        return answered;
    }

    rpc::Result Call(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // notifications.test: the plugin publishes a notification with no session.
    rpc::Result Test() {
        return Call("commands.run",
                    QJsonObject{{"command", "notifications.test"}});
    }

    // Has the fixture backend report these, in order. roostd has published
    // them when this returns.
    void Reports(const QJsonArray& messages) {
        const rpc::Result sent = Call(
            "commands.run",
            QJsonObject{{"command", "fixture.notify"}, {"args", messages}});
        QVERIFY2(sent, qPrintable(MessageOf(sent)));
    }

    // Replaces `settings`, as the settings page does.
    void PutSettings(const QJsonObject& settings) {
        const rpc::Result patched =
            Call("store.patch",
                 QJsonObject{{"plugin", PLUGIN},
                             {"patch", QJsonObject{{"settings", settings}}}});
        QVERIFY2(patched, qPrintable(MessageOf(patched)));
    }

    // A window whose connection is up and which has the focus, and which has
    // heard that it has (the others, too, when they are open: they hear the
    // same event).
    std::unique_ptr<Window> OpenFocused() {
        auto window = std::make_unique<Window>(Roostd_->SocketPath());
        [&] {
            QTRY_VERIFY_WITH_TIMEOUT(window->Api->IsConnected(), TIMEOUT_MS);
            QVERIFY(window->Focus());
            QTRY_VERIFY_WITH_TIMEOUT(window->Notifications->IsLastFocused(),
                                     TIMEOUT_MS);
        }();
        return QTest::currentTestFailed() ? nullptr : std::move(window);
    }

    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void cleanup() {
        Client_.reset();
        Roostd_.reset();
    }

    void ABlockedSessionIsShownOnceWithItsTitleAndWhatItNeeds() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        Reports({Report("s1", "working", "Fix the build"),
                 Report("s1", "blocked", "Fix the build"),
                 Report("s1", "blocked", "Fix the build")});
        // A session with no title is shown by its id; the failed one after it
        // is the barrier, nothing is shown later than it.
        Reports({Report("s2", "working"), Report("s2", "failed")});
        QTRY_COMPARE_WITH_TIMEOUT(window->Notifier->Calls.size(), size_t{2},
                                  TIMEOUT_MS);
        QCOMPARE(window->Notifier->Calls[0].Title, "Fix the build");
        QCOMPARE(window->Notifier->Calls[0].Body, "needs you");
        QCOMPARE(window->Notifier->Calls[1].Title, "s2");
        QCOMPARE(window->Notifier->Calls[1].Body, "failed");
        QVERIFY(window->Notifier->Calls[0].Id != window->Notifier->Calls[1].Id);
    }

    void NothingIsShownWithDesktopOff() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        PutSettings({{"desktop", false}});
        Reports({Report("off", "working"), Report("off", "blocked", "Off")});
        PutSettings({{"desktop", true}});
        // Shown after the one above: had that been shown, it is first.
        Reports({Report("on", "working"), Report("on", "blocked", "On")});
        QTRY_VERIFY_WITH_TIMEOUT(!window->Notifier->Calls.empty(), TIMEOUT_MS);
        QCOMPARE(window->Titles(), (QStringList{"On"}));
    }

    void NothingIsShownForAnEventOutsideTheEventsOfTheSettings() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        PutSettings({{"events", QJsonArray{"failed"}}});
        Reports({Report("b", "working"), Report("b", "blocked", "Blocked"),
                 Report("f", "working"), Report("f", "failed", "Failed")});
        QTRY_VERIFY_WITH_TIMEOUT(!window->Notifier->Calls.empty(), TIMEOUT_MS);
        QCOMPARE(window->Titles(), (QStringList{"Failed"}));
    }

    void TheTestOfThePluginIsShownWithNoSession() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        const rpc::Result ran = Test();
        QVERIFY2(ran, qPrintable(MessageOf(ran)));
        QTRY_COMPARE_WITH_TIMEOUT(window->Notifier->Calls.size(), size_t{1},
                                  TIMEOUT_MS);
        QCOMPARE(window->Notifier->Calls[0].Body,
                 "Test notification from roost");
    }

    void OnlyTheWindowThatWasFocusedLastShowsAndTheNextOneTakesOver() {
        QVERIFY(Start());
        // The second window is up before the first one is focused: the bus
        // gives an event to those who are subscribed when it is published.
        const auto second = std::make_unique<Window>(Roostd_->SocketPath());
        QTRY_VERIFY_WITH_TIMEOUT(second->Api->IsConnected(), TIMEOUT_MS);
        const auto first = OpenFocused();
        QVERIFY(first);
        // The second window hears of the first one's focus without having had
        // its own: it shows nothing.
        QTRY_COMPARE_WITH_TIMEOUT(second->Notifications->LastFocusedWindow(),
                                  first->Notifications->WindowId(), TIMEOUT_MS);
        QVERIFY(!second->Notifications->IsLastFocused());
        Reports({Report("a", "working"), Report("a", "blocked", "First")});
        QTRY_COMPARE_WITH_TIMEOUT(first->Notifier->Calls.size(), size_t{1},
                                  TIMEOUT_MS);

        // The second one is focused: its connection has had the first
        // notification before it hears of the focus, so that it is known not
        // to have been shown there.
        QVERIFY(second->Focus());
        QTRY_VERIFY_WITH_TIMEOUT(second->Notifications->IsLastFocused(),
                                 TIMEOUT_MS);
        QVERIFY(second->Notifier->Calls.empty());
        QTRY_VERIFY_WITH_TIMEOUT(!first->Notifications->IsLastFocused(),
                                 TIMEOUT_MS);
        Reports({Report("b", "working"), Report("b", "blocked", "Second")});
        QTRY_COMPARE_WITH_TIMEOUT(second->Notifier->Calls.size(), size_t{1},
                                  TIMEOUT_MS);
        QCOMPARE(second->Titles(), (QStringList{"Second"}));

        // And back: the first one has had the second notification before it
        // hears of its own focus.
        QVERIFY(first->Focus());
        QTRY_VERIFY_WITH_TIMEOUT(first->Notifications->IsLastFocused(),
                                 TIMEOUT_MS);
        QCOMPARE(first->Titles(), (QStringList{"First"}));
        QCOMPARE(second->Titles(), (QStringList{"Second"}));
    }

    void ALastFocusedWindowThatLostTheFocusShowsAfterTheConnectionIsBack() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        // Another window has the focus; this one is still the last focused.
        QVERIFY(window->LoseFocus());
        QVERIFY(window->Notifications->IsLastFocused());

        QVERIFY(Roostd_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Api->IsConnected(), TIMEOUT_MS);
        Client_.reset();
        QVERIFY(Roostd_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(window->Api->IsConnected(), TIMEOUT_MS);
        // It has said so again, and heard of it.
        QTRY_VERIFY_WITH_TIMEOUT(window->Notifications->IsLastFocused(),
                                 TIMEOUT_MS);
        QVERIFY(Handshake());
        Reports({Report("r", "working"), Report("r", "blocked", "After")});
        // (The handshake may have shown the test notification of the plugin.)
        QTRY_VERIFY_WITH_TIMEOUT(window->Titles().contains("After"),
                                 TIMEOUT_MS);
    }

    void TheLastFocusedWindowStillShowsAfterThePluginIsLoadedAgain() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        // The focus is elsewhere, and this window is the last that had it: no
        // one will say so again until it is focused. A listener of the event
        // keeps the subscription at roostd across the reload, so that the
        // notification below is not published before the new controller is
        // subscribed.
        QVERIFY(window->LoseFocus());
        QVERIFY(window->Api->Dispatch()
                    .Subscribe("notifications.show", window->Surface.get(),
                               [](const QString&, const QJsonValue&) {})
                    .has_value());

        window->Reload();
        QVERIFY(window->Notifications->IsLastFocused());
        Reports({Report("l", "working"), Report("l", "blocked", "Again")});
        QTRY_COMPARE_WITH_TIMEOUT(window->Notifier->Calls.size(), size_t{1},
                                  TIMEOUT_MS);
        QCOMPARE(window->Titles(), (QStringList{"Again"}));
    }

    void NothingIsShownForTheSessionThatTheFocusedWindowShows() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        window->ShowSession("seen");
        Reports({Report("seen", "working", "Seen"),
                 Report("seen", "blocked", "Seen"),
                 Report("other", "working", "Other"),
                 Report("other", "blocked", "Other")});
        // The one that is not shown is the barrier: it comes after the first.
        QTRY_VERIFY_WITH_TIMEOUT(!window->Notifier->Calls.empty(), TIMEOUT_MS);
        QCOMPARE(window->Titles(), (QStringList{"Other"}));
    }

    void TheSessionThatAWindowOutOfFocusShowsIsShown() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        window->ShowSession("seen");
        QVERIFY(window->LoseFocus());
        QVERIFY(window->Notifications->IsLastFocused());
        Reports({Report("seen", "working", "Seen"),
                 Report("seen", "blocked", "Seen")});
        QTRY_COMPARE_WITH_TIMEOUT(window->Notifier->Calls.size(), size_t{1},
                                  TIMEOUT_MS);
        QCOMPARE(window->Titles(), (QStringList{"Seen"}));
    }

    void AWindowThatHeardOfNoFocusShowsNothing() {
        QVERIFY(Start());
        Window unfocused(Roostd_->SocketPath());
        QTRY_VERIFY_WITH_TIMEOUT(unfocused.Api->IsConnected(), TIMEOUT_MS);
        QVERIFY(unfocused.Notifications->LastFocusedWindow().isEmpty());
        Reports({Report("a", "working"), Report("a", "blocked", "Unseen")});
        // The event for the second window is delivered after the first one on
        // the connection of `unfocused`; once it has heard of the focus of
        // another window it has had the notification before it.
        const auto other = OpenFocused();
        QVERIFY(other);
        QTRY_COMPARE_WITH_TIMEOUT(unfocused.Notifications->LastFocusedWindow(),
                                  other->Notifications->WindowId(), TIMEOUT_MS);
        QVERIFY(unfocused.Notifier->Calls.empty());
        QVERIFY(other->Notifier->Calls.empty());
    }

private:
    // An event of the GUI thread's queue, posted now: when it has run, what
    // was queued before it (a click that the notifier handed over, a callback
    // of a host that is closed or a controller that is gone) has run too.
    static bool Barrier(Window& window) {
        bool reached = false;
        QMetaObject::invokeMethod(
            window.Surface.get(), [&reached] { reached = true; },
            Qt::QueuedConnection);
        return QTest::qWaitFor([&] { return reached; }, TIMEOUT_MS);
    }

    // The stand-in of the command `sessions.open` of the sessions panel (the
    // click on the real one is sessions_open_test): it records its arguments.
    bool RegisterOpen(Window& window, std::vector<QJsonValue>& opened) {
        return window.Api->Commands().Register(
            QStringLiteral("sessions.open"), window.Surface.get(),
            [&opened](const QJsonValue& args) -> rpc::Result {
                opened.push_back(args);
                return QJsonValue(QJsonValue::Null);
            });
    }

    // The window has shown the notification of the session `id`, whose title
    // is `title`: the Id the notifier was given.
    QString ShowOne(Window& window, const QString& id, const QString& title) {
        const size_t before = window.Notifier->Calls.size();
        Reports({Report(id, "working", title), Report(id, "blocked", title)});
        [&] {
            QTRY_COMPARE_WITH_TIMEOUT(window.Notifier->Calls.size(), before + 1,
                                      TIMEOUT_MS);
        }();
        return QTest::currentTestFailed() ? QString()
                                          : window.Notifier->Calls.back().Id;
    }

private slots:
    void AClickRaisesTheWindowWithItsTokenAndOpensTheSession() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        std::vector<QJsonValue> opened;
        QVERIFY(RegisterOpen(*window, opened));
        const QString id = ShowOne(*window, "c1", "Click me");
        QVERIFY(!id.isEmpty());

        const ScopedEnv unset(TOKEN_VARIABLE, std::nullopt);
        window->Notifier->Click(id, "token-1");
        QTRY_COMPARE_WITH_TIMEOUT(window->Activations.size(), size_t{1},
                                  TIMEOUT_MS);
        // The token is the environment of that requestActivate only.
        QCOMPARE(window->Activations[0].Token, "token-1");
        QVERIFY(!qEnvironmentVariableIsSet(TOKEN_VARIABLE));
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), size_t{1}, TIMEOUT_MS);
        QCOMPARE(opened[0].toObject(),
                 (QJsonObject{{"agent", AGENT}, {"id", "c1"}}));

        // The notification is spent: a second click only raises. A click on
        // one that names no session (the test of the plugin) is the barrier.
        window->Notifier->Click(id);
        QVERIFY(Test());
        QTRY_COMPARE_WITH_TIMEOUT(window->Notifier->Calls.size(), size_t{2},
                                  TIMEOUT_MS);
        window->Notifier->Click(window->Notifier->Calls[1].Id);
        QTRY_COMPARE_WITH_TIMEOUT(window->Activations.size(), size_t{3},
                                  TIMEOUT_MS);
        QCOMPARE(window->Activations[1].Token, QString());
        QCOMPARE(window->Activations[2].Token, QString());
        QCOMPARE(opened.size(), size_t{1});
    }

    void AClickFromAnotherThreadReachesTheWindowInTheGuiThread() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        std::vector<QJsonValue> opened;
        QVERIFY(RegisterOpen(*window, opened));
        const QString id = ShowOne(*window, "t1", "From a thread");
        QVERIFY(!id.isEmpty());

        // As the notification center of macOS would, were the notifier not to
        // hand the click over: the Host refuses calls from a thread that is not
        // the GUI thread, so the click must be queued to it.
        RecordingNotifier* notifier = window->Notifier.get();
        std::thread([notifier, id] { notifier->Click(id, "token-t"); }).join();
        QTRY_COMPARE_WITH_TIMEOUT(window->Activations.size(), size_t{1},
                                  TIMEOUT_MS);
        QCOMPARE(window->Activations[0].Token, "token-t");
        QVERIFY(window->Activations[0].InGuiThread);
        QTRY_COMPARE_WITH_TIMEOUT(opened.size(), size_t{1}, TIMEOUT_MS);
    }

    void AClickAfterTheHostIsClosedOrTheControllerIsGoneTouchesNothing() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        std::vector<QJsonValue> opened;
        QVERIFY(RegisterOpen(*window, opened));
        const QString first = ShowOne(*window, "h1", "First");
        const QString second = ShowOne(*window, "h2", "Second");
        QVERIFY(!first.isEmpty() && !second.isEmpty());

        // The window closes the host before shutdown of the plugin: the calls
        // of the controller are refused, and refused at once.
        window->Host->Close();
        window->Notifier->Click(first, "token-closed");
        // The click is queued to the GUI thread; the barrier is an event of the
        // same queue, put after it.
        QVERIFY(Barrier(*window));
        QVERIFY(window->Activations.empty());
        QVERIFY(opened.empty());

        // Shutdown deletes the controller, then the notifier: a click that the
        // notifier still emits has nobody to reach.
        window->Notifications.reset();
        window->Notifier->Click(second, "token-gone");
        QVERIFY(Barrier(*window));
        QVERIFY(window->Activations.empty());
        QVERIFY(opened.empty());
    }

    // What the library cannot do it says in the log of its plugin, as a
    // third-party plugin does through its host, not in Qt's log straight.
    void TheWarningsOfTheLibraryAreInTheLogOfThePlugin() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        const QString id = ShowOne(*window, "l1", "Log me");
        QVERIFY(!id.isEmpty());

        WarningCapture capture;
        // sessions.open is registered by nobody here: the open is refused.
        window->Notifier->Click(id, "token-log");
        QTRY_VERIFY_WITH_TIMEOUT(!capture.Lines.isEmpty(), TIMEOUT_MS);
        QVERIFY2(capture.Lines.first().startsWith(
                     QStringLiteral("%1: cannot open the session of a "
                                    "notification: ")
                         .arg(PLUGIN_CATEGORY)),
                 qPrintable(capture.Lines.first()));

        // A controller over a host that is closed cannot subscribe.
        capture.Lines.clear();
        window->Host->Close();
        FocusMemory memory;
        {
            const WindowNotifications refused(*window->Sdk, *window->Notifier,
                                              window->Id, memory);
        }
        QCOMPARE(capture.Lines,
                 (QStringList{QStringLiteral("%1: desktop notifications are "
                                             "off: cannot subscribe")
                                  .arg(PLUGIN_CATEGORY)}));
    }

    void AnAnswerThatComesAfterTheControllerIsGoneDoesNothing() {
        QVERIFY(Start());
        const auto window = OpenFocused();
        QVERIFY(window);
        // A listener of the same event, subscribed after the controller's: it
        // runs after it, when the controller has asked window.shownSessions
        // and has not been answered, and deletes the controller.
        bool deleted = false;
        QVERIFY(window->Api->Dispatch()
                    .Subscribe("notifications.show", window->Surface.get(),
                               [&](const QString&, const QJsonValue&) {
                                   window->Notifications.reset();
                                   deleted = true;
                               })
                    .has_value());
        QVERIFY(Test());
        QTRY_VERIFY_WITH_TIMEOUT(deleted, TIMEOUT_MS);
        // The answers of the host come in the order of the calls, from the
        // queue of its context: a call of the window's own method through the
        // same host, made now, is answered after the controller's.
        bool answered = false;
        QVERIFY(window->Sdk->Call("window.get", {}, [&answered](sdk::Reply) {
            answered = true;
        }) != 0);
        QTRY_VERIFY_WITH_TIMEOUT(answered, TIMEOUT_MS);
        QVERIFY(window->Notifier->Calls.empty());
    }
};

QTEST_MAIN(WindowNotificationsTest)
#include "window_notifications_test.moc"
