// The shell area of the window (ShellArea.qml, design.md §6): one shell in a
// strip under the work area, opened by the key terminal.toggleShell or the
// button of the status bar. The real window on the real roostd; the shell is
// /bin/sh (the window's `shellCommand`), never the user's, in a temporary
// HOME. The keys go through the window to whatever has the keyboard.

#include <QAccessible>
#include <QClipboard>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "helpers/announcements.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The key of terminal.toggleShell: Cmd+T on macOS (Qt's Control), Ctrl+Shift+T
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers CLOSE_MODIFIERS = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers FOCUS_MODIFIERS =
    Qt::ControlModifier | Qt::AltModifier;
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers SPLIT_DOWN_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::Key SPLIT_DOWN_KEY = Qt::Key_D;
#else
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers CLOSE_MODIFIERS = TOGGLE_MODIFIERS;
constexpr Qt::KeyboardModifiers FOCUS_MODIFIERS = TOGGLE_MODIFIERS;
constexpr Qt::KeyboardModifiers PASTE_MODIFIERS = TOGGLE_MODIFIERS;
constexpr Qt::KeyboardModifiers SPLIT_DOWN_MODIFIERS = TOGGLE_MODIFIERS;
constexpr Qt::Key SPLIT_DOWN_KEY = Qt::Key_E;
#endif

}  // namespace

class ShellAreaTest : public LayoutWindow {
    Q_OBJECT

private:
    QQuickItem* Area() { return Root()->findChild<QQuickItem*>("shellArea"); }

    QQuickItem* StatusBar() {
        return Root()->findChild<QQuickItem*>("statusBar");
    }

    TerminalItem* ShellTerminal() {
        return Area()->findChild<TerminalItem*>("shellTerminal");
    }

    bool AreaIs(const char* property) {
        return Area() != nullptr && Area()->property(property).toBool();
    }

    QString ShellId() { return Area()->property("shellId").toString(); }

    QString ShellScreen() {
        const auto* pane = ShellTerminal()->findChild<SessionPane*>();
        return pane == nullptr ? QString{} : Screen(pane->Session());
    }

    // The session ALPHA of the list lives in a real directory.
    QString WorkDirectory() { return Dir_->filePath("work"); }

    QString HomeDirectory() { return Dir_->filePath("home"); }

