// The native menu bar of the main window on macOS (Main.qml, NativeMenuBar,
// MenuKeyFilter) as a person meets it: the real window on the window server
// of the machine (the cocoa platform), the real roostd with the built-in
// plugins and the Claude plugin behind a fake `claude`, as title_bar_gui_test
// has them, the keys of the table matched as main() matches them (KeyMatcher
// and MenuKeyFilter), and the keyboard of the system (gui_window.hpp): key
// presses posted to the HID event tap, which go through the window server and
// -[NSApplication sendEvent:], where AppKit runs the item whose key equivalent
// a press has, before Qt. What the bar is is read from AppKit (NSApp.mainMenu,
// NSApp.windowsMenu) and from the accessibility API (what VoiceOver reads);
// what a press did, from the commands that ran (CommandService::Started, both
// for a key of the table and for an item) and the items that fired.
//
// A GUI test: CI runs it (ROOST_GUI_TESTS=1); anywhere else it is skipped,
// for it takes the screen and the keyboard. With ROOST_TEST_SNAPSHOTS it
// leaves a picture of the window there when a case fails.

#include <QCoreApplication>
#include <QDir>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QKeyEvent>
#include <QQmlComponent>
#include <QQmlExtensionPlugin>
#include <QQmlListReference>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSignalSpy>
#include <QStringList>
#include <QTest>
#include <QWindow>

#include <execinfo.h>

#include <array>
#include <cstdlib>
#include <memory>
#include <optional>

#include "helpers/gui_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "roost/native_menu_bar.hpp"
#include "terminal/physical_keys.hpp"

using namespace roost;
using namespace roost::testing;
using namespace Qt::StringLiterals;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// Virtual key codes of the keyboard (kVK_ANSI_*, kVK_Delete of Carbon's
// Events.h): the physical keys, whatever the layout.
constexpr quint16 MAC_D = 0x02;
constexpr quint16 MAC_Z = 0x06;
constexpr quint16 MAC_RIGHT_BRACKET = 0x1E;
constexpr quint16 MAC_COMMA = 0x2B;
constexpr quint16 MAC_PERIOD = 0x2F;
constexpr quint16 MAC_M = 0x2E;
constexpr quint16 MAC_GRAVE = 0x32;
constexpr quint16 MAC_BACKSPACE = 0x33;

// Qt's names of the Mac's modifiers: Control is the Command key, Meta the
// Control key, Alt the Option key.
constexpr Qt::KeyboardModifiers CMD = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers CMD_SHIFT =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers CMD_OPTION =
    Qt::ControlModifier | Qt::AltModifier;
constexpr Qt::KeyboardModifiers CONTROL_SHIFT =
    Qt::MetaModifier | Qt::ShiftModifier;

// NSEventModifierFlags of AppKit (NSEvent.h): the glyphs drawn before the
// key in the key column.
constexpr quint64 NS_SHIFT = 1ULL << 17U;
constexpr quint64 NS_CONTROL = 1ULL << 18U;
constexpr quint64 NS_OPTION = 1ULL << 19U;
constexpr quint64 NS_COMMAND = 1ULL << 20U;

// The private character of AppKit that Qt gives Backspace
// (NSBackspaceCharacter).
constexpr char16_t NS_BACKSPACE = 0x08;

constexpr QChar WORD_JOINER(0x2060);

const QString RUSSIAN = u"com.apple.keylayout.Russian"_s;

// A title as a person reads it: without the invisible U+2060.
QString Shown(QString title) { return title.remove(WORD_JOINER); }

// A title with its invisible characters written out, for a message.
QString Escaped(const QString& text) {
    QString escaped;
    for (const QChar character : text) {
        if (character == WORD_JOINER) {
            escaped += u"<U+2060>"_s;
        } else {
            escaped += character;
        }
    }
    return escaped;
}

QString Describe(const QList<NativeMenuItem>& items) {
    QStringList shown;
    for (const NativeMenuItem& item : items) {
        if (item.Separator) {
            shown.append(u"-"_s);
            continue;
        }
        QString line = Escaped(item.Title);
        if (!item.Key.isEmpty()) {
            line += u" [U+%1 mask 0x%2]"_s
                        .arg(static_cast<uint>(item.Key.at(0).unicode()), 4, 16,
                             QChar(u'0'))
                        .arg(QString::number(item.Modifiers, 16));
        }
        if (item.Hidden) {
            line += u" hidden"_s;
        }
        if (!item.Enabled) {
            line += u" disabled"_s;
        }
        shown.append(line);
    }
    return u"[%1]"_s.arg(shown.join(u", "));
}

