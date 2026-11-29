// What a native plugin is handed as the text of a result or of an event
// (src/sdk_host/host.cpp, rpc::Value in core/rpc.hpp): for what roostd sent,
// the bytes of the frame as roostd wrote them; for what the window made
// itself (window.* methods and events), the value serialized.
//
// A roostd that is not one answers with frames that Qt would not write: space,
// another order of keys, a number as 1.0, an escape. A real roostd writes
// compact text in Qt's order, so the text of its frames and the serialization
// of their values are the same bytes, and the case could not tell them apart.

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocalServer>
#include <QLocalSocket>
#include <QQuickWindow>
#include <QString>
#include <QTemporaryDir>
#include <QTest>

#include <map>
#include <memory>
#include <vector>

#include "api/api.hpp"
#include "api/api_test_support.hpp"
#include "core/frame.hpp"
#include "core/version.hpp"
#include "roost/window_methods.hpp"
#include "sdk_host/host.hpp"

using namespace roost;
using namespace roost::api_test;
using roost::sdk_host::Host;

namespace {

// What a callback of call saw.
struct Answer {
    int Runs = 0;
    bool Failed = false;
    QByteArray Result;
};

void OnAnswer(void* user, const char* result, size_t resultSize,
              const roost_error* error) {
    auto* answer = static_cast<Answer*>(user);
    ++answer->Runs;
    answer->Failed = error != nullptr;
    if (result != nullptr) {
        answer->Result = QByteArray(result, static_cast<qsizetype>(resultSize));
    }
}

struct Heard {
    QByteArray Name;
    QByteArray Payload;
};

void OnEvent(void* user, const char* name, const char* payload,
             size_t payloadSize) {
    static_cast<std::vector<Heard>*>(user)->push_back(
        {QByteArray(name),
         QByteArray(payload, static_cast<qsizetype>(payloadSize))});
}

// A roostd that is not one: it answers hello and bus.subscribe, keeps every
// other request until the test answers it, and sends the frames the test
// gives it, byte for byte.
class ScriptedDaemon : public QObject {
public:
    bool Listen(const QString& path) {
        connect(&Server_, &QLocalServer::newConnection, this, [this] {
            Socket_ = Server_.nextPendingConnection();
            connect(Socket_, &QLocalSocket::readyRead, this, [this] {
                Decoder_.Feed(Socket_->readAll());
                while (const auto frame = Decoder_.Next()) {
                    OnRequest(QJsonDocument::fromJson(frame->Body).object());
                }
            });
        });
        return Server_.listen(path);
    }

    // The ids of the requests of this method that wait for an answer.
    int Waiting(const QString& method) const {
        const auto found = Waiting_.find(method);
        return found == Waiting_.end() ? 0
                                       : static_cast<int>(found->second.size());
    }

    // The id, as the request wrote it, of the index-th waiting request.
    QByteArray IdOf(const QString& method, int index) const {
        return QJsonDocument(QJsonArray{Waiting_.at(method).at(
                                 static_cast<std::size_t>(index))})
            .toJson(QJsonDocument::Compact)
            .sliced(1)
            .chopped(1);
    }

    // The number of the subscription that the window asked for this pattern;
    // 0 if it has not.
    int SubscriptionOf(const QString& pattern) const {
        const auto found = Subscriptions_.find(pattern);
        return found == Subscriptions_.end() ? 0 : found->second;
    }

    // The body of a frame, written by the test.
    void Send(const QByteArray& body) {
        Socket_->write(*EncodeFrame(EFrameKind::Rpc, body));
    }

private:
    void Reply(const QJsonValue& id, const QJsonObject& result) {
        Send(
            QJsonDocument(
                QJsonObject{{"jsonrpc", "2.0"}, {"id", id}, {"result", result}})
                .toJson(QJsonDocument::Compact));
    }

