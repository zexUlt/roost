// The window's own methods of the dispatcher (src/roost/window_methods.hpp:
// window.get, window.shownSessions, window.raise and the event window.changed)
// and the local events of the bus under them (BusService::Emit): the real
// roostd with a fixture backend, and windows of the real code, each on a
// connection of its own, over a Quick window of the offscreen platform.

#include <QJSValue>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPointer>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>
#include <QWindow>

#include <memory>
#include <vector>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/rpc_client.hpp"
#include "helpers/roostd_process.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/terminal_item.hpp"
#include "roost/window_methods.hpp"

using namespace roost;
using namespace roost::api_test;
using roost::testing::RoostdProcess;
using roost::testing::ScopedEnv;

// The static plugin of module Roost.Api, linked into this executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

const char* const TOKEN_VARIABLE = "XDG_ACTIVATION_TOKEN";

QJsonObject State(bool focused, bool connected) {
    return {{"focused", focused}, {"connected", connected}};
}

// What a listener of the window heard.
struct Heard {
    QString Pattern;
    QString Name;
    QJsonValue Payload;
};

// One window of the real code: a connection of its own (if it is given a
// socket), the methods of the window over a Quick window, and what its
// listeners hear.
struct Window {
    explicit Window(const QString& socket = {},
                    WindowMethods::Activator activate = {})
        : Api(std::make_unique<api::Api>()),
          Surface(std::make_unique<QQuickWindow>()) {
        Surface->resize(200, 100);
        Methods = std::make_unique<WindowMethods>(*Api, *Surface,
                                                  std::move(activate));
        if (!socket.isEmpty()) {
            Api->Connect(socket);
        }
    }

    ~Window() {
        Methods.reset();
        Child.reset();
        Other.reset();
        Surface.reset();
        Api.reset();
    }

    // A listener of the pattern that records what it hears.
    bool Listen(const QString& pattern) {
        return Api->Dispatch()
            .Subscribe(pattern, Surface.get(),
                       [this, pattern](const QString& name,
                                       const QJsonValue& payload) {
                           Events.push_back({pattern, name, payload});
                       })
            .has_value();
    }

    // What the listeners of `pattern` heard under the name.
    std::vector<Heard> Of(const QString& pattern, const QString& name) const {
        std::vector<Heard> found;
        for (const Heard& heard : Events) {
            if (heard.Pattern == pattern && heard.Name == name) {
                found.push_back(heard);
            }
        }
        return found;
    }

    // The payloads of the window.changed that a listener of exactly that
    // event heard.
    QList<QJsonObject> Changes() const {
        QList<QJsonObject> payloads;
        for (const Heard& heard : Of("window.changed", "window.changed")) {
            payloads.append(heard.Payload.toObject());
        }
        return payloads;
    }