// The visible item of the menu whose title a person reads as `title`.
std::optional<NativeMenuItem> Find(const QString& menu, const QString& title) {
    for (const NativeMenuItem& item : NativeMenuItems(menu)) {
        if (!item.Separator && !item.Hidden && Shown(item.Title) == title) {
            return item;
        }
    }
    return std::nullopt;
}

// A plugin of the case, as menu_items_test writes one: a manifest without a
// backend, in the plugins directory of the daemon.
bool WritePlugin(const QDir& plugins, const QString& id,
                 const QJsonArray& commands) {
    const QDir directory(plugins.filePath(id));
    if (!directory.mkpath(".")) {
        return false;
    }
    const QJsonObject manifest{
        {"id", id},
        {"version", "1"},
        {"api", "0"},
        {"contributes", QJsonObject{{"commands", commands}}}};
    QSaveFile file(directory.filePath("plugin.json"));
    return file.open(QIODevice::WriteOnly) &&
           file.write(QJsonDocument(manifest).toJson()) > 0 && file.commit();
}

// The key presses of the physical key that Qt delivers to a window, for the
// log of a case: each reaches the window once, whatever item has the focus.
class KeyPresses : public QObject {
public:
    explicit KeyPresses(quint16 keyCode) : KeyCode_(keyCode) {
        QCoreApplication::instance()->installEventFilter(this);
    }
    ~KeyPresses() override {
        QCoreApplication::instance()->removeEventFilter(this);
    }
    KeyPresses(const KeyPresses&) = delete;
    KeyPresses& operator=(const KeyPresses&) = delete;
    KeyPresses(KeyPresses&&) = delete;
    KeyPresses& operator=(KeyPresses&&) = delete;

    int All() const { return All_; }
    int Repeated() const { return Repeated_; }

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::KeyPress &&
            qobject_cast<QWindow*>(watched) != nullptr) {
            const auto& press = static_cast<const QKeyEvent&>(*event);
            if (press.nativeVirtualKey() == KeyCode_) {
                ++All_;
                Repeated_ += press.isAutoRepeat() ? 1 : 0;
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    quint16 KeyCode_;
    int All_ = 0;
    int Repeated_ = 0;
};

// The item with the keyboard, for the log of a case: its class and the names
// of the items it sits in.
QString FocusName(const QQuickItem* focus) {
    if (focus == nullptr) {
        return u"none"_s;
    }
    QStringList names;
    for (const QQuickItem* item = focus; item != nullptr && names.size() < 4;
         item = item->parentItem()) {
        if (!item->objectName().isEmpty()) {
            names.append(item->objectName());
        }
    }
    return QString::fromLatin1(focus->metaObject()->className()) + u" in ["_s +
           names.join(u", "_s) + u"]"_s;
}

// The stack of the calling thread, for the log of a case.
QString Backtrace() {
    std::array<void*, 48> frames{};
    const int count = backtrace(frames.data(), int(frames.size()));
    char** const symbols = backtrace_symbols(frames.data(), count);
    QStringList lines;
    for (int i = 0; symbols != nullptr && i < count; ++i) {
        lines.append(QString::fromLocal8Bit(symbols[i]));
    }
    free(symbols);  // NOLINT(cppcoreguidelines-no-malloc)
    return lines.join(u'\n');
}

// Where the keyboard went in a window from now on, for the log of a case.
class FocusTrail : public QObject {
public:
    explicit FocusTrail(QQuickWindow* window) {
        connect(window, &QQuickWindow::activeFocusItemChanged, this,
                [this, window] {
                    Moves_.append(FocusName(window->activeFocusItem()));
                });
    }

    QString Moves() const {
        return Moves_.isEmpty() ? u"none"_s : Moves_.join(u" -> "_s);
    }

private:
    QStringList Moves_;
};

}  // namespace