    void OnRequest(const QJsonObject& request) {
        const QString method = request.value("method").toString();
        const QJsonValue id = request.value("id");
        if (method == "hello") {
            Reply(id, {{"roostd", QString::fromStdString(VersionString())}});
        } else if (method == "bus.subscribe") {
            const int number = ++Subscribed_;
            Subscriptions_[request.value("params")
                               .toObject()
                               .value("pattern")
                               .toString()] = number;
            Reply(id, {{"subscription", number}});
        } else {
            Waiting_[method].push_back(id);
        }
    }

    QLocalServer Server_;
    QLocalSocket* Socket_ = nullptr;
    FrameDecoder Decoder_;
    int Subscribed_ = 0;
    std::map<QString, int> Subscriptions_;
    std::map<QString, std::vector<QJsonValue>> Waiting_;
};

// Space, keys out of order, 1.0 for 1, an escape: none of it is what Qt writes
// for the value. (The frames are made here and not in the class below: moc
// does not read the raw strings of a class body that hold a quote before a
// bracket.)
const QByteArray RESULT_VALUE =
    R"({ "z" : 1.0 ,"a":[ 1 , 2 ] , "s":"\u00e9" })";
const QByteArray EVENT_PAYLOAD = R"({ "b" : 1.0 , "a":[ true,null ] })";
// The result of sessions.list, which goes through SessionService::Refresh on
// its way (the answer must keep its frame there).
const QByteArray SESSIONS_VALUE =
    R"({ "unavailable" : [ ] , "sessions" : [ { "state" : "idle" , )"
    R"("id" : "s1" , "agent" : "claude" , "startedAt" : 1.0 } ] })";
const QByteArray PATCH_PARAMS = R"({"plugin":"fixture","patch":{"n":1}})";
const QByteArray LOCAL_PAYLOAD = R"({"a":[1,2],"b":1})";

// The response, with the result before the id.
QByteArray ResponseFrame(const QByteArray& id,
                         const QByteArray& value = RESULT_VALUE) {
    return R"({ "jsonrpc" : "2.0",
 "result" : )" +
           value + R"( , "id" : )" + id + " }";
}

QByteArray EventFrame(int subscription) {
    return R"({"jsonrpc":"2.0","method":"bus.event","params":)"
           R"({ "payload" : )" +
           EVENT_PAYLOAD + R"( ,"name":"x.y","subscription":)" +
           QByteArray::number(subscription) + "}}";
}

}  // namespace

class HostFrameTextTest : public QObject {
    Q_OBJECT

private:
    bool Open() {
        Dir_ = std::make_unique<QTemporaryDir>();
        Daemon_ = std::make_unique<ScriptedDaemon>();
        const QString socket = Dir_->filePath(QStringLiteral("fake.sock"));
        if (!Dir_->isValid() || !Daemon_->Listen(socket)) {
            return false;
        }
        Api_ = std::make_unique<api::Api>();
        Surface_ = std::make_unique<QQuickWindow>();
        Methods_ = std::make_unique<WindowMethods>(*Api_, *Surface_);
        Api_->Connect(socket);
        Host_ = std::make_unique<Host>(*Api_, "fixture");
        return QTest::qWaitFor([this] { return Api_->IsConnected(); },
                               TIMEOUT_MS);
    }

    void Close() {
        Host_.reset();
        Methods_.reset();
        Surface_.reset();
        Api_.reset();
        Daemon_.reset();
        Dir_.reset();
    }

    // The call of the table.
    bool Call(const char* method, const QByteArray& payload, Answer& answer) {
        const roost_host& table = Host_->Table();
        return table.call(&table, method, payload.constData(),
                          static_cast<size_t>(payload.size()), &OnAnswer,
                          &answer) != 0;
    }

    bool Answered(const Answer& answer) {
        return QTest::qWaitFor([&answer] { return answer.Runs > 0; },
                               TIMEOUT_MS);
    }

