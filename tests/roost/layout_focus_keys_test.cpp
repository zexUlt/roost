// The keys that move the keyboard between panels (16-keymap.md, "Навигация по
// панелям"): by direction, Cmd+Alt+arrows on macOS and Ctrl+Shift+arrows on
// Linux (the commands `layout.focusLeft`, `layout.focusRight`, `layout.focusUp`
// and `layout.focusDown`), and round the panels, Cmd+] / Cmd+[ and
// Ctrl+Shift+] / Ctrl+Shift+[ (`layout.focusNext`, `layout.focusPrevious`).
// The window is the real one, the keys go through it and the real keymap table
// of roostd; the panel of the bottom area is the real log panel of the plugin
// `logs`, opened as the window opens it (roost::BottomPanels). HOME,
// ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QDir>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QTest>

#include <memory>
#include <optional>

#include "api/keymap_service.hpp"
#include "core/key_chord.hpp"
#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "qml_api/bottom_panel.hpp"
#include "roost/bottom_panels.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// The keys as the manifest of `shell` has them: Qt's Control is Command on
// macOS, and the key there is Cmd+Alt; elsewhere Ctrl+Shift.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers FOCUS_MODIFIERS =
    Qt::ControlModifier | Qt::AltModifier;
constexpr Qt::KeyboardModifiers STEP_MODIFIERS = Qt::ControlModifier;
// What Qt reports for the key of `]` and `[`: with Shift, on a US layout, the
// key is the brace.
constexpr Qt::Key NEXT_KEY = Qt::Key_BracketRight;
constexpr Qt::Key PREVIOUS_KEY = Qt::Key_BracketLeft;
#else
constexpr Qt::KeyboardModifiers FOCUS_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::KeyboardModifiers STEP_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
constexpr Qt::Key NEXT_KEY = Qt::Key_BraceRight;
constexpr Qt::Key PREVIOUS_KEY = Qt::Key_BraceLeft;
#endif

const QString BOTTOM = QStringLiteral("@bottom");
const QString LOG_PANEL = QStringLiteral("logs.log");

LayoutNode ListLeaf(const QString& instance) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = LIST;
    return node;
}

LayoutNode TerminalLeaf(const QString& instance) {
    LayoutNode node;
    node.Instance = instance;
    node.Panel = TERMINAL;
    node.Links.insert("session",
                      {.From = "list", .Output = "selected", .Problem = {}});
    return node;
}

LayoutNode Split(bool horizontal, std::vector<LayoutNode> children,
                 std::vector<LayoutSize> sizes) {
    LayoutNode split;
    split.Kind = ELayoutNodeKind::Split;
    split.Horizontal = horizontal;
    split.Children = std::move(children);
    split.Sizes = std::move(sizes);
    return split;
}

// The list on the left, the whole height; to its right two terminals side by
// side, "top-left" and "top-right", and "bottom" under both.
Layout ListTwoTerminalsAndOneBelow() {
    std::vector<LayoutNode> top;
    top.push_back(TerminalLeaf("top-left"));
    top.push_back(TerminalLeaf("top-right"));
    std::vector<LayoutNode> right;
    right.push_back(
        Split(true, std::move(top), {LayoutSize::Rest(), LayoutSize::Rest()}));
    right.push_back(TerminalLeaf("bottom"));
    std::vector<LayoutNode> root;
    root.push_back(ListLeaf("list"));
    root.push_back(Split(false, std::move(right),
                         {LayoutSize::Rest(), LayoutSize::Rest()}));
    return {.Root = Split(true, std::move(root),
                          {LayoutSize::Px(320), LayoutSize::Rest()})};
}

// The list on the left, the whole height; to its right "short", 120 pixels
// high, and "tall" under it: the list touches both, and the corner of the list
// is nearer to "short".
Layout ListShortAndTall() {
    std::vector<LayoutNode> right;
    right.push_back(TerminalLeaf("short"));
    right.push_back(TerminalLeaf("tall"));
    std::vector<LayoutNode> root;
    root.push_back(ListLeaf("list"));
    root.push_back(Split(false, std::move(right),
                         {LayoutSize::Px(120), LayoutSize::Rest()}));
    return {.Root = Split(true, std::move(root),
                          {LayoutSize::Px(320), LayoutSize::Rest()})};
}

