// The close button in the corner of a panel (design.md §6): it shows while the
// pointer is on the panel or the keyboard is in it, closes the panel as the
// item Close of the panel menu does, is off on the last panel, and takes no
// keyboard. In the real window against a real roostd.
//
// The button does not lie on a control of its panel (the right end of every
// head leaves it room: `Roost.theme.panelCloseReserve`), and a click in a
// control meant for the panel does not reach it. A close of a panel that does
// not hold the keyboard leaves the keyboard where it is.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, a step saves a picture of the
// window there, for a person to look at.

#include <QDebug>
#include <QDir>
#include <QFile>
#include <QQuickItem>
#include <QSet>
#include <QSignalSpy>
#include <QTest>
#include <QVariant>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

namespace {
// The dark theme for the pictures: the test theme lays these tokens over the
// default ones.
const QByteArray DARK_THEME = R"({
    "windowBackground": "#11161c", "windowText": "#e6edf3",
    "controlBackground": "#1b222a", "inputBackground": "#151b22",
    "panelBackground": "#1a2129", "overlayBackground": "#f21a2129",
    "text": "#e6edf3", "textStrong": "#e6edf3",
    "textSecondary": "#a9b6c3", "textMuted": "#93a1b0",
    "accent": "#7fb0ff", "accentTint": "#1c2f4d",
    "selection": "#2a4a7a", "cursorFocused": "#1e2a3a",
    "cursorUnfocused": "#1a222b", "warning": "#e0b36a",
    "error": "#ff7b80", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

// The key of terminal.toggleShell: Cmd+T on macOS (Qt's Control), Ctrl+Shift+T
// elsewhere.
#ifdef Q_OS_MACOS
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS = Qt::ControlModifier;
#else
constexpr Qt::KeyboardModifiers TOGGLE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;
#endif
}  // namespace

class LayoutCloseButtonTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> ZshDirectory_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

    static int Writes(const QSignalSpy& spy) {
        int count = 0;
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout")) {
                ++count;
            }
        }
        return count;
    }

    // The write of this layout has come: the writes before it are all in.
    static bool Wrote(const QSignalSpy& spy, const QJsonObject& layout) {
        for (const auto& call : spy) {
            if (call.at(0).toString() == QLatin1String("layout") &&
                call.at(1).toJsonObject() == layout) {
                return true;
            }
        }
        return false;
    }

    static QPoint Center(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    // The close button of the panel: in the header of the slot when the panel
    // has one (the terminal), else a sibling of the slot in the card.
    QQuickItem* ButtonOf(const QString& instance) {
        QQuickItem* slot = SlotByInstance(instance);
        if (slot == nullptr) {
            return nullptr;
        }
        if (slot->property("headerShown").toBool()) {
            return slot->findChild<QQuickItem*>("panelClose");
        }
        for (QQuickItem* item : slot->parentItem()->childItems()) {
            if (item->objectName() == QLatin1String("panelClose")) {
                return item;
            }
        }
        return nullptr;
    }

    // The pointer on the panel, and the button shown; false on a timeout.
    bool HoverOn(const QString& instance) {
        const auto ready = [&] {
            QQuickItem* slot = SlotByInstance(instance);
            return slot != nullptr && slot->isVisible() && slot->width() > 0 &&
                   slot->height() > 0;
        };
        if (!QTest::qWaitFor(ready, TIMEOUT_MS)) {
            return false;
        }
        // A move to where the pointer already is (the last case left it) is no
        // move: come from the corner of the slot. A move that came before the
        // window took hover events is lost, so the pair is sent again until
        // the button is shown.
        return QTest::qWaitFor(
            [&] {
                QQuickItem* const slot = SlotByInstance(instance);
                if (slot == nullptr) {
                    return false;
                }
                QTest::mouseMove(Window(),
                                 slot->mapToScene(QPointF(2, 2)).toPoint());
                QTest::mouseMove(Window(), Center(slot));
                return ButtonOf(instance) != nullptr &&
                       ButtonOf(instance)->isVisible();
            },
            TIMEOUT_MS);
    }

    static QRectF SceneRect(QQuickItem* item) {
        return item->mapRectToScene(
            QRectF(0, 0, item->width(), item->height()));
    }

    // The buttons of the panel that are shown and on (the `+` of the list, the
    // pull requests, Show in folder, the shell's Hide and Kill).
    static void Controls(QQuickItem* item, QList<QQuickItem*>& found) {
        for (QQuickItem* child : item->childItems()) {
            if (child->isVisible() && child->isEnabled() &&
                child->inherits("QQuickAbstractButton")) {
                found.append(child);
            }
            Controls(child, found);
        }
    }

    // The pair and, under it, a shell, a chat and the artifacts: every type of
    // panel the window ships, in one layout.
    static Layout EveryPanel() {
        const auto leaf = [](const QString& instance, const QString& panel) {
            LayoutNode node;
            node.Instance = instance;
            node.Panel = panel;
            return node;
        };
        LayoutNode row;
        row.Kind = ELayoutNodeKind::Split;
        row.Horizontal = true;
        row.Children = {leaf("shell", "terminal.shell"),
                        leaf("chat", "chat.view"),
                        leaf("artifacts", "artifacts.view")};
        row.Sizes = {LayoutSize::Rest(), LayoutSize::Rest(),
                     LayoutSize::Rest()};
        Layout layout = Stacked({Pair("list", "terminal"), std::move(row)});
        return layout;
    }

    // The window on `layout`, the pair of "list" and "terminal" up.
    void BootLayout(const Layout& layout) {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(layout);
    }

    void BootPair() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        // The login shell of a test reads these and nothing else: a prompt
        // without the host and the user name (the pictures show it), and no
        // wizard of a new zsh user.
        for (const char* rc : {".zshrc", ".bash_profile", ".profile"}) {
            QFile file(Dir_->filePath("home/") + rc);
            QVERIFY(file.open(QIODevice::WriteOnly));
            file.write("PS1='$ '\n");
        }
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        ZshDirectory_.emplace("ZDOTDIR", Dir_->filePath("home").toUtf8());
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

    void TheButtonIsShownOnlyWhereThePointerOrTheKeyboardIs() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const terminal = SlotByInstance("terminal");
        QVERIFY(list != nullptr && terminal != nullptr);
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        // The keyboard in the list shows its button, not the other one.
        QTRY_VERIFY_WITH_TIMEOUT(
            ButtonOf("list") != nullptr && ButtonOf("list")->isVisible(),
            TIMEOUT_MS);
        QVERIFY(ButtonOf("terminal") != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!ButtonOf("terminal")->isVisible(),
                                 TIMEOUT_MS);
        // The pointer on the terminal shows its button too.
        QVERIFY(HoverOn("terminal"));
        QVERIFY(SaveSnapshot(Window(), "hover"));
    }

    void AClickClosesThePanelWithOneWrite() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const button = ButtonOf("terminal");
        QVERIFY(button->isEnabled());
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);
        QVERIFY(SlotByInstance("list") != nullptr);
        QCOMPARE(Shell_->CurrentLayout().Root.Kind, ELayoutNodeKind::Leaf);
        QCOMPARE(Shell_->CurrentLayout().Root.Instance, QString("list"));
        // The barrier: the next edit of the same queue is written once the
        // click, had it written twice, would have been; it is the second write
        // and the last.
        const QVariantMap args{{"panel", LIST}};
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, QStringLiteral("splitRight")),
            Q_ARG(QVariant, args), Q_ARG(QVariant, QStringLiteral("list"))));
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 2, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Wrote(spy, LayoutToJson(Shell_->CurrentLayout())), TIMEOUT_MS);
        QCOMPARE(Writes(spy), 2);
    }

    void NoControlOfAPanelIsUnderTheButton_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void NoControlOfAPanelIsUnderTheButton() {
        QFETCH(bool, dark);
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            themeFile.emplace("ROOST_TEST_THEME_FILE",
                              Dir_->filePath("dark-theme.json").toUtf8());
        }
        BootLayout(EveryPanel());
        if (QTest::currentTestFailed()) {
            return;
        }
        const QFuture<rpc::Result> set = Api_->Store().Set(
            QStringLiteral("settings"),
            QJsonObject{{"theme", dark ? "test" : "default"}});
        QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        QSet<QString> shown;
        for (const QString& instance :
             {"list", "terminal", "shell", "chat", "artifacts"}) {
            QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(instance) != nullptr &&
                                         SlotByInstance(instance)->width() > 0,
                                     TIMEOUT_MS);
        }
        // The controls that are laid out by now: the head of the list and of
        // the shell.
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("list")->findChild<QQuickItem*>(
                "sessionsNewButton") != nullptr &&
                PanelByInstance("shell")->findChild<QQuickItem*>("shellKill") !=
                    nullptr &&
                PanelByInstance("shell")
                    ->findChild<QQuickItem*>("shellKill")
                    ->isVisible(),
            TIMEOUT_MS);
        // Not the artifacts panel, the terminal, the chat and the list: their
        // close is in the header, over the body of the panel, which starts
        // under it (panel_header_test).
        for (const QString& instance : {"shell"}) {
            QQuickItem* const button = ButtonOf(instance);
            QVERIFY2(button != nullptr, qPrintable(instance));
            const QRectF close = SceneRect(button);
            QList<QQuickItem*> controls;
            Controls(PanelByInstance(instance), controls);
            for (QQuickItem* control : controls) {
                QVERIFY2(
                    !close.intersects(SceneRect(control)),
                    qPrintable(QStringLiteral("%1: %2 %3 under the close "
                                              "button %4")
                                   .arg(instance, control->objectName())
                                   .arg(QDebug::toString(SceneRect(control)))
                                   .arg(QDebug::toString(close))));
            }
            // Kill of the shell is in the header, beside the close button.
            QQuickItem* const kill =
                PanelByInstance(instance)->findChild<QQuickItem*>("shellKill");
            QVERIFY2(kill != nullptr && kill->isVisible(),
                     qPrintable(instance));
            QVERIFY2(!close.intersects(SceneRect(kill)), qPrintable(instance));
            shown.insert(instance);
            // The pull requests button is not there without a pull request:
            // its place is the same, and is tested all the same.
            const auto pulls =
                PanelByInstance(instance)->property("pullsButton");
            if (pulls.value<QQuickItem*>() != nullptr) {
                QVERIFY2(
                    !close.intersects(SceneRect(pulls.value<QQuickItem*>())),
                    qPrintable(instance));
            }
        }
        // The test looked at something: the shell has buttons.
        QVERIFY(shown.contains("shell"));
        // For a person: the button beside `+` of the list.
        QVERIFY(HoverOn("list"));
        QVERIFY(SaveSnapshot(Window(), dark ? "list-dark" : "list-light"));
    }

    void AClickInNewOfTheListDoesNotCloseTheList() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("list"));
        QQuickItem* const create =
            PanelByInstance("list")->findChild<QQuickItem*>(
                "sessionsNewButton");
        QVERIFY(create != nullptr);
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        // The point of `+` (New session) nearest the centre of the close
        // button: where a button laid over the head would take the click.
        QQuickItem* const close = ButtonOf("list");
        QVERIFY(close != nullptr);
        const QRectF head = SceneRect(create);
        const QPointF toward = SceneRect(close).center();
        const QPoint at(static_cast<int>(qBound(head.left() + 1, toward.x(),
                                                head.right() - 1)),
                        static_cast<int>(qBound(head.top() + 1, toward.y(),
                                                head.bottom() - 1)));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier, at);
        // The click reached `+`: the form of a new session is open.
        QTRY_VERIFY_WITH_TIMEOUT(
            PanelByInstance("list") != nullptr &&
                PanelByInstance("list")->property("newOpen").toBool(),
            TIMEOUT_MS);
        // The barrier: a later edit is the first write, so the click wrote
        // nothing.
        const QVariantMap args{{"panel", TERMINAL}};
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, QStringLiteral("splitDown")),
            Q_ARG(QVariant, args),
            Q_ARG(QVariant, QStringLiteral("terminal"))));
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Wrote(spy, LayoutToJson(Shell_->CurrentLayout())), TIMEOUT_MS);
        QCOMPARE(Writes(spy), 1);
        QVERIFY(SlotByInstance("list") != nullptr);
    }

    // The list, a second list and a terminal that the first list feeds.
    static Layout ListsAndTerminal() {
        Layout layout;
        layout.Root = Pair("list", "terminal", 240);
        LayoutNode second;
        second.Instance = "list-2";
        second.Panel = LIST;
        layout.Root.Children.insert(layout.Root.Children.begin() + 1,
                                    std::move(second));
        layout.Root.Sizes = {LayoutSize::Px(240), LayoutSize::Px(240),
                             LayoutSize::Rest()};
        return layout;
    }

    void ACloseOfAPanelWithoutTheKeyboardLeavesTheKeyboardWhereItIs() {
        BootLayout(ListsAndTerminal());
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list-2") != nullptr,
                                 TIMEOUT_MS);
        OpenIn("list", "terminal", 0);
        TerminalItem* const terminal = TerminalOf("terminal");
        QVERIFY(terminal != nullptr);
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("list-2"));
        QQuickItem* const button = ButtonOf("list-2");
        QVERIFY(button->isEnabled());
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        // The keyboard would be named by the edit in the same turn; once the
        // view has nothing pending, it has gone where it is going.
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("pendingFocus").toString().isEmpty(), TIMEOUT_MS);
        // The layout is rebuilt, and the view returns the keyboard to the panel
        // that had it.
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("list")->hasActiveFocus());
        // A key goes to the terminal, as it did before the click.
        QTest::keyClick(Window(), 'w');
        QTRY_VERIFY_WITH_TIMEOUT(
            ScreenOf("terminal").contains(QStringLiteral("total=1")),
            TIMEOUT_MS);
    }

    // The shell area open with a prompt on screen and the keyboard in it.
    QQuickItem* OpenShellArea() {
        QTest::keyClick(Window(), Qt::Key_T, TOGGLE_MODIFIERS);
        QQuickItem* const area = Root()->findChild<QQuickItem*>("shellArea");
        if (area == nullptr) {
            return nullptr;
        }
        const auto terminal = [&] {
            return area->findChild<TerminalItem*>("shellTerminal");
        };
        const bool up = QTest::qWaitFor(
            [&] {
                TerminalItem* const item = terminal();
                const auto* pane =
                    item == nullptr ? nullptr : item->findChild<SessionPane*>();
                return area->property("open").toBool() &&
                       area->property("running").toBool() && item != nullptr &&
                       item->hasActiveFocus() && pane != nullptr &&
                       Screen(pane->Session()).contains("$");
            },
            TIMEOUT_MS);
        return up ? area : nullptr;
    }

    void ACloseWithTheKeyboardInTheShellAreaLeavesItThere() {
        BootLayout(ListsAndTerminal());
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list-2") != nullptr,
                                 TIMEOUT_MS);
        OpenIn("list", "terminal", 0);
        QQuickItem* const area = OpenShellArea();
        QVERIFY(area != nullptr);
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        const auto inBottom = [view] {
            return view->property("bottomFocused").toBool();
        };
        QVERIFY(inBottom());
        const QString last = view->property("lastFocused").toString();
        QVERIFY(HoverOn("list-2"));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(ButtonOf("list-2")));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        // The barrier: the panels of the new layout have their slots, the
        // view has nothing pending and has no ring on the shell's neighbour.
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("pendingFocus").toString().isEmpty(), TIMEOUT_MS);
        TerminalItem* const shell =
            area->findChild<TerminalItem*>("shellTerminal");
        QVERIFY(shell != nullptr);
        const bool shellHasKeyboard = shell->hasActiveFocus();
        QVERIFY(shellHasKeyboard);
        QVERIFY(inBottom());
        QCOMPARE(view->property("lastFocused").toString(), last);
        // A key goes to the shell.
        QTest::keyClick(Window(), 'z');
        QTest::keyClick(Window(), 'q');
        const auto* pane = shell->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Screen(pane->Session()).contains("$ zq"),
                                 TIMEOUT_MS);
        QVERIFY(shell->hasActiveFocus());
    }

    void ACloseWithTheKeyboardOnTheTopBarLeavesItThere() {
        BootLayout(ListsAndTerminal());
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list-2") != nullptr,
                                 TIMEOUT_MS);
        // The panel that is closed had the keyboard last, then it went to the
        // button of the top bar.
        SlotByInstance("list-2")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QQuickItem* const center =
            Root()->findChild<QQuickItem*>("commandCenter");
        QVERIFY(center != nullptr);
        center->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(center->hasActiveFocus(), TIMEOUT_MS);
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QCOMPARE(view->property("lastFocused").toString(), QString("list-2"));
        QVERIFY(HoverOn("list-2"));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(ButtonOf("list-2")));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        // Nothing waits for a panel that is gone, the keyboard is on the
        // button, and the ring is on a panel that is there (one ring).
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("pendingFocus").toString().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            SlotByInstance(view->property("lastFocused").toString()) != nullptr,
            TIMEOUT_MS);
        QVERIFY(center->hasActiveFocus());
        int rings = 0;
        for (const QQuickItem* ring :
             Root()->findChildren<QQuickItem*>("panelCardRing")) {
            rings += ring->isVisible() ? 1 : 0;
        }
        QCOMPARE(rings, 1);
    }

    void ACloseOfThePanelWithTheKeyboardMovesItToTheNeighbour() {
        BootLayout(ListsAndTerminal());
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list-2") != nullptr,
                                 TIMEOUT_MS);
        SlotByInstance("list-2")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("list-2"));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(ButtonOf("list-2")));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        // The neighbour before it takes the keyboard.
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    void OnTheLastPanelTheButtonIsOffAndAClickChangesNothing() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const first = ButtonOf("terminal");
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(first));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);

        QVERIFY(HoverOn("list"));
        QQuickItem* const button = ButtonOf("list");
        QTRY_VERIFY_WITH_TIMEOUT(!button->isEnabled(), TIMEOUT_MS);
        // The header's RowLayout polishes a frame after the slot widens.
        QTRY_VERIFY_WITH_TIMEOUT(Center(button).x() < Window()->width(),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), "last"));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        // The barrier: a later edit of the same queue is written once the
        // click, had it made an edit, would have been.
        const QVariantMap args{{"panel", LIST}};
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, QStringLiteral("splitRight")),
            Q_ARG(QVariant, args), Q_ARG(QVariant, QStringLiteral("list"))));
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 2, TIMEOUT_MS);
        QVERIFY(SlotByInstance("list") != nullptr);
    }

    void TheButtonTakesNoKeyboard() {
        BootPair();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        QVERIFY(list != nullptr);
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("terminal"));
        QQuickItem* const button = ButtonOf("terminal");
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(button->property("down").toBool(), TIMEOUT_MS);
        QVERIFY(list->hasActiveFocus());
        QVERIFY(!button->hasActiveFocus());
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal") == nullptr,
                                 TIMEOUT_MS);
    }
};

QTEST_MAIN(LayoutCloseButtonTest)
#include "layout_close_button_test.moc"
