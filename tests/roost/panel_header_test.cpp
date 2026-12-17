// The header of a panel (design.md §6, PanelHeader.qml), on the artifacts
// panel, the first to have one: it is shown for a panel with a `panelTitle`
// only, has the panel's title, the panel body under it, the menu and the close
// buttons that show on the pointer, the keyboard or the open menu, close the
// panel without taking the keyboard and open the same menu as a right click.
// In the real window against a real roostd.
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
    static Layout ListShellArtifacts() {
        LayoutNode split;
        split.Kind = ELayoutNodeKind::Split;
        split.Horizontal = true;
        split.Children = {Leaf("list", LIST), Leaf("shell", TERMINAL),
                          Leaf("artifacts", "artifacts.view")};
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
                       const QString& title = {}) {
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
        QTRY_VERIFY_WITH_TIMEOUT(SlotByInstance("artifacts") != nullptr &&
                                     SlotByInstance("terminal") == nullptr &&
                                     PanelByInstance("artifacts") != nullptr &&
                                     SlotByInstance("artifacts")->width() > 0,
                                 TIMEOUT_MS);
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

    // A panel with a `panelTitle` has the header, with that title, and the
    // body of the panel starts at its lower edge; a panel with none has no
    // header and its body is the whole slot.
    void TheHeaderIsShownForAPanelWithATitleOnly() {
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
        // The slot's minimum counts the header.
        QVERIFY(slot->property("minimumHeight").toReal() > header->height());
        // The list has no `panelTitle`: no header, the body is the slot.
        QQuickItem* const list = SlotByInstance("list");
        QQuickItem* const listHeader =
            list->findChild<QQuickItem*>("panelHeader");
        QVERIFY(listHeader == nullptr || !listHeader->isVisible());
        QCOMPARE(PanelByInstance("list")->mapToItem(list, QPointF(0, 0)).y(),
                 0.0);
        QQuickItem* const corner = [&]() -> QQuickItem* {
            for (QQuickItem* item : slot->parentItem()->childItems()) {
                if (item->objectName() == QLatin1String("panelClose")) {
                    return item;
                }
            }
            return nullptr;
        }();
        // The corner close of the card is not there where the header has one.
        QVERIFY(corner != nullptr);
        QVERIFY(HoverOn("artifacts"));
        QVERIFY(!corner->isVisible());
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