// The list, and a stack of two terminals: "shown" is on its page, "hidden" is
// not.
Layout ListAndStack() {
    LayoutNode tabs;
    tabs.Kind = ELayoutNodeKind::Tabs;
    tabs.Active = 0;
    tabs.Children = {TerminalLeaf("shown"), TerminalLeaf("hidden")};
    std::vector<LayoutNode> root;
    root.push_back(ListLeaf("list"));
    root.push_back(std::move(tabs));
    return {.Root = Split(true, std::move(root),
                          {LayoutSize::Px(320), LayoutSize::Rest()})};
}

}  // namespace

class LayoutFocusKeysTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    // What the window has to open the panels of the bottom area.
    std::unique_ptr<BottomPanels> Panels_;

    // The instance id of the panel that has the keyboard, BOTTOM for the
    // panel of the bottom area, empty when it is in none.
    QString Active() {
        for (const QQuickItem* item = Window()->activeFocusItem();
             item != nullptr; item = item->parentItem()) {
            if (item->objectName() == "panelSlot") {
                return item->property("instanceId").toString();
            }
            if (item->objectName() == "bottomPanelArea") {
                return BOTTOM;
            }
        }
        return {};
    }

    void Boot(Layout layout, const QStringList& instances,
              const QStringList& notShown = {}) {
        FailOnWarnings();
        LayoutWindow::Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(std::move(layout));
        for (const QString& instance : instances) {
            QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(instance) != nullptr,
                                     TIMEOUT_MS);
        }
        // The slots of the first layout are deleted a turn later.
        QTRY_COMPARE_WITH_TIMEOUT(
            SlotCount(), static_cast<int>(instances.size()), TIMEOUT_MS);
        // A key before the panels are laid out finds no panel to go to.
        for (const QString& instance : instances) {
            if (notShown.contains(instance)) {
                continue;
            }
            const QQuickItem* slot = SlotByInstance(instance);
            QTRY_VERIFY_WITH_TIMEOUT(
                slot->isVisible() && slot->width() > 0 && slot->height() > 0,
                TIMEOUT_MS);
        }
    }

    void Focus(const QString& instance) {
        QQuickItem* slot = SlotByInstance(instance);
        QVERIFY(slot != nullptr);
        slot->forceActiveFocus();
        QTRY_COMPARE_WITH_TIMEOUT(Active(), instance, TIMEOUT_MS);
    }

    // A key of the focus by direction, and the panel that has the keyboard
    // after it.
    void Go(Qt::Key key, const QString& to) {
        Press(key, FOCUS_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(Active(), to, TIMEOUT_MS);
    }

    void Next(const QString& to) {
        Press(NEXT_KEY, STEP_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(Active(), to, TIMEOUT_MS);
    }

    void Previous(const QString& to) {
        Press(PREVIOUS_KEY, STEP_MODIFIERS);
        QTRY_COMPARE_WITH_TIMEOUT(Active(), to, TIMEOUT_MS);
    }

    // The root of the panel the bottom area shows, null while it shows none.
    QQuickItem* BottomPanel() {
        return Root()
            ->property("bottomPanelCurrent")
            .toMap()
            .value("item")
            .value<QQuickItem*>();
    }

    // The keyboard is in the tree of the log panel itself, not only in its
    // area.
    bool InBottomPanel() {
        const QQuickItem* panel = BottomPanel();
        for (const QQuickItem* item = Window()->activeFocusItem();
             panel != nullptr && item != nullptr; item = item->parentItem()) {
            if (item == panel) {
                return true;
            }
        }
        return false;
    }

    // How many items of that name are visible: the rings.
    int Shown(const char* name) {
        int count = 0;
        for (const QQuickItem* item : Root()->findChildren<QQuickItem*>(name)) {
            count += item->isVisible() ? 1 : 0;
        }
        return count;
    }

    // The bottom area with the real log panel, as the window opens it.
    void OpenBottomArea() {
        Panels_ = std::make_unique<BottomPanels>(
            *Root(), *Loader_, *Singleton_->bottomPanel(), *Api_);
        Singleton_->bottomPanel()->open(LOG_PANEL);
        QQuickItem* area = Root()->findChild<QQuickItem*>("bottomPanelArea");
        QTRY_VERIFY2_WITH_TIMEOUT(area != nullptr && area->isVisible(),
                                  "the area is open", TIMEOUT_MS);
        QTRY_VERIFY2_WITH_TIMEOUT(BottomPanel() != nullptr,
                                  "the log panel is made", TIMEOUT_MS);
        // The area is laid out under the layout.
        QTRY_VERIFY_WITH_TIMEOUT(
            BottomPanel()->height() > 0 && BottomPanel()->width() > 0,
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
        // The controller before the loader and the engine, as main() has it.
        Panels_.reset();
        Teardown();
        Config_.reset();
        Socket_.reset();
        Home_.reset();
    }

    // The keys are entries of the table of roostd, the commands have handlers
    // in the window.
    void TheCommandsAreInTheWindowAndTheKeysInTheTable() {
        FailOnWarnings();
        LayoutWindow::Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        struct Entry {
            const char* Command;
            const char* Mac;
            const char* Linux;
        };
        const Entry entries[] = {
            {"layout.focusLeft", "Cmd+Alt+Left", "Ctrl+Shift+Left"},
            {"layout.focusRight", "Cmd+Alt+Right", "Ctrl+Shift+Right"},
            {"layout.focusUp", "Cmd+Alt+Up", "Ctrl+Shift+Up"},
            {"layout.focusDown", "Cmd+Alt+Down", "Ctrl+Shift+Down"},
            {"layout.focusNext", "Cmd+]", "Ctrl+Shift+]"},
            {"layout.focusPrevious", "Cmd+[", "Ctrl+Shift+["},
        };
        QTRY_VERIFY_WITH_TIMEOUT(Api_->Keymap().IsLoaded(), TIMEOUT_MS);
        for (const Entry& entry : entries) {
            QVERIFY2(Api_->Commands().HasLocal(entry.Command), entry.Command);
            const auto chord = ParseKeyChord(
                HostPlatform() == EPlatform::Mac ? entry.Mac : entry.Linux,
                HostPlatform());
            QVERIFY2(chord.has_value(), entry.Command);
            const api::KeyBinding* binding =
                Api_->Keymap().Find(MatchForm(*chord), {});
            QVERIFY2(binding != nullptr, entry.Command);
            QCOMPARE(binding->Command, QString(entry.Command));
        }
    }

    // A step to the panel on the side and back again; the edge of the window
    // is a stop, and the key after it that does move the keyboard shows that
    // the key before it did not.
    void ByDirectionTheKeyboardGoesToThePanelOnThatSide() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("top-left");
        Go(Qt::Key_Right, "top-right");
        Go(Qt::Key_Left, "top-left");
        Go(Qt::Key_Down, "bottom");
        Go(Qt::Key_Left, "list");
        // The edge of the window: nothing moves.
        Go(Qt::Key_Left, "list");
        Go(Qt::Key_Up, "list");
        Go(Qt::Key_Down, "list");
        // The barrier: the key that does move, and where it lands says that
        // the keys before it did nothing.
        Go(Qt::Key_Right, "bottom");
        Go(Qt::Key_Down, "bottom");
        Go(Qt::Key_Right, "bottom");
        Go(Qt::Key_Up, "top-left");
    }

    // Of the panels that touch the edge, the one that had the keyboard last
    // takes it: down from either terminal is "bottom", and up from "bottom"
    // is the one it came from.
    void OfSeveralPanelsTheOneThatHadTheKeyboardLastTakesIt() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("top-right");
        Go(Qt::Key_Down, "bottom");
        Go(Qt::Key_Up, "top-right");
        Go(Qt::Key_Left, "top-left");
        Go(Qt::Key_Down, "bottom");
        Go(Qt::Key_Up, "top-left");
        // The list touches "top-left" and "bottom": the step back from the
        // list is the one it came from.
        Go(Qt::Key_Left, "list");
        Go(Qt::Key_Right, "top-left");
        Go(Qt::Key_Down, "bottom");
        Go(Qt::Key_Left, "list");
        Go(Qt::Key_Right, "bottom");
    }

    // Panels of different heights: the step back is not the panel with the
    // nearest corner but the one that had the keyboard.
    void WithPanelsOfDifferentHeightsTheStepBackReturns() {
        Boot(ListShortAndTall(), {"list", "short", "tall"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("tall");
        Go(Qt::Key_Left, "list");
        Go(Qt::Key_Right, "tall");
        Go(Qt::Key_Up, "short");
        Go(Qt::Key_Left, "list");
        Go(Qt::Key_Right, "short");
        Go(Qt::Key_Down, "tall");
    }

    // A tab that is not shown is not a panel to go to.
    void ATabThatIsNotShownIsSkipped() {
        Boot(ListAndStack(), {"list", "shown", "hidden"}, {"hidden"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("list");
        Go(Qt::Key_Right, "shown");
        Go(Qt::Key_Left, "list");
        Next("shown");
        Next("list");
        Previous("shown");
        Previous("list");
    }

    // Round the panels in reading order, and back; the last is followed by
    // the first.
    void NextAndPreviousGoRoundTheVisiblePanels() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("list");
        Next("top-left");
        Next("top-right");
        Next("bottom");
        Next("list");
        Previous("bottom");
        Previous("top-right");
        Previous("top-left");
        Previous("list");
    }

    // The panel of the bottom area is one of the panels while it is open: it
    // is below the layout, it takes the keyboard and gives it back, and it is
    // the last in the round. It is the real log panel: the keyboard is in
    // its tree.
    void ThePanelOfTheBottomAreaTakesPartWhileItIsOpen() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("bottom");
        // No bottom area: down is the edge of the window.
        Go(Qt::Key_Down, "bottom");
        OpenBottomArea();
        if (QTest::currentTestFailed()) {
            return;
        }
        Go(Qt::Key_Down, BOTTOM);
        QVERIFY(InBottomPanel());
        Go(Qt::Key_Down, BOTTOM);
        Go(Qt::Key_Up, "bottom");
        Focus("list");
        Go(Qt::Key_Down, BOTTOM);
        // The list and "bottom" both touch the area: the one that had the
        // keyboard last, which is the list, is the way up.
        Go(Qt::Key_Up, "list");
        Focus("top-right");
        Next("bottom");
        Next(BOTTOM);
        Next("list");
        Previous(BOTTOM);
        Previous("bottom");
    }

    // Only the panel that has the keyboard has the ring (#683): the log panel
    // of the bottom area shows the ring of the cards while the keyboard is in
    // it, and then no card does; back in the layout the ring is the card's.
    void TheLogPanelHasTheRingWhileItHasTheKeyboard() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomArea();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("list");
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 1, TIMEOUT_MS);
        QCOMPARE(Shown("bottomPanelRing"), 0);
        Go(Qt::Key_Down, BOTTOM);
        QVERIFY(InBottomPanel());
        QTRY_COMPARE_WITH_TIMEOUT(Shown("bottomPanelRing"), 1, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 0, TIMEOUT_MS);
        Go(Qt::Key_Up, "list");
        QTRY_COMPARE_WITH_TIMEOUT(Shown("bottomPanelRing"), 0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Shown("panelCardRing"), 1, TIMEOUT_MS);
    }

    // The palette takes the keyboard from the log panel without moving it
    // into the layout: the ring stays on the bottom area, as a card keeps its
    // own, and no card shows one.
    void ThePaletteDoesNotMoveTheRingOfTheLogPanel() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenBottomArea();
        if (QTest::currentTestFailed()) {
            return;
        }
        Focus("list");
        Go(Qt::Key_Down, BOTTOM);
        QVERIFY(InBottomPanel());
        QTRY_COMPARE_WITH_TIMEOUT(Shown("bottomPanelRing"), 1, TIMEOUT_MS);
        QObject* palette = Root()->findChild<QObject*>("commandPalette");
        QVERIFY(palette != nullptr);
        QVERIFY(QMetaObject::invokeMethod(Root(), "openPalette"));
        QTRY_VERIFY_WITH_TIMEOUT(palette->property("visible").toBool(),
                                 TIMEOUT_MS);
        QQuickItem* field = palette->findChild<QQuickItem*>("paletteField");
        QVERIFY(field != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!InBottomPanel());
        QCOMPARE(Shown("panelCardRing"), 0);
        QCOMPARE(Shown("bottomPanelRing"), 1);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!palette->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(InBottomPanel(), TIMEOUT_MS);
        QCOMPARE(Shown("panelCardRing"), 0);
        QCOMPARE(Shown("bottomPanelRing"), 1);
    }

    // The window does not take Cmd+Left (Ctrl+Left) from a field of text: the
    // caret moves and the keyboard stays in the field.
    void TheKeysOfTheFieldStayTheFieldsInTheNewSessionForm() {
        Boot(ListTwoTerminalsAndOneBelow(),
             {"list", "top-left", "top-right", "bottom"});
        if (QTest::currentTestFailed()) {
            return;
        }
        // Neither "top-left" nor "bottom" has the keyboard last: the one the
        // key at the end goes to is "top-left".
        Focus("bottom");
        Focus("top-left");
        Focus("list");
        // A field of text of the list: the task of the new session (the list
        // has no search field).
#ifdef Q_OS_MACOS
        constexpr Qt::KeyboardModifiers newModifiers = Qt::ControlModifier;
#else
        constexpr Qt::KeyboardModifiers newModifiers =
            Qt::ControlModifier | Qt::ShiftModifier;
#endif
        QTest::keyClick(Window(), Qt::Key_N, newModifiers);
        QQuickItem* search =
            PanelByInstance("list")->findChild<QQuickItem*>("sessionsNewTask");
        QVERIFY(search != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(search->hasActiveFocus(), TIMEOUT_MS);
        for (const char letter : QByteArrayView("one two")) {
            QTest::keyClick(Window(), letter);
        }
        QTRY_COMPARE_WITH_TIMEOUT(search->property("text").toString(),
                                  QString("one two"), TIMEOUT_MS);
        QCOMPARE(search->property("cursorPosition").toInt(), 7);
        // The plain Command or Control key is not the window's: the caret
        // moves (the offscreen platform has Qt's generic bindings, where it is
        // a word back; on the Mac itself it is the start of the line).
        Press(Qt::Key_Left, Qt::ControlModifier);
        QTRY_COMPARE_WITH_TIMEOUT(search->property("cursorPosition").toInt(), 4,
                                  TIMEOUT_MS);
        // The barrier: the key of the focus runs after, and the field had it
        // until then.
        QVERIFY(search->hasActiveFocus());
        Go(Qt::Key_Right, "top-left");
    }

    // Linux presses Ctrl+Shift+] as the brace with Shift; the key of the
    // manifest matches it. Platform-independent: the table form of both.
    void TheBraceWithShiftIsTheKeyOfTheBracket() {
        const auto manifest = ParseKeyChord("Ctrl+Shift+]", EPlatform::Linux);
        QVERIFY(manifest.has_value());
        KeyChord pressed;
        pressed.Key = "}";
        pressed.Shift = true;
        pressed.Ctrl = true;
        QCOMPARE(WriteKeyChord(MatchForm(pressed)),
                 WriteKeyChord(MatchForm(*manifest)));
        const auto previous = ParseKeyChord("Ctrl+Shift+[", EPlatform::Linux);
        QVERIFY(previous.has_value());
        pressed.Key = "{";
        QCOMPARE(WriteKeyChord(MatchForm(pressed)),
                 WriteKeyChord(MatchForm(*previous)));
    }
};

QTEST_MAIN(LayoutFocusKeysTest)
#include "layout_focus_keys_test.moc"
