// The flat orders of the sessions list: "Waiting longest" and "Recent
// activity" beside "By category". The window, the real roostd and the fake
// `claude` are helpers/sessions_window.hpp; in claude_agents.json ALPHA works,
// BETA is blocked (roostd stamps it with `waitingSince`), and the starts grow
// from ALPHA to DELTA, which the fake's sessions use as `activeAt` (no
// transcript).
//
// With ROOST_TEST_SNAPSHOTS set to a directory, a case saves pictures of the
// window there, for a person to look at.

#include <QAccessible>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QSaveFile>
#include <QTest>

#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "helpers/snapshot.hpp"

using namespace roost;
using namespace roost::testing;

// The static plugins of the modules Roost.Api and Roost.Shell, linked into this
// executable.
Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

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
    "error": "#ff7b80", "attention": "#e0b36a", "canvas": "#11161c", "surface": "#1a2129",
    "line": "#2b3540", "selectedBackground": "#1c2f4d",
    "focus": "#7fb0ff", "primary": "#3d78d8",
    "primaryHover": "#4a86e8", "hoverBackground": "#212a34",
    "pressedBackground": "#2a3542", "codeBackground": "#232d38",
    "promptBackground": "#1c2f4d", "stateWorking": "#6fcf8a",
    "primaryText": "#ffffff", "terminalBackground": "#11161c",
    "terminalForeground": "#d6dde4"
})";

const QStringList BY_WAITING = {BETA, ALPHA, GAMMA, DELTA};
const QStringList BY_RECENT = {DELTA, GAMMA, BETA, ALPHA};

}  // namespace

class SessionsSortTest : public SessionsWindow {
    Q_OBJECT

private:
    QString SortNow() { return List()->property("sortMode").toString(); }

    QString Subtitle() {
        return PanelOf(LIST)->property("panelSubtitle").toString();
    }

    QJsonObject StoredView() {
        return StoredDocument()
            .value("view")
            .toObject()
            .value("list")
            .toObject();
    }

