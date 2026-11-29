// rpc::Value::Text (core/rpc.hpp): the text of a value of roostd as it stands
// in the frame, found by a walk over the frame, and nothing when the walk
// cannot be sure.
//
// The frames are in tables outside the class: moc does not read the raw
// strings of a class body that hold a quote before a bracket.

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QTest>

#include <optional>
#include <vector>

#include "core/rpc.hpp"

using roost::rpc::Value;

namespace {

template <class TValue>
concept CSwapsWithAJsonValue =
    requires(TValue value, QJsonValue other) { value.swap(other); };

struct TextRow {
    const char* Name;
    QByteArray Frame;
    QByteArray Text;
};

struct FrameRow {
    const char* Name;
    QByteArray Frame;
};

// The frames of responses, and the text of the "result" in each.
std::vector<TextRow> ResultRows() {
    return {
        {"compact, result last", R"({"id":1,"jsonrpc":"2.0","result":{"a":1}})",
         R"({"a":1})"},
        {"result first", R"({"result":[1,2],"id":1,"jsonrpc":"2.0"})", "[1,2]"},
        {"space everywhere, the value's own kept",
         "  {\n \"id\" : 1 ,\t\"result\" \r\n:  { \"z\" : 1.0 , \"a\" : [ 1 ,  "
         "2 ] }  ,\"jsonrpc\":\"2.0\" }\n",
         R"({ "z" : 1.0 , "a" : [ 1 ,  2 ] })"},
        {"a number as written", R"({"id":1,"result":1.50e2})", "1.50e2"},
        {"a string with brackets, quotes and escapes",
         "{\"result\":\"}]\\\" \\\\ x {[\",\"id\":1}", "\"}]\\\" \\\\ x {[\""},
        {"a string ending in a backslash pair",
         "{\"result\":{\"k\":\"v\\\\\"},\"id\":1}", "{\"k\":\"v\\\\\"}"},
        {"null", R"({"id":1,"result":null})", "null"},
        {"true before the next member", R"({"result":true,"id":1})", "true"},
        {"nested objects and arrays",
         R"({"id":1,"result":{"a":[{"b":[[]]},{}],"c":{}}})",
         R"({"a":[{"b":[[]]},{}],"c":{}})"},
        {"a member before it that holds the word",
         R"({"other":{"result":0},"result":7})", "7"},
    };
}

// The frames of bus.event, and the text of the payload in each.
std::vector<TextRow> PayloadRows() {
    return {
        {"payload first",
         R"({"jsonrpc":"2.0","method":"bus.event","params":)"
         R"({"payload":{"b":1,"a":2},"name":"x.y","subscription":3}})",
         R"({"b":1,"a":2})"},
        {"payload last, space",
         R"({ "method":"bus.event", "params" : { "name":"x.y", )"
         R"("subscription":3, "payload" : [ 1 , "}" ] } })",
         R"([ 1 , "}" ])"},
        {"a payload outside the params is not the payload",
         R"({"payload":1,"params":{"payload":2}})", "2"},
    };
}

// The frames in which the "result" is not told.
std::vector<FrameRow> UnsureRows() {
    return {
        {"no result", R"({"id":1,"jsonrpc":"2.0"})"},
        {"the key twice", R"({"result":1,"id":1,"result":2})"},
        {"the key with an escape", "{\"re\\u0073ult\":1,\"id\":1}"},
        {"another key with an escape",
         "{\"id\":1,\"x\\u0079\":0,\"result\":1}"},
        {"a batch", R"([{"id":1,"result":1}])"},
        {"not an object", "7"},
    };
}

// The frames of bus.event in which the payload is not told.
std::vector<FrameRow> UnsureEventRows() {
    return {
        {"params twice",
         R"({"params":{"payload":1},"method":"bus.event","params":{"payload":2}})"},
        {"payload twice", R"({"params":{"payload":1,"name":"x","payload":2}})"},
        {"an escaped key inside params",
         "{\"params\":{\"na\\u006de\":\"x\",\"payload\":1}}"},
        {"payload with an escape in its key",
         "{\"params\":{\"pay\\u006coad\":1}}"},
        {"an escaped params", "{\"par\\u0061ms\":{\"payload\":1}}"},
        {"params is not an object", R"({"params":[1],"method":"bus.event"})"},
    };
}

QJsonValue ParsedMember(const QByteArray& frame, const char* member) {
    return QJsonDocument::fromJson(frame).object().value(member);
}

std::optional<QByteArray> ResultText(const QByteArray& frame) {
    const Value value = Value::OfResult(ParsedMember(frame, "result"), frame);
    const std::optional<QByteArrayView> text = value.Text();
    return text ? std::optional<QByteArray>(text->toByteArray()) : std::nullopt;
}

