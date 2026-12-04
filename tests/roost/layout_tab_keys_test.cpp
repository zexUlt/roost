// The keys of the next and previous tab of a stack (`layout.nextTab`,
// `layout.previousTab`; 16-keymap.md, "Таблица"): real presses in the real
// window over a real roostd. The shown tab changes, wraps at the ends, the
// keyboard goes to the panel on it, the stack keeps the tab in the stored
// layout, and a press outside a stack does nothing. The keys are those of the
// platform the test is built for: Cmd+Shift+] and Cmd+Shift+[ on macOS (Qt's
// Control is Command there), Ctrl+PageDown and Ctrl+PageUp elsewhere.

#include <QDir>
#include <QJsonArray>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "roost/layout_commands.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

#ifdef Q_OS_MACOS
// Cmd+Shift+] and Cmd+Shift+[ as a US keyboard sends them: with Shift the
// bracket key gives a brace.
constexpr Qt::Key NEXT_KEY = Qt::Key_BraceRight;
constexpr Qt::Key PREVIOUS_KEY = Qt::Key_BraceLeft;
constexpr Qt::KeyboardModifiers TAB_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
// Cmd+D, the split to the right: the barrier of a press that does nothing.
constexpr Qt::Key BARRIER_KEY = Qt::Key_D;
constexpr Qt::KeyboardModifiers BARRIER_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::Key NEXT_KEY = Qt::Key_PageDown;
constexpr Qt::Key PREVIOUS_KEY = Qt::Key_PageUp;
constexpr Qt::KeyboardModifiers TAB_MODIFIERS = Qt::ControlModifier;
constexpr Qt::Key BARRIER_KEY = Qt::Key_D;
constexpr Qt::KeyboardModifiers BARRIER_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif

LayoutKnownPanels Known() {
    return {
        {"sessions.list",
         {.Inputs = {}, .Outputs = {{"selected", "SessionRef"}}}},
        {"terminal.view",
         {.Inputs = {{"session", "SessionRef"}}, .Outputs = {}}},
    };
}

LayoutNode Leaf(const QString& instance, const QString& panel,
                const QMap<QString, LayoutLink>& links = {}) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = panel;
    node.Links = links;
    return node;
}

LayoutNode Term(const QString& instance) {
    return Leaf(
        instance, "terminal.view",
        {{"session", {.From = "list", .Output = "selected", .Problem = {}}}});
}

LayoutNode Split(bool horizontal, std::vector<LayoutNode> children,
                 std::vector<LayoutSize> sizes) {
    LayoutNode node;
    node.Kind = ELayoutNodeKind::Split;
    node.Horizontal = horizontal;
    node.Children = std::move(children);
    node.Sizes = std::move(sizes);
    return node;
}

LayoutNode Tabs(std::vector<LayoutNode> children, int active) {
    LayoutNode node;
    node.Kind = ELayoutNodeKind::Tabs;
    node.Children = std::move(children);
    node.Active = active;
    return node;
}

// The list and a stack of three terminals, the first one shown.
Layout ListAndTabs() {
    return {.Root = Split(true,
                          {Leaf("list", "sessions.list"),
                           Tabs({Term("terminal"), Term("t2"), Term("t3")}, 0)},
                          {LayoutSize::Px(320), LayoutSize::Rest()})};
}

}  // namespace

class LayoutTabKeysTest : public LayoutWindow {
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

