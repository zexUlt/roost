#include "sdk_host/host.hpp"

#include <QFuture>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QJsonValue>
#include <QMetaObject>
#include <QString>
#include <QThread>
#include <QtLogging>

#include <optional>
#include <string_view>
#include <utility>

#include "core/log_handler.hpp"
#include "core/rpc.hpp"

namespace roost::sdk_host {

namespace {

// A JSON value as text: "null" for an absent one.
QByteArray ToText(const QJsonValue& value) {
    // A document is an array or an object: wrap the value and cut the
    // brackets off.
    QByteArray text =
        QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return text.sliced(1, text.size() - 2);
}

// The text of a value that came from roostd is the frame's own, a slice of it;
// the value of any other origin is serialized. Either way the bytes live as
// long as `value` (and the QByteArray that is filled for the second case)
// does, which is the callback that the caller makes.
std::string_view TextOf(const rpc::Value& value, QByteArray& serialized) {
    if (const std::optional<QByteArrayView> frameText = value.Text()) {
        return {frameText->data(), static_cast<std::size_t>(frameText->size())};
    }
    serialized = ToText(value);
    return {serialized.constData(),
            static_cast<std::size_t>(serialized.size())};
}

// The payload of the C side as a value: (NULL, 0) and any other empty payload
// is absent; anything else must be one JSON value.
std::expected<QJsonValue, rpc::Error> FromPayload(const char* payload,
                                                  std::size_t size) {
    if (size == 0) {
        return QJsonValue(QJsonValue::Undefined);
    }
    // A document is an array or an object: parse the value as the one element
    // of an array. "1,2" and "1],[2" are no single value.
    QByteArray wrapped;
    wrapped.reserve(static_cast<qsizetype>(size) + 2);
    wrapped.append('[');
    wrapped.append(payload, static_cast<qsizetype>(size));
    wrapped.append(']');
    QJsonParseError error;
    const QJsonDocument document = QJsonDocument::fromJson(wrapped, &error);
    if (error.error != QJsonParseError::NoError || !document.isArray() ||
        document.array().size() != 1) {
        return std::unexpected(rpc::Error::FromCode(
            rpc::EErrorCode::InvalidParams,
            error.error != QJsonParseError::NoError
                ? QStringLiteral("the payload is not JSON: %1")
                      .arg(error.errorString())
                : QStringLiteral("the payload is not one JSON value")));
    }
    return document.array().at(0);
}

// Hands the answer to the callback, in the thread that runs it.
void Answer(roost_call_callback callback, void* user,
            const rpc::Result& result) {
    if (result) {
        // The bytes of `result`, or of `serialized`, live until the callback
        // returns: the Result is the caller's, and holds the frame.
        QByteArray serialized;
        const std::string_view text = TextOf(*result, serialized);
        callback(user, text.data(), text.size(), nullptr);
        return;
    }
    const rpc::Error& failure = result.error();
    const QByteArray message = failure.Message.toUtf8();
    const bool hasData = !failure.Data.isUndefined();
    const QByteArray data = hasData ? ToText(failure.Data) : QByteArray();
    const roost_error error{
        .code = static_cast<int32_t>(failure.Code),
        .message = message.constData(),
        .data = hasData ? data.constData() : nullptr,
        .data_size = static_cast<std::size_t>(data.size()),
    };
    callback(user, nullptr, 0, &error);
}

// Always from the event loop, never inside the caller: when `context` is
// destroyed first, the answer goes with its queued event.
void AnswerLater(QObject* context, roost_call_callback callback, void* user,
                 rpc::Result result) {
    QMetaObject::invokeMethod(
        context,
        [callback, user, result = std::move(result)] {
            Answer(callback, user, result);
        },
        Qt::QueuedConnection);
}

}  // namespace

// The functions of the table. The plugin passes back the table it got, which
// is the Host itself.
struct HostCallbacks {
    static Host& Of(const roost_host* host) {
        // The table is the base of a Host that is not const: the plugin gets
        // it as a pointer to const. The cast is only valid for the very
        // pointer that init got (documented in plugin.h): a copy of the table
        // is not a Host.
        return *static_cast<Host*>(const_cast<roost_host*>(host));
    }