std::optional<QByteArray> PayloadText(const QByteArray& frame) {
    const QJsonValue params = ParsedMember(frame, "params");
    const Value value =
        Value::OfEventPayload(params.toObject().value("payload"), frame);
    const std::optional<QByteArrayView> text = value.Text();
    return text ? std::optional<QByteArray>(text->toByteArray()) : std::nullopt;
}

}  // namespace

class RpcValueTextTest : public QObject {
    Q_OBJECT

private slots:
    void AValueOfAnotherOriginHasNoText() {
        QVERIFY(!Value(QJsonObject{{"a", 1}}).Text());
        QVERIFY(!Value().Text());
        // The frame is dropped by a copy into a QJsonValue.
        const Value received =
            Value::OfResult(1, QByteArrayLiteral("{\"result\":1}"));
        QVERIFY(received.Text());
        const Value copy{QJsonValue(received)};
        QVERIFY(!copy.Text());
    }

    void TheResultIsTheTextOfTheFrameNotASerializationOfTheValue_data() {
        QTest::addColumn<QByteArray>("frame");
        QTest::addColumn<QByteArray>("text");
        for (const TextRow& row : ResultRows()) {
            QTest::newRow(row.Name) << row.Frame << row.Text;
        }
    }

    void TheResultIsTheTextOfTheFrameNotASerializationOfTheValue() {
        QFETCH(QByteArray, frame);
        QFETCH(QByteArray, text);
        const std::optional<QByteArray> found = ResultText(frame);
        QVERIFY(found);
        QCOMPARE(*found, text);
        // What is handed out is the very value that Qt parsed.
        QCOMPARE(QJsonDocument::fromJson("[" + *found + "]").array().at(0),
                 ParsedMember(frame, "result"));
    }

    void TheTextIsTheFramesOwnBytesNotACopy() {
        const QByteArray frame = QByteArrayLiteral(
            "{\"id\":1,\"jsonrpc\":\"2.0\",\"result\":{\"a\":1}}");
        const Value value =
            Value::OfResult(ParsedMember(frame, "result"), frame);
        const std::optional<QByteArrayView> text = value.Text();
        QVERIFY(text);
        QVERIFY(text->data() >= frame.constData());
        QVERIFY(text->data() + text->size() <=
                frame.constData() + frame.size());
        // A copy of the Value shares the buffer, too.
        const Value copy = value;
        QCOMPARE(copy.Text()->data(), text->data());
    }

    void ThePayloadOfAnEventIsTheTextInItsParams_data() {
        QTest::addColumn<QByteArray>("frame");
        QTest::addColumn<QByteArray>("text");
        for (const TextRow& row : PayloadRows()) {
            QTest::newRow(row.Name) << row.Frame << row.Text;
        }
    }

    void ThePayloadOfAnEventIsTheTextInItsParams() {
        QFETCH(QByteArray, frame);
        QFETCH(QByteArray, text);
        const std::optional<QByteArray> found = PayloadText(frame);
        QVERIFY(found);
        QCOMPARE(*found, text);
    }

    void NothingWhenTheWalkCannotBeSure_data() {
        QTest::addColumn<QByteArray>("frame");
        for (const FrameRow& row : UnsureRows()) {
            QTest::newRow(row.Name) << row.Frame;
        }
    }

    void NothingWhenTheWalkCannotBeSure() {
        QFETCH(QByteArray, frame);
        QVERIFY(!ResultText(frame));
    }

    void NothingWhenTheEventCannotBeSure_data() {
        QTest::addColumn<QByteArray>("frame");
        for (const FrameRow& row : UnsureEventRows()) {
            QTest::newRow(row.Name) << row.Frame;
        }
    }

    void NothingWhenTheEventCannotBeSure() {
        QFETCH(QByteArray, frame);
        QVERIFY(!PayloadText(frame));
    }

    void AssigningAPlainValueDropsTheFrame() {
        Value value = Value::OfResult(1, QByteArrayLiteral("{\"result\":1}"));
        QVERIFY(value.Text());
        value = QJsonValue(2);
        QVERIFY(!value.Text());
        QCOMPARE(value.toInt(), 2);
        // swap(QJsonValue&) would leave the frame under another value.
        static_assert(!CSwapsWithAJsonValue<Value>);
        static_assert(CSwapsWithAJsonValue<QJsonValue>);
    }

    void NoPayloadNoText() {
        QVERIFY(!PayloadText(QByteArrayLiteral(
            "{\"method\":\"bus.event\",\"params\":{\"name\":\"x\"}}")));
        QVERIFY(!PayloadText(QByteArrayLiteral("{\"method\":\"bus.event\"}")));
    }
};

QTEST_GUILESS_MAIN(RpcValueTextTest)
#include "rpc_value_text_test.moc"