    // The order of the command: the sort, the ids, the subtitle, together.
    void NextSort(const QString& sort, const QStringList& ids,
                  const QString& subtitle) {
        PressListCommand(Qt::Key_O);
        QTRY_COMPARE_WITH_TIMEOUT(SortNow(), sort, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), ids, TIMEOUT_MS);
        QCOMPARE(Subtitle(), subtitle);
    }

    bool UseDarkTheme(std::optional<ScopedEnv>& themeFile) {
        QFile theme(Dir_->filePath("dark-theme.json"));
        if (!theme.open(QIODevice::WriteOnly) || theme.write(DARK_THEME) < 0) {
            return false;
        }
        theme.close();
        themeFile.emplace("ROOST_TEST_THEME_FILE",
                          Dir_->filePath("dark-theme.json").toUtf8());
        return true;
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    void TheCommandCyclesTheThreeOrders() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(SortNow(), QString("category"));
        QCOMPARE(Ids(), ORDER);
        QCOMPARE(Kinds().value(0), QString("header"));
        QCOMPARE(Subtitle(), QString());
        QVERIFY(StoredView().value("sort").isUndefined());

        NextSort("waiting", BY_WAITING, "Waiting longest");
        if (QTest::currentTestFailed()) {
            return;
        }
        // No header in a flat list.
        QVERIFY(!Kinds().contains("header"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredView().value("sort").toString(),
                                  QString("waiting"), TIMEOUT_MS);
        NextSort("recent", BY_RECENT, "Recent activity");
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(!Kinds().contains("header"));
        QTRY_COMPARE_WITH_TIMEOUT(StoredView().value("sort").toString(),
                                  QString("recent"), TIMEOUT_MS);
        // Round: the default again, with its headers and without the key.
        NextSort("category", ORDER, QString());
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Kinds().value(0), QString("header"));
        QTRY_VERIFY_WITH_TIMEOUT(StoredView().value("sort").isUndefined(),
                                 TIMEOUT_MS);
    }

    // The order moves under the cursor, the cursor stays on its session.
    void TheCursorFollowsItsSessionThroughAChangeOfOrder() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_J);
        PressListCommand(Qt::Key_J);
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), GAMMA, TIMEOUT_MS);
        NextSort("waiting", BY_WAITING, "Waiting longest");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), GAMMA, TIMEOUT_MS);
        NextSort("recent", BY_RECENT, "Recent activity");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(CursorId(), GAMMA, TIMEOUT_MS);
        QCOMPARE(Cursor(), 1);
    }

    void TheOrderSurvivesAWindowRestart() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        NextSort("waiting", BY_WAITING, "Waiting longest");
        NextSort("recent", BY_RECENT, "Recent activity");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(StoredView().value("sort").toString(),
                                  QString("recent"), TIMEOUT_MS);
        CloseWindow();
        OpenWindow();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_COMPARE_WITH_TIMEOUT(SortNow(), QString("recent"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), BY_RECENT, TIMEOUT_MS);
        QCOMPARE(Subtitle(), QString("Recent activity"));
    }

    // GAMMA is in the folded category Ops, ALPHA in the pinned Dev. A flat list
    // shows it, the commands of categories do nothing in it, and the folds and
    // pins are there when the list is by category again.
    void AFlatListIgnoresAndKeepsTheFoldsAndPins() {
        FailOnWarnings();
        const QJsonArray ops{"Ops"};
        const QJsonArray dev{"Dev"};
        Boot(3, FAKE_CLAUDE, false, [this, &ops, &dev] {
            QSaveFile document(Dir_->filePath("config/sessions.json"));
            return QDir().mkpath(Dir_->filePath("config")) &&
                   document.open(QIODevice::WriteOnly) &&
                   document.write(
                       QJsonDocument(
                           QJsonObject{
                               {"version", 1},
                               {"categories",
                                QJsonObject{{"claude/" + ALPHA, "Dev"},
                                            {"claude/" + GAMMA, "Ops"}}},
                               {"folded", ops},
                               {"pinned", dev}})
                           .toJson()) > 0 &&
                   document.commit();
        });
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Ids(), (QStringList{ALPHA, BETA, DELTA}));
        NextSort("waiting", BY_WAITING, "Waiting longest");
        if (QTest::currentTestFailed()) {
            return;
        }
        PressListCommand(Qt::Key_P);
        PressListCommand(Qt::Key_Z, Qt::ShiftModifier);
        PressListCommand(Qt::Key_Z);
        WAIT_FOR_EFFECTS();
        QCOMPARE(StoredDocument().value("folded").toArray(), ops);
        QCOMPARE(StoredDocument().value("pinned").toArray(), dev);
        QCOMPARE(Ids(), BY_WAITING);
        NextSort("recent", BY_RECENT, "Recent activity");
        if (QTest::currentTestFailed()) {
            return;
        }
        NextSort("category", (QStringList{ALPHA, BETA, DELTA}), QString());
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(StoredDocument().value("folded").toArray(), ops);
        QCOMPARE(StoredDocument().value("pinned").toArray(), dev);
    }

    void TheOrdersAreDrawnInTheLightAndTheDarkTheme_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    // By category, then each flat order with its subtitle, for a person to
    // look at (ROOST_TEST_SNAPSHOTS names the directory).
    void TheOrdersAreDrawnInTheLightAndTheDarkTheme() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        const QString theme = dark ? "dark" : "light";
        QVERIFY(SaveSnapshot(Window(), theme + "-sort-category"));
        NextSort("waiting", BY_WAITING, "Waiting longest");
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SaveSnapshot(Window(), theme + "-sort-waiting"));
        NextSort("recent", BY_RECENT, "Recent activity");
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SaveSnapshot(Window(), theme + "-sort-recent"));
    }

    // At the least width of the list the subtitle of each flat order is whole,
    // not cut to "Waiting …st".
    void TheSubtitleIsWholeAtTheLeastWidthOfTheList() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const slot = Slot(LIST);
        QVERIFY(slot != nullptr);
        if (slot == nullptr) {
            return;
        }
        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            slot->width(), slot->property("minimumWidth").toReal(), TIMEOUT_MS);
        const auto check = [this, slot](
                               const QString& sort, const QStringList& ids,
                               const QString& subtitle, const QString& shot) {
            NextSort(sort, ids, subtitle);
            if (QTest::currentTestFailed()) {
                return;
            }
            QTRY_VERIFY_WITH_TIMEOUT(
                slot->findChild<QQuickItem*>("panelHeaderSubtitle") != nullptr,
                TIMEOUT_MS);
            const QQuickItem* const label =
                slot->findChild<QQuickItem*>("panelHeaderSubtitle");
            if (label == nullptr) {
                return;
            }
            QTRY_COMPARE_WITH_TIMEOUT(label->property("text").toString(),
                                      subtitle, TIMEOUT_MS);
            // `truncated` is set after the layout; the whole text fitting the
            // label is the state it must settle in.
            QTRY_VERIFY_WITH_TIMEOUT(
                label->width() > 0 && label->implicitWidth() <= label->width(),
                TIMEOUT_MS);
            QVERIFY(!label->property("truncated").toBool());
            QVERIFY(SaveSnapshot(Window(), shot));
        };
        check("waiting", BY_WAITING, "Waiting longest", "narrow-sort-waiting");
        if (QTest::currentTestFailed()) {
            return;
        }
        check("recent", BY_RECENT, "Recent activity", "narrow-sort-recent");
    }

    QQuickItem* SortButton() {
        QQuickItem* const panel = PanelOf(LIST);
        return panel == nullptr
                   ? nullptr
                   : panel->findChild<QQuickItem*>("sessionsSortButton");
    }

    void Click(QQuickItem* item) {
        QTRY_VERIFY_WITH_TIMEOUT(
            item->isVisible() && item->width() > 0 && item->height() > 0,
            TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
                .toPoint());
    }

    static QString NameOf(QQuickItem* item) {
        QAccessibleInterface* const face =
            QAccessible::queryAccessibleInterface(item);
        return face == nullptr ? QString() : face->text(QAccessible::Name);
    }

    // The button does what the command does, round, and its name says the
    // order. The button takes no Tab (as `+`), so the keyboard way to it is
    // the press action of assistive technology, which is a click too.
    void TheSortButtonCyclesTheThreeOrders() {
        FailOnWarnings();
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(SortButton() != nullptr, TIMEOUT_MS);
        QQuickItem* const button = SortButton();
        if (button == nullptr) {
            return;
        }
        QCOMPARE(button->property("tip").toString(), QString("Sort"));
        QCOMPARE(button->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::NoFocus));
        QCOMPARE(NameOf(button), QString("Sort: By category"));
        // A click leaves the keyboard where it was.
        QTRY_VERIFY_WITH_TIMEOUT(Window()->activeFocusItem() != nullptr,
                                 TIMEOUT_MS);
        const QQuickItem* const focused = Window()->activeFocusItem();
        Click(button);
        QTRY_COMPARE_WITH_TIMEOUT(SortNow(), QString("waiting"), TIMEOUT_MS);
        QCOMPARE(Window()->activeFocusItem(), focused);
        QTRY_COMPARE_WITH_TIMEOUT(NameOf(button),
                                  QString("Sort: Waiting longest"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), BY_WAITING, TIMEOUT_MS);
        QAccessibleInterface* const face =
            QAccessible::queryAccessibleInterface(button);
        QVERIFY(face != nullptr);
        if (face == nullptr) {
            return;
        }
        QAccessibleActionInterface* const actions = face->actionInterface();
        QVERIFY(actions != nullptr);
        if (actions == nullptr) {
            return;
        }
        actions->doAction(QAccessibleActionInterface::pressAction());
        QTRY_COMPARE_WITH_TIMEOUT(SortNow(), QString("recent"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(NameOf(button),
                                  QString("Sort: Recent activity"), TIMEOUT_MS);
        Click(button);
        QTRY_COMPARE_WITH_TIMEOUT(SortNow(), QString("category"), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(NameOf(button), QString("Sort: By category"),
                                  TIMEOUT_MS);
    }

    // At the least width the title and the subtitle are whole and the sort
    // button stands between the title and `+`, off both.
    void TheSortButtonFitsTheLeastWidthOfTheList_data() {
        QTest::addColumn<bool>("dark");
        QTest::newRow("light") << false;
        QTest::newRow("dark") << true;
    }

    void TheSortButtonFitsTheLeastWidthOfTheList() {
        QFETCH(bool, dark);
        FailOnWarnings();
        std::optional<ScopedEnv> themeFile;
        if (dark) {
            QVERIFY(UseDarkTheme(themeFile));
        }
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        if (dark) {
            const QFuture<rpc::Result> set = Api_->Store().Set(
                QStringLiteral("settings"), QJsonObject{{"theme", "test"}});
            QTRY_VERIFY_WITH_TIMEOUT(set.isFinished(), TIMEOUT_MS);
        }
        QQuickItem* const slot = Slot(LIST);
        QVERIFY(slot != nullptr);
        if (slot == nullptr) {
            return;
        }
        for (int i = 0; i < 30; ++i) {
            PressListCommand(Qt::Key_Comma);
        }
        QTRY_COMPARE_WITH_TIMEOUT(
            slot->width(), slot->property("minimumWidth").toReal(), TIMEOUT_MS);
        NextSort("waiting", BY_WAITING, "Waiting longest");
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const panel = PanelOf(LIST);
        QQuickItem* const header = slot->findChild<QQuickItem*>("panelHeader");
        QQuickItem* const title =
            slot->findChild<QQuickItem*>("panelHeaderTitle");
        QQuickItem* const subtitle =
            slot->findChild<QQuickItem*>("panelHeaderSubtitle");
        QQuickItem* const sort = SortButton();
        QQuickItem* const plus =
            panel == nullptr
                ? nullptr
                : panel->findChild<QQuickItem*>("sessionsNewButton");
        QVERIFY(header != nullptr && title != nullptr && subtitle != nullptr &&
                sort != nullptr && plus != nullptr);
        if (header == nullptr || title == nullptr || subtitle == nullptr ||
            sort == nullptr || plus == nullptr) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            title->width() > 0 && title->implicitWidth() <= title->width() &&
                subtitle->width() > 0 &&
                subtitle->implicitWidth() <= subtitle->width(),
            TIMEOUT_MS);
        QVERIFY(!title->property("truncated").toBool());
        QVERIFY(!subtitle->property("truncated").toBool());
        const auto box = [header](QQuickItem* item) {
            return QRectF(item->mapToItem(header, QPointF(0, 0)),
                          QSizeF(item->width(), item->height()));
        };
        QVERIFY(box(title).right() <= box(sort).left());
        QVERIFY(box(sort).right() <= box(plus).left());
        QQuickItem* const menu =
            header->findChild<QQuickItem*>("panelMenuButton");
        QVERIFY(menu != nullptr);
        if (menu == nullptr) {
            return;
        }
        QVERIFY(box(plus).right() <= box(menu).left());
        QVERIFY(box(menu).right() <= header->width());
        QVERIFY(SaveSnapshot(
            Window(), (dark ? "dark-narrow-header" : "light-narrow-header")));
    }
};

QTEST_MAIN(SessionsSortTest)
#include "sessions_sort_test.moc"
