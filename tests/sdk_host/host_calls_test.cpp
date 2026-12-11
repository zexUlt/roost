// The roost_host of a native plugin over the API of a window (src/sdk_host/
// host.hpp): the real roostd with a fixture backend, windows of the real code
// (the dispatcher, the bus and the window's own methods), and the table that
// the plugin gets, called as C calls it. Every rule of the lifetimes in
// sdk/include/roost/plugin.h has its case.

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QTest>
#include <QThread>
#include <QtLogging>

#include <algorithm>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/rpc.hpp"
#include "helpers/roostd_process.hpp"
#include "roost/window_methods.hpp"
#include "sdk_host/host.hpp"
#include "sdk_host/native_library.hpp"

using namespace roost;
using namespace roost::api_test;
using roost::sdk_host::Host;
using roost::sdk_host::NativeLibrary;
using roost::sdk_host::NativeSpec;
using roost::testing::RoostdProcess;

namespace {

constexpr int METHOD_NOT_FOUND =
    static_cast<int>(rpc::EErrorCode::MethodNotFound);
constexpr int INVALID_PARAMS = static_cast<int>(rpc::EErrorCode::InvalidParams);

// What a callback of call saw.
struct Answer {
    int Runs = 0;
    bool InsideCall = false;
    bool Failed = false;
    int Code = 0;
    QByteArray Message;
    QByteArray Result;
    QThread* Thread = nullptr;
};

// True while a call of the table is on the stack: a callback that sees it set
// ran inside the call.
bool IN_CALL = false;

void OnAnswer(void* user, const char* result, size_t resultSize,
              const roost_error* error) {
    auto* answer = static_cast<Answer*>(user);
    ++answer->Runs;
    answer->InsideCall = IN_CALL;
    answer->Thread = QThread::currentThread();
    if (error != nullptr) {
        answer->Failed = result == nullptr;
        answer->Code = error->code;
        answer->Message = error->message;
    } else {
        answer->Failed = false;
        answer->Result = QByteArray(result, static_cast<qsizetype>(resultSize));
    }
}

// What a subscription heard.
struct Heard {
    QByteArray Name;
    QByteArray Payload;
    QThread* Thread;
};

struct Listener {
    std::vector<Heard> Events;
    // Runs inside the callback.
    std::function<void()> Inside;
};

void OnEvent(void* user, const char* name, const char* payload,
             size_t payloadSize) {
    auto* listener = static_cast<Listener*>(user);
    listener->Events.push_back(
        {QByteArray(name),
         QByteArray(payload, static_cast<qsizetype>(payloadSize)),
         QThread::currentThread()});
    if (listener->Inside) {
        listener->Inside();
    }
}

struct Counter {
    std::atomic<int> Runs{0};
    std::atomic<QThread*> LastThread{nullptr};
    std::vector<int> Order;
    std::mutex OrderMutex;
};

void OnPost(void* user) {
    auto* counter = static_cast<Counter*>(user);
    counter->LastThread = QThread::currentThread();
    ++counter->Runs;
}

struct Numbered {
    Counter* Of;
    int Number;
};

void OnNumbered(void* user) {
    auto* numbered = static_cast<Numbered*>(user);
    OnPost(numbered->Of);
    const std::scoped_lock lock(numbered->Of->OrderMutex);
    numbered->Of->Order.push_back(numbered->Number);
}

QJsonObject StateChanged(const QString& id, const QString& state) {
    return {
        {"jsonrpc", "2.0"},
        {"method", "session.stateChanged"},
        {"params",
         QJsonObject{{"agent", "fixture-agent"},
                     {"session", QJsonObject{{"id", id}, {"state", state}}}}}};
}

QJsonValue Parse(const QByteArray& text) {
    const QJsonDocument document = QJsonDocument::fromJson("[" + text + "]");
    return document.array().at(0);
}

// One window of the real code: its own connection, its dispatcher with the
// methods of the window over a Quick window.
struct Window {
    explicit Window(const QString& socket)
        : Api(std::make_unique<api::Api>()),
          Surface(std::make_unique<QQuickWindow>()) {
        Surface->resize(200, 100);
        Methods = std::make_unique<WindowMethods>(*Api, *Surface);
        Api->Connect(socket);
    }

    ~Window() {
        Methods.reset();
        Surface.reset();
        Api.reset();
    }

    bool IsReady() const {
        return Api->IsConnected() && Api->Plugins().IsLoaded() &&
               Api->Keymap().IsLoaded();
    }

    std::unique_ptr<api::Api> Api;
    std::unique_ptr<QQuickWindow> Surface;
    std::unique_ptr<WindowMethods> Methods;
};

// The log of a plugin on the C++ wrapper (fixtures/cpp_ok.cpp): every message
// of roost.plugin.<id>, in order; the others go on to the handler of QTest.
QStringList PLUGIN_LINES;
QtMessageHandler PREVIOUS_HANDLER = nullptr;

void CapturePluginLog(QtMsgType type, const QMessageLogContext& context,
                      const QString& message) {
    if (context.category != nullptr &&
        QByteArrayView(context.category).startsWith("roost.plugin.")) {
        PLUGIN_LINES.append(message);
        return;
    }
    PREVIOUS_HANDLER(type, context, message);
}

// What a listener of "cppok.*" heard under one name.
// Installs the capture for the length of one case: the other cases check the
// warnings of the plugin `fixture` with QTest::ignoreMessage, which a handler
// that swallows them would hide.
class PluginLogScope {
public:
    PluginLogScope() {
        PLUGIN_LINES.clear();
        PREVIOUS_HANDLER = qInstallMessageHandler(CapturePluginLog);
    }
    ~PluginLogScope() { qInstallMessageHandler(PREVIOUS_HANDLER); }
    PluginLogScope(const PluginLogScope&) = delete;
    PluginLogScope& operator=(const PluginLogScope&) = delete;
};

QList<QByteArray> PayloadsOf(const Listener& listener, const char* name) {
    QList<QByteArray> payloads;
    for (const Heard& heard : listener.Events) {
        if (heard.Name == name) {
            payloads.append(heard.Payload);
        }
    }
    return payloads;
}

}  // namespace