    rpc::Result Call(const QString& method, const QJsonValue& params = {}) {
        const QFuture<rpc::Result> future =
            Api->Dispatch().Call(method, params, Surface.get());
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // Shows the window, without the focus.
    bool Show() {
        Surface->show();
        return QTest::qWaitForWindowExposed(Surface.get());
    }

    // Shows the window and gives it the focus.
    bool Focus() {
        Surface->show();
        return QTest::qWaitForWindowExposed(Surface.get()) &&
               (Surface->requestActivate(),
                QTest::qWaitForWindowActive(Surface.get()));
    }

    // The focus goes to a window that is not this one (the settings window,
    // another application).
    bool LoseFocus() {
        Other = std::make_unique<QWindow>();
        Other->resize(100, 100);
        Other->show();
        return QTest::qWaitForWindowExposed(Other.get()) &&
               (Other->requestActivate(),
                QTest::qWaitForWindowActive(Other.get())) &&
               !Surface->isActive();
    }

    // The focus goes to a window that is a child of this one.
    bool FocusChild() {
        Child = std::make_unique<QWindow>(Surface.get());
        Child->resize(50, 50);
        Child->show();
        return QTest::qWaitForWindowExposed(Child.get()) &&
               (Child->requestActivate(),
                QTest::qWaitFor(
                    [this] {
                        return QGuiApplication::focusWindow() == Child.get();
                    },
                    TIMEOUT_MS));
    }

    // A terminal that shows the session, as the terminal panel has one.
    TerminalItem* Terminal(QQuickItem* parent, const QString& agent,
                           const QString& id) {
        auto* terminal = new TerminalItem(parent);
        terminal->setParentItem(parent);
        terminal->setSize(QSizeF(100, 50));
        if (!agent.isEmpty()) {
            terminal->setProperty("session",
                                  QVariantMap{{"agent", agent}, {"id", id}});
        }
        return terminal;
    }

    std::unique_ptr<api::Api> Api;
    std::unique_ptr<QQuickWindow> Surface;
    std::unique_ptr<WindowMethods> Methods;
    std::unique_ptr<QWindow> Other;
    std::unique_ptr<QWindow> Child;
    std::vector<Heard> Events;
};

QJsonObject Sessions(const QJsonArray& sessions) {
    return {{"sessions", sessions}};
}

QJsonObject Ref(const QString& agent, const QString& id) {
    return {{"agent", agent}, {"id", id}};
}

const char* const QML = R"(
import QtQml
import Roost.Api

QtObject {
    id: root
    property var got: []
    property var heard: []

    function get() {
        Roost.call("window.get", undefined, function (e, r) {
            got.push(JSON.stringify({err: e, res: r}))
            gotChanged()
        })
    }
    function watch() {
        Roost.bus.subscribe("window.changed", root, function (name, payload) {
            heard.push(JSON.stringify({name: name, payload: payload}))
            heardChanged()
        })
    }
}
)";

}  // namespace

class WindowMethodsTest : public QObject {
    Q_OBJECT

private:
    bool Start() {
        Roostd_ = std::make_unique<RoostdProcess>();
        return Roostd_->IsValid() &&
               Roostd_->AddFixturePlugin("fix", FIXTURE_BACKEND_PATH) &&
               Roostd_->Start(ROOSTD_PATH) && ConnectClient();
    }

    // The test's own client of the running roostd.
    bool ConnectClient() {
        Client_ = std::make_unique<RpcClient>();
        const QFuture<rpc::Result> hello =
            Client_->Connect(Roostd_->SocketPath());
        return WaitFor(hello) && hello.result();
    }

    rpc::Result ClientCall(const QString& method, const QJsonValue& params) {
        const QFuture<rpc::Result> future = Client_->Request(method, params);
        if (!WaitFor(future)) {
            return std::unexpected(rpc::Error{.Message = "timed out"});
        }
        return future.result();
    }

    // A window whose connection is up and which listens for window.changed;
    // what it said while connecting is forgotten.
    std::unique_ptr<Window> OpenConnected() {
        auto window = std::make_unique<Window>(Roostd_->SocketPath());
        [&] {
            QVERIFY(window->Listen("window.changed"));
            QTRY_VERIFY_WITH_TIMEOUT(window->Api->IsConnected(), TIMEOUT_MS);
        }();
        if (QTest::currentTestFailed()) {
            return nullptr;
        }
        window->Events.clear();
        return window;
    }

    static QJsonObject Get(Window& window) {
        const rpc::Result got = window.Call("window.get");
        return got ? got->toObject() : QJsonObject{{"error", Why(got)}};
    }

    // The messages that roostd sent the fixture backend and that are no
    // command: the answers to what it asked and the events it is subscribed
    // to.
    QJsonArray BackendReceived() {
        const rpc::Result received = ClientCall(
            "commands.run", QJsonObject{{"command", "fixture.received"}});
        return received ? received->toArray() : QJsonArray();
    }

    // Waits until what the backend has received satisfies the predicate.
    template <typename TPredicate>
    bool BackendReceives(TPredicate predicate) {
        QDeadlineTimer deadline(TIMEOUT_MS);
        while (!deadline.hasExpired()) {
            if (predicate(BackendReceived())) {
                return true;
            }
            QTest::qWait(50);
        }
        return false;
    }

    static bool HasEvent(const QJsonArray& received, const QString& name) {
        for (const QJsonValue& message : received) {
            const QJsonObject object = message.toObject();
            if (object.value("method") == "bus.event" &&
                object.value("params").toObject().value("name") == name) {
                return true;
            }
        }
        return false;
    }

