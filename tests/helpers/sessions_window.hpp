// A window of the shell against the real roostd with the real Claude plugin
// behind a fake `claude`, with the built-in plugins `sessions` and `terminal`:
// what the tests of the sessions panel drive. What the user sees is read from
// the panels, and keys go through the window, to whatever has the focus.

#pragma once

#include <QAbstractItemModel>
#include <QDir>
#include <QJsonObject>
#include <QKeyEvent>
#include <QList>
#include <QObject>
#include <QProcess>
#include <QQmlApplicationEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QString>
#include <QStringList>
#include <QTemporaryDir>

#include <functional>
#include <memory>

#include "api/api.hpp"
#include "helpers/process_lifeline.hpp"
#include "notifications/window/desktop_notifier.hpp"
#include "notifications/window/window_notifications.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/terminal_item.hpp"
#include "roost/key_matcher.hpp"
#include "roost/plugin_loader.hpp"
#include "roost/shell.hpp"
#include "roost/window_methods.hpp"
#include "sdk_host/host.hpp"
#include "terminal/terminal_session.hpp"

namespace roost::testing {

inline constexpr int TIMEOUT_MS = 10000;
inline const QString LIST = "sessions.list";
inline const QString TERMINAL = "terminal.view";
// How often the adapter runs the fake `claude agents`.
inline constexpr int POLL_MS = 200;
inline constexpr int NO_CURSOR = -1;
inline constexpr int ON_HEADER = -2;
inline const QString EMPTY_TEXT = "No session. Choose one in the list.";

// The sessions of tests/fixtures/claude_agents.json that `claude agents` lists,
// in the order roostd answers.
inline const QString ALPHA = "bg-0a1b2c3d";
inline const QString BETA = "bg-1b2c3d4e";
inline const QString GAMMA = "bg-2c3d4e5f";
inline const QString DELTA = "bg-3d4e5f60";
inline const QStringList ORDER = {ALPHA, BETA, GAMMA, DELTA};

// Each query answered once; a digit after the 1 would be more than once.
inline const QRegularExpression ANSWERED_ONCE(
    QStringLiteral(R"(answers da1=1 cpr=1(?!\d))"));

// What row 5 of the TUI shows once "world" has arrived, whatever the split. No
// 'e', 'q' or 'x': fake_tui takes them for commands when one arrives in a read
// of its own.
inline const QRegularExpression TYPED_WORLD(
    QStringLiteral(R"(input (?:d|ld|rld|orld|world) total=5(?!\d))"));

// The modifier Qt delivers for the physical Control key, written out per
// platform on purpose: deriving it from the options under test would pass
// whatever they said. On macOS Qt names the Command key Control and the
// Control key Meta.
#ifdef Q_OS_MACOS
inline constexpr Qt::KeyboardModifier CONTROL_KEY = Qt::MetaModifier;
#else
inline constexpr Qt::KeyboardModifier CONTROL_KEY = Qt::ControlModifier;
#endif

// A fake `claude`, steered by the files next to it: agents.json is what
// `agents` prints, and `attach <id>` runs fake_tui, which shows the id as its
// greeting. In the root directory, so that the greeting shares its row with a
// short cwd and does not wrap.
inline constexpr const char* FAKE_CLAUDE = R"sh(#!/bin/sh
dir=$(dirname "$0")
case "$1" in
agents) cat "$dir/agents.json" ;;
attach) cd / && FAKE_TUI_GREETING=$2 exec "$dir/fake_tui" ;;
*) exit 2 ;;
esac
)sh";

// A `claude` that cannot list.
inline constexpr const char* BROKEN_CLAUDE = R"sh(#!/bin/sh
echo "claude is broken" >&2
exit 2
)sh";

// Whether a roostd, perhaps still starting, answers hello at the path.
bool Greets(const QString& socketPath);

// What the terminal shows, as the VT sequences that rebuild it.
QString Screen(const std::shared_ptr<TerminalSession>& session);

// Every warning fails the test but one of Qt's font database, which the first
// text of a process draws with and which depends on the machine's fonts.
void FailOnWarnings();

QString Greeting(const QString& id);

QByteArray ReadFile(const QString& path);

// The waits of the window are void functions with QTRY_* inside: a failure
// ends the function only. These end the case at the first failure, so that it
// does not go on to the checks that follow and fail again for the same cause.
#define WAIT_FOR_EFFECTS()                \
    do {                                  \
        WaitForEffects();                 \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)
#define PIN_LIST_CLOCK(id, afterMs)       \
    do {                                  \
        PinListClock(id, afterMs);        \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)
#define FLUSH_DEFERRED_CALLS()            \
    do {                                  \
        FlushDeferredCalls();             \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)

