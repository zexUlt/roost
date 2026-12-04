#include "notifications/window/window_notifications.hpp"

#include <QJsonArray>
#include <QPointer>
#include <QtLogging>

#include <roost/plugin_qt.hpp>

#include <utility>

namespace roost::notifications {

namespace {

constexpr std::string_view SHOW_EVENT = "notifications.show";
constexpr std::string_view FOCUSED_EVENT = "shell.windowFocused";
constexpr std::string_view CHANGED_EVENT = "window.changed";
constexpr std::string_view OPEN_COMMAND = "sessions.open";
// The notifications that name a session and are not clicked: the oldest are
// forgotten past this many.
constexpr std::size_t MAX_TARGETS = 100;

// Whether the answer of window.shownSessions lists the session.
bool Lists(const sdk::Reply& answer, const QString& agent,
           const QString& session) {
    if (!answer.Ok || agent.isEmpty() || session.isEmpty()) {
        return false;
    }
    const QJsonArray sessions = sdk::qt::ParseJson(answer.Result)
                                    .toObject()
                                    .value(QStringLiteral("sessions"))
                                    .toArray();
    for (const QJsonValue& entry : sessions) {
        const QJsonObject shown = entry.toObject();
        if (shown.value(QStringLiteral("agent")).toString() == agent &&
            shown.value(QStringLiteral("id")).toString() == session) {
            return true;
        }
    }
    return false;
}

}  // namespace

WindowNotifications::WindowNotifications(sdk::Host& host,
                                         DesktopNotifier& notifier,
                                         QString windowId, QObject* parent)
    : QObject(parent),
      Host_(host),
      Notifier_(notifier),
      WindowId_(std::move(windowId)),
      OwnMemory_(std::make_unique<FocusMemory>()),
      Memory_(*OwnMemory_) {
    Start();
}

WindowNotifications::WindowNotifications(sdk::Host& host,
                                         DesktopNotifier& notifier,
                                         QString windowId, FocusMemory& memory,
                                         QObject* parent)
    : QObject(parent),
      Host_(host),
      Notifier_(notifier),
      WindowId_(std::move(windowId)),
      Memory_(memory) {
    Start();
}

void WindowNotifications::Start() {
    // The state of the window now; the events after it are newer.
    Host_.Call("window.get", {},
               [self = QPointer<WindowNotifications>(this)](sdk::Reply answer) {
                   if (!self || !answer.Ok || self->StateKnown_) {
                       return;
                   }
                   const QJsonObject state =
                       sdk::qt::ParseJson(answer.Result).toObject();
                   self->OnWindowState(
                       state.value(QStringLiteral("focused")).toBool(),
                       state.value(QStringLiteral("connected")).toBool());
               });
    Shown_ = Host_.Subscribe(SHOW_EVENT, [this](const sdk::Event& event) {
        OnShow(sdk::qt::ParseJson(event.Payload));
    });
    Focus_ = Host_.Subscribe(FOCUSED_EVENT, [this](const sdk::Event& event) {
        Memory_.LastFocused = sdk::qt::ParseJson(event.Payload)
                                  .toObject()
                                  .value(QStringLiteral("window"))
                                  .toString();
    });
    Changed_ = Host_.Subscribe(CHANGED_EVENT, [this](const sdk::Event& event) {
        const QJsonObject state = sdk::qt::ParseJson(event.Payload).toObject();
        StateKnown_ = true;
        OnWindowState(state.value(QStringLiteral("focused")).toBool(),
                      state.value(QStringLiteral("connected")).toBool());
    });
    if (!Shown_ || !Focus_ || !Changed_) {
        Host_.Log(sdk::ELogLevel::Warning,
                  "desktop notifications are off: cannot subscribe");
    }
    connect(&Notifier_, &DesktopNotifier::Activated, this,
            &WindowNotifications::OnActivated);
}

void WindowNotifications::OnWindowState(bool focused, bool connected) {
    const bool wasFocused = std::exchange(Focused_, focused);
    const bool wasConnected = std::exchange(Connected_, connected);
    if (!connected) {
        if (wasConnected) {
            Memory_.WasLast = IsLastFocused();
            Memory_.LastFocused.clear();
        }
        // Not connected: the connection says it again when it is back.
        return;
    }
    if (!wasConnected) {
        const bool wasLast = std::exchange(Memory_.WasLast, false);
        if (focused || wasLast) {
            PublishFocus();
        }
    } else if (focused && !wasFocused) {
        PublishFocus();
    }
}

void WindowNotifications::PublishFocus() {
    Host_.Publish(
        FOCUSED_EVENT,
        sdk::qt::ToJson(QJsonObject{{QStringLiteral("window"), WindowId_}}));
}

void WindowNotifications::OnShow(const QJsonValue& payload) {
    if (!IsLastFocused()) {
        return;
    }
    // The answers come in the order of the calls, and so do the notifications.
    Host_.Call("window.shownSessions", {},
               [self = QPointer<WindowNotifications>(this),
                shown = payload.toObject()](sdk::Reply answer) {
                   if (self) {
                       self->Decide(shown, answer);
                   }
               });
}

void WindowNotifications::Decide(const QJsonObject& shown,
                                 const sdk::Reply& answer) {
    const QString agent = shown.value(QStringLiteral("agent")).toString();
    const QString session = shown.value(QStringLiteral("session")).toString();
    // The user is looking at that session in this window: nothing to tell.
    if (Focused_ && Lists(answer, agent, session)) {
        return;
    }
    const quint64 id = NextId_++;
    if (!agent.isEmpty() && !session.isEmpty()) {
        Targets_.emplace(id, Target{.Agent = agent, .Session = session});
        while (Targets_.size() > MAX_TARGETS) {
            Targets_.erase(Targets_.begin());
        }
    }
    Notifier_.Show(QString::number(id),
                   shown.value(QStringLiteral("title")).toString(),
                   shown.value(QStringLiteral("body")).toString());
}

void WindowNotifications::OnActivated(const QString& id,
                                      const QString& activationToken) {
    QJsonObject params;
    if (!activationToken.isEmpty()) {
        params.insert(QStringLiteral("activationToken"), activationToken);
    }
    Host_.Call("window.raise", sdk::qt::ToJson(params),
               [self = QPointer<WindowNotifications>(this)](sdk::Reply answer) {
                   if (self && !answer.Ok) {
                       self->Host_.Log(
                           sdk::ELogLevel::Warning,
                           "cannot raise the window for a notification: " +
                               answer.Failure.Message);
                   }
               });
    const auto target = Targets_.find(id.toULongLong());
    if (target == Targets_.end()) {
        return;
    }
    const Target opened = target->second;
    Targets_.erase(target);
    OpenSession(opened);
}

void WindowNotifications::OpenSession(const Target& target) {
    const QJsonObject run{
        {QStringLiteral("command"),
         QString::fromUtf8(OPEN_COMMAND.data(), OPEN_COMMAND.size())},
        {QStringLiteral("args"),
         QJsonObject{{QStringLiteral("agent"), target.Agent},
                     {QStringLiteral("id"), target.Session}}}};
    Host_.Call("commands.run", sdk::qt::ToJson(run),
               [self = QPointer<WindowNotifications>(this)](sdk::Reply answer) {
                   if (self && !answer.Ok) {
                       self->Host_.Log(
                           sdk::ELogLevel::Warning,
                           "cannot open the session of a notification: " +
                               answer.Failure.Message);
                   }
               });
}

}  // namespace roost::notifications
