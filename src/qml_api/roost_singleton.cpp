#include "qml_api/roost_singleton.hpp"

#include <QCoreApplication>
#include <QEvent>
#include <QJsonArray>
#include <QJsonValue>
#include <QKeyEvent>
#include <QKeySequence>
#include <QtLogging>

#include "api/dispatcher.hpp"
#include "core/protocol.hpp"
#include "core/shell_scrollback.hpp"
#include "qml_api/agent_commands.hpp"
#include "qml_api/js_callback.hpp"
#include "qml_api/menu_key.hpp"
#include "terminal/physical_keys.hpp"
#include "terminal/qt_key_mapping.hpp"

namespace roost {

RoostSingleton::RoostSingleton(QJSEngine& engine)
    : Engine_(engine),
      Theme_(new Theme(this)),
      Logs_(new Logs(protocol::LogDirectory(protocol::SocketPath()),
                     InstalledLogCounts(), Logs::INTERVAL_MS, Logs::SystemClock,
                     this)),
      Updates_(new Updates(this)),
      BottomPanel_(new BottomPanel(this)) {}

RoostSingleton* RoostSingleton::create(QQmlEngine* /*qmlEngine*/,
                                       QJSEngine* jsEngine) {
    auto* const singleton = new RoostSingleton(*jsEngine);
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        app->installEventFilter(singleton);
    }
    return singleton;
}

RoostSingleton::~RoostSingleton() {
    if (QCoreApplication* const app = QCoreApplication::instance()) {
        app->removeEventFilter(this);
    }
}

bool RoostSingleton::eventFilter(QObject* /*watched*/, QEvent* event) {
    if (event->type() == QEvent::KeyPress ||
        event->type() == QEvent::KeyRelease) {
        const auto& keyEvent = static_cast<const QKeyEvent&>(*event);
        if (event->type() == QEvent::KeyPress) {
            const ENativeKeyCodes codes =
                QtKeyOptions::ForThisPlatform().NativeKeys;
            ObserveLayout(keyEvent.key(), keyEvent.modifiers(),
                          PhysicalKey(codes, NativeKeyCode(keyEvent, codes)));
        }
        Recorded_ = {.Key = keyEvent.key(),
                     .Modifiers = keyEvent.modifiers(),
                     .NativeScanCode = keyEvent.nativeScanCode(),
                     .NativeVirtualKey = keyEvent.nativeVirtualKey(),
                     .NativeModifiers = keyEvent.nativeModifiers(),
                     .Valid = true};
    }
    return false;
}

int RoostSingleton::bindingKey(QObject* event) const {
    if (event == nullptr) {
        return 0;
    }
    const int key = event->property("key").toInt();
    const auto modifiers =
        Qt::KeyboardModifiers::fromInt(event->property("modifiers").toUInt());
    EKey physical = EKey::Unidentified;
    if (Recorded_.Valid && Recorded_.Key == key &&
        Recorded_.Modifiers == modifiers) {
        const QKeyEvent recorded(
            QEvent::KeyPress, key, modifiers, Recorded_.NativeScanCode,
            Recorded_.NativeVirtualKey, Recorded_.NativeModifiers);
        const ENativeKeyCodes codes =
            QtKeyOptions::ForThisPlatform().NativeKeys;
        physical = PhysicalKey(codes, NativeKeyCode(recorded, codes));
    }
    return BindingKey(key, modifiers, physical, NonLatinLayout());
}

