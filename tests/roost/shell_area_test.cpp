// The shell area of the window (ShellArea.qml, design.md §6): one shell in a
// strip under the work area, opened by the key terminal.toggleShell or the
// button of the status bar. The real window on the real roostd; the shell is
// /bin/sh (the window's `shellCommand`), never the user's, in a temporary
// HOME. The keys go through the window to whatever has the keyboard.

#include <QClipboard>
#include <QDir>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The key of terminal.toggleShell: Cmd+T on macOS (Qt's Control), Ctrl+Shift+T
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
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
        // list.
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const terminal = SlotByInstance("terminal");
        QTRY_VERIFY_WITH_TIMEOUT(
            terminal->height() + Area()->height() <= list->height() + 1,
            TIMEOUT_MS);
        QVERIFY(Area()->height() > 40);
        QVERIFY(Area()->mapToScene(QPointF(0, 0)).x() >=
                list->mapToScene(QPointF(list->width(), 0)).x() - 1);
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
        // The shell prints a second after the area is hidden.
        TypeLine("(sleep 1; echo late-output) &");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("[1]"), TIMEOUT_MS);

        ClickItem(button);
        QTRY_VERIFY_WITH_TIMEOUT(!AreaIs("open"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Area()->height(), 0.0, TIMEOUT_MS);
        // The shell runs on, and the layout has the keyboard back.
        QCOMPARE(ShellId(), id);
        QVERIFY(AreaIs("running"));
        QVERIFY(StatusBar()->property("shellRunning").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!ShellTerminal()->hasActiveFocus(),
                                 TIMEOUT_MS);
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

    // Paste is terminal.paste with `when` terminal.shell: the key goes to the
    // terminal that has the keyboard, the area's.
    void PasteGoesToTheShellThatHasTheKeyboard() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        ToggleByKey();
        WaitForShell();
        if (QTest::currentTestFailed()) {
            return;
        }
        QGuiApplication::clipboard()->setText("pasted-words");
#ifdef Q_OS_MACOS
        Press(Qt::Key_V, Qt::ControlModifier);
#else
        Press(Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
#endif
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen().contains("pasted-words"),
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

        // Close: the shell is killed and the area closes.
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
        QVERIFY(ShellTerminal()->opacity() < 1.0);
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
};

QTEST_MAIN(ShellAreaTest)
#include "shell_area_test.moc"
