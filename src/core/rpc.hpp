#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QFuture>
#include <QHash>
#include <QJsonValue>
#include <QObject>
#include <QString>

#include <cstdint>
#include <expected>
#include <functional>
#include <optional>
#include <utility>

// JSON-RPC 2.0 (https://www.jsonrpc.org/specification), the server side: a
// method table and the dispatch of requests, notifications and batches. No
// I/O: a message body comes in, a response body comes out.
namespace roost::rpc {

// The error codes the specification reserves.
enum class EErrorCode : int {
    ParseError = -32700,
    InvalidRequest = -32600,
    MethodNotFound = -32601,
    InvalidParams = -32602,
    InternalError = -32603,
};

struct Error {
    int Code = static_cast<int>(EErrorCode::InternalError);
    QString Message;
    QJsonValue Data = QJsonValue::Undefined;  // omitted from the response

    static Error FromCode(EErrorCode code, QString message,
                          QJsonValue data = QJsonValue::Undefined);
};

// A JSON value that remembers where its text is. The value of a response or of
// a notification that roostd sent is parsed from a frame; the frame stays
// beside the parsed value (a share of the body's buffer, not a copy), so that
// a consumer that wants the text, the SDK host, gets the bytes as roostd wrote
// them with no serialization. A value that was made anywhere else (a method of
// the window, a cache, an event of the window) has no frame, and Text() is
// empty for it. Every consumer that wants the value reads it as a QJsonValue:
// a copy of it into a QJsonValue drops the frame. Assigning a plain QJsonValue
// to a Value makes a Value with no frame first, so the old frame goes with the
// old value; what could keep a stale one is an assignment through a
// `QJsonValue&` that refers to a Value (a slice), which a public base cannot
// forbid and no code here does. swap is deleted for the same reason.
class Value : public QJsonValue {
public:
    using QJsonValue::QJsonValue;
    Value(const QJsonValue& value) : QJsonValue(value) {}

    // The one member that QJsonValue has and that would swap the parsed value
    // under the frame that stays.
    void swap(QJsonValue&) = delete;

    // Only for a place that holds the frame the value was parsed from
    // (RpcClient, BusService, the bench and the tests that stand in for them):
    // the pair is not checked. Not private with a friend: the tests and the
    // bench make their own frames, and a friend per test is no safer than this
    // contract. `value` is the "result" of the response in `frame`, the body
    // of an Rpc frame that is one JSON object (not a batch).
    static Value OfResult(const QJsonValue& value, QByteArray frame);
    // `value` is the "payload" in the "params" of the notification in `frame`.
    static Value OfEventPayload(const QJsonValue& value, QByteArray frame);

    // The JSON text of the value as it stands in the frame, with no space
    // around it; empty if there is no frame, the member is not in it, or the
    // frame has a shape that is not worth guessing at (a key with an escape,
    // the same key twice). The bytes are the frame's: they live as long as
    // this Value, or a copy of it, does. Walks the frame from its start each
    // time it is called: over the members of the top-level object to its end
    // (so that a key that stands twice is seen), and for an event payload over
    // those of "params" as well; the values of the members are skipped, not
    // parsed. A value that nobody asks for costs only the share of the buffer.
    std::optional<QByteArrayView> Text() const;

private:
    enum class EPlace : std::uint8_t { None, Result, EventPayload };

    Value(const QJsonValue& value, QByteArray frame, EPlace place)
        : QJsonValue(value), Frame_(std::move(frame)), Place_(place) {}

    QByteArray Frame_;
    EPlace Place_ = EPlace::None;
};

using Result = std::expected<Value, Error>;

// One request as a handler sees it. Peer identifies the connection the request
// came in on, so a handler can tie state such as subscriptions to it; the
// dispatcher never dereferences it.
struct Call {
    QString Method;
    QJsonValue Params = QJsonValue::Undefined;  // an object, an array or absent
    QObject* Peer = nullptr;
    // The plugin whose code makes the call, for a dispatcher that answers a
    // plugin and the window alike (api::Dispatcher); empty for the window
    // itself and for every other dispatcher.
    QString Plugin;
};

// A handler answers through a future, so it can wait on a backend process. One
// that knows the answer at once returns Ready(...). The Call is gone once the
// handler returns: an asynchronous handler copies what it needs. The response
// is built on the thread that completes the future.
using Handler = std::function<QFuture<Result>(const Call&)>;

QFuture<Result> Ready(Result result);

// An integer, as JSON numbers carry one: 3 and 3.0, not 3.5, "3" or 2^64.
std::optional<qint64> ToInteger(const QJsonValue& value);

class Dispatcher {
public:
    // False if the method is already taken, or the name is reserved by the
    // specification (starts with "rpc.").
    [[nodiscard]] bool Register(const QString& method, Handler handler);

    // Handles one message: a request, a notification or a batch of them. The
    // future yields the response body, or an empty array when the message
    // needs none (notifications only). A handler that throws, fails its
    // future, drops its promise or finishes it without a result answers with
    // InternalError.
    //
    // Numeric ids pass through a double: integers beyond 2^53 come back
    // rounded. roost's own clients send small integers.
    QFuture<QByteArray> Handle(QByteArrayView message, QObject* peer) const;

private:
    QFuture<QJsonValue> HandleOne(const QJsonValue& message,
                                  QObject* peer) const;

    QHash<QString, Handler> Handlers_;
};

}  // namespace roost::rpc