    // The fake `claude agents` lists ALPHA in WorkDirectory().
    bool ListAlphaInWork() {
        QJsonArray listed;
        for (const QJsonValue& value :
             QJsonDocument::fromJson(
                 ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                 .array()) {
            QJsonObject entry = value.toObject();
            if (entry.value("id").toString() == ALPHA) {
                entry.insert("cwd", WorkDirectory());
            }
            listed.append(entry);
        }
        QSaveFile agents(AgentsPath());
        return agents.open(QIODevice::WriteOnly) &&
               agents.write(
                   QJsonDocument(listed).toJson(QJsonDocument::Compact)) >= 0 &&
               agents.commit();
    }

    void BootWindow() {
        FailOnWarnings();
        QVERIFY(QDir().mkpath(WorkDirectory()));
        Boot(4, FAKE_CLAUDE, false, [this] { return ListAlphaInWork(); });
        if (QTest::currentTestFailed()) {
            return;
        }
        Root()->setProperty("shellCommand", QStringList{"/bin/sh"});
        QVERIFY(Area() != nullptr);
        QVERIFY(StatusBar() != nullptr);
    }

    void ToggleByKey() { Press(Qt::Key_T, TOGGLE_MODIFIERS); }

    QQuickItem* LayoutViewItem() {
        return Root()->findChild<QQuickItem*>("layoutView");
    }

    // How many items of that name are visible: the rings.
    int Shown(const char* name) {
        int count = 0;
        for (const QQuickItem* item : Root()->findChildren<QQuickItem*>(name)) {
            count += item->isVisible() ? 1 : 0;
        }
        return count;
    }

    // The slot of the panel that had the keyboard last has it now.
    bool LastFocusedHasTheKeyboard() {
        const QQuickItem* slot = SlotByInstance(
            LayoutViewItem()->property("lastFocused").toString());
        return slot != nullptr && slot->hasActiveFocus();
    }

    // The shells that roostd runs.
    int ShellsRunning() {
        const QFuture<rpc::Result> listed =
            Api_->Dispatch().Call("shells.list", QJsonValue(), this);
        if (!QTest::qWaitFor([&] { return listed.isFinished(); }, TIMEOUT_MS) ||
            !listed.result().has_value()) {
            return -1;
        }
        return static_cast<int>(
            listed.result()->toObject().value("shells").toArray().size());
    }

    // The shell terminal has the keyboard with a prompt on screen, the
    // layout terminal shows ALPHA and has no keyboard.
    void OpenShellFromTheSession() {
        OpenRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal") != nullptr &&
                                     TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        ToggleByKey();
        WaitForShell();
    }

    // Waits until the area is open with a shell that shows a prompt, and the
    // terminal has the keyboard.
    void WaitForShell() {
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("open") && AreaIs("running"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellTerminal()->status(), QString("open"),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("$"), TIMEOUT_MS);
    }

    // Types a line as the user does.
    void TypeLine(const QString& line) {
        for (const QChar letter : line) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        Press(Qt::Key_Return);
    }

    void ClickItem(QQuickItem* item) {
        QVERIFY(item != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            item->isVisible() && item->width() > 1 && item->height() > 1,
            TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    // The shell is in `directory`: the last name of its real path is printed
    // as `dir=<name>`, which the typed line does not contain (the path itself
    // wraps at the edge of the terminal).
    void ExpectDirectory(const QString& directory) {
        TypeLine("echo dir=$(basename \"$(pwd -P)\")");
        const QString expected =
            "dir=" + QFileInfo(directory).canonicalFilePath().section('/', -1);
        QTRY_VERIFY2_WITH_TIMEOUT(ShellScreen().contains("\n" + expected),
                                  qPrintable(ShellScreen().right(300)),
                                  TIMEOUT_MS);
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(HomeDirectory()));
        Home_.emplace("HOME", HomeDirectory().toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    void TheKeyOpensAShellInTheDirectoryOfTheFocusedSession() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!AreaIs("open"));
        QCOMPARE(Area()->height(), 0.0);
        QVERIFY(SaveSnapshot(Window(), "closed"));

        OpenRow(0);
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(WorkDirectory());
        // Typing echoes: the answer of the shell is not in the line typed.
        TypeLine("echo $((20+22))");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("\n42"), TIMEOUT_MS);

        // Under the work area: the list keeps the whole height, the terminal
        // of the session ends above the area, and the area starts past the
        // list and its divider of 1 px, which goes on down beside the area.
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const terminal = SlotByInstance("terminal");
        QTRY_VERIFY_WITH_TIMEOUT(
            terminal->height() + Area()->height() <= list->height() + 1,
            TIMEOUT_MS);
        QVERIFY(Area()->height() > 40);
        QCOMPARE(Area()->mapToScene(QPointF(0, 0)).x(),
                 list->mapToScene(QPointF(list->width() + 1, 0)).x());
        QVERIFY(StatusBar()->property("shellRunning").toBool());
        QVERIFY(StatusBar()->property("shellOpen").toBool());
        QVERIFY(SaveSnapshot(Window(), "open"));
    }

    void WithoutASessionTheShellStartsInHome() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(HomeDirectory());
    }

