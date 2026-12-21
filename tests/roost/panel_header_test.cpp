// The header of a panel (design.md §6, PanelHeader.qml): every panel has one,
// with the panel's title (the instance id when it has none, the placeholder
// of a panel that is not there too), the panel body under it, the menu and
// the close buttons that show on the pointer, the keyboard or the open menu,
// close the panel without taking the keyboard (the last panel's close is off)
// and open the same menu as a right click. In the real window against a real
// roostd.
//
// With ROOST_TEST_SNAPSHOTS set to a directory, a step saves a picture of the
// window there, for a person to look at.

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQuickItem>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/theme.hpp"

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

class PanelHeaderTest : public LayoutWindow {
    Q_OBJECT

private:
    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> ZshDirectory_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;
    std::optional<ScopedEnv> Theme_;

    static QPoint Center(QQuickItem* item) {
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    static QRectF SceneRect(QQuickItem* item) {
        return item->mapRectToScene(
            QRectF(0, 0, item->width(), item->height()));
    }

    // The writes of the layout to the store.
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

    static LayoutNode Leaf(const QString& instance, const QString& panel) {
        LayoutNode leaf;
        leaf.Instance = instance;
        leaf.Panel = panel;
        return leaf;
    }

    // The list on the left and the artifacts panel on the right; with `linked`
    // the panel shows the session that the list selects.
    static Layout ListAndArtifacts(bool linked = false) {
        LayoutNode artifacts = Leaf("artifacts", "artifacts.view");
        if (linked) {
            artifacts.Links.insert(
                "session",
                {.From = "list", .Output = "selected", .Problem = {}});
        }
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), std::move(artifacts)};
        split.Sizes = {LayoutSize::Px(320), LayoutSize::Rest()};
        Layout layout;
        layout.Root = std::move(split);
        return layout;
    }

    // The list, a terminal and the artifacts panel: the neighbour of the
    // panel that is closed is not where the keyboard is.
    static Layout ListShellArtifacts(bool linked = false) {
        LayoutNode artifacts = Leaf("artifacts", "artifacts.view");
        if (linked) {
            artifacts.Links.insert(
                "session",
                {.From = "list", .Output = "selected", .Problem = {}});
        }
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), Leaf("shell", TERMINAL),
                          std::move(artifacts)};
        split.Sizes = {LayoutSize::Px(320), LayoutSize::Px(320),
                       LayoutSize::Rest()};
        Layout layout;
        layout.Root = std::move(split);
        return layout;
    }

    // The list on the left, and on the right a stack of the terminal (shown)
    // and the artifacts panel (the other page).
    static Layout ListAndTabs() {
        LayoutNode tabs;
        tabs.Kind = ELayoutNodeKind::Tabs;
        tabs.Active = 0;
        tabs.Children = {Leaf("shell", TERMINAL),
                         Leaf("artifacts", "artifacts.view")};
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), std::move(tabs)};
        split.Sizes = {LayoutSize::Px(320), LayoutSize::Rest()};
        Layout layout;
        layout.Root = std::move(split);
        return layout;
    }

    // The list, a terminal, and a stack of two pages on the right: the terminal
    // and the artifacts panel, which is shown.
    static Layout ListShellAndTabs() {
        LayoutNode tabs;
        tabs.Kind = ELayoutNodeKind::Tabs;
        tabs.Active = 1;
        tabs.Children = {Leaf("page", TERMINAL),
                         Leaf("artifacts", "artifacts.view")};
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), Leaf("shell", TERMINAL),
                          std::move(tabs)};
        split.Sizes = {LayoutSize::Px(320), LayoutSize::Px(320),
                       LayoutSize::Rest()};
        Layout layout;
        layout.Root = std::move(split);
        return layout;
    }

    // Every session of the fake claude has `title`.
    bool TitleAllSessions(const QString& title) {
        QJsonArray list =
            QJsonDocument::fromJson(
                ReadFile(QStringLiteral(FIXTURES_DIR "/claude_agents.json")))
                .array();
        for (qsizetype at = 0; at < list.size(); ++at) {
            QJsonObject entry = list.at(at).toObject();
            entry.insert("name", title);
            list.replace(at, entry);
        }
        QSaveFile agents(AgentsPath());
        return agents.open(QIODevice::WriteOnly) &&
               agents.write(
                   QJsonDocument(list).toJson(QJsonDocument::Compact)) >= 0 &&
               agents.commit();
    }

    void BootArtifacts(bool dark = false,
                       const Layout& layout = ListAndArtifacts(),
                       const QString& title = {},
                       const QString& shownInstance = "artifacts") {
        if (dark) {
            QFile theme(Dir_->filePath("dark-theme.json"));
            QVERIFY(theme.open(QIODevice::WriteOnly));
            theme.write(DARK_THEME);
            theme.close();
            Theme_.emplace("ROOST_TEST_THEME_FILE",
                           Dir_->filePath("dark-theme.json").toUtf8());
        }
        FailOnWarnings();
        Boot(4, FAKE_CLAUDE, false,
             [&] { return title.isEmpty() || TitleAllSessions(title); });
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForLayout({{"list", "terminal"}});
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        Shell_->SetLayout(layout);
        // The panel is up, or the slot says why it is not (a placeholder).
        const auto shown = [&] {
            QQuickItem* const slot = SlotByInstance(shownInstance);
            return slot != nullptr && slot->width() > 0 &&
                   (PanelByInstance(shownInstance) != nullptr ||
                    !slot->property("error").toString().isEmpty());
        };
        QTRY_VERIFY_WITH_TIMEOUT(shown(), TIMEOUT_MS);
    }

    // `name` among the children of the header of the panel; null if none.
    QQuickItem* InHeader(const QString& instance, const char* name) {
        QQuickItem* const slot = SlotByInstance(instance);
        QQuickItem* const header =
            slot == nullptr ? nullptr
                            : slot->findChild<QQuickItem*>("panelHeader");
        return header == nullptr ? nullptr
                                 : header->findChild<QQuickItem*>(name);
    }

    bool InHeaderShown(const QString& instance, const char* name) {
        QQuickItem* const item = InHeader(instance, name);
        return item != nullptr && item->isVisible();
    }

    // The pointer on the panel, and the buttons shown; false on a timeout.
    bool HoverOn(const QString& instance) {
        return QTest::qWaitFor(
            [&] {
                QQuickItem* const slot = SlotByInstance(instance);
                if (slot == nullptr || !slot->isVisible() ||
                    slot->width() <= 0) {
                    return false;
                }
                // A move to where the pointer already is is no move.
                QTest::mouseMove(Window(),
                                 slot->mapToScene(QPointF(2, 2)).toPoint());
                QTest::mouseMove(Window(), Center(slot));
                return InHeaderShown(instance, "panelClose");
            },
            TIMEOUT_MS);
    }

    // Chooses the row of a menu with `click()` of the item, not a real press:
    // the submenu widens after it is reported settled and shifts left, so a
    // press at the point where the row was misses it (the right-click menu does
    // the same, before this header).
    static bool ChooseRow(QQuickItem* row) {
        return QMetaObject::invokeMethod(row, "click");
    }

    // A left click on `button`, the pointer coming to it first as a person's
    // does.
    static void Click(QQuickItem* button, QQuickWindow* window) {
        QTest::mouseMove(window, Center(button));
        QTest::mouseClick(window, Qt::LeftButton, Qt::NoModifier,
                          Center(button));
    }

    // The pointer on the list, away from the artifacts panel.
    bool HoverAway() {
        QQuickItem* const list = SlotByInstance("list");
        QTest::mouseMove(Window(), list->mapToScene(QPointF(2, 2)).toPoint());
        QTest::mouseMove(Window(), Center(list));
        return QTest::qWaitFor(
            [&] {
                return list->property("hovered").toBool() &&
                       !SlotByInstance("artifacts")
                            ->property("hovered")
                            .toBool();
            },
            TIMEOUT_MS);
    }

    // The keyboard is in `instance` and nowhere else, and the layout view has
    // no keyboard hand-over to make: it is not on its way somewhere.
    bool KeyboardSettledIn(const QString& instance) {
        QQuickItem* const slot = SlotByInstance(instance);
        return slot != nullptr && slot->hasActiveFocus() &&
               Root()
                   ->findChild<QObject*>("layoutView")
                   ->property("pendingFocus")
                   .toString()
                   .isEmpty();
    }

    // Opens the panel menu from the header of `artifacts` and chooses the item
    // at the end of `path` (the submenus before it are opened first).
    void ChooseFromHeaderMenu(const QStringList& path) {
        QVERIFY(HoverOn("artifacts"));
        Click(InHeader("artifacts", "panelMenuButton"), Window());
        QObject* const menu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QObject* holder = menu;
        for (qsizetype at = 0; at < path.size(); ++at) {
            const QByteArray name = path.at(at).toUtf8();
            if (at + 1 < path.size()) {
                QObject* const submenu =
                    Root()->findChild<QObject*>(name.constData());
                QVERIFY2(submenu != nullptr, name.constData());
                // The row of the submenu in the panel menu, as a person
                // opens it.
                QQuickItem* row = nullptr;
                for (int i = 0; i < 64 && row == nullptr; ++i) {
                    QQuickItem* candidate = nullptr;
                    if (!QMetaObject::invokeMethod(
                            menu, "itemAt",
                            Q_RETURN_ARG(QQuickItem*, candidate),
                            Q_ARG(int, i)) ||
                        candidate == nullptr) {
                        break;
                    }
                    if (candidate->property("subMenu").value<QObject*>() ==
                        submenu) {
                        row = candidate;
                    }
                }
                QVERIFY2(row != nullptr, name.constData());
                Click(row, Window());
                QTRY_VERIFY_WITH_TIMEOUT(submenu->property("visible").toBool(),
                                         TIMEOUT_MS);
                holder = submenu;
                continue;
            }
            QQuickItem* const entry =
                Root()->findChild<QQuickItem*>(name.constData());
            QVERIFY2(entry != nullptr && entry->isEnabled(), name.constData());
            QTRY_VERIFY_WITH_TIMEOUT(RowSettled(entry, holder), TIMEOUT_MS);
            QVERIFY(ChooseRow(entry));
        }
    }

    // The row is laid out in `menu` (the rows of a menu are given their width
    // after they are made, the menu is as wide as its widest row), and is in
    // the window: a click on it hits it.
    bool RowSettled(QQuickItem* row, QObject* menu) {
        const qreal inner = menu->property("width").toReal() -
                            menu->property("leftPadding").toReal() -
                            menu->property("rightPadding").toReal();
        return menu->property("opened").toBool() && row->isVisible() &&
               row->width() > 0 && qFuzzyCompare(row->width(), inner) &&
               QRectF(QPointF(0, 0), QSizeF(Window()->size()))
                   .contains(SceneRect(row));
    }

    // The box of the input `session` in the link editor: a dialog hangs on the
    // overlay of the window, not on the item tree of the root.
    QQuickItem* LinkBox() {
        const auto walk = [](auto&& self, QQuickItem* item) -> QQuickItem* {
            if (item->objectName() == QLatin1String("linkInput_session")) {
                return item;
            }
            for (QQuickItem* child : item->childItems()) {
                if (QQuickItem* found = self(self, child)) {
                    return found;
                }
            }
            return nullptr;
        };
        return walk(walk, Window()->contentItem());
    }

    bool LinkShown(bool linked) {
        QQuickItem* const icon = InHeader("artifacts", "panelLinksIcon");
        return icon != nullptr && icon->property("paths").toString().contains(
                                      "M3 3l18 18") == !linked;
    }

    // The header of the list and its parts: see the cases below.
    void VerifyTheHeaderOfTheList() {
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const slot = SlotByInstance("list");
        QQuickItem* const header = slot->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr && header->isVisible());
        QQuickItem* const title = InHeader("list", "panelHeaderTitle");
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), QString("Sessions"));
        QQuickItem* const panel = PanelByInstance("list");
        const auto under = [](QQuickItem* item, const QQuickItem* top) {
            for (; item != nullptr; item = item->parentItem()) {
                if (item == top) {
                    return true;
                }
            }
            return false;
        };
        QQuickItem* const toggle = panel->findChild<QQuickItem*>("listsButton");
        QQuickItem* const create =
            panel->findChild<QQuickItem*>("sessionsNewButton");
        QVERIFY(toggle != nullptr && create != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(under(toggle, header) && under(create, header),
                                 TIMEOUT_MS);
        QVERIFY(toggle != nullptr &&
                toggle->property("focusPolicy").toInt() == Qt::TabFocus);
        QVERIFY(create != nullptr &&
                create->property("focusPolicy").toInt() == Qt::NoFocus);
        QVERIFY(create != nullptr &&
                create->property("tip").toString() == "New session");
        // The toggle, the title, the button, the buttons of the layout.
        const auto at = [&](QQuickItem* item) {
            return item->mapToItem(header, QPointF(0, 0)).x();
        };
        QTRY_VERIFY_WITH_TIMEOUT(
            at(toggle) < at(title) &&
                at(title) + title->width() <= at(create) &&
                at(create) + create->width() <=
                    at(InHeader("list", "panelMenuButton")),
            TIMEOUT_MS);
        // The head has the chips, and the body of the panel starts under the
        // header.
        QQuickItem* const head = panel->findChild<QQuickItem*>("sessionsHead");
        QVERIFY(head != nullptr);
        QVERIFY(!under(toggle, head) && !under(create, head));
        QCOMPARE(panel->mapToItem(slot, QPointF(0, 0)).y(), header->height());
        QVERIFY(SaveSnapshot(Window(), "list"));

        // The button stands right before the buttons of the layout that the
        // panel shows (it has no inputs: no place for the links button), and
        // the title takes the width that is left.
        QVERIFY(HoverOn("list"));
        QQuickItem* const split = InHeader("list", "panelSplit");
        QVERIFY(split != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            at(split) - (at(create) + create->width()) == Theme::panelGap(),
            TIMEOUT_MS);
        const qreal minimum = slot->property("minimumWidth").toReal();
        const qreal toggleAt = at(toggle);

        // With the form open the header says New session and has the arrow
        // back in the place of the toggle; the slot is as wide at least.
        QVERIFY(panel->setProperty("newOpen", true));
        QTRY_VERIFY_WITH_TIMEOUT(!create->isVisible(), TIMEOUT_MS);
        QVERIFY(title->isVisible());
        QTRY_COMPARE_WITH_TIMEOUT(title->property("text").toString(),
                                  QString("New session"), TIMEOUT_MS);
        QQuickItem* const back =
            panel->findChild<QQuickItem*>("sessionsNewBack");
        QVERIFY(back != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            back->isVisible() && under(back, header) && !toggle->isVisible(),
            TIMEOUT_MS);
        QCOMPARE(back->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::TabFocus));
        QCOMPARE(back->property("tip").toString(), QString("Back to the list"));
        QCOMPARE(at(back), toggleAt);
        QCOMPARE(slot->property("minimumWidth").toReal(), minimum);
        // The form has neither its own link back nor its own heading.
        QVERIFY(panel->findChild<QQuickItem*>("sessionsNewTitle") == nullptr);
        QVERIFY(SaveSnapshot(Window(), "list-form"));

        // The arrow closes the form, and the list is as it was.
        Click(back, Window());
        QTRY_VERIFY_WITH_TIMEOUT(!panel->property("newOpen").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            create->isVisible() && toggle->isVisible() && !back->isVisible(),
            TIMEOUT_MS);
        QCOMPARE(title->property("text").toString(), QString("Sessions"));
        QCOMPARE(slot->property("minimumWidth").toReal(), minimum);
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

    // The window on `ListsAndTerminal`, the lists up and the terminal open.
    void BootListsAndTerminal() {
        BootArtifacts(false, ListsAndTerminal(), {}, "list-2");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list-2") != nullptr &&
                                     PanelByInstance("terminal") != nullptr,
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

    // The list and a panel of a type that nobody offers: its placeholder.
    static Layout ListAndGhost() {
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), Leaf("ghost", "ghost.view")};
        split.Sizes = {LayoutSize::Px(320), LayoutSize::Rest()};
        Layout layout;
        layout.Root = std::move(split);
        return layout;
    }

