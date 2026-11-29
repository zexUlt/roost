#include "core/rpc.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QList>

#include <optional>
#include <utility>

namespace roost::rpc {

namespace {

const QString VERSION = QStringLiteral("2.0");

// The scanner of Value::Text. The frame was parsed by Qt before it got here,
// but that does not make it strict JSON (Qt 6.12 also takes `1.`, `.5` and a
// raw control character in a string), so the walk trusts nothing it does not
// need and gives up on anything else (the caller serializes the value). What
// holds is where the frames come from: roostd writes them with
// toJson(Compact) (src/roostd/server.cpp), so the slice found here is the
// same bytes that ToText would give for the value. A sender that is not
// roostd is not a source of frames for Value.

const char* SkipSpace(const char* at, const char* end) {
    while (at < end &&
           (*at == ' ' || *at == '\t' || *at == '\n' || *at == '\r')) {
        ++at;
    }
    return at;
}

// Past the string that starts at `at` (a quote); null if it does not end.
// `escaped` is set if it has a backslash.
const char* SkipString(const char* at, const char* end, bool& escaped) {
    for (++at; at < end; ++at) {
        if (*at == '\\') {
            escaped = true;
            ++at;
        } else if (*at == '"') {
            return at + 1;
        }
    }
    return nullptr;
}

// Past the value that starts at `at`; null if it does not end.
const char* SkipValue(const char* at, const char* end) {
    if (at >= end) {
        return nullptr;
    }
    bool escaped = false;
    if (*at == '"') {
        return SkipString(at, end, escaped);
    }
    if (*at != '{' && *at != '[') {
        // A number, true, false or null.
        const char* const start = at;
        while (at < end && *at != ',' && *at != '}' && *at != ']' &&
               *at != ' ' && *at != '\t' && *at != '\n' && *at != '\r') {
            ++at;
        }
        return at == start ? nullptr : at;
    }
    int depth = 0;
    for (; at < end; ++at) {
        switch (*at) {
            case '"':
                at = SkipString(at, end, escaped);
                if (at == nullptr) {
                    return nullptr;
                }
                --at;
                break;
            case '{':
            case '[':
                ++depth;
                break;
            case '}':
            case ']':
                if (--depth == 0) {
                    return at + 1;
                }
                break;
            default:
                break;
        }
    }
    return nullptr;
}

// The text of the member `key` of the JSON object that `object` is, as it
// stands; nothing if there is none, if a key of the object has an escape or
// `key` is there twice, or if the text is not as expected.
std::optional<QByteArrayView> MemberText(QByteArrayView object,
                                         QByteArrayView key) {
    const char* at = object.data();
    const char* const end = at + object.size();
    at = SkipSpace(at, end);
    if (at >= end || *at != '{') {
        return std::nullopt;
    }
    ++at;
    std::optional<QByteArrayView> found;
    for (;;) {
        at = SkipSpace(at, end);
        if (at >= end) {
            return std::nullopt;
        }
        if (*at == '}') {
            return found;
        }
        if (*at == ',') {
            ++at;
            continue;
        }
        if (*at != '"') {
            return std::nullopt;
        }
        bool escaped = false;
        const char* const afterKey = SkipString(at, end, escaped);
        if (afterKey == nullptr || escaped) {
            return std::nullopt;
        }
        const QByteArrayView name(at + 1, afterKey - 1 - (at + 1));
        at = SkipSpace(afterKey, end);
        if (at >= end || *at != ':') {
            return std::nullopt;
        }
        at = SkipSpace(at + 1, end);
        const char* const afterValue = SkipValue(at, end);
        if (afterValue == nullptr) {
            return std::nullopt;
        }
        if (name == key) {
            if (found) {
                return std::nullopt;
            }
            found = QByteArrayView(at, afterValue - at);
        }
        at = afterValue;
    }
}

Result Fail(EErrorCode code, const QString& message) {
    return std::unexpected(Error::FromCode(code, message));
}

QJsonObject ErrorObject(const Error& error) {
    QJsonObject object{
        {QStringLiteral("code"), error.Code},
        {QStringLiteral("message"), error.Message},
    };
    if (!error.Data.isUndefined()) {
        object.insert(QStringLiteral("data"), error.Data);
    }
    return object;
}

QJsonValue Response(const QJsonValue& id, const Result& result) {
    QJsonObject object{{QStringLiteral("jsonrpc"), VERSION}};
    if (result) {
        // An undefined value would drop the key, and a response must carry
        // either "result" or "error".
        object.insert(QStringLiteral("result"),
                      result->isUndefined()
                          ? QJsonValue(QJsonValue::Null)
                          : static_cast<const QJsonValue&>(*result));
    } else {
        object.insert(QStringLiteral("error"), ErrorObject(result.error()));
    }
    object.insert(QStringLiteral("id"), id);
    return object;
}

QJsonValue ErrorResponse(const QJsonValue& id, EErrorCode code,
                         const QString& message) {
    return Response(id, Fail(code, message));
}

bool IsValidId(const QJsonValue& id) {
    return id.isString() || id.isDouble() || id.isNull();
}

QByteArray Serialize(const QJsonValue& value) {
    const QJsonDocument document = value.isArray()
                                       ? QJsonDocument(value.toArray())
                                       : QJsonDocument(value.toObject());
    return document.toJson(QJsonDocument::Compact);
}

// QJsonDocument only takes an object or an array at the top level. A bare
// scalar is still valid JSON, and the specification answers it with Invalid
// Request rather than Parse error, so a failed parse is retried as the single
// element of an array.
std::optional<QJsonValue> ParseJson(QByteArrayView message) {
    QJsonParseError error{};
    const QJsonDocument document =
        QJsonDocument::fromJson(message.toByteArray(), &error);
    if (error.error == QJsonParseError::NoError) {
        return document.isArray() ? QJsonValue(document.array())
                                  : QJsonValue(document.object());
    }
    QByteArray wrapped;
    wrapped.reserve(message.size() + 2);
    wrapped.append('[').append(message).append(']');
    const QJsonDocument retry = QJsonDocument::fromJson(wrapped, &error);
    if (error.error == QJsonParseError::NoError && retry.array().size() == 1) {
        return retry.array().first();
    }
    return std::nullopt;
}

// What a finished, not canceled, handler future amounts to.
Result Settle(QFuture<Result> done) {
    try {
        done.waitForFinished();  // rethrows what the handler failed with
    } catch (...) {
        return Fail(EErrorCode::InternalError,
                    QStringLiteral("Internal error: handler failed"));
    }
    if (done.resultCount() == 0) {
        return Fail(EErrorCode::InternalError,
                    QStringLiteral(
                        "Internal error: handler finished without a result"));
    }
    return done.result();
}

}  // namespace

Error Error::FromCode(EErrorCode code, QString message, QJsonValue data) {
    return Error{
        .Code = static_cast<int>(code),
        .Message = std::move(message),
        .Data = std::move(data),
    };
}

Value Value::OfResult(const QJsonValue& value, QByteArray frame) {
    return Value(value, std::move(frame), EPlace::Result);
}

Value Value::OfEventPayload(const QJsonValue& value, QByteArray frame) {
    return Value(value, std::move(frame), EPlace::EventPayload);
}

std::optional<QByteArrayView> Value::Text() const {
    switch (Place_) {
        case EPlace::Result:
            return MemberText(Frame_, QByteArrayView("result"));
        case EPlace::EventPayload: {
            const std::optional<QByteArrayView> params =
                MemberText(Frame_, QByteArrayView("params"));
            return params ? MemberText(*params, QByteArrayView("payload"))
                          : std::nullopt;
        }
        case EPlace::None:
            break;
    }
    return std::nullopt;
}

QFuture<Result> Ready(Result result) {
    return QtFuture::makeReadyValueFuture(std::move(result));
}

std::optional<qint64> ToInteger(const QJsonValue& value) {
    // toInteger gives its default for anything that is not an integer, so two
    // different defaults agree only on a real one.
    const qint64 integer = value.toInteger(0);
    if (integer != value.toInteger(1)) {
        return std::nullopt;
    }
    return integer;
}

bool Dispatcher::Register(const QString& method, Handler handler) {
    if (method.startsWith(QLatin1String("rpc.")) ||
        Handlers_.contains(method)) {
        return false;
    }
    Handlers_.insert(method, std::move(handler));
    return true;
}

QFuture<QByteArray> Dispatcher::Handle(QByteArrayView message,
                                       QObject* peer) const {
    const std::optional<QJsonValue> parsed = ParseJson(message);
    if (!parsed) {
        return QtFuture::makeReadyValueFuture(
            Serialize(ErrorResponse(QJsonValue::Null, EErrorCode::ParseError,
                                    QStringLiteral("Parse error"))));
    }

    if (!parsed->isArray()) {
        return HandleOne(*parsed, peer)
            .then(QtFuture::Launch::Sync, [](const QJsonValue& response) {
                return response.isUndefined() ? QByteArray()
                                              : Serialize(response);
            });
    }

    const QJsonArray batch = parsed->toArray();
    if (batch.isEmpty()) {
        return QtFuture::makeReadyValueFuture(Serialize(
            ErrorResponse(QJsonValue::Null, EErrorCode::InvalidRequest,
                          QStringLiteral("Invalid Request: empty batch"))));
    }
    QList<QFuture<QJsonValue>> answers;
    answers.reserve(batch.size());
    for (const QJsonValue& element : batch) {
        answers.append(HandleOne(element, peer));
    }
    return QtFuture::whenAll(answers.begin(), answers.end())
        .then(QtFuture::Launch::Sync,
              [](const QList<QFuture<QJsonValue>>& done) {
                  QJsonArray responses;
                  for (const QFuture<QJsonValue>& answer : done) {
                      const QJsonValue response = answer.result();
                      if (!response.isUndefined()) {
                          responses.append(response);
                      }
                  }
                  return responses.isEmpty() ? QByteArray()
                                             : Serialize(responses);
              });
}

// Yields the response object, or undefined for a notification.
QFuture<QJsonValue> Dispatcher::HandleOne(const QJsonValue& message,
                                          QObject* peer) const {
    auto invalid = [](const QJsonValue& id, const QString& why) {
        return QtFuture::makeReadyValueFuture(
            ErrorResponse(id, EErrorCode::InvalidRequest,
                          QStringLiteral("Invalid Request: %1").arg(why)));
    };

    if (!message.isObject()) {
        return invalid(QJsonValue::Null, QStringLiteral("not an object"));
    }
    const QJsonObject request = message.toObject();
    const bool isNotification = !request.contains(QStringLiteral("id"));
    const QJsonValue id = request.value(QStringLiteral("id"));
    if (!isNotification && !IsValidId(id)) {
        return invalid(QJsonValue::Null,
                       QStringLiteral("id must be a string, number or null"));
    }
    // An invalid message is answered even without an id: the peer may have
    // meant a request, and silence would leave it waiting.
    const QJsonValue replyId = isNotification ? QJsonValue::Null : id;
    if (request.value(QStringLiteral("jsonrpc")) != VERSION) {
        return invalid(replyId, QStringLiteral("jsonrpc must be \"2.0\""));
    }
    const QJsonValue method = request.value(QStringLiteral("method"));
    if (!method.isString()) {
        return invalid(replyId, QStringLiteral("method must be a string"));
    }
    const QJsonValue params = request.value(QStringLiteral("params"));
    if (!params.isUndefined() && !params.isObject() && !params.isArray()) {
        return invalid(replyId,
                       QStringLiteral("params must be an object or an array"));
    }

    QFuture<Result> answer;
    const auto handler = Handlers_.constFind(method.toString());
    if (handler == Handlers_.cend()) {
        answer = Ready(Fail(
            EErrorCode::MethodNotFound,
            QStringLiteral("Method not found: %1").arg(method.toString())));
    } else {
        try {
            answer = (*handler)(Call{
                .Method = method.toString(),
                .Params = params,
                .Peer = peer,
                .Plugin = {},
            });
        } catch (...) {
            answer =
                Ready(Fail(EErrorCode::InternalError,
                           QStringLiteral("Internal error: handler threw")));
        }
    }

    // then() with the whole future settles a failure and a missing result;
    // onFailed would instead pass a healthy future on by copying its result,
    // which crashes on a promise finished without one. A canceled future
    // skips then(), so onCanceled comes after it, where the value it passes
    // on always exists.
    auto reply = [isNotification, id](const Result& result) {
        // A notification is never answered, not even with an error.
        return isNotification ? QJsonValue(QJsonValue::Undefined)
                              : Response(id, result);
    };
    return answer
        .then(QtFuture::Launch::Sync,
              [reply](QFuture<Result> done) { return reply(Settle(done)); })
        .onCanceled([reply] {
            return reply(Fail(
                EErrorCode::InternalError,
                QStringLiteral("Internal error: handler dropped the request")));
        });
}

}  // namespace roost::rpc