    bool Subscribe(const char* pattern, std::vector<Heard>& heard) {
        const roost_host& table = Host_->Table();
        return table.subscribe(&table, pattern, &OnEvent, &heard) != 0;
    }

    std::unique_ptr<QTemporaryDir> Dir_;
    std::unique_ptr<ScriptedDaemon> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQuickWindow> Surface_;
    std::unique_ptr<WindowMethods> Methods_;
    std::unique_ptr<Host> Host_;

private slots:
    void cleanup() { Close(); }

    void AResultOfRoostdIsTheTextOfItsFrame() {
        QVERIFY(Open());
        Answer answer;
        QVERIFY(Call("store.patch", PATCH_PARAMS, answer));
        QTRY_VERIFY_WITH_TIMEOUT(Daemon_->Waiting("store.patch") == 1,
                                 TIMEOUT_MS);
        Daemon_->Send(ResponseFrame(Daemon_->IdOf("store.patch", 0)));
        QVERIFY(Answered(answer));
        QVERIFY(!answer.Failed);
        QCOMPARE(answer.Result, RESULT_VALUE);
    }

    void AListOfSessionsIsTheTextOfItsFrameThroughTheService() {
        QVERIFY(Open());
        Answer answer;
        // The Api asked for the list itself when it connected; the call of
        // the plugin is the last of the requests that wait.
        QTRY_VERIFY_WITH_TIMEOUT(Daemon_->Waiting("sessions.list") == 1,
                                 TIMEOUT_MS);
        QVERIFY(Call("sessions.list", {}, answer));
        QTRY_VERIFY_WITH_TIMEOUT(Daemon_->Waiting("sessions.list") == 2,
                                 TIMEOUT_MS);
        Daemon_->Send(
            ResponseFrame(Daemon_->IdOf("sessions.list", 1), SESSIONS_VALUE));
        QVERIFY(Answered(answer));
        QVERIFY(!answer.Failed);
        QCOMPARE(answer.Result, SESSIONS_VALUE);
    }

    void AnEventOfRoostdIsTheTextOfItsFrame() {
        QVERIFY(Open());
        std::vector<Heard> heard;
        QVERIFY(Subscribe("x.*", heard));
        QTRY_VERIFY_WITH_TIMEOUT(Daemon_->SubscriptionOf("x.*") != 0,
                                 TIMEOUT_MS);
        Daemon_->Send(EventFrame(Daemon_->SubscriptionOf("x.*")));
        QTRY_COMPARE_WITH_TIMEOUT(heard.size(), 1U, TIMEOUT_MS);
        QCOMPARE(heard.at(0).Name, QByteArray("x.y"));
        QCOMPARE(heard.at(0).Payload, EVENT_PAYLOAD);
    }

    void AResultOfTheWindowIsSerialized() {
        QVERIFY(Open());
        Answer answer;
        QVERIFY(Call("window.get", {}, answer));
        QVERIFY(Answered(answer));
        QVERIFY(!answer.Failed);
        const QJsonDocument value = QJsonDocument::fromJson(answer.Result);
        QVERIFY(value.isObject());
        QVERIFY(value.object().contains("focused"));
        QVERIFY(value.object().contains("connected"));
        QCOMPARE(answer.Result, value.toJson(QJsonDocument::Compact));
    }

    void AnEventOfTheWindowIsSerialized() {
        QVERIFY(Open());
        std::vector<Heard> heard;
        QVERIFY(Subscribe("window.x.*", heard));
        QVERIFY(Api_->Bus().Emit(
            "window.x.y", QJsonObject{{"b", 1}, {"a", QJsonArray{1, 2}}}));
        QTRY_COMPARE_WITH_TIMEOUT(heard.size(), 1U, TIMEOUT_MS);
        QCOMPARE(heard.at(0).Payload, LOCAL_PAYLOAD);
    }
};

QTEST_MAIN(HostFrameTextTest)
#include "host_frame_text_test.moc"