class HostCallsTest : public QObject {
    Q_OBJECT

private:
    bool Start() {
        Roostd_ = std::make_unique<RoostdProcess>();
        return Roostd_->IsValid() &&
               Roostd_->AddFixturePlugin("fixture", FIXTURE_BACKEND_PATH) &&
               Roostd_->AddQmlPlugin("other", {}, {}) &&
               Roostd_->Start(ROOSTD_PATH);
    }

    std::unique_ptr<Window> OpenWindow() {
        auto window = std::make_unique<Window>(Roostd_->SocketPath());
        const Window& ready = *window;
        if (!QTest::qWaitFor([&ready] { return ready.IsReady(); },
                             TIMEOUT_MS)) {
            return nullptr;
        }
        return window;
    }

    // The call of the table, with the flag that tells a callback inside it.
    static uint64_t Call(const Host& host, const char* method,
                         const QByteArray& payload, Answer* answer) {
        const roost_host& table = host.Table();
        IN_CALL = true;
        const uint64_t id =
            table.call(&table, method, payload.constData(),
                       static_cast<size_t>(payload.size()),
                       answer != nullptr ? &OnAnswer : nullptr, answer);
        IN_CALL = false;
        return id;
    }

    static bool WaitAnswered(const Answer& answer) {
        return QTest::qWaitFor([&answer] { return answer.Runs > 0; },
                               TIMEOUT_MS);
    }

    // A call and its answer.
    static Answer Ask(const Host& host, const char* method,
                      const QByteArray& payload = {}) {
        Answer answer;
        const uint64_t id = Call(host, method, payload, &answer);
        if (id == 0 || !WaitAnswered(answer)) {
            answer.Failed = true;
            answer.Code = id == 0 ? -1 : -2;
        }
        return answer;
    }

    // The barrier: an answer of the same window that comes after what was sent
    // before it. sessions.list always asks roostd, so the subscriptions made
    // before it are in place there when it answers.
    static bool Barrier(const Host& host) {
        Answer answer;
        return Call(host, "sessions.list", {}, &answer) != 0 &&
               WaitAnswered(answer) && !answer.Failed;
    }

    static uint64_t Subscribe(const Host& host, const char* pattern,
                              Listener* listener) {
        const roost_host& table = host.Table();
        return table.subscribe(&table, pattern, &OnEvent, listener);
    }

    static int32_t Publish(const Host& host, const char* name,
                           const QByteArray& payload) {
        const roost_host& table = host.Table();
        return table.publish(&table, name, payload.constData(),
                             static_cast<size_t>(payload.size()));
    }

    std::unique_ptr<RoostdProcess> Roostd_;

private slots:
    void cleanup() { Roostd_.reset(); }

