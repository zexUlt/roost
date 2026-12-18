// The panel terminal.shell (plugins/terminal/qml/ShellPanel.qml, design.md §6,
// "Оболочка в раскладке"): a login shell in a slot of the layout, made by
// "Split with… Shell" in the directory of the session of the panel that was
// split. The real window on the real roostd; the shell is the login shell of
// the user's passwd entry, run in a temporary HOME with a rc file that sets
// the prompt, so nothing of the user's configuration is read.

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QTest>

#include <functional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "terminal/warm_terminals.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

constexpr const char* SHELL_PANEL = "terminal.shell";
constexpr const char* FIRST = "terminal.shell-2";
constexpr const char* SECOND = "terminal.shell-3";

// The nearest node of the stored layout with a "tabs" array, or an empty
// object.
QJsonObject TabsNodeOf(const QJsonObject& node) {
    if (node.contains("tabs")) {
        return node;
    }
    for (const char* key : {"children", "tabs"}) {
        for (const QJsonValue& child : node.value(key).toArray()) {
            const QJsonObject found = TabsNodeOf(child.toObject());
            if (!found.isEmpty()) {
                return found;
            }
        }
    }
    return {};
}

// The leaf of the stored layout with the instance id, or an empty object.
QJsonObject LeafOf(const QJsonObject& node, const QString& instance) {
    if (node.value("instance").toString() == instance) {
        return node;
    }
    for (const char* key : {"children", "tabs"}) {
        for (const QJsonValue& child : node.value(key).toArray()) {
            const QJsonObject found = LeafOf(child.toObject(), instance);
            if (!found.isEmpty()) {
                return found;
            }
        }
    }
    return {};
}

}  // namespace

class ShellPanelTest : public LayoutWindow {
    Q_OBJECT

private:
    QString WorkDirectory() { return Dir_->filePath("work"); }
    QString HomeDirectory() { return Dir_->filePath("home"); }