class MenuBarGuiTest : public SessionsWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    // As main() has it on macOS, beside the KeyMatcher of the window.
    std::unique_ptr<MenuKeyFilter> MenuKeys_;
    std::unique_ptr<SystemKeyboard> Keyboard_;
    // Every command a person asked for, by a key or an item.
    std::unique_ptr<QSignalSpy> Started_;

    NativeWindowState State() { return NativeStateOf(Window()); }

    QQuickWindow* Settings() {
        return Root()->findChild<QQuickWindow*>("settingsWindow");
    }

    // A user keymap.json, there before the daemon starts.
    bool WriteKeymap(const QByteArray& json) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QSaveFile file(Dir_->filePath("config/keymap.json"));
        return file.open(QIODevice::WriteOnly) && file.write(json) >= 0 &&
               file.commit();
    }

    // The window of the shell, key, with the keys of main() and the bar of
    // the window the application's, the commands of the plugins in it.
    void Open() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        MenuKeys_ = std::make_unique<MenuKeyFilter>(Api_->Keymap());
        Keyboard_ = std::make_unique<SystemKeyboard>();
        Started_ = std::make_unique<QSignalSpy>(&Api_->Commands(),
                                                &api::CommandService::Started);
        QTRY_VERIFY_WITH_TIMEOUT(State().Key, TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            Find(u"Window"_s, u"Split Right"_s).has_value(),
            qPrintable(Describe(NativeMenuItems(u"Window"_s))), TIMEOUT_MS);
    }

    // The runs of a command that a person asked for, since Open.
    int Ran(const QString& command) const {
        int runs = 0;
        for (const QList<QVariant>& arguments : *Started_) {
            runs += arguments.value(0).toString() == command ? 1 : 0;
        }
        return runs;
    }

    // The item of the bar whose command, else whose objectName, is `name`.
    QQuickItem* Item(const QString& name) {
        auto* const loader = Root()->findChild<QObject*>("menuBarLoader");
        QObject* const bar = loader == nullptr
                                 ? nullptr
                                 : loader->property("item").value<QObject*>();
        if (bar == nullptr) {
            return nullptr;
        }
        const QQmlListReference menus(bar, "menus");
        for (qsizetype i = 0; i < menus.count(); ++i) {
            QObject* const menu = menus.at(i);
            for (int index = 0; index < menu->property("count").toInt();
                 ++index) {
                QQuickItem* item = nullptr;
                QMetaObject::invokeMethod(menu, "itemAt",
                                          Q_RETURN_ARG(QQuickItem*, item),
                                          Q_ARG(int, index));
                if (item != nullptr &&
                    (item->property("commandId").toString() == name ||
                     item->objectName() == name)) {
                    return item;
                }
            }
        }
        return nullptr;
    }

    // The times the item fires from now on: AppKit ran its native item.
    std::unique_ptr<QSignalSpy> Fired(const QString& name) {
        QQuickItem* const item = Item(name);
        if (item == nullptr) {
            return nullptr;
        }
        return std::make_unique<QSignalSpy>(item, SIGNAL(triggered()));
    }

    void OpenSettings() {
        QVERIFY(QMetaObject::invokeMethod(Root(), "openSettings",
                                          Q_ARG(QVariant, QVariant())));
        QQuickWindow* const settings = Settings();
        QVERIFY(settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(settings->isVisible(), TIMEOUT_MS);
        settings->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(settings).Key, TIMEOUT_MS);
    }

    // Why the bar is not as it should be around full screen: View has a
    // visible item `title` with ⌃⌘F and no other menu has it, and the
    // application menu has a visible, enabled Quit with ⌘Q; empty when it is
    // so.
    static QString FullScreenAndQuit(const QString& title) {
        const QList<NativeMenuItem> view = NativeMenuItems(u"View"_s);
        const std::optional<NativeMenuItem> item = Find(u"View"_s, title);
        if (!item) {
            return u"no visible %1 in View %2"_s.arg(title, Describe(view));
        }
        if (item->Key != u"f"_s ||
            item->Modifiers != (NS_CONTROL | NS_COMMAND)) {
            return u"%1 has not ⌃⌘F: %2"_s.arg(title, Describe(view));
        }
        const QList<NativeMenuItem> application = NativeMenuItems(QString());
        for (const NativeMenuItem& other : application) {
            if (Shown(other.Title).contains(u"Full Screen"_s)) {
                return u"Full Screen in the application menu %1"_s.arg(
                    Describe(application));
            }
        }
        for (const NativeMenuItem& quit : application) {
            if (!quit.Title.startsWith(u"Quit"_s)) {
                continue;
            }
            if (quit.Hidden || !quit.Enabled || quit.Key != u"q"_s ||
                quit.Modifiers != NS_COMMAND) {
                return u"Quit is not a visible, enabled item with ⌘Q: %1"_s.arg(
                    Describe(application));
            }
            return {};
        }
        return u"no Quit in the application menu %1"_s.arg(
            Describe(application));
    }

    void Screenshot(const QString& step) {
        if (!SaveScreenshot(Window(), step)) {
            qWarning("no picture of %s", qPrintable(step));
        }
    }

