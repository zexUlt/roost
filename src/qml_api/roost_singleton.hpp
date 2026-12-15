#pragma once

#include <QtQml/qqmlregistration.h>
#include <QJSEngine>
#include <QJSValue>
#include <QObject>
#include <QQmlContext>
#include <QQmlEngine>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QVariantMap>
#include <Qt>

#include "api/api.hpp"
#include "core/log_handler.hpp"
#include "qml_api/bottom_panel.hpp"
#include "qml_api/bus_adapter.hpp"
#include "qml_api/calling_context.hpp"
#include "qml_api/commands_adapter.hpp"
#include "qml_api/logs.hpp"
#include "qml_api/sessions_model.hpp"
#include "qml_api/store_adapter.hpp"
#include "qml_api/theme.hpp"
#include "qml_api/updates.hpp"

namespace roost {

// The singleton Roost of module Roost.Api (design.md §5): the window's API as
// QML sees it. Thin adapters over api::Api: every method goes through its
// dispatcher, and an answer comes to a callback(error, result) in the GUI
// thread (error is null or {code, message, data?}).
//
// The engine owns the object. The shell gives it the Api with setApi before
// any QML that uses it is loaded; the Api must outlive the engine.
class RoostSingleton : public QObject {
    Q_OBJECT
    QML_NAMED_ELEMENT(Roost)
    QML_SINGLETON
    Q_PROPERTY(roost::CommandsAdapter* commands READ commands CONSTANT)
    Q_PROPERTY(roost::SessionsModel* sessions READ sessions CONSTANT)
    Q_PROPERTY(roost::StoreAdapter* store READ store CONSTANT)
    Q_PROPERTY(roost::BusAdapter* bus READ bus CONSTANT)
    // The colours of the window by role (ADR 009: the built-in plugins read
    // them here too). Present before setApi.
    Q_PROPERTY(roost::Theme* theme READ theme CONSTANT)
    // The log files and how many warnings and errors are unseen (the log
    // plugin). Present before setApi; without roostd it counts the window's
    // own.
    Q_PROPERTY(roost::Logs* logs READ logs CONSTANT)
    // Whether a newer release is out (design.md §17). Present before
    // setApi, and idle without an API.
    Q_PROPERTY(roost::Updates* updates READ updates CONSTANT)
    // The panel of the bottom area of the window (design.md §6). Present
    // before setApi; without the window's controller open() only warns.
    Q_PROPERTY(roost::BottomPanel* bottomPanel READ bottomPanel CONSTANT)
    // Whether the window is connected to roostd now.
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    // Whether the window has the keymap table (design.md §16). False before
    // the first answer of roostd, after a lost connection, and in a window
    // without an API: the keys of the table do not work then.
    Q_PROPERTY(bool keymapLoaded READ keymapLoaded NOTIFY keymapLoadedChanged)
    // The problems of the keymap table as roostd answered them (the texts of
    // design.md §16: keymap.json and the keys of the plugins). Empty while the
    // table is not loaded.
    Q_PROPERTY(QStringList keymapProblems READ keymapProblems NOTIFY
                   keymapProblemsChanged)
    // Counts the changes of the keymap table (a load, a rebind, a lost
    // connection): a binding that calls keyOf reads it, so that it is
    // evaluated again.
    Q_PROPERTY(
        int keymapRevision READ keymapRevision NOTIFY keymapRevisionChanged)
    // The key of the standard Copy of the platform as a menu shows it
    // ("⌘C" on macOS, "Ctrl+C" on Linux), for a Copy that no command of the
    // keymap stands behind (the text of a chat message).
    Q_PROPERTY(QString copyKey READ copyKey CONSTANT)
    // What is wrong with settings.shellScrollbackLines, as the log says it
    // (core/shell_scrollback.hpp); empty when the value is fine or absent.
    Q_PROPERTY(QString shellScrollbackProblem READ shellScrollbackProblem NOTIFY
                   shellScrollbackProblemChanged)

public:
    static RoostSingleton* create(QQmlEngine* qmlEngine, QJSEngine* jsEngine);
    ~RoostSingleton() override;

    // From C++ only, once. Creates the parts that QML reaches by property.
    void setApi(api::Api& api);

    CommandsAdapter* commands() const { return Commands_; }
    SessionsModel* sessions() const { return Sessions_; }
    StoreAdapter* store() const { return Store_; }
    BusAdapter* bus() const { return Bus_; }
    Theme* theme() const { return Theme_; }
    Logs* logs() const { return Logs_; }
    Updates* updates() const { return Updates_; }
    BottomPanel* bottomPanel() const { return BottomPanel_; }
    bool connected() const { return Connected_; }
    bool keymapLoaded() const { return KeymapLoaded_; }
    const QStringList& keymapProblems() const { return KeymapProblems_; }
    int keymapRevision() const { return KeymapRevision_; }
    QString copyKey() const;
    const QString& shellScrollbackProblem() const {
        return ShellScrollbackProblem_;
    }

    // From C++ only. The window's API, or null until setApi (and in a window
    // that has none, such as the one of `roost --session`). The terminal item
    // reaches the IO thread through it.
    api::Api* api() const { return Api_; }