    // The buttons of the shell are real buttons: a role, a name and a press
    // action for the assistive technology, the arrow under the mouse (not the
    // hand), and a tooltip on every one that has a picture only.
    void TheButtonsOfTheShellAreButtonsWithTooltips() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        const std::pair<QQuickItem*, QString> buttons[] = {
            {Area()->findChild<QQuickItem*>("shellHide"), "Hide the shell"},
            {Area()->findChild<QQuickItem*>("shellKill"), "Kill the shell"},
            {StatusBar()->findChild<QQuickItem*>("shellStatusButton"),
             "Shell: running"}};
        for (const auto& [item, name] : buttons) {
            QVERIFY(item != nullptr);
            QAccessibleInterface* const accessible =
                QAccessible::queryAccessibleInterface(item);
            QVERIFY2(accessible != nullptr, qPrintable(name));
            QCOMPARE(accessible->role(), QAccessible::Button);
            QCOMPARE(accessible->text(QAccessible::Name), name);
            QVERIFY2(accessible->actionInterface() != nullptr &&
                         accessible->actionInterface()->actionNames().contains(
                             QAccessibleActionInterface::pressAction()),
                     qPrintable(name));
            // The tooltip starts with the name; the arrow, no hand.
            const QString tip =
                QQmlProperty(item, "ToolTip.text", qmlContext(item))
                    .read()
                    .toString();
            QVERIFY2(tip.startsWith(name.split(':').first()), qPrintable(name));
            QCOMPARE(QQmlProperty(item, "ToolTip.delay", qmlContext(item))
                         .read()
                         .toInt(),
                     600);
            QVERIFY2(item->cursor().shape() != Qt::PointingHandCursor,
                     qPrintable(name));
            for (QObject* const part : item->findChildren<QObject*>()) {
                // A handler that is off asks for nothing.
                QVERIFY2(part->property("cursorShape").toInt() !=
                                 Qt::PointingHandCursor ||
                             !part->property("enabled").toBool(),
                         qPrintable(name));
            }
        }
        // The press of the assistive technology is a click: the hide button
        // hides the area.
        QAccessibleInterface* const hide =
            QAccessible::queryAccessibleInterface(buttons[0].first);
        hide->actionInterface()->doAction(
            QAccessibleActionInterface::pressAction());
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
    }

    void HidingKeepsTheShellRunningAndTheButtonTellsOfOutput() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const button =
            StatusBar()->findChild<QQuickItem*>("shellStatusButton");
        QVERIFY(button != nullptr);
        QVERIFY(!StatusBar()->property("shellRunning").toBool());
        QVERIFY(SaveSnapshot(Window(), "button-idle"));

        ClickItem(button);
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString id = ShellId();
        // The shell prints when the test lets it, after the area is hidden.
        TypeLine(
            "(until [ -e \"$HOME/go\" ]; do sleep 0.1; done; "
            "echo late-output) &");
        // The echo of the typed line has `$((1+1))`, only the output has 2.
        TypeLine("echo job-started-$((1+1))");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("job-started-2"),
                                 TIMEOUT_MS);

        ClickItem(button);
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Area()->height(), 0.0, TIMEOUT_MS);
        // The shell runs on, and the layout has the keyboard back.
        QCOMPARE(ShellId(), id);
        QVERIFY(AreaIs("running"));
        QVERIFY(StatusBar()->property("shellRunning").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(
            !ShellTerminal()->hasActiveFocus() && LastFocusedHasTheKeyboard(),
            TIMEOUT_MS);
        QFile go(HomeDirectory() + "/go");
        QVERIFY(go.open(QIODevice::WriteOnly));
        go.close();
        QTRY_VERIFY_WITH_TIMEOUT(StatusBar()->property("shellUnseen").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "hidden-with-output"));

        // Open again: the same shell, the output is there, the dot is gone.
        ClickItem(button);
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("open"), TIMEOUT_MS);
        QCOMPARE(ShellId(), id);
        QVERIFY(!StatusBar()->property("shellUnseen").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("late-output"),
                                 TIMEOUT_MS);
    }

    // Paste is terminal.paste with `when` terminal.shell: with the keyboard in
    // the shell the layout's terminal (which has the session on screen and
    // would paste into itself) declines, and the text goes to the shell.
    void PasteGoesToTheShellThatHasTheKeyboard() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        QGuiApplication::clipboard()->setText("pasted-words");
        Press(Qt::Key_V, PASTE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("pasted-words"),
                                 TIMEOUT_MS);
        QVERIFY(!ScreenOf("terminal").contains("pasted-words"));
    }

    // Edit > Paste and Edit > Copy are the shell's while it has the keyboard.
    void TheEditMenuCopiesAndPastesInTheShell() {
#ifndef Q_OS_MACOS
        QSKIP("The menu bar is only on macOS");
#endif
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const paste = Root()->findChild<QObject*>("pasteMenuItem");
        QObject* const copy = Root()->findChild<QObject*>("copyMenuItem");
        QVERIFY(paste != nullptr && copy != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(paste->property("enabled").toBool() &&
                                     copy->property("enabled").toBool(),
                                 TIMEOUT_MS);
        QGuiApplication::clipboard()->setText("menu-words");
        QVERIFY(QMetaObject::invokeMethod(paste, "triggered"));
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("menu-words"),
                                 TIMEOUT_MS);
        QVERIFY(!ScreenOf("terminal").contains("menu-words"));

        // Select the line of the prompt with the mouse and copy it.
        TerminalItem* const shell = ShellTerminal();
        const qreal y = shell->cellHeight() / 2;
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier,
                          shell->mapToScene(QPointF(2, y)).toPoint());
        QTest::mouseMove(
            Window(),
            shell->mapToScene(QPointF(shell->cellWidth() * 30, y)).toPoint());
        QTest::mouseRelease(
            Window(), Qt::LeftButton, Qt::NoModifier,
            shell->mapToScene(QPointF(shell->cellWidth() * 30, y)).toPoint());
        QVERIFY(shell->hasSelection());
        QGuiApplication::clipboard()->setText("kept");
        QVERIFY(QMetaObject::invokeMethod(copy, "triggered"));
        QTRY_VERIFY_WITH_TIMEOUT(QGuiApplication::clipboard()->text() != "kept",
                                 TIMEOUT_MS);
    }

    void KillingARunningShellAsksFirst() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString id = ShellId();
        // A popup is a QObject, not an item.
        QObject* const popup = Area()->findChild<QObject*>("shellKillDialog");
        QVERIFY(popup != nullptr);

        // Cancel: the shell stays.
        ClickItem(Area()->findChild<QQuickItem*>("shellKill"));
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "confirm-kill"));
        ClickItem(popup->findChild<QQuickItem*>("cancelButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(ShellId(), id);
        QVERIFY(AreaIs("running"));
        QVERIFY(AreaIs("open"));
        // The keyboard was in the shell and is there again.
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);

        // Kill: the shell is killed and the area closes.
        ClickItem(Area()->findChild<QQuickItem*>("shellKill"));
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        ClickItem(popup->findChild<QQuickItem*>("confirmButton"));
        QTRY_VERIFY_WITH_TIMEOUT(ShellId().isEmpty() && !AreaIs("open"),
                                 TIMEOUT_MS);
        QVERIFY(!StatusBar()->property("shellRunning").toBool());
        const QFuture<rpc::Result> listed =
            Api_->Dispatch().Call("shells.list", QJsonValue(), this);
        QTRY_VERIFY_WITH_TIMEOUT(listed.isFinished(), TIMEOUT_MS);
        QVERIFY(listed.result().has_value());
        QCOMPARE(listed.result()->toObject().value("shells").toArray().size(),
                 0);
    }

    void ExitZeroClosesTheAreaAndAnotherCodeKeepsTheOutputUntilEnter() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        TypeLine("exit 0");
        QTRY_VERIFY_WITH_TIMEOUT(ShellId().isEmpty() && !AreaIs("open"),
                                 TIMEOUT_MS);

        // A new shell on the next opening; it exits with 3.
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString first = ShellId();
        TypeLine("echo before-exit");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("\nbefore-exit"),
                                 TIMEOUT_MS);
        TypeLine("exit 3");
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("dead"), TIMEOUT_MS);
        QVERIFY(AreaIs("open"));
        QVERIFY(!AreaIs("running"));
        QVERIFY(Area()
                    ->property("deadText")
                    .toString()
                    .contains("exited with code 3"));
        QVERIFY(Area()
                    ->property("deadText")
                    .toString()
                    .contains("Enter to start a new shell"));
        QVERIFY(ShellScreen().contains("before-exit"));
        // The text keeps its colour (no opacity): the bar says the state.
        QCOMPARE(ShellTerminal()->opacity(), 1.0);
        QCOMPARE(Area()
                     ->findChild<QQuickItem*>("shellHeadText")
                     ->property("color")
                     .value<QColor>(),
                 Singleton_->theme()->textMuted());
        // The head is the row font at DemiBold, not a bold set by hand.
        QCOMPARE(
            Area()
                ->findChild<QQuickItem*>("shellHeadText")
                ->property("font")
                .value<QFont>(),
            Theme::withWeight(Singleton_->theme()->rowFont(), QFont::DemiBold));
        QVERIFY(Area()->findChild<QQuickItem*>("shellDeadBar")->isVisible());
        QVERIFY(SaveSnapshot(Window(), "exit-code"));

        // Enter starts a new shell.
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("running") && ShellId() != first,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellTerminal()->status(), QString("open"),
                                  TIMEOUT_MS);
        QVERIFY(!Area()->findChild<QQuickItem*>("shellDeadBar")->isVisible());
        QVERIFY(ShellTerminal()->opacity() == 1.0);
        TypeLine("echo again");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("\nagain"), TIMEOUT_MS);
    }
    // Cancel in the dialog of Kill leaves the keyboard where it was: in the
    // layout, if the click on Kill came from there.
    void CancelOfKillDoesNotTakeTheKeyboardFromTheLayout() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const terminal = SlotByInstance("terminal");
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(
            terminal->hasActiveFocus() && !ShellTerminal()->hasActiveFocus(),
            TIMEOUT_MS);
        QObject* const popup = Area()->findChild<QObject*>("shellKillDialog");
        QVERIFY(popup != nullptr);
        ClickItem(Area()->findChild<QQuickItem*>("shellKill"));
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        ClickItem(popup->findChild<QQuickItem*>("cancelButton"));
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        // The restore of the focus of the dialog and its close handler have
        // run.
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!ShellTerminal()->hasActiveFocus());
    }

    // A Kill that comes while shell.spawn is on its way: the shell that
    // arrives is killed, not left running under a closed area.
    void AKillDuringTheSpawnLeavesNoShell() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QMetaObject::invokeMethod(Area(), "show"));
        QVERIFY(QMetaObject::invokeMethod(Area(), "askKill"));
        QVERIFY(!AreaIs("open"));
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("busy"), TIMEOUT_MS);
        QVERIFY(ShellId().isEmpty());
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
        QVERIFY(!StatusBar()->property("shellRunning").toBool());
    }

    // The ring of the focus is the shell's while it has the keyboard, and the
    // layout panel's is not drawn then.
    void TheRingIsOnTheShellWhileItHasTheKeyboard() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(Shown("shellPanelRing"), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 0, TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "ring-in-shell"));

        // Up leaves it, Down comes back.
        Press(Qt::Key_Up, FOCUS_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(!ShellTerminal()->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("shellPanelRing"), 0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 1, TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "ring-in-layout"));
        Press(Qt::Key_Down, FOCUS_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("shellPanelRing"), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 0, TIMEOUT_MS);

        // The key that hides the area gives the ring back to the layout.
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("shellPanelRing"), 0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 1, TIMEOUT_MS);
    }

    // The layout has no panel under the shell: Close Panel does nothing there.
    void TheLayoutCommandsDoNothingWithTheKeyboardInTheShell() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Layout before = Shell_->CurrentLayout();
        const int slotCount = SlotCount();
        Press(Qt::Key_W, CLOSE_MODIFIERS);
        // The barrier: the next key reaches the window after the first one.
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QCOMPARE(Shell_->CurrentLayout(), before);
        QCOMPARE(SlotCount(), slotCount);
    }

    // The key of the area: it opens, it takes the keyboard when it is open
    // and the keyboard is elsewhere, it hides when the keyboard is in it.
    void TheKeyMovesTheKeyboardIntoAnOpenShellAndHidesItFromThere() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const terminal = SlotByInstance("terminal");
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(!ShellTerminal()->hasActiveFocus(),
                                 TIMEOUT_MS);
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(AreaIs("open"));
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(terminal->hasActiveFocus(), TIMEOUT_MS);
        // Closed, it opens with the keyboard.
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(
            AreaIs("open") && ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    // The item of View says what the key does now: from the shell it hides
    // the area, from anywhere else it moves the keyboard in.
    void TheMenuTitleSaysWhatTheKeyDoes() {
#ifndef Q_OS_MACOS
        QSKIP("The menu bar is only on macOS");
#endif
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenShellFromTheSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        const auto title = [this] {
            const QQuickItem* const item =
                Root()->findChild<QQuickItem*>("menuItem:terminal.toggleShell");
            return item == nullptr ? QString()
                                   : item->property("text")
                                         .toString()
                                         .section(u'\t', 0, 0)
                                         .remove(QChar(0x2060));
        };
        QTRY_COMPARE_WITH_TIMEOUT(title(), QString("Hide Shell"), TIMEOUT_MS);
        BackToList();
        QTRY_VERIFY_WITH_TIMEOUT(!ShellTerminal()->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(AreaIs("open"));
        QTRY_COMPARE_WITH_TIMEOUT(title(), QString("Show Shell"), TIMEOUT_MS);
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(title(), QString("Hide Shell"), TIMEOUT_MS);
    }

    // The list split vertically does not reach the bottom edge: the area has
    // the whole width and no strip under the list stays empty.
    void ASplitListLeavesNoHoleUnderIt() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        BackToList();
        const int before = SlotCount();
        Press(SPLIT_DOWN_KEY, SPLIT_DOWN_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotCount() > before, TIMEOUT_MS);
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const view = LayoutViewItem();
        QTRY_COMPARE_WITH_TIMEOUT(Area()->mapToItem(view, QPointF()).x(), 0.0,
                                  TIMEOUT_MS);
        QCOMPARE(Area()->width(), view->width());
        // Nothing of the layout lies under the top edge of the area.
        const qreal top = Area()->mapToItem(view, QPointF()).y();
        for (const QQuickItem* slot : LiveSlots()) {
            QVERIFY2(slot->mapToItem(view, QPointF(0, slot->height())).y() <=
                         top + 1,
                     "a panel reaches under the area");
        }
        QVERIFY(SaveSnapshot(Window(), "list-split-vertically"));
    }

    // roostd goes: the shells go with it, the area closes and tells nothing of
    // a shell that is not there when the window connects again.
    void ARestartOfRoostdClosesTheArea() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        StopDaemon();
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("disconnected"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open") && ShellId().isEmpty(),
                                 TIMEOUT_MS);
        QVERIFY(!StatusBar()->property("shellRunning").toBool());
        QVERIFY(StartDaemon());
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("connected"), 30000);
        QVERIFY(!AreaIs("open"));
        QVERIFY(ShellId().isEmpty());
        QVERIFY(!AreaIs("dead"));
        QVERIFY(!Area()->findChild<QQuickItem*>("shellDeadBar")->isVisible());
        QVERIFY(!StatusBar()->property("shellRunning").toBool());
    }

    // The header is no divider of the split under it.
    void ADragOnTheHeaderDoesNotMoveTheDividerOfTheList() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const head = Area()->findChild<QQuickItem*>("shellHead");
        QTRY_VERIFY_WITH_TIMEOUT(head->isVisible() && head->height() > 1,
                                 TIMEOUT_MS);
        const qreal width = list->width();
        // At the left edge of the area, where the divider of the split is.
        const QPoint from =
            Area()
                ->mapToScene(QPointF(1, head->y() + head->height() / 2))
                .toPoint();
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, from);
        QTest::mouseMove(Window(), from + QPoint(60, 0));
        QTest::mouseMove(Window(), from + QPoint(90, 0));
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            from + QPoint(90, 0));
        // The barrier: a key that reaches the window after the drag.
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QCOMPARE(list->width(), width);
    }

    // Enter after a code other than 0 starts in the directory of the dead
    // shell, $HOME too (not in that of the session that is chosen now).
    void EnterRestartsInHomeWhenTheShellStartedThere() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Area()->property("headText").toString().endsWith("— ~"));
        TypeLine("exit 3");
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("dead"), TIMEOUT_MS);
        // A session with another directory is chosen, then the key brings the
        // keyboard back to the shell.
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(
            list->hasActiveFocus() && !ShellTerminal()->hasActiveFocus(),
            TIMEOUT_MS);
        OpenRow(0);
        ToggleByKey();
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("running"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellTerminal()->status(), QString("open"),
                                  TIMEOUT_MS);
        ExpectDirectory(HomeDirectory());
    }

    // A shell that a signal ended reads as a sentence.
    void AShellKilledBySignalSaysSo() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        const Announcements announced;
        TypeLine("kill -9 $$");
        QTRY_VERIFY_WITH_TIMEOUT(AreaIs("dead"), TIMEOUT_MS);
        const QString text =
            "The shell was killed by a signal. Press Enter to start a new "
            "shell.";
        QCOMPARE(Area()->property("deadText").toString(), text);
        // A screen reader hears the end as it does a session's.
        QTRY_VERIFY_WITH_TIMEOUT(announced.Texts().contains(text), TIMEOUT_MS);
        QCOMPARE(announced.PolitenessOf(text),
                 QAccessible::AnnouncementPoliteness::Assertive);
    }
};

QTEST_MAIN(ShellAreaTest)
#include "shell_area_test.moc"