    static uint64_t Call(const roost_host* host, const char* method,
                         const char* payload, size_t payloadSize,
                         roost_call_callback cb, void* user) {
        Host& self = Of(host);
        QObject* const context = self.GuiContext("roost_host.call");
        if (context == nullptr || method == nullptr ||
            (payload == nullptr && payloadSize != 0)) {
            return 0;
        }
        const uint64_t id = self.NextCall_++;
        const std::expected<QJsonValue, rpc::Error> params =
            FromPayload(payload, payloadSize);
        if (!params) {
            if (cb != nullptr) {
                AnswerLater(context, cb, user, std::unexpected(params.error()));
            }
            return id;
        }
        QFuture<rpc::Result> future = self.Api_.Dispatch().Call(
            QString::fromUtf8(method), *params, context, self.PluginId_);
        if (cb != nullptr) {
            // The future may be finished already, and then this runs at once:
            // the answer still goes through the event loop.
            std::move(future).then(
                context, [context, cb, user](const rpc::Result& result) {
                    AnswerLater(context, cb, user, result);
                });
        }
        return id;
    }

    static uint64_t Subscribe(const roost_host* host, const char* pattern,
                              roost_event_callback cb, void* user) {
        Host& self = Of(host);
        QObject* const context = self.GuiContext("roost_host.subscribe");
        if (context == nullptr || pattern == nullptr || cb == nullptr) {
            return 0;
        }
        const auto id = self.Api_.Dispatch().Subscribe(
            QString::fromUtf8(pattern), context,
            [cb, user](const QString& name, const rpc::Value& payload) {
                const QByteArray nameText = name.toUtf8();
                // `payload` is the bus's own until the listener returns.
                QByteArray serialized;
                const std::string_view text = TextOf(payload, serialized);
                cb(user, nameText.constData(), text.data(), text.size());
            });
        if (!id) {
            self.Warn(QStringLiteral("subscribe %1: %2")
                          .arg(QString::fromUtf8(pattern), id.error().Message));
            return 0;
        }
        self.Subscriptions_.insert(*id);
        return *id;
    }

    static void Unsubscribe(const roost_host* host, uint64_t subscription) {
        Host& self = Of(host);
        if (self.GuiContext("roost_host.unsubscribe") == nullptr) {
            return;
        }
        // Only what this plugin subscribed: an id of another plugin, or one
        // that is gone, is nothing.
        if (self.Subscriptions_.erase(subscription) != 0) {
            self.Api_.Dispatch().Unsubscribe(subscription);
        }
    }

    static int32_t Publish(const roost_host* host, const char* name,
                           const char* payload, size_t payloadSize) {
        Host& self = Of(host);
        QObject* const context = self.GuiContext("roost_host.publish");
        if (context == nullptr || name == nullptr ||
            (payload == nullptr && payloadSize != 0)) {
            return -1;
        }
        const QString eventName = QString::fromUtf8(name);
        if (api::BusService::IsWindowLocal(eventName)) {
            self.Warn(QStringLiteral("publish %1: the events under window. "
                                     "are the window's own")
                          .arg(eventName));
            return -1;
        }
        const std::expected<QJsonValue, rpc::Error> value =
            FromPayload(payload, payloadSize);
        if (!value) {
            self.Warn(QStringLiteral("publish %1: %2")
                          .arg(eventName, value.error().Message));
            return -1;
        }
        self.Api_.Dispatch()
            .Call(QStringLiteral("bus.publish"),
                  QJsonObject{{"name", eventName}, {"payload", *value}},
                  context, self.PluginId_)
            .then(context, [&self, eventName](const rpc::Result& result) {
                // The continuation is bound to the context, which Close
                // destroys before the Host goes: `self` is alive.
                if (!result) {
                    self.Warn(QStringLiteral("publish %1: %2")
                                  .arg(eventName, result.error().Message));
                }
            });
        return 0;
    }