class SessionsWindow : public QObject {
public:
    // The start and the end of a test case: a new directory for the daemon, the
    // fake claude and the config; the window, the daemon and the switches of
    // the case gone.
    void Prepare();
    void Teardown();

    QString SocketPath() const { return Dir_->filePath("roostd.sock"); }
    QString AgentsPath() const { return Dir_->filePath("bin/agents.json"); }

    bool WriteFakeClaude(const char* script) const;

    // The script of the fake claude replaced whole, for a case that changes
    // what the agent does while the window is up (the next daemon runs it).
    bool ReplaceClaude(const char* script) const;

    // `claude agents` lists the sessions of the fixture but those in `gone`;
    // the file is replaced whole, so that no run reads half of it.
    bool ListWithout(const QStringList& gone) const;

    // The plugins directory of the case: the built-in plugins, without
    // `terminal` (no panel terminal.view) when WithoutTerminal_ is set, and
    // `claude` polling every POLL_MS.
    bool LinkPlugins() const;

    // The `notifications` plugin of the case, without its native library.
    bool LinkNotifications(const QDir& plugins) const;
    bool StartDaemon();

    // roostd ends the way it does at a SIGTERM.
    void StopDaemon();

    // The window of the shell, connected to the daemon, with the panels
    // loaded; waits until both slots hold theirs and the list has its rows
    // (`rows`, none when the sessions cannot be listed or `empty` says the
    // list starts without any). `beforeStart`, when given, runs after the fake
    // claude is written and before the daemon starts: what it changes in the
    // files of the fake claude is in the first listing, whatever the pace of
    // the machine (a rename alone is told to no one once the list is read).
    void Boot(int rows = 4, const char* claude = FAKE_CLAUDE,
              bool empty = false,
              const std::function<bool()>& beforeStart = {});

    // The style of the controls, as main() selects it, before the first
    // engine of the process (the style cannot be changed once Controls are
    // loaded). OpenWindow does it; a case that makes an engine of its own
    // does it first.
    static void SelectStyleOnce();

    // A window of the shell, connected to the running daemon, with the panels
    // loaded; waits until both slots hold theirs and the list has its first
    // sessions.
    void OpenWindow();

    // Whether the list panel is loaded; with SpySelected_, the first time it
    // is, every change of its `selected` is recorded, before any list is in.
    bool WatchSelectedOnLoad();

    // The desktop notifications of the window, as the library of the
    // notifications plugin makes them (plugins/notifications/window), with a
    // notifier of the test in place of the system's: the window's own methods,
    // the host of the plugin over the API and the controller over it. The
    // real library is not loaded (LinkPlugins takes `native` out of the
    // manifest). For a case that runs after OpenWindow, since the window is
    // focused by then.
    notifications::WindowNotifications& AttachNotifications(
        notifications::DesktopNotifier& notifier);

    // The window goes, the daemon stays: the shell before the loader, the
    // loader before the engine, which holds the terminal that closes its
    // session through the API.
    void CloseWindow();

    bool HasWindow() const {
        return Engine_ && !Engine_->rootObjects().isEmpty();
    }
    QObject* Root() { return Engine_->rootObjects().first(); }
    QQuickWindow* Window() { return qobject_cast<QQuickWindow*>(Root()); }

