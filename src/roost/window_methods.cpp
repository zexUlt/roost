#include "roost/window_methods.hpp"

#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonObject>
#include <QQuickItem>
#include <QSet>
#include <QtLogging>

#include <expected>

#include "api/thread_check.hpp"
#include "qml_api/terminal_item.hpp"

namespace roost {

namespace {

constexpr const char* ACTIVATION_TOKEN_VARIABLE = "XDG_ACTIVATION_TOKEN";

rpc::Result InvalidParams(const QString& message) {
    return std::unexpected(
        rpc::Error::FromCode(rpc::EErrorCode::InvalidParams, message));
}

// The sessions that the visible terminals at or below `item` show, in the
// order of the tree. The terminal is the one the shell reads the session of
// its panel from (roost/shell.cpp, OpeningOf): its `session` is the SessionRef
// the panel is linked to; an item that is not visible shows nothing, and
// neither do its children.
void CollectSessions(const QQuickItem& item, QJsonArray& sessions,
                     QSet<QString>& seen) {
    if (!item.isVisible()) {
        return;
    }
    if (const auto* terminal = qobject_cast<const TerminalItem*>(&item)) {
        const QVariantMap ref = terminal->sessionRef().toMap();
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
    qputenv(ACTIVATION_TOKEN_VARIABLE, token.toUtf8());
    fn();
    qunsetenv(ACTIVATION_TOKEN_VARIABLE);
}

WindowMethods::WindowMethods(api::Api& api, QQuickWindow& main, QObject* parent)
    : QObject(parent), Api_(api), Main_(&main), Said_(Current()) {
    api::Dispatcher& dispatch = Api_.Dispatch();
    const bool getting = dispatch.Register(
        QStringLiteral("window.get"),
        [this](const rpc::Call& /*call*/) { return rpc::Ready(Get()); });
    const bool listing =
        dispatch.Register(QStringLiteral("window.shownSessions"),
                          [this](const rpc::Call& /*call*/) {
                              return rpc::Ready(ShownSessions());
                          });
    const bool raising = dispatch.Register(
        QStringLiteral("window.raise"), [this](const rpc::Call& call) {
            return rpc::Ready(Raise(call.Params));
        });
    Q_ASSERT(getting && listing && raising);
    Q_UNUSED(getting)
    Q_UNUSED(listing)
    Q_UNUSED(raising)
    connect(qGuiApp, &QGuiApplication::focusWindowChanged, this,
            &WindowMethods::Refresh);
    connect(&Api_, &api::Api::Connected, this, &WindowMethods::Refresh);
    connect(&Api_, &api::Api::Disconnected, this, &WindowMethods::Refresh);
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
    Said_ = now;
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
    if (Main_ != nullptr) {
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
        WithActivationToken(token.toString(),
                            [this] { Main_->requestActivate(); });
    }
    return QJsonValue(QJsonValue::Null);
}

}  // namespace roost