void RoostSingleton::setApi(api::Api& api) {
    if (Api_ != nullptr) {
        qWarning("roost: Roost.setApi called twice; ignored");
        return;
    }
    Api_ = &api;
    Commands_ = new CommandsAdapter(api, Engine_, Owners_, this);
    Sessions_ = new SessionsModel(api, Engine_, Owners_, this);
    Store_ = new StoreAdapter(api, Engine_, Owners_, this);
    Bus_ = new BusAdapter(api, Engine_, Owners_, this);
    Updates_->attach(api);
    Logs_->attach(api);
    Connected_ = api.IsConnected();
    // The theme follows settings.theme, and the terminals follow the theme:
    // the ones open now and the ones opened later (design.md §5).
    connect(Theme_, &Theme::terminalColorsChanged, this,
            [this] { Api_->Io().SetColors(Theme_->terminalColors()); });
    Api_->Io().SetColors(Theme_->terminalColors());
    // The history of shells follows settings.shellScrollbackLines, as
    // roostd's does (core/shell_scrollback.hpp); a document that cannot be
    // read gives the default, which roostd uses then too.
    const auto followScrollback = [this](const QJsonObject& document) {
        const ShellScrollback scrollback = ReadShellScrollback(document);
        // Once for each distinct problem, not on every write of the settings.
        if (scrollback.Problem != ShellScrollbackProblem_) {
            ShellScrollbackProblem_ = scrollback.Problem;
            if (!ShellScrollbackProblem_.isEmpty()) {
                qWarning("roost: %s", qUtf8Printable(ShellScrollbackProblem_));
            }
            emit shellScrollbackProblemChanged();
        }
        Api_->Io().SetShellScrollback(scrollback.Lines);
    };
    followScrollback(QJsonObject());
    connect(&api.Store(), &api::StoreService::Changed, this,
            [this, followScrollback](const QString& plugin,
                                     const QJsonObject& document) {
                if (plugin == QLatin1String("settings")) {
                    followScrollback(document);
                    Theme_->follow(document);
                    Updates_->follow(document);
                } else if (plugin == QLatin1String("updates")) {
                    Updates_->followState(document);
                }
            });
    connect(&api, &api::Api::Connected, this, [this, followScrollback] {
        // A settings that cannot be read leaves the theme as it is, and the
        // check for updates on, as by default.
        Api_->Store()
            .Get(QStringLiteral("settings"))
            .then(this, [this, followScrollback](const rpc::Result& result) {
                if (result) {
                    const QJsonObject document =
                        result->toObject().value("document").toObject();
                    followScrollback(document);
                    Theme_->follow(document);
                    Updates_->follow(document);
                } else {
                    Updates_->follow(QJsonObject());
                }
            });
        // The dismissed version. A document that cannot be read is an empty
        // one: the offer is shown, and the dismissal is written anew.
        Api_->Store()
            .Get(QStringLiteral("updates"))
            .then(this, [this](const rpc::Result& result) {
                Updates_->followState(
                    result ? result->toObject()
                                 .value(QStringLiteral("document"))
                                 .toObject()
                           : QJsonObject());
            });
    });
    connect(&api, &api::Api::Connected, this, [this] { setConnected(true); });
    connect(&api, &api::Api::Disconnected, this,
            [this] { setConnected(false); });
    connect(&api.Plugins(), &api::PluginService::Changed, this,
            &RoostSingleton::pluginsChanged);
    // Changed comes at each load, replacement and drop of the table.
    KeymapLoaded_ = api.Keymap().IsLoaded();
    connect(&api.Keymap(), &api::KeymapService::Changed, this, [this] {
        if (const bool loaded = Api_->Keymap().IsLoaded();
            loaded != KeymapLoaded_) {
            KeymapLoaded_ = loaded;
            emit keymapLoadedChanged();
        }
        ++KeymapRevision_;
        emit keymapRevisionChanged();
        UpdateKeymapProblems();
    });
    UpdateKeymapProblems();
    // A binding read before the API was set reads the table again.
    ++KeymapRevision_;
    emit keymapRevisionChanged();
}

void RoostSingleton::call(const QString& method, const QJSValue& params,
                          const QJSValue& callback) {
    QObject* const context = Owners_.contextFor(Engine_, this, method);
    if (context == nullptr) {
        return;
    }
    if (Api_ == nullptr) {
        answerLater(Engine_, context, callback, method,
                    std::unexpected(rpc::Error::FromCode(
                        rpc::EErrorCode::InternalError,
                        QStringLiteral("the API of the window is not set"))));
        return;
    }
    // The plugin is looked for only where the answer depends on it: the walk
    // of the JS stack costs a path lookup for each frame.
    callMethod(
        *Api_, Engine_, context, method, toJson(Engine_, params), callback, {},
        api::Dispatcher::JudgesPlugin(method) ? Owners_.callingPlugin(Engine_)
                                              : QString());
}

QVariantList RoostSingleton::agentCommandIds(const QVariantMap& list,
                                             const QStringList& verbs) const {
    return AgentCommandIds(list, verbs);
}

QString RoostSingleton::keyOf(const QString& commandId) const {
    if (Api_ == nullptr) {
        return {};
    }
    return MenuKeyOfCommand(
        Api_->Keymap().Table().value(QStringLiteral("bindings")).toArray(),
        commandId, HostPlatform());
}

QString RoostSingleton::copyKey() const {
    return QKeySequence(QKeySequence::Copy).toString(QKeySequence::NativeText);
}

QString RoostSingleton::callerPlugin() const {
    return Owners_.callingPlugin(Engine_);
}

void RoostSingleton::UpdateKeymapProblems() {
    QStringList problems;
    for (const QJsonValue& problem :
         Api_->Keymap().Table().value(QStringLiteral("problems")).toArray()) {
        problems.append(problem.toString());
    }
    if (problems == KeymapProblems_) {
        return;
    }
    // Only the new ones of keymap.json: roostd writes the problems of the
    // plugins' keys to its own log.
    for (const QString& problem : problems) {
        if (problem.startsWith(QStringLiteral("keymap.json ")) &&
            !KeymapProblems_.contains(problem)) {
            qWarning("roost: %s", qUtf8Printable(problem));
        }
    }
    KeymapProblems_ = problems;
    emit keymapProblemsChanged();
}

void RoostSingleton::setConnected(bool connected) {
    if (Connected_ != connected) {
        Connected_ = connected;
        emit connectedChanged();
    }
}

}  // namespace roost