    // The split of the panel with the keyboard (else the last that had it),
    // as the panel menu asks LayoutView for it; `panel` is the type of the new
    // one, empty for the same type. No command does it: Split with… is the
    // one way in the window.
    void SplitFocused(bool right, const QString& panel = QString()) {
        QVariantMap args;
        if (!panel.isEmpty()) {
            args.insert("panel", panel);
        }
        QObject* view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, right ? "splitRight" : "splitDown"),
            Q_ARG(QVariant, args), Q_ARG(QVariant, QString())));
    }

    // Runs a layout command of the window; the splits are no commands, see
    // SplitFocused.
    void RunLayoutCommand(const QString& command,
                          const QJsonValue& args = QJsonValue::Undefined) {
        QVERIFY(Api_->Commands().HasLocal(command));
        Api_->Commands().Run(command, args);
    }

    // The slots of the layout the window shows. A layout that is replaced
    // leaves its slots in the tree of objects until the event loop deletes
    // them (a Loader drops the item with deleteLater, and its slots lose the
    // window with it): one of them found by an instance id that the new
    // layout has too is freed at the next event a test waits for.
    QList<QQuickItem*> LiveSlots();

    // The items of the window with the object name, by the visual tree: the
    // ones that a Repeater makes are not objects of the tree that
    // findChildren walks.
    QList<QQuickItem*> ItemsNamed(const QString& name);

    QQuickItem* Slot(const QString& type);

    QQuickItem* PanelOf(const QString& type);

    // The slot that holds the panel: the nearest PanelSlot above it. The panel
    // sits in the body under the slot's header, not directly in the slot.
    static QQuickItem* SlotHolding(QQuickItem* panel);

    QQuickItem* ListView();

    // The command palette of the window (the search of the sessions is its
    // sessions mode: the list has no search field), whether it is open, and
    // its field of text.
    QObject* ThePalette() {
        return Root()->findChild<QObject*>("commandPalette");
    }
    bool ThePaletteIsOpen() {
        return ThePalette()->property("visible").toBool();
    }
    QQuickItem* ThePaletteField() {
        return ThePalette()->findChild<QQuickItem*>("paletteField");
    }

    // The model of the list: its rows are headers and sessions.
    QAbstractItemModel* List();

    QVariant Role(int row, const QByteArray& name);

    // The rows of the sessions, in the order of the list.
    QList<int> SessionRows();

    // The sessions of the list, whatever the headers between them; a row of
    // the view is a session's number here, so that the cases do not count
    // headers.
    int Count() { return static_cast<int>(SessionRows().size()); }
    int CursorRow() { return ListView()->property("currentIndex").toInt(); }
    // The number of the session under the cursor; NO_CURSOR without one,
    // ON_HEADER on a header.
    int Cursor();

    // The row of the view of the session with the number.
    int ViewRow(int session) { return SessionRows().value(session, -1); }

    void Invoke(const char* method, const QString& argument);

    // The kind of every row, "header" or "session", in the order of the list.
    QStringList Kinds();

    // What the list stored for the plugin, as the daemon keeps it.
    QJsonObject StoredDocument();

    QQuickItem* ListStatus();

    QString ListStatusNow();

    QString UnavailableNow();

    // The id of the row of the model, whatever the view shows.
    QString IdAt(int session);

    QString CursorId() { return IdAt(Cursor()); }

    // The ids of the list's sessions, in its order.
    QStringList Ids();

    // The id of the session in the list's output `selected`; empty without one.
    QString SelectedId();

    // The delegate of the view's row; of the session's number below.
    QQuickItem* ViewItem(int viewRow);

    QQuickItem* RowItem(int session) { return ViewItem(ViewRow(session)); }

    QString RowText(int row, const QString& objectName);

    // The second line of the row as it reads: the word, then the shortened
    // folder after " · " (none without a folder).
    QString RowDetail(int row);

    // The minute clock of the list panel stopped at `afterMs` after the
    // session began to wait (the `waitingSince` roostd gave it; waits for it):
    // the row says what it says at that instant, whatever the machine clock
    // says and without waiting for the timer. A failure leaves the case
    // failed: call it through PIN_LIST_CLOCK.
    void PinListClock(const QString& id, qint64 afterMs);

    TerminalItem* Terminal();

    QQuickItem* StatusText();

    QString Status() { return Terminal()->status(); }

    // Records "<status>|<text>" at each change of the terminal's status, from
    // now on, so that a state that passes quickly is still seen.
    void Watch();

    bool Opened() const;

    // What the session in the terminal shows now; empty without one.
    QString ScreenNow();

    // Waits until the session has had its queries answered.
    void Settle();

    // A tap at the centre of the row's delegate, through the window.
    void TapRow(int row);

    void Press(Qt::Key key, Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Whether the press of the key matches no binding of the keymap in any
    // panel (once the table is loaded): a case that presses a key to show that
    // the list does not take it must use one that nothing else takes either,
    // or a command of a plugin runs (Cmd+J is logs.togglePanel on macOS, whose
    // status item this window does not have). A press that the matcher turns
    // into no chord matches nothing. Check it before pressing.
    bool KeyIsUnbound(Qt::Key key,
                      Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Runs a command of the list the way its default key does, or, for a
    // command with no default key, the way the palette does (the command id
    // through `RunByPerson`, which is what Enter in the palette runs). The
    // command is named by the letter it had before the keys of the list were
    // moved, so that the cases read as they did: D remove, R respawn, Shift+R
    // respawn all, X archive, / search, ? help, J and K move the cursor (Down
    // and Up), A the next tab, O the next order, V the archive, M the compact
    // view, P pin, Z fold (Left), Shift+Z unfold all, C category, E rename, ,
    // and < narrower, . and > wider. Any other key is pressed as it is.
    void PressListCommand(Qt::Key key,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // A press of a physical key on another layout: the Qt key and the text are
    // the letter typed, and the event carries the native codes of both
    // platforms (the macOS virtual key, the xkb keycode).
    void PressNative(int key, const QString& text, quint32 mac, quint32 xkb,
                     Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Waits until the list panel is not replacing its list (`resetting`): it
    // drops Enter then, and a relist or a reconnect may start one at any time.
    // The checks and the press that follow in the same turn of the event loop
    // meet no reset.
    void WaitUntilSettled();

    // The barrier of a check that something did not happen: flushes the
    // deferred calls (what they send goes out first), sends a request to
    // roostd and waits for its answer, flushes again. roostd answers the
    // `store.*` requests synchronously and in order on the one connection, so
    // the answers to what the earlier events sent have been handled by then.
    // Not covered: an effect that comes from an adapter poll (`commands.run`,
    // `sessions.list`, opening a terminal); wait for that answer itself (the
    // list with the session, the terminal) before the check.
    // A failure leaves the case failed: call it through WAIT_FOR_EFFECTS.
    void WaitForEffects();

    // The deferred calls (Qt.callLater, queued signals) that are queued now
    // and those they queue have run. For a check while roostd is away, where
    // there is no answer to wait for.
    // A failure leaves the case failed: FLUSH_DEFERRED_CALLS ends it.
    void FlushDeferredCalls();

    // Press, once the list is not being replaced; for the Enter that the list
    // must take. Keys that a field or a confirmation takes need no wait.
    void PressWhenSettled(Qt::Key key,
                          Qt::KeyboardModifiers modifiers = Qt::NoModifier);

    // Moves the cursor to the row and opens it with Return; waits until the
    // session is open in the terminal.
    void OpenRow(int row);

    // Ctrl+\ from the terminal; waits until the list has the keyboard.
    void BackToList();

    QStringList Problems();

    // Auto-repeat of a key held down: the press arrives with `autorep` set.
    void PressRepeated(Qt::Key key,
                       Qt::KeyboardModifiers modifiers = Qt::NoModifier,
                       const QString& text = QStringLiteral("\r"));

    // A press as Press, and whether the window's item took the event.
    bool PressAccepted(Qt::Key key,
                       Qt::KeyboardModifiers modifiers = Qt::NoModifier);

protected:
    QStringList Changes_;
    bool WithoutTerminal_ = false;
    // What a case changes in the Claude plugin it runs: more arguments for
    // the adapter, commands the manifest does not contribute, and a result of
    // `claude.newSession` without the id of the session.
    QStringList AdapterArgs_;
    QStringList WithoutCommands_;
    // The manifest of `claude` without the capability `chat`, for a case that
    // needs an agent that has none.
    bool ClaudeWithoutChat_ = false;
    bool AnswerWithoutSessionId_ = false;
    // OpenWindow makes the loader and the shell only after roostd has told
    // the plugins, as a window does whose QML took long to load.
    bool PluginsFirst_ = false;
    // The window hears that the Api is connected only after the answer of
    // `plugins.list`, as when roostd answers it before the hello's
    // continuation is attached (PluginService::Fetch) and pluginsChanged comes
    // inside the hello, before Connected. Nobody hears the first Connected;
    // it is said once more after the plugins.
    bool ConnectedAfterPlugins_ = false;
    // With ConnectedAfterPlugins_: the panels are made before the window hears
    // Connected, as for a window that is already open when roostd comes back.
    bool ConnectedAfterPanels_ = false;
    // The type of the list panel OpenWindow waits for.
    QString ListType_ = LIST;
    bool SpySelected_ = false;
    std::unique_ptr<QSignalSpy> SelectedSpy_;
    std::unique_ptr<QTemporaryDir> Dir_;
    ProcessLifeline Lifeline_;
    std::unique_ptr<QProcess> Daemon_;
    std::unique_ptr<api::Api> Api_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    RoostSingleton* Singleton_ = nullptr;
    std::unique_ptr<roost::sdk_host::NativePlugins> Natives_;
    std::unique_ptr<PluginLoader> Loader_;
    std::unique_ptr<Shell> Shell_;
    // The key presses of the window against the keymap table, as main() has
    // it: the keys of the built-in `shell` plugin (Ctrl+Backslash) are entries
    // of the table, not of a Shortcut.
    std::unique_ptr<KeyMatcher> KeyMatcher_;
    // What AttachNotifications makes, in the order of making: they go in the
    // opposite one.
    std::unique_ptr<WindowMethods> WindowMethods_;
    std::unique_ptr<roost::sdk_host::Host> NotificationsHost_;
    std::unique_ptr<roost::sdk::Host> NotificationsSdk_;
    std::unique_ptr<notifications::WindowNotifications> Notifications_;

public:
    // Until the panel has nothing left to write: it writes the document by
    // itself after it is ready (the first read, then the open session once the
    // list is in), one write at a time, the next one sent when the answer to
    // the last comes. A write of a plugin made before that is stored between
    // the panel's own, and the stale one that follows it comes back as a
    // foreign change that replaces what the plugin wrote. `restored` is the
    // last event that makes the panel write, so at most one write is in flight
    // and one follows it. The answer to a request comes after those of the
    // requests sent before it, on the one connection and in one order of
    // delivery: so after the first round trip the follow-up is sent, and after
    // the second its answer is in too.
    void WaitForThePanelToStopWriting();
};

}  // namespace roost::testing