    // Any thread.
    static int32_t PostToGui(const roost_host* host, roost_gui_callback fn,
                             void* user) {
        if (fn == nullptr) {
            return -1;
        }
        Host& self = Of(host);
        const std::lock_guard lock(self.ContextMutex_);
        if (!self.Context_) {
            return -1;
        }
        QMetaObject::invokeMethod(
            self.Context_.get(), [fn, user] { fn(user); },
            Qt::QueuedConnection);
        return 0;
    }

    // Any thread: the category is only read, and Qt's logging is thread safe.
    static void Log(const roost_host* host, int32_t level, const char* message,
                    size_t messageSize) {
        const Host& self = Of(host);
        const QLoggingCategory& category = self.Category_;
        const QString text =
            message != nullptr
                ? QString::fromUtf8(message,
                                    static_cast<qsizetype>(messageSize))
                : QString();
        QMessageLogger logger(nullptr, 0, nullptr, category.categoryName());
        switch (level) {
            case ROOST_LOG_DEBUG:
                if (category.isDebugEnabled()) {
                    logger.debug().noquote() << text;
                }
                break;
            case ROOST_LOG_INFO:
                if (category.isInfoEnabled()) {
                    logger.info().noquote() << text;
                }
                break;
            case ROOST_LOG_ERROR:
                if (category.isCriticalEnabled()) {
                    logger.critical().noquote() << text;
                }
                break;
            default:
                // ROOST_LOG_WARNING, and a level this roost does not know.
                if (category.isWarningEnabled()) {
                    logger.warning().noquote() << text;
                }
                break;
        }
    }
};

QByteArray Host::CategoryName(const QString& pluginId) {
    return PluginLogCategory(pluginId);
}

Host::Host(api::Api& api, const QString& pluginId)
    : roost_host{},
      Api_(api),
      PluginId_(pluginId),
      CategoryName_(CategoryName(pluginId)),
      Category_(CategoryName_.constData(), QtInfoMsg),
      Context_(std::make_unique<QObject>()) {
    struct_size = sizeof(roost_host);
    sdk_minor = ROOST_SDK_VERSION_MINOR;
    call = &HostCallbacks::Call;
    subscribe = &HostCallbacks::Subscribe;
    unsubscribe = &HostCallbacks::Unsubscribe;
    publish = &HostCallbacks::Publish;
    post_to_gui = &HostCallbacks::PostToGui;
    log = &HostCallbacks::Log;
}

Host::~Host() { Close(); }

void Host::Close() {
    std::unique_ptr<QObject> context;
    {
        const std::lock_guard lock(ContextMutex_);
        context = std::move(Context_);
    }
    // Destroyed outside the lock: the subscriptions and the futures that hang
    // on the context go with it, and the events it has queued are dropped.
    context.reset();
    Subscriptions_.clear();
}

bool Host::IsClosed() const {
    const std::lock_guard lock(ContextMutex_);
    return !Context_;
}

QObject* Host::GuiContext(const char* function) {
    // Checked in every build type: a plugin that calls from its own thread is
    // refused, not trusted to be rare. (api::CheckThread is a debug-build
    // assert that aborts, which is not a refusal.)
    if (!Api_.Dispatch().thread()->isCurrentThread()) {
        if (!WrongThreadWarned_.exchange(true)) {
            Warn(QStringLiteral("%1: called from a thread other than the GUI "
                                "thread, refused")
                     .arg(QString::fromUtf8(function)));
        }
        return nullptr;
    }
    // Only this thread writes Context_ (Close), so it reads without the lock.
    return Context_.get();
}

void Host::Warn(const QString& text) const {
    if (Category_.isWarningEnabled()) {
        QMessageLogger(nullptr, 0, nullptr, Category_.categoryName())
                .warning()
                .noquote()
            << text;
    }
}

}  // namespace roost::sdk_host