private slots:
    void init() {
        Prepare();
        QVERIFY(QDir().mkpath(Dir_->filePath("home")));
        Home_.emplace("HOME", Dir_->filePath("home").toUtf8());
        ZshDirectory_.emplace("ZDOTDIR", Dir_->filePath("home").toUtf8());
        Socket_.emplace("ROOST_SOCKET", SocketPath().toUtf8());
        Config_.emplace("ROOST_CONFIG", Dir_->filePath("config").toUtf8());
    }

    void cleanup() {
        Teardown();
        Theme_.reset();
        Config_.reset();
        Socket_.reset();
        ZshDirectory_.reset();
        Home_.reset();
    }

    // A panel has the header, with its title, and the body of the panel
    // starts at its lower edge. The corner close of the card is gone.
    void TheHeaderIsShownWithTheTitleOfThePanelAndTheBodyUnderIt() {
        BootArtifacts();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const slot = SlotByInstance("artifacts");
        QQuickItem* const header = slot->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr);
        QVERIFY(header->isVisible());
        QVERIFY(header->height() >= 76);
        QQuickItem* const title = InHeader("artifacts", "panelHeaderTitle");
        QVERIFY(title != nullptr);
        QCOMPARE(title->property("text").toString(), QString("Files"));
        QQuickItem* const panel = PanelByInstance("artifacts");
        QCOMPARE(panel->mapToItem(slot, QPointF(0, 0)).y(), header->height());
        QCOMPARE(panel->height(), slot->height() - header->height());
        // The slot's minimum is the panel's and the header's.
        QCOMPARE(slot->property("minimumHeight").toReal(),
                 panel->property("minimumHeight").toReal() + header->height());
        // So has the list: the header, and the body under it.
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const listHeader =
            list->findChild<QQuickItem*>("panelHeader");
        QVERIFY(listHeader != nullptr && listHeader->isVisible());
        QCOMPARE(PanelByInstance("list")->mapToItem(list, QPointF(0, 0)).y(),
                 listHeader->height());
        QVERIFY(HoverOn("artifacts"));
        for (QQuickItem* item : slot->parentItem()->childItems()) {
            QVERIFY(item->objectName() != QLatin1String("panelClose"));
        }
    }

    // The header of the list: its title, the lists toggle before it and the
    // New session button after it; only the chips stay in `sessionsHead`. The
    // button is not there while the form is open.
    void TheHeaderOfTheListHasTheToggleTheTitleAndTheNewButton() {
        BootArtifacts();
        VerifyTheHeaderOfTheList();
    }

    void TheHeaderOfTheListInTheDarkTheme() {
        BootArtifacts(true);
        VerifyTheHeaderOfTheList();
    }

    // At its least width, the list asks of the layout.
    void TheHeaderOfTheListAtTheLeastWidth() {
        Layout layout = ListAndArtifacts();
        layout.Root.Sizes = {LayoutSize::Px(100), LayoutSize::Rest()};
        BootArtifacts(false, layout);
        VerifyTheHeaderOfTheList();
    }

    // At the least width, each title of the list is whole in the header, in the
    // font of the interface that is set (the width is not a number of pixels).
    void TheTitlesOfTheListAreWholeAtTheLeastWidth_data() {
        QTest::addColumn<int>("fontSize");
        QTest::newRow("light") << 0;
        QTest::newRow("large") << 36;
    }

    void TheTitlesOfTheListAreWholeAtTheLeastWidth() {
        QFETCH(int, fontSize);
        Layout layout = ListAndArtifacts();
        layout.Root.Sizes = {LayoutSize::Px(100), LayoutSize::Rest()};
        BootArtifacts(false, layout);
        if (QTest::currentTestFailed()) {
            return;
        }
        if (fontSize > 0) {
            const QFuture<rpc::Result> set =
                Api_->Store().Set(QStringLiteral("settings"),
                                  QJsonObject{{"uiFontSize", fontSize}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        QQuickItem* const slot = SlotByInstance("list");
        QQuickItem* const panel = PanelByInstance("list");
        QObject* const model = panel->findChild<QObject*>("sessionsModel");
        QVERIFY(model != nullptr);
        const auto whole = [&](const QString& text) {
            QTRY_COMPARE_WITH_TIMEOUT(InHeader("list", "panelHeaderTitle")
                                          ->property("text")
                                          .toString(),
                                      text, TIMEOUT_MS);
            QQuickItem* const title = InHeader("list", "panelHeaderTitle");
            QTRY_VERIFY_WITH_TIMEOUT(
                !title->property("truncated").toBool() &&
                    title->property("implicitWidth").toReal() <= title->width(),
                TIMEOUT_MS);
        };
        const qreal minimum = slot->property("minimumWidth").toReal();
        whole("Sessions");
        QVERIFY(model->setProperty("viewArchive", true));
        whole("Archive");
        QVERIFY(model->setProperty("viewArchive", false));
        QVERIFY(panel->setProperty("newOpen", true));
        whole("New session");
        QCOMPARE(slot->property("minimumWidth").toReal(), minimum);
    }

    // The toggle is in the header, over the panel: with the keyboard on it (Tab
    // reaches it) the keys of the list still run, as the slot has the
    // keyboard, and the list has it back when the window gives it back.
    void TheKeyboardOnTheToggleStillRunsTheListKeysAndComesBack() {
        BootArtifacts();
        QQuickItem* const panel = PanelByInstance("list");
        QQuickItem* const toggle = panel->findChild<QQuickItem*>("listsButton");
        QVERIFY(toggle != nullptr);
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(QMetaObject::invokeMethod(view, "focusInstance",
                                          Q_ARG(QVariant, QString("list"))));
        QTRY_VERIFY_WITH_TIMEOUT(panel->hasActiveFocus(), TIMEOUT_MS);
        toggle->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(toggle->hasActiveFocus() &&
                                     SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        const int row = CursorRow();
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(CursorRow(), row + 1, TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(
            view, "focusInstance", Q_ARG(QVariant, QString("artifacts"))));
        QTRY_VERIFY_WITH_TIMEOUT(!SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(view, "focusInstance",
                                          Q_ARG(QVariant, QString("list"))));
        QTRY_VERIFY_WITH_TIMEOUT(
            panel->hasActiveFocus() && !toggle->hasActiveFocus(), TIMEOUT_MS);
    }

    // The buttons of the header are shown under the pointer, with the keyboard
    // in the panel and under its open menu; hidden otherwise, the title stays.
    void TheButtonsAreShownOnThePointerTheKeyboardAndTheMenu() {
        BootArtifacts();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverAway());
        QVERIFY(InHeader("artifacts", "panelClose") != nullptr);
        QVERIFY(InHeader("artifacts", "panelMenuButton") != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            !InHeaderShown("artifacts", "panelClose") &&
                !InHeaderShown("artifacts", "panelMenuButton"),
            TIMEOUT_MS);
        QVERIFY(InHeaderShown("artifacts", "panelHeaderTitle"));
        // The pointer.
        QVERIFY(HoverOn("artifacts"));
        QVERIFY(InHeaderShown("artifacts", "panelMenuButton"));
        QVERIFY(SaveSnapshot(Window(), "hover"));
        // The keyboard.
        QVERIFY(HoverAway());
        QTRY_VERIFY_WITH_TIMEOUT(!InHeaderShown("artifacts", "panelClose"),
                                 TIMEOUT_MS);
        SlotByInstance("artifacts")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(
            InHeaderShown("artifacts", "panelClose") &&
                InHeaderShown("artifacts", "panelMenuButton"),
            TIMEOUT_MS);
        // The menu opened from the header holds them with no pointer.
        list->forceActiveFocus();
        QVERIFY(HoverOn("artifacts"));
        Click(InHeader("artifacts", "panelMenuButton"), Window());
        QObject* const menu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(HoverAway());
        QVERIFY(menu->property("visible").toBool());
        QVERIFY(InHeaderShown("artifacts", "panelClose"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!InHeaderShown("artifacts", "panelClose"),
                                 TIMEOUT_MS);
    }

    // The close of the header closes its panel with one write, and the
    // keyboard stays where it was (in the list, which is not the neighbour of
    // the closed panel: the terminal is).
    void TheCloseClosesThePanelAndLeavesTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelClose");
        QVERIFY(button->isEnabled());
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QVERIFY(!button->property("tip").toString().isEmpty());
        Click(button, Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") == nullptr,
                                 TIMEOUT_MS);
        QVERIFY(SlotByInstance("shell") != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list") != nullptr &&
                                     SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("shell")->hasActiveFocus());
    }

    // The menu button opens the menu of the panel it is on, not of the one
    // with the keyboard; Esc closes it and the keyboard stays.
    void TheMenuButtonOpensThePanelMenu() {
        BootArtifacts();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelMenuButton");
        QVERIFY(button != nullptr && button->isVisible());
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        Click(button, Window());
        QObject* const menu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            menu->property("visible").toBool() &&
                menu->property("instance").toString() == "artifacts",
            TIMEOUT_MS);
        // The same menu as a right click: Split with…, Edit links…, Close.
        for (const char* item :
             {"menuSplitWith", "menuEditLinks", "menuClose"}) {
            QVERIFY2(Root()->findChild<QObject*>(item) != nullptr, item);
        }
        QVERIFY(SaveSnapshot(Window(), "menu"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(list->hasActiveFocus());
        QVERIFY(SlotByInstance("artifacts") != nullptr);
    }

    // The Close of the menu of the header leaves the keyboard too.
    void TheCloseOfTheHeaderMenuLeavesTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        Click(InHeader("artifacts", "panelMenuButton"), Window());
        QObject* const menu = Root()->findChild<QObject*>("panelMenu");
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QQuickItem* const entry = Root()->findChild<QQuickItem*>("menuClose");
        QVERIFY(entry != nullptr && entry->isEnabled());
        Click(entry, Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") == nullptr,
                                 TIMEOUT_MS);
        QVERIFY(SlotByInstance("shell") != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list") != nullptr &&
                                     SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("shell")->hasActiveFocus());
    }

    // A second click on the menu button closes the menu it opened.
    void ASecondClickOnTheMenuButtonClosesTheMenu() {
        BootArtifacts();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelMenuButton");
        Click(button, Window());
        QObject* const menu = Root()->findChild<QObject*>("panelMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        Click(button, Window());
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        // And a third opens it again.
        Click(button, Window());
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
    }

    // The page of a stack that is not shown has the header too: its minimum
    // counts it, so the minimum of the stack does not change with the page.
    void TheMinimumOfAPageThatIsNotShownCountsTheHeader() {
        BootArtifacts(false, ListAndTabs());
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const slot = SlotByInstance("artifacts");
        QQuickItem* const panel = PanelByInstance("artifacts");
        QVERIFY(slot != nullptr && panel != nullptr);
        QVERIFY(!slot->isVisible());
        QQuickItem* const header = slot->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr);
        const qreal headerHeight = header->property("implicitHeight").toReal();
        QVERIFY(headerHeight >= 76);
        QTRY_COMPARE_WITH_TIMEOUT(
            slot->property("minimumHeight").toReal(),
            panel->property("minimumHeight").toReal() + headerHeight,
            TIMEOUT_MS);
    }

    // The session title under the title is one line: a line break of a title
    // is a space.
    void ATitleWithALineBreakIsOneLineInTheHeader() {
        BootArtifacts(false, ListAndArtifacts(true),
                      QStringLiteral("Fix the\nflaky test"));
        if (QTest::currentTestFailed()) {
            return;
        }
        // A session of the fixture, opened as a person opens it.
        const QFuture<rpc::Result> run = Api_->Commands().Run(
            "sessions.open",
            QJsonObject{{"agent", "claude"}, {"id", "bg-0a1b2c3d"}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QVERIFY(run.result().has_value());
        QTRY_VERIFY_WITH_TIMEOUT(
            InHeaderShown("artifacts", "panelHeaderSubtitle"), TIMEOUT_MS);
        QQuickItem* const subtitle =
            InHeader("artifacts", "panelHeaderSubtitle");
        QTRY_COMPARE_WITH_TIMEOUT(subtitle->property("text").toString(),
                                  QString("Fix the flaky test"), TIMEOUT_MS);
        QCOMPARE(subtitle->property("lineCount").toInt(), 1);
        QVERIFY(HoverAway());
        QVERIFY(SaveSnapshot(Window(), "subtitle"));
    }

    // The links button is a state: with inputs it is shown with no pointer and
    // no keyboard, `link-off` with no link and `link` with one; its click
    // opens the editor of this panel, and a link chosen there leaves the
    // keyboard where it was (in the list, which is not the panel).
    void TheLinksButtonShowsTheStateAndOpensTheEditor() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QVERIFY(HoverAway());
        QTRY_VERIFY_WITH_TIMEOUT(!InHeaderShown("artifacts", "panelClose"),
                                 TIMEOUT_MS);
        QQuickItem* const button = InHeader("artifacts", "panelLinks");
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QVERIFY(button->isEnabled());
        QVERIFY(!InHeaderShown("artifacts", "panelSplit"));
        QVERIFY(LinkShown(false));
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QVERIFY(button->property("tip").toString().contains("Not linked"));
        QVERIFY(button->property("tip").toString().contains("Edit links"));
        QVERIFY(SaveSnapshot(Window(), "links-off"));
        // The click opens the editor of this panel.
        Click(button, Window());
        QObject* const editor = Root()->findChild<QObject*>("linkEditor");
        QVERIFY(editor != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(editor->property("title").toString().startsWith(
            "Links of artifacts "));
        // A choice in it: the panel is linked, the editor stays open.
        QTRY_VERIFY_WITH_TIMEOUT(LinkBox() != nullptr, TIMEOUT_MS);
        QVERIFY(LinkBox()->setProperty("currentIndex", 1));
        QVERIFY(
            QMetaObject::invokeMethod(LinkBox(), "activated", Q_ARG(int, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(LinkShown(true), TIMEOUT_MS);
        QVERIFY(editor->property("visible").toBool());
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        QVERIFY(!SlotByInstance("artifacts")->hasActiveFocus());
        QVERIFY(InHeader("artifacts", "panelLinks")
                    ->property("tip")
                    .toString()
                    .contains(QStringLiteral("session \u2190 ")));
        // The editor opened from the header with the keyboard in the panel
        // itself leaves it there.
        SlotByInstance("artifacts")->forceActiveFocus();
        Click(InHeader("artifacts", "panelLinks"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("artifacts"), TIMEOUT_MS);
    }

    // The same editor from the menu of the header.
    void TheEditLinksOfTheHeaderMenuLeavesTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        ChooseFromHeaderMenu({"menuEditLinks"});
        QObject* const editor = Root()->findChild<QObject*>("linkEditor");
        QTRY_VERIFY_WITH_TIMEOUT(editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(LinkBox() != nullptr, TIMEOUT_MS);
        QVERIFY(LinkBox()->setProperty("currentIndex", 1));
        QVERIFY(
            QMetaObject::invokeMethod(LinkBox(), "activated", Q_ARG(int, 1)));
        QTRY_VERIFY_WITH_TIMEOUT(LinkShown(true), TIMEOUT_MS);
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!editor->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
    }

    // The links button of a panel that is linked has the `link` shape.
    void TheLinksButtonOfALinkedPanelIsLink() {
        BootArtifacts(false, ListShellArtifacts(true));
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(LinkShown(true), TIMEOUT_MS);
        QVERIFY(!InHeader("artifacts", "panelLinks")
                     ->property("tip")
                     .toString()
                     .contains("Not linked"));
    }

    // Split with… of the header opens the menu under its button on this panel,
    // a choice splits this panel (the new one is next to it, one more panel),
    // and the keyboard stays in the list.
    void TheSplitButtonSplitsThisPanelAndLeavesTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelSplit");
        QVERIFY(button != nullptr);
        QVERIFY(button->isVisible());
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        const int before = SlotCount();
        Click(button, Window());
        QObject* const menu = Root()->findChild<QObject*>("splitMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(menu->property("instance").toString(), QString("artifacts"));
        QVERIFY(SaveSnapshot(Window(), "split-menu"));
        QQuickItem* const entry =
            Root()->findChild<QQuickItem*>("splitMenuItem_terminal.view_right");
        QVERIFY(entry != nullptr && entry->isEnabled());
        QTRY_VERIFY_WITH_TIMEOUT(RowSettled(entry, menu), TIMEOUT_MS);
        QVERIFY(ChooseRow(entry));
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), before + 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        // The new panel is to the right of the artifacts panel.
        QQuickItem* const artifacts = SlotByInstance("artifacts");
        QVERIFY(artifacts != nullptr);
        const QRectF at = SceneRect(artifacts);
        bool nextToIt = false;
        for (QQuickItem* const slot : LiveSlots()) {
            const QRectF other = SceneRect(slot);
            nextToIt = nextToIt ||
                       (slot != artifacts && other.left() >= at.right() - 1 &&
                        other.top() < at.bottom() && other.bottom() > at.top());
        }
        QVERIFY(nextToIt);
    }

    // The Split button lists the panels by their names.
    void TheSplitButtonMenuNamesThePanels_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void TheSplitButtonMenuNamesThePanels() {
        QFETCH(bool, dark);
        BootArtifacts(dark, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("artifacts"));
        Click(InHeader("artifacts", "panelSplit"), Window());
        QObject* const menu = Root()->findChild<QObject*>("splitMenu");
        QVERIFY(menu != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        const auto text = [this](const char* row) {
            QObject* const item = Root()->findChild<QObject*>(row);
            return item == nullptr ? QString("<no row>")
                                   : item->property("text").toString();
        };
        QTRY_COMPARE_WITH_TIMEOUT(text("splitMenuItem_terminal.shell_right"),
                                  QString("Right: Shell"), TIMEOUT_MS);
        QCOMPARE(text("splitMenuItem_artifacts.view_down"),
                 QString("Down: Files"));
        QVERIFY(SaveSnapshot(Window(), dark ? "dark" : "light"));
    }

    // A second click on the Split button closes its menu; Esc leaves the
    // keyboard.
    void TheSplitMenuClosesOnASecondClickAndOnEscape() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelSplit");
        Click(button, Window());
        QObject* const menu = Root()->findChild<QObject*>("splitMenu");
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        // The buttons stay under the open menu.
        QVERIFY(HoverAway());
        QVERIFY(InHeaderShown("artifacts", "panelSplit"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        Click(button, Window());
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        Click(button, Window());
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
    }

    // A header narrower than `fullWidth` has the menu and the close only; at
    // `fullWidth` it has all four, and nothing of them is outside the header or
    // over another. The header is made narrow by freeing its right edge: the
    // artifacts panel itself is never narrower than its minimum.
    void ANarrowHeaderHidesTheLinksAndSplitButtons() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const header =
            SlotByInstance("artifacts")->findChild<QQuickItem*>("panelHeader");
        QVERIFY(header != nullptr);
        const qreal full = header->property("fullWidth").toReal();
        QVERIFY(header->width() >= full);
        for (const char* name :
             {"panelLinks", "panelSplit", "panelMenuButton", "panelClose"}) {
            QVERIFY2(InHeaderShown("artifacts", name), name);
        }
        QObject* const anchors = header->property("anchors").value<QObject*>();
        const QMetaObject* const meta = anchors->metaObject();
        QVERIFY(meta->property(meta->indexOfProperty("right")).reset(anchors));
        const auto widthTo = [&](qreal width) {
            header->setWidth(width);
            QTRY_COMPARE_WITH_TIMEOUT(header->width(), width, TIMEOUT_MS);
        };
        widthTo(full - 1);
        QTRY_VERIFY_WITH_TIMEOUT(!InHeaderShown("artifacts", "panelLinks") &&
                                     !InHeaderShown("artifacts", "panelSplit"),
                                 TIMEOUT_MS);
        QVERIFY(InHeaderShown("artifacts", "panelMenuButton"));
        QVERIFY(InHeaderShown("artifacts", "panelClose"));
        QVERIFY(SceneRect(InHeader("artifacts", "panelClose")).right() <=
                SceneRect(header).right());
        QVERIFY(SceneRect(InHeader("artifacts", "panelMenuButton")).right() <=
                SceneRect(InHeader("artifacts", "panelClose")).left());
        QVERIFY(SceneRect(InHeader("artifacts", "panelHeaderTitle")).right() <=
                SceneRect(InHeader("artifacts", "panelMenuButton")).left());
        QVERIFY(SaveSnapshot(Window(), "narrow"));
        widthTo(full);
        QTRY_VERIFY_WITH_TIMEOUT(InHeaderShown("artifacts", "panelLinks") &&
                                     InHeaderShown("artifacts", "panelSplit"),
                                 TIMEOUT_MS);
        const char* const order[] = {"panelLinks", "panelSplit",
                                     "panelMenuButton", "panelClose"};
        for (int at = 0; at + 1 < 4; ++at) {
            QVERIFY(SceneRect(InHeader("artifacts", order[at])).right() <=
                    SceneRect(InHeader("artifacts", order[at + 1])).left());
        }
        QVERIFY(SceneRect(InHeader("artifacts", "panelHeaderTitle")).right() <=
                SceneRect(InHeader("artifacts", "panelLinks")).left());
    }

    // An edit from the menu of the header never moves the keyboard from the
    // list (it is in none of the panels that the edit touches), whatever the
    // edit does to the layout.
    void ARowOfTheHeaderMenuLeavesTheKeyboard_data() {
        QTest::addColumn<bool>("tabs");
        QTest::addColumn<QStringList>("path");
        QTest::newRow("move left")
            << false << QStringList{"menuMove", "menuMoveLeft"};
        QTest::newRow("tab left")
            << true << QStringList{"menuMove", "menuTabLeft"};
        QTest::newRow("into tabs") << false << QStringList{"menuIntoTabs"};
        QTest::newRow("out of tabs") << true << QStringList{"menuOutOfTabs"};
        QTest::newRow("turn split") << false << QStringList{"menuRotate"};
        QTest::newRow("swap")
            << false << QStringList{"menuSwapWith", "menuSwapWith_shell"};
        QTest::newRow("split with")
            << false
            << QStringList{"menuSplitWith",
                           "menuSplitWith_terminal.view_right"};
    }

    void ARowOfTheHeaderMenuLeavesTheKeyboard() {
        QFETCH(bool, tabs);
        QFETCH(QStringList, path);
        BootArtifacts(false, tabs ? ListShellAndTabs() : ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        const Layout before = Shell_->CurrentLayout();
        ChooseFromHeaderMenu(path);
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout() != before, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        QVERIFY(!SlotByInstance("artifacts")->hasActiveFocus());
    }

    // Undo from the menu of the header leaves the keyboard where it was (in
    // the list), not in the panel of the header.
    void UndoOfTheHeaderMenuLeavesTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        const Layout before = Shell_->CurrentLayout();
        ChooseFromHeaderMenu({"menuRotate"});
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout() != before, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        ChooseFromHeaderMenu({"menuUndo"});
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout() == before, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        QVERIFY(!SlotByInstance("artifacts")->hasActiveFocus());
    }

    // Hide the lists, show them, put the keyboard in the list: Undo from the
    // header menu brings the hiding back, and the list is not shown, so the
    // keyboard goes to the panel of the header, not to the hidden list.
    void UndoThatHidesTheListsDoesNotGiveItTheKeyboard() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        for (const bool hidden : {true, false}) {
            QVERIFY(QMetaObject::invokeMethod(
                view, "edit", Q_ARG(QVariant, QStringLiteral("toggleLists")),
                Q_ARG(QVariant, QVariantMap{}),
                Q_ARG(QVariant, QStringLiteral("list"))));
            QTRY_COMPARE_WITH_TIMEOUT(Shell_->CurrentLayout().ListsHidden,
                                      hidden, TIMEOUT_MS);
        }
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list")->isVisible(),
                                 TIMEOUT_MS);
        SlotByInstance("list")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("list"), TIMEOUT_MS);
        ChooseFromHeaderMenu({"menuUndo"});
        QTRY_VERIFY_WITH_TIMEOUT(Shell_->CurrentLayout().ListsHidden,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("artifacts"), TIMEOUT_MS);
        QVERIFY(!SlotByInstance("list")->hasActiveFocus());
    }

    // The keyboard is in the shell next to the panel; "Move into tabs" shows
    // the panel in the stack and hides the shell: the keyboard goes to a panel
    // that is shown, not to the hidden page.
    void TheKeyboardIsNotGivenToAPanelThatTheEditHides() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("shell")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("shell"), TIMEOUT_MS);
        ChooseFromHeaderMenu({"menuIntoTabs"});
        QTRY_VERIFY_WITH_TIMEOUT(KeyboardSettledIn("artifacts"), TIMEOUT_MS);
        // The keyboard is in the page that is shown, not in the hidden one.
        QVERIFY(SlotByInstance("artifacts")->isVisible());
        QVERIFY(!SlotByInstance("shell")->isVisible());
        QVERIFY(!SlotByInstance("shell")->hasActiveFocus());
    }

    // A link that is set and does not work (its source is not there) is
    // `link` in the warning colour with the problem in the tip, not `link-off`.
    void TheLinksButtonOfABrokenLinkIsLinkInTheWarningColour() {
        Layout layout = ListShellArtifacts();
        layout.Root.Children[2].Links.insert(
            "session", {.From = "gone", .Output = "selected", .Problem = {}});
        BootArtifacts(true, layout);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(InHeader("artifacts", "panelLinks")
                                     ->property("tip")
                                     .toString()
                                     .contains("Link does not work"),
                                 TIMEOUT_MS);
        QVERIFY(LinkShown(true));
        QVERIFY(!InHeader("artifacts", "panelLinks")
                     ->property("tip")
                     .toString()
                     .contains("Not linked"));
        QCOMPARE(InHeader("artifacts", "panelLinksIcon")
                     ->property("color")
                     .value<QColor>(),
                 QColor("#e0b36a"));
        QVERIFY(SaveSnapshot(Window(), "links-broken"));
    }

    // The title is on one baseline with a subtitle and without it.
    void TheTitleStaysOnItsBaselineWithASubtitle() {
        BootArtifacts(false, ListAndArtifacts(true),
                      QStringLiteral("Fix the flaky test"));
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const title = InHeader("artifacts", "panelHeaderTitle");
        QVERIFY(!InHeaderShown("artifacts", "panelHeaderSubtitle"));
        const qreal without = title->mapToScene(QPointF(0, 0)).y();
        const qreal buttons = InHeader("artifacts", "panelMenuButton")
                                  ->mapToScene(QPointF(0, 0))
                                  .y();
        const QFuture<rpc::Result> run = Api_->Commands().Run(
            "sessions.open",
            QJsonObject{{"agent", "claude"}, {"id", "bg-0a1b2c3d"}});
        QTRY_VERIFY_WITH_TIMEOUT(run.isFinished(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            InHeaderShown("artifacts", "panelHeaderSubtitle"), TIMEOUT_MS);
        QCOMPARE(InHeader("artifacts", "panelHeaderTitle")
                     ->mapToScene(QPointF(0, 0))
                     .y(),
                 without);
        QCOMPARE(InHeader("artifacts", "panelMenuButton")
                     ->mapToScene(QPointF(0, 0))
                     .y(),
                 buttons);
        // The header of the list's neighbour is 76 high: the subtitle fits.
        QQuickItem* const header =
            SlotByInstance("artifacts")->findChild<QQuickItem*>("panelHeader");
        QVERIFY(
            SceneRect(InHeader("artifacts", "panelHeaderSubtitle")).bottom() <=
            SceneRect(header).bottom());
    }

    // The close of the header makes one write; the barrier edit after it is
    // the second and the last.
    void TheCloseMakesOneWrite() {
        BootArtifacts(false, ListShellArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("artifacts"));
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Click(InHeader("artifacts", "panelClose"), Window());
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") == nullptr,
                                 TIMEOUT_MS);
        const QVariantMap args{{"panel", LIST}};
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(QMetaObject::invokeMethod(
            view, "edit", Q_ARG(QVariant, QStringLiteral("splitRight")),
            Q_ARG(QVariant, args), Q_ARG(QVariant, QStringLiteral("list"))));
        QTRY_COMPARE_WITH_TIMEOUT(SlotCount(), 3, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Wrote(spy, LayoutToJson(Shell_->CurrentLayout())), TIMEOUT_MS);
        QCOMPARE(Writes(spy), 2);
    }

    void ACloseOfAPanelWithoutTheKeyboardLeavesTheKeyboardWhereItIs() {
        BootListsAndTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIn("list", "terminal", 0);
        TerminalItem* const terminal = TerminalOf("terminal");
        QVERIFY(terminal != nullptr);
        terminal->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("list-2"));
        Click(InHeader("list-2", "panelClose"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("pendingFocus").toString().isEmpty(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("terminal")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(!SlotByInstance("list")->hasActiveFocus());
        // A key goes to the terminal, as it did before the click.
        QTest::keyClick(Window(), 'w');
        QTRY_VERIFY_WITH_TIMEOUT(
            ScreenOf("terminal").contains(QStringLiteral("total=1")),
            TIMEOUT_MS);
    }

    void ACloseWithTheKeyboardInTheShellAreaLeavesItThere() {
        BootListsAndTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenIn("list", "terminal", 0);
        QQuickItem* const area = OpenShellArea();
        QVERIFY(area != nullptr);
        QObject* const view = Root()->findChild<QObject*>("layoutView");
        QVERIFY(view != nullptr);
        QVERIFY(view->property("bottomFocused").toBool());
        const QString last = view->property("lastFocused").toString();
        QVERIFY(HoverOn("list-2"));
        Click(InHeader("list-2", "panelClose"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            view->property("pendingFocus").toString().isEmpty(), TIMEOUT_MS);
        TerminalItem* const shell =
            area->findChild<TerminalItem*>("shellTerminal");
        QVERIFY(shell != nullptr);
        QVERIFY(shell->hasActiveFocus());
        QVERIFY(view->property("bottomFocused").toBool());
        QCOMPARE(view->property("lastFocused").toString(), last);
        QTest::keyClick(Window(), 'z');
        QTest::keyClick(Window(), 'q');
        const auto* pane = shell->findChild<SessionPane*>();
        QVERIFY(pane != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(Screen(pane->Session()).contains("$ zq"),
                                 TIMEOUT_MS);
        QVERIFY(shell->hasActiveFocus());
    }

    void ACloseWithTheKeyboardOnTheTopBarLeavesItThere() {
        BootListsAndTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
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
        Click(InHeader("list-2", "panelClose"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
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
        BootListsAndTerminal();
        if (QTest::currentTestFailed()) {
            return;
        }
        SlotByInstance("list-2")->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2")->hasActiveFocus(),
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("list-2"));
        Click(InHeader("list-2", "panelClose"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list-2") == nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("list")->hasActiveFocus(),
                                 TIMEOUT_MS);
    }

    // The close of the last panel is off, and a click on it changes nothing.
    void OnTheLastPanelTheCloseIsOffAndAClickChangesNothing() {
        BootArtifacts(false, ListAndArtifacts());
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverOn("artifacts"));
        QSignalSpy spy(&Api_->Store(), &api::StoreService::Changed);
        Click(InHeader("artifacts", "panelClose"), Window());
        QTRY_COMPARE_WITH_TIMEOUT(Writes(spy), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") == nullptr,
                                 TIMEOUT_MS);
        QVERIFY(HoverOn("list"));
        QQuickItem* const button = InHeader("list", "panelClose");
        QVERIFY(button != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(!button->isEnabled(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Center(button).x() < Window()->width(),
                                 TIMEOUT_MS);
        Click(button, Window());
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

    // A press on the close takes no keyboard from the panel that has it.
    void ThePressOnTheCloseTakesNoKeyboard() {
        BootArtifacts();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const list = SlotByInstance("list");
        list->forceActiveFocus();
        QTRY_VERIFY_WITH_TIMEOUT(list->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(HoverOn("artifacts"));
        QQuickItem* const button = InHeader("artifacts", "panelClose");
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier,
                          Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(button->property("down").toBool(), TIMEOUT_MS);
        QVERIFY(list->hasActiveFocus());
        QVERIFY(!button->hasActiveFocus());
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier,
                            Center(button));
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") == nullptr,
                                 TIMEOUT_MS);
    }

    // A panel that is not there has the header all the same: the instance id
    // for a title, the buttons, the body (the placeholder's text) under it.
    void ThePlaceholderHasTheHeaderWithTheInstanceId_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void ThePlaceholderHasTheHeaderWithTheInstanceId() {
        QFETCH(bool, dark);
        BootArtifacts(dark, ListAndGhost(), {}, "ghost");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const slot = SlotByInstance("ghost");
        QVERIFY(slot != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(slot->width() > 0, TIMEOUT_MS);
        QVERIFY(slot->property("panel").value<QQuickItem*>() == nullptr);
        QQuickItem* const title = InHeader("ghost", "panelHeaderTitle");
        QVERIFY(title != nullptr && title->isVisible());
        QCOMPARE(title->property("text").toString(), QString("ghost"));
        QVERIFY(HoverOn("ghost"));
        QVERIFY(InHeaderShown("ghost", "panelClose"));
        QVERIFY(InHeaderShown("ghost", "panelMenuButton"));
        QQuickItem* const text =
            slot->findChild<QQuickItem*>("placeholderText");
        QVERIFY(text != nullptr && text->isVisible());
        QVERIFY(
            SceneRect(text).top() >=
            SceneRect(slot->findChild<QQuickItem*>("panelHeader")).bottom());
        QVERIFY(SaveSnapshot(Window(), dark ? "dark" : "light"));
        // The close works on the placeholder too.
        Click(InHeader("ghost", "panelClose"), Window());
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("ghost") == nullptr,
                                 TIMEOUT_MS);
    }

    // The pictures for the pull request: light and dark, the pointer on the
    // panel and not.
    void ThePictures_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void ThePictures() {
        QFETCH(bool, dark);
        BootArtifacts(dark);
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HoverAway());
        QTRY_VERIFY_WITH_TIMEOUT(!InHeaderShown("artifacts", "panelClose"),
                                 TIMEOUT_MS);
        QVERIFY(SaveSnapshot(Window(), dark ? "dark-idle" : "light-idle"));
        QVERIFY(HoverOn("artifacts"));
        QVERIFY(SaveSnapshot(Window(), dark ? "dark-hover" : "light-hover"));
    }
};

QTEST_MAIN(PanelHeaderTest)
#include "panel_header_test.moc"