    void EveryMethodOfTheDispatcherAnswersThroughTheTable() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const QJsonObject document{{"pins", QJsonArray{"a"}}};
        // shell.kill needs a shell of this connection to kill.
        const QJsonValue shell =
            Parse(Ask(host, "shell.spawn", R"({"command":["/bin/sleep","60"]})")
                      .Result);
        // The params of each method; a method without a line fails the test,
        // so that a new one is not left unchecked.
        const QMap<QString, QJsonObject> params{
            {"bus.publish", {{"name", "x.y"}, {"payload", 1}}},
            {"commands.run",
             {{"command", "fixture.echo"}, {"args", QJsonArray{1, "two"}}}},
            {"keymap.get", {}},
            {"keymap.resetCommand", {{"command", "fixture.echo"}}},
            {"keymap.setCommand",
             {{"command", "fixture.echo"},
              {"entries", QJsonArray{QJsonObject{{"key", "Ctrl+Alt+Z"}}}}}},
            {"plugins.list", {}},
            {"plugins.reload", {}},
            {"sessions.list", {}},
            {"shell.kill", {{"id", shell.toObject().value("id")}}},
            {"shell.spawn", {{"command", QJsonArray{"/bin/sleep", "60"}}}},
            {"shells.list", {}},
            {"store.get", {{"plugin", "fixture"}}},
            {"store.patch",
             {{"plugin", "fixture"}, {"patch", QJsonObject{{"n", 1}}}}},
            {"store.set", {{"plugin", "fixture"}, {"document", document}}},
            {"window.get", {}},
            {"window.raise", {}},
            {"window.shownSessions", {}},
        };
        const QStringList methods = window->Api->Dispatch().Methods();
        QCOMPARE(QStringList(params.keyBegin(), params.keyEnd()), methods);
        for (const QString& method : methods) {
            const QByteArray method8 = method.toUtf8();
            const Answer answer = Ask(host, method8.constData(),
                                      QJsonDocument(params.value(method))
                                          .toJson(QJsonDocument::Compact));
            QVERIFY2(!answer.Failed,
                     qPrintable(method + ": " + answer.Message));
            QVERIFY2(!answer.InsideCall, qPrintable(method));
            QCOMPARE(answer.Thread, QThread::currentThread());
        }
        // And what they answered.
        QCOMPARE(Parse(Ask(host, "commands.run",
                           QJsonDocument(params["commands.run"]).toJson())
                           .Result),
                 QJsonValue(QJsonArray{1, "two"}));
        QCOMPARE(Parse(Ask(host, "window.get").Result).toObject().keys(),
                 (QStringList{"connected", "focused"}));
        QCOMPARE(Parse(Ask(host, "plugins.list").Result)
                     .toObject()
                     .value("plugins")
                     .toArray()
                     .size(),
                 2);
        // The store follows its own events, not the answer to a write.
        QTRY_COMPARE_WITH_TIMEOUT(
            Parse(Ask(host, "store.get", R"({"plugin":"fixture"})").Result),
            QJsonValue(QJsonObject{{"document", document}}), TIMEOUT_MS);
    }

    void WhatTheDispatcherDoesNotExposeIsMethodNotFound() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        for (const char* method : {"hello", "session.open", "no.such"}) {
            const Answer answer = Ask(host, method);
            QVERIFY2(answer.Failed, method);
            QCOMPARE(answer.Code, METHOD_NOT_FOUND);
            QVERIFY(!answer.Message.isEmpty());
            // A refusal that is known at once is still no callback inside the
            // call.
            QVERIFY2(!answer.InsideCall, method);
            QCOMPARE(answer.Runs, 1);
        }
    }

    void TheCallbackNeverRunsInsideCallAndRunsOnce() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        Answer first;
        Answer second;
        const uint64_t id1 = Call(host, "plugins.list", {}, &first);
        const uint64_t id2 = Call(host, "plugins.list", {}, &second);
        QVERIFY(id1 != 0);
        QVERIFY(id2 != 0);
        QVERIFY(id1 != id2);
        // Nothing before the event loop.
        QCOMPARE(first.Runs, 0);
        QCOMPARE(second.Runs, 0);
        QVERIFY(WaitAnswered(first));
        QVERIFY(WaitAnswered(second));
        QVERIFY(Barrier(host));
        QCOMPARE(first.Runs, 1);
        QCOMPARE(second.Runs, 1);
        QVERIFY(!first.InsideCall);
        QVERIFY(!second.InsideCall);
    }

    void ARefusedCallHasNoCallback() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        Answer answer;
        // No method; a payload that is a null pointer with a size.
        QCOMPARE(table.call(&table, nullptr, nullptr, 0, &OnAnswer, &answer),
                 uint64_t{0});
        QCOMPARE(
            table.call(&table, "plugins.list", nullptr, 3, &OnAnswer, &answer),
            uint64_t{0});
        QVERIFY(Barrier(host));
        QCOMPARE(answer.Runs, 0);
    }

    void BadJsonIsInvalidParamsThroughTheCallback() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        // Not JSON, an unfinished object, and two values.
        for (const char* payload : {"{", "nope", "1,2", "1],[2", " "}) {
            Answer answer;
            QVERIFY2(Call(host, "store.get", payload, &answer) != 0, payload);
            QCOMPARE(answer.Runs, 0);
            QVERIFY2(WaitAnswered(answer), payload);
            QVERIFY2(answer.Failed, payload);
            QCOMPARE(answer.Code, INVALID_PARAMS);
            QVERIFY2(!answer.InsideCall, payload);
        }
        // Bad JSON with no callback is only dropped.
        QVERIFY(Call(host, "store.get", "{", nullptr) != 0);
        QVERIFY(Barrier(host));
    }

    void ThePayloadIsParsedBeforeCallReturns() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        QByteArray payload = R"({"plugin":"fixture"})";
        Answer answer;
        QVERIFY(Call(host, "store.get", payload, &answer) != 0);
        // The memory is the plugin's again at once.
        payload.fill('x');
        QVERIFY(WaitAnswered(answer));
        QVERIFY2(!answer.Failed, answer.Message);
    }

    void AnEmptyPayloadIsNoParamsAndANullCallbackDropsTheAnswer() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        Answer answer;
        // (NULL, 0): keymap.get takes no params.
        QVERIFY(table.call(&table, "keymap.get", nullptr, 0, &OnAnswer,
                           &answer) != 0);
        QVERIFY(WaitAnswered(answer));
        QVERIFY2(!answer.Failed, answer.Message);
        // Without a callback the call is still made: the write lands.
        const QByteArray set =
            R"({"plugin":"fixture","document":{"written":true}})";
        QVERIFY(table.call(&table, "store.set", set.constData(),
                           static_cast<size_t>(set.size()), nullptr,
                           nullptr) != 0);
        QTRY_COMPARE_WITH_TIMEOUT(
            Parse(Ask(host, "store.get", R"({"plugin":"fixture"})").Result),
            QJsonValue(
                QJsonObject{{"document", QJsonObject{{"written", true}}}}),
            TIMEOUT_MS);
    }

    void KeymapSetCommandOfAnotherPluginsCommandIsRefused() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host own(*window->Api, "fixture");
        Host other(*window->Api, "other");
        const QByteArray payload =
            R"({"command":"fixture.echo","entries":[{"key":"Ctrl+Alt+Z"}]})";
        // The plugin judged is the one of the table that calls.
        const Answer refused = Ask(other, "keymap.setCommand", payload);
        QVERIFY(refused.Failed);
        QCOMPARE(refused.Code, INVALID_PARAMS);
        const Answer refusedReset =
            Ask(other, "keymap.resetCommand", R"({"command":"fixture.echo"})");
        QVERIFY(refusedReset.Failed);
        QCOMPARE(refusedReset.Code, INVALID_PARAMS);
        const Answer accepted = Ask(own, "keymap.setCommand", payload);
        QVERIFY2(!accepted.Failed, accepted.Message);
    }

    void ASubscriptionSeesWhatRoostdSays() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        Listener listener;
        const uint64_t id = Subscribe(host, "session.stateChanged", &listener);
        QVERIFY(id != 0);
        // Nothing before the event loop, even for a subscription at once.
        QVERIFY(listener.Events.empty());
        QVERIFY(Barrier(host));
        const QFuture<rpc::Result> sent = window->Api->Commands().Run(
            "fixture.notify", QJsonArray{StateChanged("s9", "blocked")});
        QVERIFY(WaitFor(sent) && sent.result());
        QTRY_VERIFY_WITH_TIMEOUT(!listener.Events.empty(), TIMEOUT_MS);
        const Heard& heard = listener.Events.front();
        QCOMPARE(heard.Name, QByteArray("session.stateChanged"));
        QCOMPARE(heard.Thread, QThread::currentThread());
        const QJsonObject payload = Parse(heard.Payload).toObject();
        QCOMPARE(payload.value("id"), QJsonValue("s9"));
        QCOMPARE(payload.value("state"), QJsonValue("blocked"));
    }

    void ASubscriptionMayUnsubscribeFromItsOwnCallback() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        Listener once;
        Listener barrier;
        uint64_t id = 0;
        once.Inside = [&] { table.unsubscribe(&table, id); };
        id = Subscribe(host, "t.*", &once);
        QVERIFY(id != 0);
        // Subscribed after it: it hears what `once` would hear if it were
        // still subscribed.
        QVERIFY(Subscribe(host, "t.*", &barrier) != 0);
        QVERIFY(Barrier(host));
        QCOMPARE(Publish(host, "t.one", "1"), 0);
        QCOMPARE(Publish(host, "t.two", "2"), 0);
        QTRY_COMPARE_WITH_TIMEOUT(barrier.Events.size(), size_t{2}, TIMEOUT_MS);
        QCOMPARE(once.Events.size(), size_t{1});
        QCOMPARE(once.Events.front().Name, QByteArray("t.one"));
    }

    void SubscribeRefusalsAndUnsubscribeOfAnIdThatIsNotYours() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        Host other(*window->Api, "other");
        const roost_host& table = host.Table();
        Listener listener;
        // No callback, no pattern, a pattern the bus does not take.
        QCOMPARE(table.subscribe(&table, "t.*", nullptr, nullptr), uint64_t{0});
        QCOMPARE(table.subscribe(&table, nullptr, &OnEvent, &listener),
                 uint64_t{0});
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("subscribe a\\.\\*\\.b: a pattern is an event"));
        QCOMPARE(table.subscribe(&table, "a.*.b", &OnEvent, &listener),
                 uint64_t{0});

        const uint64_t id = Subscribe(host, "t.mine", &listener);
        QVERIFY(id != 0);
        // Another plugin names the id, and an id nobody got: nothing happens.
        const roost_host& otherTable = other.Table();
        otherTable.unsubscribe(&otherTable, id);
        table.unsubscribe(&table, id + 1000);
        table.unsubscribe(&table, 0);
        QVERIFY(Barrier(host));
        QCOMPARE(Publish(host, "t.mine", "1"), 0);
        QTRY_COMPARE_WITH_TIMEOUT(listener.Events.size(), size_t{1},
                                  TIMEOUT_MS);
        // And its own id works, once; the second is nothing.
        table.unsubscribe(&table, id);
        table.unsubscribe(&table, id);
        Listener barrier;
        QVERIFY(Subscribe(host, "t.mine", &barrier) != 0);
        QVERIFY(Barrier(host));
        QCOMPARE(Publish(host, "t.mine", "2"), 0);
        QTRY_COMPARE_WITH_TIMEOUT(barrier.Events.size(), size_t{1}, TIMEOUT_MS);
        QCOMPARE(listener.Events.size(), size_t{1});
    }

    void PublishReachesSubscribersWithItsPayload() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        Listener listener;
        QVERIFY(Subscribe(host, "t.*", &listener) != 0);
        QVERIFY(Barrier(host));
        QCOMPARE(Publish(host, "t.object", R"({"a":[1,"b"]})"), 0);
        // (NULL, 0) is an empty payload.
        const roost_host& table = host.Table();
        QCOMPARE(table.publish(&table, "t.empty", nullptr, 0), 0);
        QTRY_COMPARE_WITH_TIMEOUT(listener.Events.size(), size_t{2},
                                  TIMEOUT_MS);
        QCOMPARE(listener.Events[0].Name, QByteArray("t.object"));
        QCOMPARE(Parse(listener.Events[0].Payload),
                 QJsonValue(QJsonObject{{"a", QJsonArray{1, "b"}}}));
        QCOMPARE(listener.Events[1].Name, QByteArray("t.empty"));
        QCOMPARE(Parse(listener.Events[1].Payload),
                 QJsonValue(QJsonValue::Null));
    }

    void PublishRefusalsAreSynchronous() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        Listener listener;
        QVERIFY(Subscribe(host, "*", &listener) != 0);
        QVERIFY(Barrier(host));
        // The window's own events, bad JSON, no name, a null payload with a
        // size.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("publish window\\.changed: the events under"));
        QCOMPARE(Publish(host, "window.changed", "{}"), -1);
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression("publish t\\.bad: the payload is not JSON"));
        QCOMPARE(Publish(host, "t.bad", "{"), -1);
        QCOMPARE(table.publish(&table, nullptr, nullptr, 0), -1);
        QCOMPARE(table.publish(&table, "t.x", nullptr, 4), -1);
        QCOMPARE(Publish(host, "t.last", "1"), 0);
        // t.last goes after every refused one, through the same connection:
        // when it is heard, a refused one that was sent would be heard too.
        const auto heardLast = [&] {
            return std::any_of(
                listener.Events.begin(), listener.Events.end(),
                [](const Heard& heard) { return heard.Name == "t.last"; });
        };
        QTRY_VERIFY_WITH_TIMEOUT(heardLast(), TIMEOUT_MS);
        for (const Heard& heard : listener.Events) {
            QVERIFY2(heard.Name != "t.bad" && heard.Name != "t.x" &&
                         heard.Name != "window.changed",
                     heard.Name.constData());
        }
    }

    void NoCallbackRunsAfterClose() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host closed(*window->Api, "fixture");
        Host other(*window->Api, "other");

        Listener heardByClosed;
        Listener barrier;
        QVERIFY(Subscribe(closed, "t.close", &heardByClosed) != 0);
        QVERIFY(Subscribe(other, "t.close", &barrier) != 0);
        QVERIFY(Barrier(other));
        Answer pending;
        Answer refused;
        Answer sent;
        Counter posted;
        // A call that is on its way to roostd (sessions.list always asks it;
        // plugins.list is answered from the cache of the window), one whose
        // answer is known at once (a method that is not there) and one that
        // is sent for sure; an event on its way; a function that is queued.
        QVERIFY(Call(closed, "sessions.list", {}, &pending) != 0);
        QVERIFY(Call(closed, "hello", {}, &refused) != 0);
        QVERIFY(Call(closed, "store.get", R"({"plugin":"fixture"})", &sent) !=
                0);
        const roost_host& table = closed.Table();
        QCOMPARE(table.post_to_gui(&table, &OnPost, &posted), 0);
        QCOMPARE(Publish(other, "t.close", "1"), 0);

        closed.Close();
        QVERIFY(closed.IsClosed());

        // The barrier is the answer to a call of another plugin and an event
        // that came after the one that the closed host would have heard.
        QCOMPARE(Publish(other, "t.close", "2"), 0);
        QVERIFY(Barrier(other));
        QTRY_COMPARE_WITH_TIMEOUT(barrier.Events.size(), size_t{2}, TIMEOUT_MS);
        QCOMPARE(pending.Runs, 0);
        QCOMPARE(refused.Runs, 0);
        QCOMPARE(sent.Runs, 0);
        QCOMPARE(posted.Runs.load(), 0);
        QVERIFY(heardByClosed.Events.empty());

        // Everything but log refuses afterwards.
        Answer late;
        QCOMPARE(Call(closed, "plugins.list", {}, &late), uint64_t{0});
        Listener lateListener;
        QCOMPARE(Subscribe(closed, "t.*", &lateListener), uint64_t{0});
        QCOMPARE(Publish(closed, "t.late", "1"), -1);
        QCOMPARE(table.post_to_gui(&table, &OnPost, &posted), -1);
        table.unsubscribe(&table, 1);
        closed.Close();
        QVERIFY(Barrier(other));
        QCOMPARE(late.Runs, 0);
        QCOMPARE(posted.Runs.load(), 0);
    }

    void PostToGuiFromAnotherThreadRunsInTheGuiThreadInOrder() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        constexpr int numberOfPosts = 200;
        Counter counter;
        std::vector<Numbered> numbered;
        for (int number = 0; number < numberOfPosts; ++number) {
            numbered.push_back({&counter, number});
        }
        std::atomic<int> refused{0};
        std::thread poster([&] {
            for (Numbered& each : numbered) {
                if (table.post_to_gui(&table, &OnNumbered, &each) != 0) {
                    ++refused;
                }
            }
        });
        poster.join();
        QCOMPARE(refused.load(), 0);
        QTRY_COMPARE_WITH_TIMEOUT(counter.Runs.load(), numberOfPosts,
                                  TIMEOUT_MS);
        QCOMPARE(counter.LastThread.load(), QThread::currentThread());
        std::vector<int> expected(numberOfPosts);
        for (int number = 0; number < numberOfPosts; ++number) {
            expected[static_cast<size_t>(number)] = number;
        }
        QCOMPARE(counter.Order, expected);
        // No function: refused.
        QCOMPARE(table.post_to_gui(&table, nullptr, nullptr), -1);
    }

    void FunctionsStillQueuedAtCloseAreDropped() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host closed(*window->Api, "fixture");
        Host other(*window->Api, "other");
        const roost_host& table = closed.Table();
        Counter counter;
        QCOMPARE(table.post_to_gui(&table, &OnPost, &counter), 0);
        std::atomic<int> fromThread{-1};
        std::thread poster(
            [&] { fromThread = table.post_to_gui(&table, &OnPost, &counter); });
        poster.join();
        QCOMPARE(fromThread.load(), 0);
        closed.Close();
        // The barrier is a function of another plugin posted after them.
        Counter barrier;
        const roost_host& otherTable = other.Table();
        QCOMPARE(otherTable.post_to_gui(&otherTable, &OnPost, &barrier), 0);
        QTRY_COMPARE_WITH_TIMEOUT(barrier.Runs.load(), 1, TIMEOUT_MS);
        QCOMPARE(counter.Runs.load(), 0);
    }

    void PostToGuiRacingWithCloseNeverRunsAfterIt() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host closed(*window->Api, "fixture");
        Host other(*window->Api, "other");
        const roost_host& table = closed.Table();
        Counter counter;
        std::atomic<int> posts{0};
        std::atomic<bool> refused{false};
        std::atomic<bool> stop{false};
        std::atomic<bool> closedDone{false};
        // A bound on the queue: ASan runs are slow, and an unbounded poster
        // would queue hundreds of thousands of functions.
        constexpr int maxPosts = 10000;
        std::thread poster([&] {
            // Until the bound or a refusal, which only Close can do; `stop`
            // is the way out of a host that never refuses.
            while (!stop && !refused && posts < maxPosts) {
                if (table.post_to_gui(&table, &OnPost, &counter) == 0) {
                    ++posts;
                } else {
                    refused = true;
                }
            }
            // The bound came first: what Close has done is still refused.
            while (!stop && !refused && !closedDone) {
                std::this_thread::yield();
            }
            if (!stop && !refused &&
                table.post_to_gui(&table, &OnPost, &counter) != 0) {
                refused = true;
            }
        });
        QTRY_VERIFY_WITH_TIMEOUT(posts.load() > 100, TIMEOUT_MS);
        // Some of them run before Close.
        QVERIFY(QTest::qWaitFor([&] { return counter.Runs.load() > 0; },
                                TIMEOUT_MS));
        closed.Close();
        closedDone = true;
        const int runsAtClose = counter.Runs.load();
        const bool wasRefused =
            QTest::qWaitFor([&] { return refused.load(); }, TIMEOUT_MS);
        stop = true;
        poster.join();
        QVERIFY(wasRefused);
        Counter barrier;
        const roost_host& otherTable = other.Table();
        QCOMPARE(otherTable.post_to_gui(&otherTable, &OnPost, &barrier), 0);
        QTRY_COMPARE_WITH_TIMEOUT(barrier.Runs.load(), 1, TIMEOUT_MS);
        QCOMPARE(counter.Runs.load(), runsAtClose);
    }

    void TwoWindowsHaveTheirOwnHostForOnePluginId() {
        QVERIFY(Start());
        auto first = OpenWindow();
        auto second = OpenWindow();
        QVERIFY(first);
        QVERIFY(second);
        Host firstHost(*first->Api, "fixture");
        Host secondHost(*second->Api, "fixture");
        // A witness on the first window's own connection: what it has heard,
        // the closed host would have heard.
        Host witness(*first->Api, "witness");
        Listener witnessHears;
        Listener firstHears;
        Listener secondHears;
        QVERIFY(Subscribe(firstHost, "t.*", &firstHears) != 0);
        QVERIFY(Subscribe(secondHost, "t.*", &secondHears) != 0);
        QVERIFY(Subscribe(witness, "t.*", &witnessHears) != 0);
        QVERIFY(Barrier(firstHost));
        QVERIFY(Barrier(witness));
        QVERIFY(Barrier(secondHost));
        QCOMPARE(Publish(firstHost, "t.a", "1"), 0);
        QTRY_COMPARE_WITH_TIMEOUT(firstHears.Events.size(), size_t{1},
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(secondHears.Events.size(), size_t{1},
                                  TIMEOUT_MS);
        // Closing one leaves the other.
        firstHost.Close();
        QCOMPARE(Publish(secondHost, "t.b", "2"), 0);
        QTRY_COMPARE_WITH_TIMEOUT(secondHears.Events.size(), size_t{2},
                                  TIMEOUT_MS);
        // t.b has reached the first window's connection: the witness heard it.
        QTRY_COMPARE_WITH_TIMEOUT(witnessHears.Events.size(), size_t{2},
                                  TIMEOUT_MS);
        QCOMPARE(witnessHears.Events.back().Name, QByteArray("t.b"));
        QCOMPARE(firstHears.Events.size(), size_t{1});
        QVERIFY(!Ask(secondHost, "plugins.list").Failed);
    }

    void TheFunctionsThatNeedTheGuiThreadCheckIt() {
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host host(*window->Api, "fixture");
        const roost_host& table = host.Table();
        Listener listener;
        // One warning for the first refusal, in every build type.
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(
                "roost_host\\.call: .*other than the GUI thread"));
        uint64_t called = 1;
        uint64_t subscribed = 1;
        int32_t published = 0;
        std::thread other([&] {
            called = table.call(&table, "plugins.list", nullptr, 0, nullptr,
                                nullptr);
            subscribed = table.subscribe(&table, "t.*", &OnEvent, &listener);
            table.unsubscribe(&table, 1);
            published = table.publish(&table, "t.x", nullptr, 0);
            // And these are for any thread.
            table.log(&table, ROOST_LOG_INFO, "from a thread", 13);
        });
        other.join();
        QCOMPARE(called, uint64_t{0});
        QCOMPARE(subscribed, uint64_t{0});
        QCOMPARE(published, -1);
        // The refusals left nothing behind: the host still works here.
        QVERIFY(Barrier(host));
    }

