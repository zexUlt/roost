#include "roost/window_methods.hpp"

#include <QGuiApplication>
#include <QJSValue>
#include <QJsonArray>
#include <QJsonObject>
#include <QQuickItem>
#include <QScopeGuard>
#include <QSet>
#include <QStringList>
#include <QVariant>
#include <QVariantMap>
#include <QtLogging>

#include <expected>

#include "api/thread_check.hpp"
#include "qml_api/terminal_item.hpp"

namespace roost {

namespace {

constexpr const char* ACTIVATION_TOKEN_VARIABLE = "XDG_ACTIVATION_TOKEN";
// The object name of the root of the panel chat.view (plugins/chat).
constexpr const char* CHAT_PANEL = "chatPanel";

rpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        rpc::Error::FromCode(rpc::EErrorCode::InvalidParams, message));
}

// The sessions that the visible terminals and chats at or below `item` show,
// in the order of the tree. The terminal is the one the shell reads the session
// of its panel from (roost/shell.cpp, OpeningOf): its `session` is the
// SessionRef the panel is linked to. The chat is the panel chat.view that
// says `showsSession` (its feed is there, not a card of the runtime). An item
// that is not visible shows nothing, and neither do its children.
void CollectSessions(const QQuickItem& item, QJsonArray& sessions,
                     QSet<QString>& seen) {
    if (!item.isVisible()) {
        return;
    }
    QVariant session;
    if (const auto* terminal = qobject_cast<const TerminalItem*>(&item)) {
        session = terminal->sessionRef();
    } else if (item.objectName() == CHAT_PANEL &&
               item.property("showsSession").toBool()) {
        session = item.property("session");
    }
    if (session.isValid()) {
        if (session.metaType() == QMetaType::fromType<QJSValue>()) {
            session = session.value<QJSValue>().toVariant();
        }
        const QVariantMap ref = session.toMap();
        const QString agent = ref.value(QStringLiteral("agent")).toString();
        const QString id = ref.value(QStringLiteral("id")).toString();
        if (!agent.isEmpty() && !id.isEmpty() &&
            !seen.contains(agent + QLatin1Char('\n') + id)) {
            seen.insert(agent + QLatin1Char('\n') + id);
            sessions.append(QJsonObject{{QStringLiteral("agent"), agent},
                                        {QStringLiteral("id"), id}});
        }
    }
    for (const QQuickItem* child : item.childItems()) {
        CollectSessions(*child, sessions, seen);
    }
}

}  // namespace

void WithActivationToken(const QString& token,
                         const std::function<void()>& fn) {
    if (token.isEmpty()) {
        fn();
        return;
    }
    // The environment is the process's and not thread-safe; this runs in the
    // GUI thread and only for the span of `fn`, which is why qputenv is safe
    // here.
    const bool wasSet = qEnvironmentVariableIsSet(ACTIVATION_TOKEN_VARIABLE);
    const QByteArray before = qgetenv(ACTIVATION_TOKEN_VARIABLE);
    const auto restore = qScopeGuard([&] {
        if (wasSet) {
            qputenv(ACTIVATION_TOKEN_VARIABLE, before);
        } else {
            qunsetenv(ACTIVATION_TOKEN_VARIABLE);
        }
    });
    qputenv(ACTIVATION_TOKEN_VARIABLE, token.toUtf8());
    fn();
}

WindowMethods::WindowMethods(api::Api& api, QQuickWindow& main,
                             Activator activate, QObject* parent)
    : QObject(parent),
      Api_(api),
      Main_(&main),
      Activate_(activate
                    ? std::move(activate)
                    : [](QQuickWindow& window) { window.requestActivate(); }),
      Said_(Current()) {
    api::Dispatcher& dispatch = Api_.Dispatch();
    const auto add = [&](const QString& method, rpc::Handler handler) {
        if (dispatch.Register(method, std::move(handler))) {
            Registered_.append(method);
        } else {
            qWarning(
                "roost: %s is already registered; the window does not "
                "answer it",
                qUtf8Printable(method));
        }
    };
    add(QStringLiteral("window.get"),
        [this](const rpc::Call& /*call*/) { return rpc::Ready(Get()); });
    add(QStringLiteral("window.shownSessions"),
        [this](const rpc::Call& /*call*/) {
            return rpc::Ready(ShownSessions());
        });
    add(QStringLiteral("window.raise"), [this](const rpc::Call& call) {
        return rpc::Ready(Raise(call.Params));
    });
    connect(qGuiApp, &QGuiApplication::focusWindowChanged, this,
            &WindowMethods::Refresh);
    connect(&Api_, &api::Api::Connected, this, &WindowMethods::Refresh);
    connect(&Api_, &api::Api::Disconnected, this, &WindowMethods::Refresh);
}

WindowMethods::~WindowMethods() {
    for (const QString& method : Registered_) {
        Api_.Dispatch().Unregister(method);
    }
}

WindowMethods::State WindowMethods::Current() const {
    return State{
        .Focused = Main_ != nullptr && QGuiApplication::focusWindow() == Main_,
        .Connected = Api_.IsConnected(),
    };
}

void WindowMethods::Refresh() {
    if (!api::CheckThread(*this, "WindowMethods::Refresh")) {
        return;
    }
    const State now = Current();
    if (now == Said_) {
        return;
    }
    if (Saying_) {
        // Called from a listener of window.changed: say it when that returns.
        QMetaObject::invokeMethod(this, &WindowMethods::Refresh,
                                  Qt::QueuedConnection);
        return;
    }
    Said_ = now;
    Saying_ = true;
    const auto done = qScopeGuard([this] { Saying_ = false; });
    const bool said = Api_.Bus().Emit(
        QStringLiteral("window.changed"),
        QJsonObject{{QStringLiteral("focused"), now.Focused},
                    {QStringLiteral("connected"), now.Connected}});
    Q_ASSERT(said);
    Q_UNUSED(said)
}

QJsonValue WindowMethods::Get() const {
    if (!api::CheckThread(*this, "WindowMethods::Get")) {
        return QJsonValue::Null;
    }
    const State now = Current();
    return QJsonObject{{QStringLiteral("focused"), now.Focused},
                       {QStringLiteral("connected"), now.Connected}};
}

QJsonValue WindowMethods::ShownSessions() const {
    if (!api::CheckThread(*this, "WindowMethods::ShownSessions")) {
        return QJsonValue::Null;
    }
    QJsonArray sessions;
    QSet<QString> seen;
    // A hidden or minimized window shows nothing, whatever its items say.
    if (Main_ != nullptr && Main_->isVisible() &&
        Main_->visibility() != QWindow::Minimized) {
        CollectSessions(*Main_->contentItem(), sessions, seen);
    }
    return QJsonObject{{QStringLiteral("sessions"), sessions}};
}

rpc::Result WindowMethods::Raise(const QJsonValue& params) {
    if (!api::CheckThread(*this, "WindowMethods::Raise")) {
        return std::unexpected(api::WrongThread());
    }
    const QJsonValue token =
        params.toObject().value(QStringLiteral("activationToken"));
    if (!token.isUndefined() && !token.isNull() && !token.isString()) {
        return InvalidParams(QStringLiteral(
            "window.raise takes {activationToken?}: a string, the token of "
            "the activation that asks for the focus"));
    }
    if (Main_ != nullptr) {
        Main_->raise();
        WithActivationToken(token.toString(), [this] { Activate_(*Main_); });
    }
    return QJsonValue(QJsonValue::Null);
}

}  // namespace roost