    std::unique_ptr<RoostdProcess> Roostd_;
    std::unique_ptr<RpcClient> Client_;

private slots:
    void cleanup() {
        Client_.reset();
        Roostd_.reset();
    }

    void TheFocusOfTheMainWindowIsGotAndSaid() {
        QVERIFY(Start());
        const auto window = OpenConnected();
        QVERIFY(window);
        QCOMPARE(Get(*window), State(false, true));

        QVERIFY(window->Focus());
        QCOMPARE(Get(*window), State(true, true));
        QVERIFY(window->LoseFocus());
        QCOMPARE(Get(*window), State(false, true));
        QVERIFY(window->Focus());
        QCOMPARE(Get(*window), State(true, true));
        // The focus in a child window of the main one is not the main
        // window's.
        QVERIFY(window->FocusChild());
        QCOMPARE(Get(*window), State(false, true));

        // One event for each change, and none for what did not change.
        const QList<QJsonObject> expected{State(true, true), State(false, true),
                                          State(true, true),
                                          State(false, true)};
        QCOMPARE(window->Changes(), expected);
    }

    void TheConnectionIsSaidAfterTheListenersAreSubscribedAgain() {
        QVERIFY(Start());
        const auto window = OpenConnected();
        QVERIFY(window);
        QVERIFY(window->Listen("test.after"));
        // When the window hears that it is connected again it publishes an
        // event that its own listener hears only if roostd has the
        // subscription by then: the Connected of the Api, which window.changed
        // follows, comes after the bus has subscribed again.
        QVERIFY(window->Api->Dispatch()
                    .Subscribe("window.changed", window->Surface.get(),
                               [&window = *window](const QString& /*name*/,
                                                   const QJsonValue& payload) {
                                   if (payload.toObject().value("connected") ==
                                       true) {
                                       window.Api->Bus()
                                           .Publish("test.after", QJsonValue())
                                           .then(window.Surface.get(),
                                                 [](const rpc::Result&) {});
                                   }
                               })
                    .has_value());

        QVERIFY(Roostd_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window->Api->IsConnected(), TIMEOUT_MS);
        QCOMPARE(window->Changes(), (QList<QJsonObject>{State(false, false)}));
        QCOMPARE(Get(*window), State(false, false));
        // Said with no connection too.
        QVERIFY(window->Focus());
        QCOMPARE(window->Changes().last(), State(true, false));

        Client_.reset();
        QVERIFY(Roostd_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(window->Api->IsConnected(), TIMEOUT_MS);
        QCOMPARE(window->Changes().last(), State(true, true));
        QCOMPARE(Get(*window), State(true, true));
        QTRY_COMPARE_WITH_TIMEOUT(window->Of("test.after", "test.after").size(),
                                  size_t{1}, TIMEOUT_MS);
    }

    void WindowEventsAreHeardInTheOrderOfSubscriptionAndAreNotRoostds() {
        QVERIFY(Start());
        // The backend of the fixture plugin is subscribed at roostd to the
        // events of the window, and to a barrier.
        const rpc::Result subscribed = ClientCall(
            "commands.run",
            QJsonObject{
                {"command", "fixture.notify"},
                {"args",
                 QJsonArray{
                     QJsonObject{
                         {"jsonrpc", "2.0"},
                         {"id", 101},
                         {"method", "bus.subscribe"},
                         {"params", QJsonObject{{"pattern", "window.*"}}}},
                     QJsonObject{
                         {"jsonrpc", "2.0"},
                         {"id", 102},
                         {"method", "bus.subscribe"},
                         {"params", QJsonObject{{"pattern", "test.*"}}}}}}});
        QVERIFY2(subscribed, qPrintable(Why(subscribed)));
        QVERIFY(BackendReceives(
            [](const QJsonArray& received) { return received.size() >= 2; }));

        Window window(Roostd_->SocketPath());
        QVERIFY(window.Listen("window.*"));
        QVERIFY(window.Listen("*"));
        QVERIFY(window.Listen("window.changed"));
        QVERIFY(window.Listen("other.*"));
        QTRY_VERIFY_WITH_TIMEOUT(window.Api->IsConnected(), TIMEOUT_MS);
        window.Events.clear();

        QVERIFY(window.Focus());
        QStringList patterns;
        for (const Heard& heard : window.Events) {
            if (heard.Name.startsWith("window.")) {
                patterns.append(heard.Pattern);
                QCOMPARE(heard.Name, "window.changed");
                QCOMPARE(heard.Payload.toObject(), State(true, true));
            }
        }
        QCOMPARE(patterns, (QStringList{"window.*", "*", "window.changed"}));

        // The barrier goes to roostd on the connection that would have carried
        // the event of the window: nothing before it was published.
        window.Api->Bus()
            .Publish("test.barrier", QJsonValue())
            .then(window.Surface.get(), [](const rpc::Result&) {});
        QVERIFY(BackendReceives([](const QJsonArray& received) {
            return HasEvent(received, "test.barrier");
        }));
        for (const QJsonValue& message : BackendReceived()) {
            QVERIFY2(!message.toObject()
                          .value("params")
                          .toObject()
                          .value("name")
                          .toString()
                          .startsWith("window."),
                     "roostd had an event of the window");
        }
    }

    void WindowPatternsAreNotAskedOfRoostd() {
        QVERIFY(Start());
        Window window(Roostd_->SocketPath());
        QVERIFY(window.Listen("window.*"));
        QVERIFY(window.Listen("window.fromRoostd"));
        // `*` is asked: it hears what roostd says, whatever the name.
        QVERIFY(window.Listen("*"));
        QVERIFY(window.Listen("test.after"));
        QTRY_VERIFY_WITH_TIMEOUT(window.Api->IsConnected(), TIMEOUT_MS);

        // The barrier: roostd answers this publish after every request that the
        // window sent before it on the same connection, the subscriptions
        // among them. Roostd that was asked of a window pattern has it by then,
        // and says what is published next to it.
        const auto barrier = [&] {
            const QFuture<rpc::Result> ready =
                window.Api->Bus().Publish("test.ready", QJsonValue());
            QVERIFY(WaitFor(ready));
            QVERIFY2(ready.result(), qPrintable(Why(ready.result())));
        };
        const auto publishTwice = [&](int round) {
            barrier();
            if (QTest::currentTestFailed()) {
                return;
            }
            const rpc::Result first = ClientCall(
                "bus.publish",
                QJsonObject{{"name", "window.fromRoostd"}, {"payload", round}});
            const rpc::Result second = ClientCall(
                "bus.publish",
                QJsonObject{{"name", "test.after"}, {"payload", round}});
            QVERIFY2(first && second, "publish failed");
            // The second comes after the first for every listener of roostd.
            QTRY_COMPARE_WITH_TIMEOUT(
                window.Of("test.after", "test.after").size(),
                static_cast<size_t>(round), TIMEOUT_MS);
            QCOMPARE(window.Of("*", "window.fromRoostd").size(),
                     static_cast<size_t>(round));
            QCOMPARE(window.Of("window.*", "window.fromRoostd").size(),
                     size_t{0});
            QCOMPARE(window.Of("window.fromRoostd", "window.fromRoostd").size(),
                     size_t{0});
        };
        publishTwice(1);
        if (QTest::currentTestFailed()) {
            return;
        }

        // The same after the connection is back and the listeners ask again.
        QVERIFY(Roostd_->Stop());
        QTRY_VERIFY_WITH_TIMEOUT(!window.Api->IsConnected(), TIMEOUT_MS);
        Client_.reset();
        QVERIFY(Roostd_->Start(ROOSTD_PATH));
        QTRY_VERIFY_WITH_TIMEOUT(window.Api->IsConnected(), TIMEOUT_MS);
        QVERIFY(ConnectClient());
        publishTwice(2);
    }

    void WindowEventsAreSaidWithNoConnectionAndOnlyUnderTheRoot() {
        Window window;
        QVERIFY(window.Listen("window.*"));
        QVERIFY(window.Listen("*"));
        QVERIFY(!window.Api->IsConnected());

        QVERIFY(window.Api->Bus().Emit("window.x", QJsonValue(1)));
        QCOMPARE(window.Events.size(), size_t{2});
        QCOMPARE(window.Events[0].Pattern, "window.*");
        QCOMPARE(window.Events[1].Pattern, "*");
        QCOMPARE(window.Events[1].Payload, QJsonValue(1));
        // Not under the root of the window, or not a name.
        QVERIFY(!window.Api->Bus().Emit("session.opened", QJsonValue()));
        QVERIFY(!window.Api->Bus().Emit("windowed.x", QJsonValue()));
        QVERIFY(!window.Api->Bus().Emit("window.", QJsonValue()));
        QVERIFY(!window.Api->Bus().Emit("window.a b", QJsonValue()));
        QCOMPARE(window.Events.size(), size_t{2});

        QCOMPARE(Get(window), State(false, false));
        QVERIFY(window.Focus());
        QCOMPARE(window.Of("window.*", "window.changed").size(), size_t{1});
        QCOMPARE(window.Of("window.*", "window.changed")[0].Payload.toObject(),
                 State(true, false));
    }

    void TheSessionsOfTheVisibleTerminalsAreListed() {
        Window window;
        QVERIFY(window.Show());
        QQuickItem* const root = window.Surface->contentItem();
        QCOMPARE(window.Call("window.shownSessions").value(),
                 QJsonValue(Sessions({})));

        window.Terminal(root, "claude", "a");
        // Not visible, and with no session: not listed.
        window.Terminal(root, "claude", "hidden")->setVisible(false);
        window.Terminal(root, {}, {});
        // The same session in two terminals: once.
        window.Terminal(root, "claude", "a");
        // Nested in an item of the tree: listed, in the order of the tree.
        auto* group = new QQuickItem(root);
        group->setParentItem(root);
        window.Terminal(group, "codex", "b");
        // Below an item that is not visible: not listed.
        auto* closed = new QQuickItem(root);
        closed->setParentItem(root);
        window.Terminal(closed, "claude", "closed");
        closed->setVisible(false);

        const rpc::Result listed = window.Call("window.shownSessions");
        QVERIFY2(listed, qPrintable(Why(listed)));
        QCOMPARE(*listed,
                 QJsonValue(Sessions({Ref("claude", "a"), Ref("codex", "b")})));
    }

    void RaiseMakesTheWindowActive() {
        Window window;
        QVERIFY(window.Focus());
        QVERIFY(window.LoseFocus());
        const ScopedEnv unset(TOKEN_VARIABLE, std::nullopt);

        // The offscreen platform cannot raise, and says so.
        QTest::ignoreMessage(QtWarningMsg,
                             "This plugin does not support raise()");
        const rpc::Result raised = window.Call("window.raise");
        QVERIFY2(raised, qPrintable(Why(raised)));
        QVERIFY(raised->isNull());
        QVERIFY(QTest::qWaitForWindowActive(window.Surface.get()));

        // With a token: answered the same, and the variable is not left set.
        QVERIFY(window.LoseFocus());
        QTest::ignoreMessage(QtWarningMsg,
                             "This plugin does not support raise()");
        const rpc::Result withToken =
            window.Call("window.raise", QJsonObject{{"activationToken", "t"}});
        QVERIFY2(withToken, qPrintable(Why(withToken)));
        QVERIFY(withToken->isNull());
        QVERIFY(QTest::qWaitForWindowActive(window.Surface.get()));
        QVERIFY(!qEnvironmentVariableIsSet(TOKEN_VARIABLE));
    }

    void ARaiseTokenThatIsNotAStringIsInvalidParams() {
        Window window;
        for (const QJsonValue& token :
             {QJsonValue(5), QJsonValue(true), QJsonValue(QJsonObject{})}) {
            const rpc::Result raised = window.Call(
                "window.raise", QJsonObject{{"activationToken", token}});
            QVERIFY(!raised);
            QCOMPARE(raised.error().Code,
                     static_cast<int>(rpc::EErrorCode::InvalidParams));
        }
    }

    void TheActivationTokenIsTheVariableInsideTheCallOnly() {
        {
            const ScopedEnv unset(TOKEN_VARIABLE, std::nullopt);
            QByteArray inside;
            WithActivationToken("abc",
                                [&] { inside = qgetenv(TOKEN_VARIABLE); });
            QCOMPARE(inside, "abc");
            QVERIFY(!qEnvironmentVariableIsSet(TOKEN_VARIABLE));
        }
        {
            // No token: the environment is left alone.
            const ScopedEnv set(TOKEN_VARIABLE, QByteArray("before"));
            QByteArray inside;
            WithActivationToken({}, [&] { inside = qgetenv(TOKEN_VARIABLE); });
            QCOMPARE(inside, "before");
            QCOMPARE(qgetenv(TOKEN_VARIABLE), "before");
        }
        {
            // A token over one that was set: the old value comes back.
            const ScopedEnv set(TOKEN_VARIABLE, QByteArray("before"));
            QByteArray inside;
            WithActivationToken("abc",
                                [&] { inside = qgetenv(TOKEN_VARIABLE); });
            QCOMPARE(inside, "abc");
            QVERIFY(qEnvironmentVariableIsSet(TOKEN_VARIABLE));
            QCOMPARE(qgetenv(TOKEN_VARIABLE), "before");
        }
    }

    void RaiseGivesTheActivationTheTokenOfTheCall() {
        const ScopedEnv unset(TOKEN_VARIABLE, std::nullopt);
        QList<QByteArray> seen;
        QList<bool> wasSet;
        const QQuickWindow* activated = nullptr;
        Window window({}, [&](QQuickWindow& target) {
            activated = &target;
            seen.append(qgetenv(TOKEN_VARIABLE));
            wasSet.append(qEnvironmentVariableIsSet(TOKEN_VARIABLE));
        });

        const rpc::Result withToken =
            window.Call("window.raise", QJsonObject{{"activationToken", "t1"}});
        QVERIFY2(withToken, qPrintable(Why(withToken)));
        QCOMPARE(activated, window.Surface.get());
        // Without one the activation sees no variable.
        const rpc::Result without = window.Call("window.raise");
        QVERIFY2(without, qPrintable(Why(without)));
        QCOMPARE(seen, (QList<QByteArray>{"t1", ""}));
        QCOMPARE(wasSet, (QList<bool>{true, false}));
        QVERIFY(!qEnvironmentVariableIsSet(TOKEN_VARIABLE));
    }

    void TheMethodsLeaveTheDispatcherWithTheObject() {
        Window window;
        const QStringList names{"window.get", "window.shownSessions",
                                "window.raise"};
        for (const QString& name : names) {
            QVERIFY(window.Api->Dispatch().Methods().contains(name));
        }

        // What a plugin that calls while the window goes down gets: an
        // answer, not a call of a destroyed object.
        window.Methods.reset();
        for (const QString& name : names) {
            QVERIFY(!window.Api->Dispatch().Methods().contains(name));
            const rpc::Result answer = window.Call(name);
            QVERIFY(!answer);
            QCOMPARE(answer.error().Code,
                     static_cast<int>(rpc::EErrorCode::MethodNotFound));
        }

        // The names are free again.
        window.Methods =
            std::make_unique<WindowMethods>(*window.Api, *window.Surface);
        QCOMPARE(Get(window), State(false, false));
    }

    void AChangeMadeInsideAListenerIsSaidAfterItReturns() {
        Window window;
        QStringList trace;
        bool changed = false;
        QVERIFY(
            window.Api->Dispatch()
                .Subscribe(
                    "window.changed", window.Surface.get(),
                    [&](const QString& /*name*/, const QJsonValue& payload) {
                        const bool focused =
                            payload.toObject().value("focused").toBool();
                        trace.append(QStringLiteral("in:%1").arg(focused));
                        if (focused && !std::exchange(changed, true)) {
                            // The window closes, and the focus with it:
                            // the next change comes while this listener
                            // still runs.
                            window.Surface->destroy();
                            QCOMPARE(QGuiApplication::focusWindow(),
                                     static_cast<QWindow*>(nullptr));
                            emit qGuiApp->focusWindowChanged(nullptr);
                        }
                        trace.append(QStringLiteral("out:%1").arg(focused));
                    })
                .has_value());
        QVERIFY(window.Listen("window.changed"));

        // Not Focus(): the window is destroyed once it has the focus, which
        // showing it gives it.
        window.Surface->show();
        QTRY_COMPARE_WITH_TIMEOUT(window.Changes().size(), 2, TIMEOUT_MS);
        QCOMPARE(window.Changes(),
                 (QList<QJsonObject>{State(true, false), State(false, false)}));
        QCOMPARE(trace, (QStringList{"in:1", "out:1", "in:0", "out:0"}));
    }

    void ASessionIsNotShownWhileTheWindowIsHiddenOrMinimized() {
        Window window;
        QVERIFY(window.Show());
        window.Terminal(window.Surface->contentItem(), "claude", "a");
        const QJsonValue shown = Sessions({Ref("claude", "a")});
        const QJsonValue none = Sessions({});
        QCOMPARE(window.Call("window.shownSessions").value(), shown);

        window.Surface->showMinimized();
        QTRY_COMPARE_WITH_TIMEOUT(window.Surface->visibility(),
                                  QWindow::Minimized, TIMEOUT_MS);
        QCOMPARE(window.Call("window.shownSessions").value(), none);

        window.Surface->showNormal();
        QTRY_COMPARE_WITH_TIMEOUT(window.Surface->visibility(),
                                  QWindow::Windowed, TIMEOUT_MS);
        QCOMPARE(window.Call("window.shownSessions").value(), shown);

        window.Surface->hide();
        QVERIFY(!window.Surface->isVisible());
        QCOMPARE(window.Call("window.shownSessions").value(), none);
    }

    void PublishingAnEventOfTheWindowIsInvalidParams() {
        QVERIFY(Start());
        const auto window = OpenConnected();
        QVERIFY(window);
        for (const QString& name : {"window.x", "window.changed"}) {
            const rpc::Result refused =
                window->Call("bus.publish", QJsonObject{{"name", name}});
            QVERIFY(!refused);
            QCOMPARE(refused.error().Code,
                     static_cast<int>(rpc::EErrorCode::InvalidParams));
        }
        // Another name goes to roostd as before.
        const rpc::Result published =
            window->Call("bus.publish", QJsonObject{{"name", "windows.x"}});
        QVERIFY2(published, qPrintable(Why(published)));
    }

    void TheMethodsOfTheWindowAreReachedFromQml() {
        QVERIFY(Start());
        const auto window = OpenConnected();
        QVERIFY(window);
        QQmlEngine engine;
        auto* singleton =
            engine.singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        singleton->setApi(*window->Api);
        QQmlComponent component(&engine);
        component.setData(QML, QUrl());
        const std::unique_ptr<QObject> page(component.create());
        QVERIFY2(page, qPrintable(component.errorString()));
        QJSEngine::setObjectOwnership(page.get(), QJSEngine::CppOwnership);
        QJSValue self = engine.newQObject(page.get());
        const auto records = [&](const char* property) {
            QList<QJsonObject> list;
            const QJSValue array = self.property(property);
            for (quint32 i = 0; i < array.property("length").toUInt(); ++i) {
                list.append(QJsonDocument::fromJson(
                                array.property(i).toString().toUtf8())
                                .object());
            }
            return list;
        };

        self.property("watch").callWithInstance(self);
        self.property("get").callWithInstance(self);
        QTRY_COMPARE_WITH_TIMEOUT(records("got").size(), 1, TIMEOUT_MS);
        QCOMPARE(records("got")[0].value("err"), QJsonValue());
        QCOMPARE(records("got")[0].value("res"),
                 QJsonValue(State(false, true)));

        QVERIFY(window->Focus());
        QTRY_COMPARE_WITH_TIMEOUT(records("heard").size(), 1, TIMEOUT_MS);
        QCOMPARE(records("heard")[0].value("name"), "window.changed");
        QCOMPARE(records("heard")[0].value("payload"),
                 QJsonValue(State(true, true)));
        self.property("get").callWithInstance(self);
        QTRY_COMPARE_WITH_TIMEOUT(records("got").size(), 2, TIMEOUT_MS);
        QCOMPARE(records("got")[1].value("res"), QJsonValue(State(true, true)));
    }
};

QTEST_MAIN(WindowMethodsTest)
#include "window_methods_test.moc"