    void StartWith(const Layout& layout) {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Shell_->SetLayout(layout);
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), layout, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredLayout(), LayoutToJson(layout),
                                  TIMEOUT_MS);
        // The store tells of this write after roostd keeps it: a count of
        // writes started later must not take it in. Wait for the event of
        // this very document; the events come in order, so the write of the
        // default layout at the start is in by then too.
        const QJsonObject document = LayoutToJson(layout);
        QTRY_VERIFY_WITH_TIMEOUT(
            std::any_of(spy.cbegin(), spy.cend(),
                        [&document](const QList<QVariant>& call) {
                            return call.at(0).toString() ==
                                       QLatin1String("layout") &&
                                   call.at(1).toJsonObject() == document;
                        }),
            TIMEOUT_MS);
    }

    // The tab of the stack (the second child of the root split) the document
    // roostd keeps shows.
    int StoredActive() {
        return StoredLayout()
            .value("root")
            .toObject()
            .value("children")
            .toArray()
            .at(1)
            .toObject()
            .value("active")
            .toInt(-1);
    }

    // The stack shows `instance` alone among the three, and the keyboard is in
    // its panel; the window and the stored layout agree.
    void ExpectShown(const QString& instance, int index) {
        for (const QString& other : {"terminal", "t2", "t3"}) {
            QTRY_COMPARE_WITH_TIMEOUT(SlotByInstance(other)->isVisible(),
                                      other == instance, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance(instance)->hasActiveFocus(),
                                 TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(StoredActive(), index, TIMEOUT_MS);
        QCOMPARE(Shell_->CurrentLayout().Root.Children[1].Active, index);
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

    void TheNextTabKeyShowsTheTabsInTurnAndWrapsAtTheEnd() {
        StartWith(ListAndTabs());
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        Press(NEXT_KEY, TAB_MODIFIERS);
        ExpectShown("t2", 1);
        Press(NEXT_KEY, TAB_MODIFIERS);
        ExpectShown("t3", 2);
        Press(NEXT_KEY, TAB_MODIFIERS);
        ExpectShown("terminal", 0);
    }

    void ThePreviousTabKeyShowsTheTabsBackwardAndWrapsAtTheStart() {
        StartWith(ListAndTabs());
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        Press(PREVIOUS_KEY, TAB_MODIFIERS);
        ExpectShown("t3", 2);
        Press(PREVIOUS_KEY, TAB_MODIFIERS);
        ExpectShown("t2", 1);
        Press(PREVIOUS_KEY, TAB_MODIFIERS);
        ExpectShown("terminal", 0);
    }

    // The tab is the stack's own state, not an edit: no history entry (the
    // undo key has nothing to take back) and one write per press.
    void AKeyPressWritesOnceAndLeavesNothingToUndo() {
        StartWith(ListAndTabs());
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Press(NEXT_KEY, TAB_MODIFIERS);
        ExpectShown("t2", 1);
        // The store tells of the write after roostd keeps it.
        const auto writes = [&spy] {
            int count = 0;
            for (const auto& call : spy) {
                count +=
                    call.at(0).toString() == QLatin1String("layout") ? 1 : 0;
            }
            return count;
        };
        QTRY_COMPARE_WITH_TIMEOUT(writes(), 1, TIMEOUT_MS);
        QVERIFY(!Root()->property("canUndo").toBool());
    }

    // A hidden list has no tab button: the keys step over its tab, at the
    // ends too.
    void TheKeysStepOverTheTabOfAHiddenList() {
        StartWith({.Root = Tabs({Leaf("list", "sessions.list"),
                                 Term("terminal"), Term("t2")},
                                1)});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("terminal");
        QVERIFY(Api_->Commands().HasLocal("layout.toggleLists"));
        Api_->Commands().Run("layout.toggleLists");
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout().ListsHidden,
                                 TIMEOUT_MS);
        Focus("terminal");
        const auto shown = [this](const QString& instance, int index) {
            QTRY_VERIFY_WITH_TIMEOUT(
                SlotByInstance(instance)->isVisible() &&
                    SlotByInstance(instance)->hasActiveFocus(),
                TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout().Root.Active,
                                      index, TIMEOUT_MS);
        };
        Press(NEXT_KEY, TAB_MODIFIERS);
        shown("t2", 2);
        // Past the last tab comes the first one that has a button: the list's
        // tab (0) is stepped over.
        Press(NEXT_KEY, TAB_MODIFIERS);
        shown("terminal", 1);
        Press(PREVIOUS_KEY, TAB_MODIFIERS);
        shown("t2", 2);
    }

    void OutsideAStackTheKeysDoNothing() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        Focus("terminal");
        const Layout start = Shell_->CurrentLayout();
        Press(NEXT_KEY, TAB_MODIFIERS);
        Press(PREVIOUS_KEY, TAB_MODIFIERS);
        // The barrier: a split key that follows acts on the layout as it was,
        // and nothing was reported before it.
        const Layout split =
            SplitPanel(start, "terminal", true, QString(), Known()).Tree;
        Press(BARRIER_KEY, BARRIER_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout(), split, TIMEOUT_MS);
        QVERIFY(Problems().isEmpty());
    }
};

QTEST_MAIN(LayoutTabKeysTest)
#include "layout_tab_keys_test.moc"