private:
    // The fixture plugin `id` of the C++ wrapper, loaded as the loader does.
    static std::expected<NativeLibrary, QString> OpenCppFixture(
        const QString& id) {
        const QString directory =
            QDir(QStringLiteral(SDK_HOST_FIXTURES_DIR)).filePath(id);
        return NativeLibrary::Open(id, directory,
                                   {.Library = QStringLiteral("lib/lib") + id,
                                    .Sdk = QStringLiteral("%1.%2")
                                               .arg(ROOST_SDK_VERSION_MAJOR)
                                               .arg(ROOST_SDK_VERSION_MINOR),
                                    .Qt = {}});
    }

    static bool WaitHeard(const Listener& listener, const char* name,
                          size_t count = 1) {
        return QTest::qWaitFor(
            [&] {
                return static_cast<size_t>(PayloadsOf(listener, name).size()) >=
                       count;
            },
            TIMEOUT_MS);
    }

    static bool WaitLine(const QString& text) {
        return QTest::qWaitFor([&] { return PLUGIN_LINES.contains(text); },
                               TIMEOUT_MS);
    }

private slots:

    // The plugin of fixtures/cpp_ok.cpp, written on roost/plugin.hpp, loaded
    // through NativeLibrary over a Host of a real window: its init's call,
    // subscribe, publish, post_to_gui and log work, and a Subscription that is
    // destroyed (in its own callback, at the end of a scope, by an
    // assignment) is unsubscribed.
    void ACppPluginUsesEveryFunctionOfTheTable() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        Listener heard;
        QVERIFY(Subscribe(observer, "cppok.*", &heard) != 0);
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "cpp_ok");
        auto library = OpenCppFixture("cpp_ok");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY2(inited, inited ? "" : qPrintable(inited.error()));

        // call (a result, a failure with its code), post_to_gui from the GUI
        // thread and from another one.
        QVERIFY(WaitHeard(heard, "cppok.call"));
        QVERIFY(WaitHeard(heard, "cppok.failed"));
        QVERIFY(WaitHeard(heard, "cppok.posted"));
        QVERIFY(WaitHeard(heard, "cppok.thread"));
        QCOMPARE(Parse(PayloadsOf(heard, "cppok.call").front())
                     .toObject()
                     .value("plugins")
                     .toArray()
                     .size(),
                 2);
        QCOMPARE(PayloadsOf(heard, "cppok.failed").front(),
                 QByteArray::number(METHOD_NOT_FOUND));
        // log, and the callables that were passed: each ran, then was
        // destroyed, once.
        QVERIFY(WaitLine("init"));
        QVERIFY(WaitLine("post queued"));
        for (const char* what : {"call", "post"}) {
            const QString ran = QStringLiteral("sentinel %1 ran").arg(what);
            const QString gone =
                QStringLiteral("sentinel %1 destroyed").arg(what);
            QVERIFY(WaitLine(gone));
            QCOMPARE(PLUGIN_LINES.count(ran), 1);
            QCOMPARE(PLUGIN_LINES.count(gone), 1);
            QVERIFY(PLUGIN_LINES.indexOf(ran) < PLUGIN_LINES.indexOf(gone));
        }
        // An exception in a callback is a line in the log, nothing more.
        QVERIFY(WaitLine("exception in a call callback: call boom"));
        QVERIFY(WaitLine("exception in a function of PostToGui: post boom"));

        // subscribe and publish: an event in, an event out.
        QCOMPARE(Publish(observer, "cppok.in", R"({"a":1})"), 0);
        QVERIFY2(WaitHeard(heard, "cppok.heard"),
                 qPrintable(PLUGIN_LINES.join('|')));
        QCOMPARE(PayloadsOf(heard, "cppok.heard").front(),
                 QByteArray(R"({"name":"cppok.in","payload":{"a":1}})"));

        // An exception in the callback of a subscription: logged, and the
        // plugin goes on.
        QCOMPARE(Publish(observer, "cppok.throw", "1"), 0);
        QVERIFY(WaitLine("exception in a subscription callback: boom"));
        QCOMPARE(Publish(observer, "cppok.in", "2"), 0);
        QVERIFY(WaitHeard(heard, "cppok.heard", 2));

        // A Subscription destroyed in its own callback: that callback runs
        // once, and the next event of it is not heard. cppok.in is the barrier.
        QCOMPARE(Publish(observer, "cppok.drop", "1"), 0);
        QCOMPARE(Publish(observer, "cppok.drop", "2"), 0);
        QCOMPARE(Publish(observer, "cppok.in", "3"), 0);
        QVERIFY(WaitHeard(heard, "cppok.heard", 3));
        QCOMPARE(PayloadsOf(heard, "cppok.dropped").size(), 1);
        // The callable of the callback lived until the callback returned.
        QVERIFY(PLUGIN_LINES.contains("sentinel drop destroyed"));
        QVERIFY(PLUGIN_LINES.contains("drop callback returns"));
        QVERIFY(PLUGIN_LINES.indexOf("drop callback returns") <
                PLUGIN_LINES.indexOf("sentinel drop destroyed"));
        QCOMPARE(PLUGIN_LINES.count("sentinel drop destroyed"), 1);

        // The destructor of a Subscription (a local of a scope) unsubscribes.
        QCOMPARE(Publish(observer, "cppok.scope", "1"), 0);
        QVERIFY(WaitHeard(heard, "cppok.local_open"));
        QCOMPARE(PayloadsOf(heard, "cppok.local_open").front(),
                 QByteArray("true"));
        QCOMPARE(Publish(observer, "cppok.local", "1"), 0);
        QCOMPARE(Publish(observer, "cppok.in", "4"), 0);
        QVERIFY(WaitHeard(heard, "cppok.heard", 4));
        QVERIFY(Barrier(observer));
        QCOMPARE(PayloadsOf(heard, "cppok.local_heard").size(), 0);

        // So does the move assignment that replaces one.
        QCOMPARE(Publish(observer, "cppok.kept", "1"), 0);
        QVERIFY(WaitHeard(heard, "cppok.kept_heard"));
        QCOMPARE(Publish(observer, "cppok.replace", "1"), 0);
        QVERIFY(WaitHeard(heard, "cppok.replaced"));
        QCOMPARE(Publish(observer, "cppok.kept", "2"), 0);
        QCOMPARE(Publish(observer, "cppok.in", "5"), 0);
        QVERIFY(WaitHeard(heard, "cppok.heard", 5));
        QVERIFY(Barrier(observer));
        QCOMPARE(PayloadsOf(heard, "cppok.kept_heard").size(), 1);

        // The loader closes the host, then shuts the plugin down. Everything
        // the plugin asks of the closed host is refused, and what it passed
        // with the refused call is destroyed without running.
        pluginHost.Close();
        library->Shutdown();
        QVERIFY(PLUGIN_LINES.contains(
            "shutdown call=0 subscribe=0 publish=0 post=0"));
        QCOMPARE(PLUGIN_LINES.count("sentinel refused destroyed"), 1);
        QCOMPARE(PLUGIN_LINES.count("sentinel refused ran"), 0);
        // And its subscriptions stay cancelled: nothing of it answers.
        const qsizetype heardBefore = PayloadsOf(heard, "cppok.heard").size();
        QCOMPARE(Publish(observer, "cppok.in", "6"), 0);
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(PayloadsOf(heard, "cppok.heard").size(), heardBefore);
    }

    // roost cancels the pending calls and the queued functions of a plugin
    // without telling it, so the wrapper keeps what it owns for them and
    // destroys it with the Host of the plugin: the callables carry a sentinel
    // that logs its destruction. init runs and the host closes without a turn
    // of the event loop in between, so the call and the function are still
    // pending for sure.
    void ACallableThatTheHostDroppedIsDestroyedAtShutdown() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        Listener heard;
        QVERIFY(Subscribe(observer, "cppok.*", &heard) != 0);
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "cpp_ok");
        auto library = OpenCppFixture("cpp_ok");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY2(inited, inited ? "" : qPrintable(inited.error()));
        pluginHost.Close();

        // Dropped, not run; and not yet destroyed: the wrapper holds them.
        QCOMPARE(PLUGIN_LINES.count("sentinel call ran"), 0);
        QCOMPARE(PLUGIN_LINES.count("sentinel call destroyed"), 0);
        QCOMPARE(PLUGIN_LINES.count("sentinel post destroyed"), 0);
        library->Shutdown();
        QCOMPARE(PLUGIN_LINES.count("sentinel call destroyed"), 1);
        QCOMPARE(PLUGIN_LINES.count("sentinel post destroyed"), 1);
        // The window goes on without them: no callback runs afterwards.
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(PLUGIN_LINES.count("sentinel call ran"), 0);
        QCOMPARE(PLUGIN_LINES.count("sentinel post ran"), 0);
        QCOMPARE(PayloadsOf(heard, "cppok.call").size(), 0);
        QCOMPARE(PayloadsOf(heard, "cppok.posted").size(), 0);
    }

    // A constructor of the plugin class that throws is a failed init that is
    // logged, not an exception through the boundary; what the constructor
    // had made is destroyed, a Subscription unsubscribes.
    void AConstructorThatThrowsFailsInitAndIsLogged() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        Listener heard;
        QVERIFY(Subscribe(observer, "cppok.*", &heard) != 0);
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "cpp_throws");
        auto library = OpenCppFixture("cpp_throws");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY(!inited);
        QVERIFY(!library->IsInitialized());
        QVERIFY(PLUGIN_LINES.contains(
            "exception in the constructor of the plugin: the constructor "
            "failed"));
        // The host is closed when init fails, and the Subscription that was
        // destroyed has gone: the plugin hears nothing.
        QVERIFY(pluginHost.IsClosed());
        QCOMPARE(Publish(observer, "cppok.in", "1"), 0);
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(PayloadsOf(heard, "cppok.heard").size(), 0);
    }

    // A constructor that throws after a call and a function for post_to_gui
    // are pending: the wrapper has destroyed what it owned for them, and roost
    // must not run them (the user pointers are freed) in the turn of the event
    // loop that follows. The host is closed when init returns non-zero.
    void AConstructorThatThrowsAfterACallLeavesNothingPending() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        Listener heard;
        QVERIFY(Subscribe(observer, "cppok.*", &heard) != 0);
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "cpp_throws_after_call");
        auto library = OpenCppFixture("cpp_throws_after_call");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY(!inited);
        QVERIFY(PLUGIN_LINES.contains(
            "exception in the constructor of the plugin: the constructor "
            "failed late"));
        QVERIFY(pluginHost.IsClosed());
        // Past the barrier: an answer of roostd that comes after the call of
        // the plugin, and the functions queued before it.
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(PLUGIN_LINES.count("sentinel call ran"), 0);
        QCOMPARE(PLUGIN_LINES.count("sentinel post ran"), 0);
        QCOMPARE(PayloadsOf(heard, "cppok.call").size(), 0);
        QCOMPARE(PayloadsOf(heard, "cppok.posted").size(), 0);
        QCOMPARE(PayloadsOf(heard, "cppok.failed").size(), 0);
    }

    // The same for a plugin in C: init calls and posts, then returns non-zero.
    void AnInitThatReturnsNonZeroAfterACallLeavesNothingPending() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "init_pending");
        auto library = OpenCppFixture("init_pending");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY(!inited);
        QCOMPARE(inited.error(),
                 QStringLiteral("plugin init_pending: init returned 1"));
        QVERIFY(pluginHost.IsClosed());
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        library->Shutdown();
        // Only the line of init: no callback ran and shutdown was not called.
        QCOMPARE(PLUGIN_LINES, QStringList{"init pending"});
    }

    // A Subscription destroyed in another thread: unsubscribe is refused there,
    // so the wrapper hands the release to the GUI thread. The event that comes
    // after must find no state to run (a use after free before), and the
    // subscription is gone from roost (no warning of the refused call).
    void ASubscriptionDestroyedInAnotherThreadStopsHearing() {
        const PluginLogScope logScope;
        QVERIFY(Start());
        auto window = OpenWindow();
        QVERIFY(window);
        Host observer(*window->Api, "observer");
        Listener heard;
        QVERIFY(Subscribe(observer, "cppok.*", &heard) != 0);
        QVERIFY(Barrier(observer));

        Host pluginHost(*window->Api, "cpp_ok");
        auto library = OpenCppFixture("cpp_ok");
        QVERIFY2(library, library ? "" : qPrintable(library.error()));
        const auto inited = library->Init(pluginHost);
        QVERIFY2(inited, inited ? "" : qPrintable(inited.error()));

        QCOMPARE(Publish(observer, "cppok.off", "1"), 0);
        QVERIFY(WaitHeard(heard, "cppok.off_heard"));
        QCOMPARE(Publish(observer, "cppok.off_destroy", "1"), 0);
        QVERIFY(WaitHeard(heard, "cppok.off_destroyed"));
        // The release is queued in the GUI thread: past the barrier it ran.
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(Publish(observer, "cppok.off", "2"), 0);
        QVERIFY(Barrier(observer));
        QVERIFY(Barrier(observer));
        QCOMPARE(PayloadsOf(heard, "cppok.off_heard").size(), 1);

        pluginHost.Close();
        library->Shutdown();
    }
};

QTEST_MAIN(HostCallsTest)
#include "host_calls_test.moc"