private slots:
    void initTestCase() {
        qInfo(
            "main display %s, may post events: %s, accessibility: %s, "
            "input source %s",
            qPrintable(u"%1x%2"_s.arg(MainDisplay().width())
                           .arg(MainDisplay().height())),
            CanPostEvents() ? "yes" : "no",
            AccessibilityTrusted() ? "yes" : "no",
            qPrintable(CurrentInputSource()));
        QVERIFY2(CanPostEvents(),
                 "this process may not post events: no Accessibility or "
                 "PostEvent for it in TCC");
    }

    void init() {
        // A layout is observed in a static of the process: every case starts
        // on a Latin one, told by the presses only.
        SetOsLayout(ELayoutScript::Unknown);
        SetNonLatinLayout(false);
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        if (QTest::currentTestFailed() && Engine_ != nullptr &&
            !Engine_->rootObjects().isEmpty()) {
            Screenshot(u"failed"_s);
        }
        Started_.reset();
        Keyboard_.reset();
        MenuKeys_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
        SetOsLayout(ELayoutScript::Unknown);
        SetNonLatinLayout(false);
    }

    void AKeyOfTheTableRunsItsCommandAndNotTheItem_data() {
        // The command the key runs where the focus is, and the one of the
        // item that shows the key in the key column.
        QTest::addColumn<QString>("command");
        QTest::addColumn<QString>("item");
        QTest::addColumn<quint16>("keyCode");
        QTest::addColumn<Qt::KeyboardModifiers>("modifiers");
        // The focus in the terminal, else in the list.
        QTest::addColumn<bool>("terminal");
        // The bug report dialog open.
        QTest::addColumn<bool>("dialog");
        // Key-downs of auto-repeat after the first: the key held.
        QTest::addColumn<int>("repeats");
        QTest::addColumn<int>("runs");
        const QString splitDown = u"layout.splitDown"_s;
        const QString undo = u"layout.undo"_s;
        const QString nextTab = u"layout.nextTab"_s;
        const QString deleteToLineStart = u"terminal.deleteToLineStart"_s;
        const QString archive = u"sessions.archive"_s;
        // Shift: Qt's check of the key equivalent misses the letter in upper
        // case, AppKit would run the item itself.
        QTest::newRow("Cmd+Shift+D") << splitDown << splitDown << MAC_D
                                     << CMD_SHIFT << false << false << 0 << 1;
        // No `repeat` in the table: the held key runs the command once.
        QTest::newRow("Cmd+Shift+D held")
            << splitDown << splitDown << MAC_D << CMD_SHIFT << false << false
            << 2 << 1;
        // Option: the typed character is Ω.
        QTest::newRow("Cmd+Alt+Z")
            << undo << undo << MAC_Z << CMD_OPTION << false << false << 0 << 1;
        QTest::newRow("Cmd+Alt+Z held")
            << undo << undo << MAC_Z << CMD_OPTION << false << false << 2 << 1;
        // Backspace: the item of the archive of the list shows ⌘⌫, the
        // terminal deletes to the start of the line with it, with `repeat`.
        QTest::newRow("Cmd+Backspace in the terminal")
            << deleteToLineStart << archive << MAC_BACKSPACE << CMD << true
            << false << 0 << 1;
        QTest::newRow("Cmd+Backspace held in the terminal")
            << deleteToLineStart << archive << MAC_BACKSPACE << CMD << true
            << false << 2 << 3;
        // Shift with a symbol: the typed character is }.
        QTest::newRow("Cmd+Shift+]") << nextTab << nextTab << MAC_RIGHT_BRACKET
                                     << CMD_SHIFT << false << false << 0 << 1;
        QTest::newRow("Cmd+Shift+] held")
            << nextTab << nextTab << MAC_RIGHT_BRACKET << CMD_SHIFT << false
            << false << 2 << 1;
        // A dialog holds the keys of the table: the command is refused, and
        // the item does not run it either.
        QTest::newRow("Cmd+Shift+D under a dialog")
            << splitDown << splitDown << MAC_D << CMD_SHIFT << false << true
            << 0 << 0;
        QTest::newRow("Cmd+Alt+Z under a dialog")
            << undo << undo << MAC_Z << CMD_OPTION << false << true << 0 << 0;
        QTest::newRow("Cmd+Shift+] held under a dialog")
            << nextTab << nextTab << MAC_RIGHT_BRACKET << CMD_SHIFT << false
            << true << 2 << 0;
    }

    // A key of the table that an item shows in its key column reaches the
    // window, which runs its command as the table says (once, or once a
    // key-down when the key is held and the binding has `repeat`), and AppKit
    // does not run the item; under a dialog the window refuses it, and the
    // item does not run it either.
    void AKeyOfTheTableRunsItsCommandAndNotTheItem() {
        QFETCH(QString, command);
        QFETCH(QString, item);
        QFETCH(quint16, keyCode);
        QFETCH(Qt::KeyboardModifiers, modifiers);
        QFETCH(bool, terminal);
        QFETCH(bool, dialog);
        QFETCH(int, repeats);
        QFETCH(int, runs);
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (terminal) {
            OpenRow(1);
            if (QTest::currentTestFailed()) {
                return;
            }
            QVERIFY(Terminal()->hasActiveFocus());
        }
        if (item == u"layout.undo"_s) {
            // Two edits, so that Undo stays enabled after one undo, and a
            // repeat would find the item enabled.
            for (int edit = 1; edit <= 2; ++edit) {
                const qsizetype panels = LiveSlots().size();
                Api_->Commands().Run(u"layout.splitRight"_s);
                QTRY_VERIFY_WITH_TIMEOUT(LiveSlots().size() > panels,
                                         TIMEOUT_MS);
            }
            QTRY_VERIFY_WITH_TIMEOUT(Root()->property("canUndo").toBool(),
                                     TIMEOUT_MS);
        }
        QObject* const bugReport =
            Root()->findChild<QObject*>("bugReportDialog");
        QVERIFY(bugReport != nullptr);
        if (dialog) {
            QVERIFY(QMetaObject::invokeMethod(Root(), "reportBug"));
            QTRY_VERIFY_WITH_TIMEOUT(
                bugReport->property("opened").toBool() &&
                    KeyMatcher::InOverlay(Window()->activeFocusItem()),
                TIMEOUT_MS);
        }
        const FocusTrail trail(Window());
        // Diagnostics: the QML that moves the keyboard while the dialog is
        // open, from the stack of the script that moved it.
        std::unique_ptr<QObject> tracer;
        if (dialog) {
            QQmlComponent component(Engine_.get());
            component.setData(R"(import QtQuick
QtObject {
    id: tracer
    required property var win
    property Connections watcher: Connections {
        target: tracer.win
        function onActiveFocusItemChanged() {
            console.warn("focus moved to " + tracer.win.activeFocusItem + "\n" + new Error().stack);
        }
    }
})",
                              QUrl());
            tracer.reset(component.createWithInitialProperties(
                {{u"win"_s, QVariant::fromValue<QObject*>(Window())}}));
            QVERIFY2(tracer != nullptr, qPrintable(component.errorString()));
        }
        QQuickItem* const shown = Item(item);
        QVERIFY(shown != nullptr);
        // The item would run on the press if AppKit had it: enabled (but the
        // archive, which is the list's, with the focus in the terminal).
        if (item == command) {
            QTRY_VERIFY_WITH_TIMEOUT(shown->isEnabled(), TIMEOUT_MS);
        }
        const std::unique_ptr<QSignalSpy> fired = Fired(item);
        QVERIFY(fired != nullptr && fired->isValid());
        const int before = Ran(command);
        const int itemBefore = Ran(item);
        const int downs = Keyboard_->KeyDowns();
        const int repeated = Keyboard_->RepeatedKeyDowns();
        const KeyPresses presses(keyCode);
        const QString focusBefore = FocusName(Window()->activeFocusItem());
        const QString movesBefore = trail.Moves();
        // Diagnostics: what called a run under a dialog.
        QStringList callers;
        QObject context;
        connect(&Api_->Commands(), &api::CommandService::Started, &context,
                [&callers, dialog](const QString& started) {
                    if (dialog) {
                        callers.append(started + u":\n"_s + Backtrace());
                    }
                });
        const bool pressed = Keyboard_->Press(keyCode, modifiers, repeats);
        WAIT_FOR_EFFECTS();
        for (const QString& caller : callers) {
            qInfo("run under the dialog: %s", qPrintable(caller));
        }
        const QString seen =
            u"key-downs taken by the application %1 (repeated %2), key "
            u"presses of Qt %3 (repeated %4), runs of %5 %6, of %7 %8, the "
            u"item fired %9; focus at the press %10 (moves before it: %11), "
            u"all moves %12"_s.arg(Keyboard_->KeyDowns() - downs)
                .arg(Keyboard_->RepeatedKeyDowns() - repeated)
                .arg(presses.All())
                .arg(presses.Repeated())
                .arg(command)
                .arg(Ran(command) - before)
                .arg(item)
                .arg(Ran(item) - itemBefore)
                .arg(fired->count())
                .arg(focusBefore, movesBefore, trail.Moves());
        qInfo("%s", qPrintable(seen));
        // Each key-down reached the application: a press is posted after the
        // one before it was taken (SystemKeyboard::Press).
        QVERIFY2(pressed && Keyboard_->KeyDowns() - downs == 1 + repeats,
                 qPrintable(seen));
        QVERIFY2(Ran(command) - before == runs &&
                     (item == command || Ran(item) == itemBefore) &&
                     fired->count() == 0,
                 qPrintable(seen));
        QCOMPARE(bugReport->property("visible").toBool(), dialog);
    }

    // ⌘M, which the table does not bind, is the item Minimize's: AppKit runs
    // it, and the key window goes into the Dock.
    void AKeyTheTableDoesNotBindRunsTheItem() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const std::unique_ptr<QSignalSpy> fired = Fired(u"minimizeMenuItem"_s);
        QVERIFY(fired != nullptr && fired->isValid());
        const qsizetype commands = Started_->count();
        QVERIFY(Keyboard_->Press(MAC_M, CMD));
        QTRY_VERIFY_WITH_TIMEOUT(State().Miniaturized, TIMEOUT_MS);
        QCOMPARE(fired->count(), 1);
        QCOMPARE(Started_->count(), commands);
    }

    // ⌘`, which the table does not bind, is AppKit's: it makes the next
    // window of the application the key window, and back.
    void CmdBacktickCyclesTheWindows() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSettings();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings = Settings();
        const qsizetype commands = Started_->count();
        QVERIFY(Keyboard_->Press(MAC_GRAVE, CMD));
        QTRY_VERIFY_WITH_TIMEOUT(State().Key && !NativeStateOf(settings).Key,
                                 TIMEOUT_MS);
        QVERIFY(Keyboard_->Press(MAC_GRAVE, CMD));
        QTRY_VERIFY_WITH_TIMEOUT(!State().Key && NativeStateOf(settings).Key,
                                 TIMEOUT_MS);
        QCOMPARE(Started_->count(), commands);
    }

    // keymap.json moves Settings from ⌘, to ⌃⇧.: the item "Settings…" of the
    // application menu, titled so, shows ⌃⇧., and so it does while the
    // settings window is the key window; ⌘, opens nothing, ⌃⇧. opens the
    // settings window through the table, not through the item.
    void TheSettingsItemFollowsTheTable() {
        QVERIFY(WriteKeymap(
            R"([{"mac": "Cmd+,", "command": null},
                {"mac": "Ctrl+Shift+.", "command": "shell.settings"}])"));
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickWindow* const settings = Settings();
        QVERIFY(settings != nullptr);
        const auto settingsItemIsRight = [] {
            const std::optional<NativeMenuItem> item =
                Find(QString(), u"Settings…"_s);
            return item && item->Title == u"Settings…"_s &&
                   item->Key == u"."_s &&
                   item->Modifiers == (NS_CONTROL | NS_SHIFT);
        };
        QTRY_VERIFY2_WITH_TIMEOUT(
            settingsItemIsRight(),
            qPrintable(Describe(NativeMenuItems(QString()))), TIMEOUT_MS);
        const std::unique_ptr<QSignalSpy> fired = Fired(u"settingsMenuItem"_s);
        QVERIFY(fired != nullptr && fired->isValid());

        QVERIFY(Keyboard_->Press(MAC_COMMA, CMD));
        WAIT_FOR_EFFECTS();
        QVERIFY(!settings->isVisible());
        QCOMPARE(Ran(u"shell.settings"_s), 0);
        QCOMPARE(fired->count(), 0);

        QVERIFY(Keyboard_->Press(MAC_PERIOD, CONTROL_SHIFT));
        QTRY_VERIFY_WITH_TIMEOUT(settings->isVisible(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(Ran(u"shell.settings"_s), 1);
        QCOMPARE(fired->count(), 0);

        settings->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(NativeStateOf(settings).Key, TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            settingsItemIsRight(),
            qPrintable(Describe(NativeMenuItems(QString()))), TIMEOUT_MS);
        QVERIFY(Keyboard_->Press(MAC_COMMA, CMD));
        WAIT_FOR_EFFECTS();
        QCOMPARE(Ran(u"shell.settings"_s), 1);
        QCOMPARE(fired->count(), 0);
    }

    // In full screen the item of the View menu reads "Exit Full Screen" and
    // stays there, and Quit stays in the application menu, visible, enabled,
    // with ⌘Q (not pressed); out of full screen, the same with "Enter Full
    // Screen".
    void FullScreenKeepsItsItemAndQuit() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(FullScreenAndQuit(u"Enter Full Screen"_s),
                                  QString(), TIMEOUT_MS);
        const FullScreenEvents events(Window());
        ToggleFullScreen(Window());
        QTRY_VERIFY_WITH_TIMEOUT(events.Entered() == 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(FullScreenAndQuit(u"Exit Full Screen"_s),
                                  QString(), TIMEOUT_MS);
        ToggleFullScreen(Window());
        QTRY_VERIFY_WITH_TIMEOUT(events.Left() == 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!State().FullScreen, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(FullScreenAndQuit(u"Enter Full Screen"_s),
                                  QString(), TIMEOUT_MS);
    }

    // A plugin's "Options…" and "About This Plugin", titled as Qt's roles of
    // the application menu, stay in View and Help; the application menu has
    // its own About and Settings only. VoiceOver reads every item of the
    // menus as it is shown, without the invisible U+2060.
    void ItemsTitledLikeARoleStayInTheirMenus() {
        const auto command = [](const QString& id, const QString& title,
                                const QString& menu) {
            return QJsonObject{{"id", id}, {"title", title}, {"menu", menu}};
        };
        QVERIFY(
            WritePlugin(QDir(Dir_->filePath("plugins")), "px",
                        {command("px.options", u"Options…"_s, "View"),
                         command("px.about", "About This Plugin", "Help")}));
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY2_WITH_TIMEOUT(
            Find(u"View"_s, u"Options…"_s).has_value(),
            qPrintable(Describe(NativeMenuItems(u"View"_s))), TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            Find(u"Help"_s, u"About This Plugin"_s).has_value(),
            qPrintable(Describe(NativeMenuItems(u"Help"_s))), TIMEOUT_MS);
        // Qt titles the merged "About roost" with the name of the process
        // (qt_mac_applicationmenu_string, "About %1"): the test binary's here.
        const QList<NativeMenuItem> application = NativeMenuItems(QString());
        QVERIFY2(!Find(QString(), u"Options…"_s) &&
                     !Find(QString(), u"About This Plugin"_s) &&
                     Find(QString(),
                          u"About "_s + QCoreApplication::applicationName()) &&
                     Find(QString(), u"Settings…"_s),
                 qPrintable(Describe(application)));

        QVERIFY2(AccessibilityTrusted(),
                 "this process may not use the accessibility API");
        for (const QString& menu :
             {u"Session"_s, u"Edit"_s, u"View"_s, u"Window"_s, u"Help"_s}) {
            const AccessibleMenu read = AccessibleMenuOf(menu);
            QVERIFY2(read.Error.isEmpty(), qPrintable(read.Error));
            for (const QString& title : read.Titles) {
                QVERIFY2(!title.contains(WORD_JOINER),
                         qPrintable(u"%1: %2"_s.arg(menu, Escaped(title))));
            }
            if (menu == u"View"_s) {
                QVERIFY2(read.Titles.contains(u"Options…"_s),
                         qPrintable(read.Titles.join(u", ")));
            }
            if (menu == u"Help"_s) {
                QVERIFY2(read.Titles.contains(u"About This Plugin"_s),
                         qPrintable(read.Titles.join(u", ")));
            }
        }
    }

    // The key column as macOS draws it, the key equivalent and its
    // modifiers, for keys of the table in each form Qt writes them (a letter
    // in lower case, Shift in the mask, Backspace, a symbol) and the fixed
    // items.
    void TheKeyColumnHasTheKeysOfTheTable() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        struct Row {
            QString Menu;
            QString Title;
            QString Key;
            quint64 Modifiers;
        };
        const QList<Row> rows{
            {u"Window"_s, u"Split Right"_s, u"d"_s, NS_COMMAND},
            {u"Window"_s, u"Split Down"_s, u"d"_s, NS_SHIFT | NS_COMMAND},
            {u"Window"_s, u"Show Next Tab"_s, u"]"_s, NS_SHIFT | NS_COMMAND},
            {u"Window"_s, u"Minimize"_s, u"m"_s, NS_COMMAND},
            {u"Edit"_s, u"Undo Layout Change"_s, u"z"_s,
             NS_OPTION | NS_COMMAND},
            {u"Edit"_s, u"Redo Layout Change"_s, u"z"_s,
             NS_OPTION | NS_SHIFT | NS_COMMAND},
            {u"Session"_s, u"Archive Session"_s, QString(QChar(NS_BACKSPACE)),
             NS_COMMAND},
            {u"View"_s, u"Enter Full Screen"_s, u"f"_s,
             NS_CONTROL | NS_COMMAND},
        };
        for (const Row& row : rows) {
            QTRY_VERIFY2_WITH_TIMEOUT(
                Find(row.Menu, row.Title).has_value(),
                qPrintable(row.Title + u" in "_s + row.Menu + u' ' +
                           Describe(NativeMenuItems(row.Menu))),
                TIMEOUT_MS);
            const NativeMenuItem item = *Find(row.Menu, row.Title);
            QVERIFY2(item.Key == row.Key && item.Modifiers == row.Modifiers,
                     qPrintable(row.Title + u": "_s +
                                Describe(QList<NativeMenuItem>{item})));
        }
    }

    // The Window menu is the one where AppKit lists the windows: the main
    // one and the settings window once it is open.
    void TheWindowMenuListsTheOpenWindows() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSettings();
        if (QTest::currentTestFailed()) {
            return;
        }
        const std::int64_t main = State().Number;
        const std::int64_t settings = NativeStateOf(Settings()).Number;
        QVERIFY(main != 0 && settings != 0);
        const auto listed = [] {
            QStringList numbers;
            for (const std::int64_t number : WindowsMenu().Windows) {
                numbers.append(QString::number(number));
            }
            return numbers.join(u", ");
        };
        QTRY_COMPARE_WITH_TIMEOUT(WindowsMenu().Title, u"Window"_s, TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(
            WindowsMenu().Windows.contains(main) &&
                WindowsMenu().Windows.contains(settings),
            qPrintable(
                u"main %1, settings %2, listed [%3]: %4"_s.arg(main)
                    .arg(settings)
                    .arg(listed(), Describe(NativeMenuItems(u"Window"_s)))),
            TIMEOUT_MS);
    }

    // On the Russian layout the physical D with ⌘ types a Cyrillic letter;
    // the table binds the key by its place, so ⌘D splits once through the
    // table, and the item Split Right, whose key equivalent is "d", does not
    // run.
    void CmdDSplitsOnceOnARussianLayout() {
        Open();
        if (QTest::currentTestFailed()) {
            return;
        }
        const ScopedInputSource russian(RUSSIAN);
        QVERIFY2(russian.Error().isEmpty(), qPrintable(russian.Error()));
        QTRY_COMPARE_WITH_TIMEOUT(CurrentInputSource(), RUSSIAN, TIMEOUT_MS);
        const std::unique_ptr<QSignalSpy> fired = Fired(u"layout.splitRight"_s);
        QVERIFY(fired != nullptr && fired->isValid());
        QVERIFY(Keyboard_->Press(MAC_D, CMD));
        qInfo("the key-down of Cmd+D: characters ignoring modifiers \"%s\"",
              qPrintable(Keyboard_->LastCharactersIgnoringModifiers()));
        // The press is the one the case is about: a Cyrillic letter.
        QCOMPARE(Keyboard_->LastCharactersIgnoringModifiers(), u"в"_s);
        WAIT_FOR_EFFECTS();
        QCOMPARE(Ran(u"layout.splitRight"_s), 1);
        QCOMPARE(fired->count(), 0);
    }
};

ROOST_GUI_TEST_MAIN(MenuBarGuiTest)
#include "menu_bar_gui_test.moc"
