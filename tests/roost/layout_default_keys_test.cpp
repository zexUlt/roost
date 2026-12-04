// The default keys of the layout commands of the plugin `shell`: split right
// and down, close, move and hide the lists (16-keymap.md, "Таблица"). Each key
// is a real press (QTest::keyClick) in the real window over a real roostd, and
// what it did is compared with the pure edit of the same name on the layout
// that was there. The keys are those of the platform the test is built for:
// Qt's Control is Command on macOS, and macOS has the move and hide-lists keys
// that Linux does not; Linux checks that its press does nothing.

#include <QDir>
#include <QQmlExtensionPlugin>
#include <QSignalSpy>
#include <QTest>

#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "roost/layout_commands.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

LayoutKnownPanels Known() {
    return {
        {"sessions.list",
         {.Inputs = {}, .Outputs = {{"selected", "SessionRef"}}}},
        {"terminal.view",
         {.Inputs = {{"session", "SessionRef"}}, .Outputs = {}}},
    };
}

// The keys as the manifest of `shell` has them. macOS: Cmd+D, Cmd+Shift+D,
// Cmd+W, Cmd+Shift+Alt+arrows, Cmd+B. Elsewhere: Ctrl+Shift+D, Ctrl+Shift+E,
// Ctrl+Shift+W, and nothing for the move and the lists.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers SPLIT_RIGHT = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers SPLIT_DOWN =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::Key SPLIT_DOWN_KEY = Qt::Key_D;
constexpr Qt::KeyboardModifiers CLOSE = Qt::ControlModifier;
constexpr Qt::KeyboardModifiers MOVE =
    Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier;
constexpr Qt::KeyboardModifiers LISTS = Qt::ControlModifier;
constexpr bool HAS_MOVE_AND_LISTS_KEYS = true;
#else
constexpr Qt::KeyboardModifiers SPLIT_RIGHT =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers SPLIT_DOWN =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::Key SPLIT_DOWN_KEY = Qt::Key_E;
constexpr Qt::KeyboardModifiers CLOSE = Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers MOVE =
    Qt::ControlModifier | Qt::ShiftModifier | Qt::AltModifier;
constexpr Qt::KeyboardModifiers LISTS = Qt::ControlModifier | Qt::ShiftModifier;
constexpr bool HAS_MOVE_AND_LISTS_KEYS = false;
#endif

}  // namespace

class LayoutDefaultKeysTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    void Focus(const QString& instance) {
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance) != nullptr,
                                 TIMEOUT_MS);
        QQuickItem* slot = SlotByInstance(instance);
        slot->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(slot->hasActiveFocus(), TIMEOUT_MS);
    }

    // The window shows the default pair, "list | terminal".
    void Boot2() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
    }

    // The layout of the window is `expected`, and so is the document roostd
    // keeps.
    void ExpectLayout(const Layout& expected) {
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), expected,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredLayout(), LayoutToJson(expected),
                                  TIMEOUT_MS);
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    void TheSplitKeysSplitTheFocusedPanelRightAndDown() {
        Boot2();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        const Layout start = Shell_->CurrentLayout();
        const Layout right =
            SplitPanel(start, "terminal", true, QString(), Known()).Tree;
        QVERIFY(right != start);
        Press(Qt::Key_D, SPLIT_RIGHT);
        ExpectLayout(right);

        // The panel that was split keeps the keyboard; the next split is its.
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance("terminal-2") != nullptr &&
                SlotByInstance("terminal")->hasActiveFocus(),
            TIMEOUT_MS);
        const Layout down =
            SplitPanel(right, "terminal", false, QString(), Known()).Tree;
        QVERIFY(down != right);
        Press(SPLIT_DOWN_KEY, SPLIT_DOWN);
        ExpectLayout(down);
    }

    void TheCloseKeyClosesTheFocusedPanelAndKeepsTheLastOne() {
        Boot2();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("list");
        const Layout start = Shell_->CurrentLayout();
        const Layout closed = ClosePanel(start, "list").Tree;
        QVERIFY(closed != start);
        Press(Qt::Key_W, CLOSE);
        ExpectLayout(closed);
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance("terminal") != nullptr &&
                SlotByInstance("terminal")->hasActiveFocus(),
            TIMEOUT_MS);

        // The last panel stays: the press does nothing, and the split key that
        // follows it acts on the same panel (the barrier: the keys are handled
        // in order, so the close is over when the split shows).
        Press(Qt::Key_W, CLOSE);
        const Layout split =
            SplitPanel(closed, "terminal", true, QString(), Known()).Tree;
        Press(Qt::Key_D, SPLIT_RIGHT);
        ExpectLayout(split);
    }

    void TheMoveKeysMoveThePanelOnMacAndDoNothingOnLinux() {
        Boot2();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        const Layout start = Shell_->CurrentLayout();
        const Layout left =
            MovePanel(start, "terminal", EMoveDirection::Left).Tree;
        QVERIFY(left != start);
        Press(Qt::Key_Left, MOVE);
        if (HAS_MOVE_AND_LISTS_KEYS) {
            ExpectLayout(left);
            const Layout back =
                MovePanel(left, "terminal", EMoveDirection::Right).Tree;
            QVERIFY(back != left);
            Press(Qt::Key_Right, MOVE);
            ExpectLayout(back);
            return;
        }
        // Linux has no move key: the layout is what it was when the split that
        // follows is done.
        const Layout split =
            SplitPanel(start, "terminal", true, QString(), Known()).Tree;
        Press(Qt::Key_D, SPLIT_RIGHT);
        ExpectLayout(split);
    }

    void TheListsKeyHidesAndShowsTheListsOnMacAndDoesNothingOnLinux() {
        Boot2();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        const Layout start = Shell_->CurrentLayout();
        const Layout hidden = ToggleLists(start, "terminal", Known()).Tree;
        QVERIFY(hidden.ListsHidden);
        Press(Qt::Key_B, LISTS);
        if (HAS_MOVE_AND_LISTS_KEYS) {
            ExpectLayout(hidden);
            QTRY_VERIFY_WITH_TIMEOUT(Root()->property("listsHidden").toBool(),
                                     TIMEOUT_MS);
            Press(Qt::Key_B, LISTS);
            ExpectLayout(start);
            QTRY_VERIFY_WITH_TIMEOUT(!Root()->property("listsHidden").toBool(),
                                     TIMEOUT_MS);
            return;
        }
        // Linux has no such key (Ctrl+Shift+B is the program's).
        const Layout split =
            SplitPanel(start, "terminal", true, QString(), Known()).Tree;
        Press(Qt::Key_D, SPLIT_RIGHT);
        ExpectLayout(split);
    }
};

QTEST_MAIN(LayoutDefaultKeysTest)
#include "layout_default_keys_test.moc"