    // From C++ only. Returns the owner of the one-shot calls that QML code
    // makes from `context` (or a context below it). The owner belongs to the
    // context: when it is destroyed, their callbacks are not called, and a call
    // made after that is dropped. The loader may delete the owner first to
    // start unloading; deleting the context alone is also enough. A call from
    // a context with no registered one above it belongs to the singleton.
    // GUI thread.
    void bindCallOwnerPanel(const QObject* owner, QObject* panel) {
        Owners_.bindPanel(owner, panel);
    }

    // `plugin` is the id of the plugin whose panel the context is: the
    // methods that a plugin may call only for its own (keymap.setCommand,
    // keymap.resetCommand) are judged by it. Empty: no plugin.
    QObject* registerCallOwner(QQmlContext* context,
                               const QString& plugin = {}) {
        return Owners_.add(context, plugin);
    }

    // The files under `directory` are the code of `plugin`: see
    // CallOwners::addPluginDirectory. Its QML and JS files also log under the
    // category roost.plugin.<id>, as its native library does
    // (SetLogCategoryOfFiles).
    void addPluginDirectory(const QString& plugin, const QString& directory) {
        Owners_.addPluginDirectory(plugin, directory);
        SetLogCategoryOfFiles(directory, PluginLogCategory(plugin));
    }
    void dropPluginDirectory(const QString& plugin) {
        Owners_.dropPluginDirectory(plugin);
        DropLogCategoryOfFiles(PluginLogCategory(plugin));
    }

    // Any method of the dispatcher by name, as host->call of the C SDK does.
    // callback(error, result).
    Q_INVOKABLE void call(const QString& method,
                          const QJSValue& params = QJSValue(),
                          const QJSValue& callback = QJSValue());

    // The session commands of the agents in the answer of
    // Roost.call("plugins.list"): [{agent, verb, id}] for each agent and each
    // of `verbs` whose "<agent>.<verb>" some plugin declares (AgentCommandIds).
    // A window-local helper: it has no twin in host->call.
    Q_INVOKABLE QVariantList agentCommandIds(const QVariantMap& list,
                                             const QStringList& verbs) const;

    // The id of the plugin whose code is calling, "" for the window's own: the
    // plugin that has a frame among the JS frames that are running. A window
    // helper that a plugin must not reach asks it first (the keys of the
    // settings window). A window-local helper, as bindingKey: it has no twin in
    // host->call.
    Q_INVOKABLE QString callerPlugin() const;

    // The Qt key a binding matches for a QML KeyEvent: event.key on a Latin
    // layout, else the key the US layout types at the physical position of the
    // key (the letter j for the Russian "о", Qt.Key_Less for Shift+"б"). A
    // window-local helper, not a dispatcher method: it has no twin in
    // host->call. QQuickKeyEvent does not expose nativeVirtualKey, which macOS
    // needs, so the singleton records the native codes of the last key event
    // in an application event filter and uses them when the recorded key and
    // modifiers equal the KeyEvent's; otherwise event.key is returned. Call
    // it from a key handler, while the event is being delivered.
    Q_INVOKABLE int bindingKey(QObject* event) const;

    // The key of a command as a menu shows it in its key column ("⇧⌘Y" on
    // macOS, "Ctrl+Shift+Y" on Linux), from the keymap table as it is now:
    // the same text as the menu bar and the palette. The key without a panel
    // type if the command has one, else the first one; "" for no key or no
    // table. A window-local helper: it has no twin in host->call. Read
    // keymapRevision in a binding so that a rebind updates it.
    Q_INVOKABLE QString keyOf(const QString& commandId) const;

signals:
    void connectedChanged();
    // The list that roostd gave for plugins.list was fetched again: at the
    // first answer and after each new connection (the cache that
    // Roost.call("plugins.list") answers from is the new one by then).
    void pluginsChanged();
    void keymapLoadedChanged();
    void keymapProblemsChanged();
    void keymapRevisionChanged();
    void shellScrollbackProblemChanged();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    explicit RoostSingleton(QJSEngine& engine);
    void setConnected(bool connected);
    // Copies the problems of the keymap table; writes to the log each problem
    // of keymap.json that the previous list did not have (the list is empty
    // after a lost connection, so a reconnect writes them again).
    void UpdateKeymapProblems();

    // The last key event the application filter saw.
    struct RecordedKey {
        int Key = 0;
        Qt::KeyboardModifiers Modifiers;
        quint32 NativeScanCode = 0;
        quint32 NativeVirtualKey = 0;
        quint32 NativeModifiers = 0;
        bool Valid = false;
    };

    QJSEngine& Engine_;
    RecordedKey Recorded_;
    CallOwners Owners_;
    api::Api* Api_ = nullptr;
    CommandsAdapter* Commands_ = nullptr;
    SessionsModel* Sessions_ = nullptr;
    StoreAdapter* Store_ = nullptr;
    BusAdapter* Bus_ = nullptr;
    Theme* Theme_ = nullptr;
    Logs* Logs_ = nullptr;
    Updates* Updates_ = nullptr;
    BottomPanel* BottomPanel_ = nullptr;
    bool Connected_ = false;
    bool KeymapLoaded_ = false;
    QStringList KeymapProblems_;
    int KeymapRevision_ = 0;
    QString ShellScrollbackProblem_;
};

}  // namespace roost