    bool WriteFile(const QString& path, const QByteArray& content) {
        QSaveFile file(path);
        return file.open(QIODevice::WriteOnly) && file.write(content) >= 0 &&
               file.commit();
    }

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
        return WriteFile(AgentsPath(),
                         QJsonDocument(listed).toJson(QJsonDocument::Compact));
    }

    void BootWindow() {
        FailOnWarnings();
        QVERIFY(QDir().mkpath(WorkDirectory()));
        Boot(4, FAKE_CLAUDE, false, [this] { return ListAlphaInWork(); });
    }

    // The session ALPHA is open in the terminal of the layout, which has the
    // keyboard.
    void OpenSession() {
        OpenRow(0);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal") != nullptr &&
                                     TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // What "Split with… Shell" of the menu runs, on the panel that has the
    // keyboard.
    void SplitWithShell(bool right = true) { SplitFocused(right, SHELL_PANEL); }

    void FocusSlot(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance) != nullptr,
                                 TIMEOUT_MS);
        SlotByInstance(instance)->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance)->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    TerminalItem* ShellTerminal(const QString& instance) {
        QQuickItem* panel = PanelByInstance(instance);
        return panel == nullptr
                   ? nullptr
                   : panel->findChild<TerminalItem*>("shellTerminal");
    }

    QString ShellId(const QString& instance) {
        QQuickItem* panel = PanelByInstance(instance);
        QObject* head = panel == nullptr
                            ? nullptr
                            : panel->findChild<QObject*>("shellHead");
        return head == nullptr ? QString{}
                               : head->parent()->property("shellId").toString();
    }

    QString ShellScreen(const QString& instance) {
        TerminalItem* terminal = ShellTerminal(instance);
        const auto* pane =
            terminal == nullptr ? nullptr : terminal->findChild<SessionPane*>();
        return pane == nullptr ? QString{} : Screen(pane->Session());
    }

    // An object of the shell panel of `instance`, looked up at the call: the
    // layout can rebuild the panel between two waits, so a test keeps no
    // pointer to it.
    QObject* ShellChild(const QString& instance, const char* name) {
        QQuickItem* panel = PanelByInstance(instance);
        return panel == nullptr ? nullptr : panel->findChild<QObject*>(name);
    }

    bool ShellChildVisible(const QString& instance, const char* name) {
        const QObject* child = ShellChild(instance, name);
        return child != nullptr && child->property("visible").toBool();
    }

    QString DeadText(const QString& instance) {
        const QObject* text = ShellChild(instance, "shellDeadText");
        return text == nullptr ? QString{} : text->property("text").toString();
    }

    static QRectF SceneRect(const QQuickItem* item) {
        return item->mapRectToScene(item->boundingRect());
    }

    // `name` among the children of the header of the slot of `instance`.
    QQuickItem* InHeader(const QString& instance, const char* name) {
        QQuickItem* const slot = SlotByInstance(instance);
        QQuickItem* const header =
            slot == nullptr ? nullptr
                            : slot->findChild<QQuickItem*>("panelHeader");
        return header == nullptr ? nullptr
                                 : header->findChild<QQuickItem*>(name);
    }

    // The shell of the panel is open and shows its prompt.
    void WaitForShell(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(
            ShellTerminal(instance) != nullptr &&
                !ShellId(instance).isEmpty() &&
                ShellTerminal(instance)->status() == QLatin1String("open"),
            TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen(instance).contains("$"),
                                 TIMEOUT_MS);
    }

    void TypeLine(const QString& instance, const QString& line) {
        ShellTerminal(instance)->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(ShellTerminal(instance)->hasActiveFocus(),
                                 TIMEOUT_MS);
        for (const QChar letter : line) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        Press(Qt::Key_Return);
    }

    // The shell of the panel is in `directory`: the last name of its real path
    // is printed as `dir=<name>`, which the typed line does not contain.
    void ExpectDirectory(const QString& instance, const QString& directory) {
        TypeLine(instance, "echo dir=$(basename \"$(pwd -P)\")");
        const QString expected =
            "dir=" + QFileInfo(directory).canonicalFilePath().section('/', -1);
        QTRY_VERIFY2_WITH_TIMEOUT(
            ShellScreen(instance).contains("\n" + expected),
            qPrintable(ShellScreen(instance).right(300)), TIMEOUT_MS);
    }

    // The shells that roostd runs for this window.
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

    // The shell panel FIRST has the keyboard and a tab of its own next to the
    // terminal; `nextTab` shows the other one, then the shell is hidden.
    void ShellIntoTabsAndAway() {
        FocusSlot(FIRST);
        Api_->Commands().Run("layout.intoTabs", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(FIRST)->isVisible() &&
                                     !SlotByInstance("terminal")->isVisible(),
                                 TIMEOUT_MS);
        Api_->Commands().Run("layout.nextTab", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(!SlotByInstance(FIRST)->isVisible() &&
                                     SlotByInstance("terminal")->isVisible(),
                                 TIMEOUT_MS);
        // The edit's save must land before a caller stops roostd, or the save
        // in flight warns "Remote closed" and fails the test (FailOnWarnings).
        QTRY_VERIFY_WITH_TIMEOUT(
            [this] {
                const QJsonObject tabs =
                    TabsNodeOf(StoredLayout().value("root").toObject());
                const int active = tabs.value("active").toInt(-1);
                const QJsonArray children = tabs.value("tabs").toArray();
                return active >= 0 && active < children.size() &&
                       children.at(active).toObject().value("instance") ==
                           QLatin1String("terminal");
            }(),
            TIMEOUT_MS);
    }

    void ShowShellTab() {
        Api_->Commands().Run("layout.nextTab", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(FIRST)->isVisible(),
                                 TIMEOUT_MS);
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> ZshDirectory_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(HomeDirectory()));
        // The login shell reads these and nothing else: a prompt that the
        // test can wait for, and no wizard of a new zsh user.
        for (const char* rc : {".zshrc", ".bash_profile", ".profile"}) {
            QVERIFY(WriteFile(HomeDirectory() + "/" + rc, "PS1='$ '\n"));
        }
        Home_.emplace("HOME", HomeDirectory().toUtf8());
        ZshDirectory_.emplace("ZDOTDIR", HomeDirectory().toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        ZshDirectory_.reset();
        Home_.reset();
    }

    // "Split with… Shell" of a session's terminal: the shell is in the
    // directory of the session, and the layout keeps that directory.
    void SplitWithShellStartsInTheDirectoryOfTheSession() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(FIRST, WorkDirectory());
        QTRY_COMPARE_WITH_TIMEOUT(
            LeafOf(StoredLayout().value("root").toObject(), FIRST)
                .value("state")
                .toObject()
                .value("cwd")
                .toString(),
            WorkDirectory(), TIMEOUT_MS);
        // The session stays where it was.
        QCOMPARE(SelectedOf("list"), ALPHA);
        QVERIFY(SaveSnapshot(Window(), "shell-beside-terminal"));
    }

    // No session on the panel that is split: $HOME, and no directory is kept.
    void WithoutASessionTheShellIsInTheHomeDirectory() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        FocusSlot("terminal");
        SplitWithShell(false);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(FIRST, HomeDirectory());
        QTRY_VERIFY_WITH_TIMEOUT(
            !LeafOf(StoredLayout().value("root").toObject(), FIRST).isEmpty(),
            TIMEOUT_MS);
        QVERIFY(!LeafOf(StoredLayout().value("root").toObject(), FIRST)
                     .contains("state"));
    }

    // Two panels, two shells, each in its own process.
    void TwoShellPanelsHaveTwoShells() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        // A shell split off a shell panel starts where that shell started.
        FocusSlot(FIRST);
        SplitWithShell(false);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SECOND) != nullptr,
                                 TIMEOUT_MS);
        WaitForShell(SECOND);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(ShellId(FIRST) != ShellId(SECOND));
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 2, TIMEOUT_MS);
        ExpectDirectory(SECOND, WorkDirectory());
        // The first one still has its own: what is typed in one is not in the
        // other.
        TypeLine(FIRST, "echo only-in-first");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen(FIRST).contains("\nonly-in-first"),
                                 TIMEOUT_MS);
        QVERIFY(!ShellScreen(SECOND).contains("only-in-first"));
        QVERIFY(SaveSnapshot(Window(), "two-shells"));
    }

    // Closing the panel ends its shell and no other.
    void ClosingThePanelKillsItsShell() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        FocusSlot(FIRST);
        SplitWithShell(false);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SECOND) != nullptr,
                                 TIMEOUT_MS);
        WaitForShell(SECOND);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 2, TIMEOUT_MS);
        const QString kept = ShellId(FIRST);

        FocusSlot(SECOND);
        Api_->Commands().Run("layout.close", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(SECOND) == nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 1, TIMEOUT_MS);
        QCOMPARE(ShellId(FIRST), kept);
        TypeLine(FIRST, "echo still-here");
        QTRY_VERIFY_WITH_TIMEOUT(ShellScreen(FIRST).contains("\nstill-here"),
                                 TIMEOUT_MS);

        FocusSlot(FIRST);
        Api_->Commands().Run("layout.close", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
    }

    // The panel is closed, not hidden: the pool keeps no entry (and so no
    // screen) of the shell that ended with it.
    void ClosingThePanelDropsItsEntryInThePool() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        const SessionKey key{"shell", ShellId(FIRST)};
        const std::size_t before = Api_->Terminals().Size();
        QCOMPARE(Api_->Terminals().Status(key), EPaneStatus::Open);

        FocusSlot(FIRST);
        Api_->Commands().Run("layout.close", QJsonObject{});
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Api_->Terminals().Status(key),
                                  EPaneStatus::None, TIMEOUT_MS);
        QCOMPARE(Api_->Terminals().Size(), before - 1);
    }

    // The same with the panel on a hidden tab, its shell already ended: the
    // entry that kept the exit code goes with the panel.
    void ClosingAHiddenPanelWithAnEndedShellDropsItsEntry() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        const SessionKey key{"shell", ShellId(FIRST)};
        const QString gate = Dir_->filePath("gate");
        TypeLine(FIRST, "exec sh -c 'while [ ! -e " + gate +
                            " ]; do sleep 0.1; done; exit 3'");
        ShellIntoTabsAndAway();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(WriteFile(gate, "go"));
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Api_->Terminals().Status(key),
                                  EPaneStatus::Ended, TIMEOUT_MS);
        const std::size_t before = Api_->Terminals().Size();

        // What the close of the panel menu does: it names the hidden panel.
        auto* const layout = Window()->findChild<QObject*>("layoutView");
        QVERIFY(layout != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            layout, "edit", Q_ARG(QVariant, QStringLiteral("close")),
            Q_ARG(QVariant, QVariantMap{}), Q_ARG(QVariant, QString(FIRST))));
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Api_->Terminals().Status(key),
                                  EPaneStatus::None, TIMEOUT_MS);
        QCOMPARE(Api_->Terminals().Size(), before - 1);
    }

    // roostd restarts: the shell is gone with it, and the panel starts a new
    // one in the directory the layout keeps.
    void ARestartOfRoostdStartsANewShellInTheSameDirectory() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString before = ShellId(FIRST);
        StopDaemon();
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("disconnected"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellId(FIRST).isEmpty(), TIMEOUT_MS);
        QVERIFY(StartDaemon());
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("connected"), 30000);
        QTRY_VERIFY_WITH_TIMEOUT(
            !ShellId(FIRST).isEmpty() && ShellId(FIRST) != before, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(FIRST, WorkDirectory());
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 1, TIMEOUT_MS);
    }

    // A new shell asked with the keyboard in a shell panel starts where that
    // panel's shell was started, not in the directory of the chosen session of
    // the list.
    void TheNewShellOfAShellPanelTakesTheDirectoryOfThePanel() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        // The list now chooses another session, in another directory.
        FocusSlot("list");
        OpenRow(1);
        QTRY_VERIFY_WITH_TIMEOUT(TerminalOf("terminal") != nullptr &&
                                     TerminalOf("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        FocusSlot(FIRST);
        QVariant directory;
        QVERIFY(QMetaObject::invokeMethod(Root(), "shellDirectory",
                                          Q_RETURN_ARG(QVariant, directory)));
        QCOMPARE(directory.toString(), WorkDirectory());
    }

    // The shell is on a tab that is hidden when roostd restarts: the panel
    // gave its session back, so it never sees "disconnected"; shown again, it
    // starts a new shell in the same directory, not the old id on the new
    // daemon.
    void AHiddenShellStartsANewShellAfterARestartOfRoostd() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString before = ShellId(FIRST);
        ShellIntoTabsAndAway();
        if (QTest::currentTestFailed()) {
            return;
        }
        StopDaemon();
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("disconnected"), TIMEOUT_MS);
        QVERIFY(StartDaemon());
        QTRY_COMPARE_WITH_TIMEOUT(Root()->property("connection").toString(),
                                  QString("connected"), 30000);
        ShowShellTab();
        QTRY_VERIFY_WITH_TIMEOUT(
            !ShellId(FIRST).isEmpty() && ShellId(FIRST) != before, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!PanelByInstance(FIRST)
                     ->findChild<QQuickItem*>("shellDeadBar")
                     ->isVisible());
        ExpectDirectory(FIRST, WorkDirectory());
    }

    // The program ends with a code while its tab is hidden: the exit line is
    // there when the tab is shown.
    void AShellThatExitsOnAHiddenTabShowsItsCode() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        // The shell waits for a file, so the exit comes after the tab is
        // hidden.
        const QString gate = Dir_->filePath("gate");
        TypeLine(FIRST, "exec sh -c 'while [ ! -e " + gate +
                            " ]; do sleep 0.1; done; exit 3'");
        ShellIntoTabsAndAway();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(WriteFile(gate, "go"));
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
        ShowShellTab();
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellDeadBar"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            DeadText(FIRST),
            QString("The shell exited with code 3. Press Enter to start a new "
                    "shell."),
            TIMEOUT_MS);
    }

    // The window restarts on the same roostd: the layout has the panel and
    // its directory, the shell is new.
    void ARestartOfTheWindowStartsANewShellInTheSameDirectory() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            LeafOf(StoredLayout().value("root").toObject(), FIRST)
                .contains("state"),
            TIMEOUT_MS);
        const QString before = ShellId(FIRST);
        CloseWindow();
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(ShellId(FIRST) != before);
        ExpectDirectory(FIRST, WorkDirectory());
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 1, TIMEOUT_MS);
    }

    // The title, the directory and Kill are in the header of the layout; the
    // head of the view is not drawn, and the header takes nothing from the
    // keyboard.
    void TheHeaderOfTheLayoutHasTheTitleTheDirectoryAndKill() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!ShellChildVisible(FIRST, "shellHead"));
        QTRY_VERIFY_WITH_TIMEOUT(InHeader(FIRST, "panelHeaderTitle") != nullptr,
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            InHeader(FIRST, "panelHeaderTitle")->property("text").toString(),
            QString("Shell"), TIMEOUT_MS);
        QCOMPARE(
            InHeader(FIRST, "panelHeaderSubtitle")->property("text").toString(),
            WorkDirectory());
        auto* const kill =
            qobject_cast<QQuickItem*>(ShellChild(FIRST, "shellKill"));
        QVERIFY(kill != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(kill->isVisible(), TIMEOUT_MS);
        // Kill is laid in the header (a visual child of it), Hide is not shown.
        bool inHeader = false;
        for (const QQuickItem* up = kill->parentItem(); up != nullptr;
             up = up->parentItem()) {
            inHeader =
                inHeader || up->objectName() == QLatin1String("panelHeader");
        }
        QVERIFY(inHeader);
        QVERIFY(!ShellChildVisible(FIRST, "shellHide"));
        // The terminal starts under the header, with no head of its own.
        QVERIFY(SceneRect(ShellTerminal(FIRST)).top() >=
                SceneRect(SlotByInstance(FIRST)->findChild<QQuickItem*>(
                              "panelHeader"))
                    .bottom());
        // The button takes no keyboard: after the question is closed (Esc)
        // the terminal has it.
        ShellTerminal(FIRST)->forceActiveFocus();
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          SceneRect(kill).center().toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellKillDialog"),
                                 TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!ShellChildVisible(FIRST, "shellKillDialog") &&
                                     ShellTerminal(FIRST)->hasActiveFocus(),
                                 TIMEOUT_MS);
        QCOMPARE(ShellsRunning(), 1);
    }

    // A shell that exits with a code stays with its exit line; Enter starts a
    // new one in the same directory. Kill asks, then the line says it.
    void TheExitLineAndKillAreTheOnesOfTheShellArea() {
        BootWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenSession();
        if (QTest::currentTestFailed()) {
            return;
        }
        SplitWithShell();
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(FIRST) != nullptr, TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(ShellChild(FIRST, "shellDeadBar") != nullptr);
        QVERIFY(!ShellChildVisible(FIRST, "shellDeadBar"));
        const QString first = ShellId(FIRST);
        TypeLine(FIRST, "exit 3");
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellDeadBar"),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            DeadText(FIRST),
            QString("The shell exited with code 3. Press Enter to start a new "
                    "shell."),
            TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "exit-line"));

        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!ShellChildVisible(FIRST, "shellDeadBar") &&
                                     ShellId(FIRST) != first,
                                 TIMEOUT_MS);
        WaitForShell(FIRST);
        if (QTest::currentTestFailed()) {
            return;
        }
        ExpectDirectory(FIRST, WorkDirectory());

        // Kill: the question first, Cancel changes nothing. Every item is
        // looked up when it is used.
        auto dialogButton = [this](const char* name) -> QObject* {
            const QObject* dialog = ShellChild(FIRST, "shellKillDialog");
            return dialog == nullptr ? nullptr
                                     : dialog->findChild<QObject*>(name);
        };
        auto ready = [](QObject* object) {
            const auto* item = qobject_cast<QQuickItem*>(object);
            return item != nullptr && item->isVisible() && item->width() > 1 &&
                   item->height() > 1;
        };
        // `find` looks the item up again on every try of the wait.
        auto click = [this, &ready](const std::function<QObject*()>& find) {
            QTRY_VERIFY_WITH_TIMEOUT(ready(find()), TIMEOUT_MS);
            const auto* item = qobject_cast<QQuickItem*>(find());
            QTest::mouseClick(
                Window(), Qt::LeftButton, Qt::NoModifier,
                item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                    .toPoint());
        };
        auto kill = [this] { return ShellChild(FIRST, "shellKill"); };
        click(kill);
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellKillDialog"),
                                 TIMEOUT_MS);
        click([&] { return dialogButton("cancelButton"); });
        QTRY_VERIFY_WITH_TIMEOUT(!ShellChildVisible(FIRST, "shellKillDialog"),
                                 TIMEOUT_MS);
        QCOMPARE(ShellsRunning(), 1);
        click(kill);
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellKillDialog"),
                                 TIMEOUT_MS);
        click([&] { return dialogButton("confirmButton"); });
        QTRY_COMPARE_WITH_TIMEOUT(ShellsRunning(), 0, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ShellChildVisible(FIRST, "shellDeadBar"),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            DeadText(FIRST).endsWith("Press Enter to start a new shell."),
            TIMEOUT_MS);
        // The panel stays: a killed shell is not a closed panel.
        QVERIFY(PanelByInstance(FIRST) != nullptr);
    }
};

QTEST_MAIN(ShellPanelTest)

#include "shell_panel_test.moc"
