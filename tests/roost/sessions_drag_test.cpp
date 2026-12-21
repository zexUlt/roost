// A session card dragged to another category in the sessions panel: real
// mouse events through the window, against the real roostd. What is checked
// is what the daemon stored in the document `sessions` and what the panel
// shows while the button is down. The window, the daemon and the fake `claude`
// are helpers/sessions_window.hpp; the panel and the model are the real ones.

#include <QtTest/qtesttouch.h>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPoint>
#include <QPointerEvent>
#include <QQmlContext>
#include <QQmlExpression>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QQuickWindow>
#include <QSaveFile>
#include <QSignalSpy>
#include <QTest>
#include <QWindow>
#include <functional>
#include <vector>

#include "helpers/announcements.hpp"
#include "helpers/sessions_window.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/sessions_model.hpp"
#include "qml_api/theme.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

// DragOver ends only itself at a failure; the case ends at the first one.
#define DRAG_OVER(id, to)                 \
    do {                                  \
        DragOver(id, to);                 \
        if (QTest::currentTestFailed()) { \
            return;                       \
        }                                 \
    } while (false)

namespace {

// The keys of the sessions in the document `sessions`.
QString KeyOf(const QString& id) { return "claude/" + id; }

// The sessions of a fake `claude` that lists COUNT_MANY of them: more rows than
// the list shows, so that it scrolls.
constexpr int COUNT_MANY = 99;
const QString MANY_CLAUDE = QStringLiteral(R"sh(#!/bin/sh
case "$1" in
agents)
    i=0
    printf '['
    while [ $i -lt COUNT ]; do
        [ $i -gt 0 ] && printf ','
        printf '{"id":"bg-%08x","cwd":"/work/s%d","kind":"background","startedAt":1790150000000,"sessionId":"00000000-0000-4000-8000-%012d","name":"Session %d","state":"blocked","pid":4242,"status":"busy"}' $i $i $i $i
        i=$((i + 1))
    done
    printf ']'
    ;;
*) exit 2 ;;
esac
)sh")
                                .replace("COUNT", QString::number(COUNT_MANY));

// Pixels of a step of the pointer: below the drag threshold, so that the
// press-move-release is a drag of several events, not one jump.
constexpr int STEP = 3;

// Takes the exclusive grab of the pointer from whoever holds it, to an item of
// its own, at the first move it sees: what another handler or item does when
// it steals the grab in the middle of a drag.
class GrabThief : public QObject {
public:
    explicit GrabThief(QQuickItem* thief) : Thief_(thief) {}

    bool Stole() const { return Stole_; }

protected:
    bool eventFilter(QObject* /*watched*/, QEvent* event) override {
        if (!Stole_ && event->type() == QEvent::MouseMove) {
            auto* move = static_cast<QPointerEvent*>(event);
            move->setExclusiveGrabber(move->point(0), Thief_);
            Stole_ = true;
        }
        return false;
    }

private:
    QQuickItem* Thief_;
    bool Stole_ = false;
};

}  // namespace

class SessionsDragTest : public SessionsWindow {
    Q_OBJECT

private:
    // The keys of the base class stay callable next to the pointer's Press.
    using SessionsWindow::Press;

    // The pointer, where the last event left it (window coordinates).
    QPoint Pointer_;

    bool Seed(const QJsonObject& sections) {
        if (!QDir().mkpath(Dir_->filePath("config"))) {
            return false;
        }
        QJsonObject document = sections;
        document.insert("version", 1);
        QSaveFile file(Dir_->filePath("config/sessions.json"));
        return file.open(QIODevice::WriteOnly) &&
               file.write(QJsonDocument(document).toJson()) >= 0 &&
               file.commit();
    }

    // Dev: ALPHA, Ops: BETA and GAMMA, Uncategorized: DELTA. The view rows:
    // header Dev, ALPHA, header Ops, BETA, GAMMA, header Uncategorized, DELTA.
    void BootGrouped() {
        FailOnWarnings();
        QVERIFY(Seed({{"categories", QJsonObject{{KeyOf(ALPHA), "Dev"},
                                                 {KeyOf(BETA), "Ops"},
                                                 {KeyOf(GAMMA), "Ops"}}}}));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(Ids(), (QStringList{ALPHA, BETA, GAMMA, DELTA}));
        QCOMPARE(Kinds(), (QStringList{"header", "session", "header", "session",
                                       "session", "header", "session"}));
        WaitForThePanelToStopWriting();
    }

    QQuickItem* Panel() { return PanelOf(LIST); }

    QPoint CenterOfViewRow(int viewRow) {
        QQuickItem* item = ViewItem(viewRow);
        if (item == nullptr) {
            return {};
        }
        return item->mapToScene(QPointF(item->width() / 2, item->height() / 2))
            .toPoint();
    }

    // The number of the session in the list's order.
    int NumberOf(const QString& id) {
        return static_cast<int>(Ids().indexOf(id));
    }

    QPoint CenterOfSession(const QString& id) {
        return CenterOfViewRow(ViewRow(NumberOf(id)));
    }

    // The view row of the header of the category.
    int HeaderRow(const QString& category) {
        for (int row = 0; row < List()->rowCount(); ++row) {
            if (Role(row, "kind").toString() == "header" &&
                Role(row, "category").toString() == category) {
                return row;
            }
        }
        return -1;
    }

    QPoint CenterOfHeader(const QString& category) {
        return CenterOfViewRow(HeaderRow(category));
    }

    void Press(const QPoint& at) {
        Pointer_ = at;
        QTest::mouseMove(Window(), at);
        QTest::mousePress(Window(), Qt::LeftButton, Qt::NoModifier, at);
    }

    // The pointer goes to the point in steps, with the button down.
    void MoveTo(const QPoint& to) {
        while (Pointer_ != to) {
            const QPoint left = to - Pointer_;
            const int dx = qBound(-STEP, left.x(), STEP);
            const int dy = qBound(-STEP, left.y(), STEP);
            Pointer_ += QPoint(dx, dy);
            QTest::mouseMove(Window(), Pointer_);
        }
    }

    void Release() {
        QTest::mouseRelease(Window(), Qt::LeftButton, Qt::NoModifier, Pointer_);
    }

    // The footer has no rows (the closed prompt, the notice that is gone) and
    // the list has the room back, not scrolled. The footer keeps its height
    // until the column lays out again, a frame after the prompt is closed, and
    // the list, anchored above it, keeps its short height with a scroll: the
    // cards are not where CenterOfSession finds them until then.
    void WaitForTheFooterToEmpty() {
        auto* footer = Panel()->findChild<QQuickItem*>("footer");
        QVERIFY(footer != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(
            footer->height() == 0 &&
                ListView()->property("contentY").toDouble() ==
                    ListView()->property("originY").toDouble(),
            TIMEOUT_MS);
    }

    // The button down on the card of the session and the pointer moved over
    // the point; the drag is on when this returns.
    void DragOver(const QString& id, const QPoint& to) {
        Press(CenterOfSession(id));
        MoveTo(to);
        QTRY_COMPARE_WITH_TIMEOUT(DraggedId(), id, TIMEOUT_MS);
    }

    QString DraggedId() {
        return Panel()->property("dragRef").toMap().value("id").toString();
    }

    bool DraggingNow() {
        return Panel()->property("dragRef").toMap().contains("id");
    }

    // The category that takes the card now; false when none does.
    bool HasDrop() {
        return Panel()->property("dropCategory").typeId() == QMetaType::QString;
    }

    QString DropCategory() {
        return Panel()->property("dropCategory").toString();
    }

    // Whether the drag handler of the list is on (the hover gate).
    bool CardDragEnabled() {
        for (QObject* child : ListView()->findChildren<QObject*>()) {
            if (QByteArray(child->metaObject()->className())
                    .contains("DragHandler")) {
                return child->property("enabled").toBool();
            }
        }
        return false;
    }

    QQuickItem* Ghost() { return Panel()->findChild<QQuickItem*>("dragGhost"); }

    bool GhostShown() { return Ghost() != nullptr && Ghost()->isVisible(); }

    // Where the copy of the card is, in the window.
    QRectF GhostRect() {
        return Ghost()->mapRectToScene(Ghost()->boundingRect());
    }

    // The name of a header, where the window shows it.
    QRectF HeaderNameRect(const QString& category) {
        QQuickItem* name = ViewItem(HeaderRow(category))
                               ->findChild<QQuickItem*>("headerTitle");
        return name->mapRectToScene(name->boundingRect());
    }

    // The ghost is a `panelGap` down and right of the pointer, so that it
    // leaves the row under the pointer, with its name and its ring, in sight.
    void VerifyTheGhostLeavesTheHeaderInSight(const QString& category) {
        QVERIFY(GhostShown());
        QCOMPARE(
            Ghost()->mapToScene(QPointF(0, 0)),
            QPointF(Pointer_ + QPoint(Theme::panelGap(), Theme::panelGap())));
        QVERIFY(!GhostRect().contains(QPointF(Pointer_)));
        const QRectF name = HeaderNameRect(category);
        QVERIFY2(!GhostRect().intersects(name),
                 qPrintable(QStringLiteral("the copy %1 covers the name %2")
                                .arg(QDebug::toString(GhostRect()),
                                     QDebug::toString(name))));
        QVERIFY(Shown(HeaderRow(category), "dropRing"));
    }

    bool Shown(int viewRow, const QString& part) {
        QQuickItem* item = ViewItem(viewRow);
        const auto* found =
            item == nullptr ? nullptr : item->findChild<QQuickItem*>(part);
        return found != nullptr && found->isVisible();
    }

    QString CategoryOf(const QString& id) {
        return StoredDocument()
            .value("categories")
            .toObject()
            .value(KeyOf(id))
            .toString();
    }

    QString TitleOf(const QString& id) {
        return RowText(NumberOf(id), "sessionTitle");
    }

    QString Notice() { return Panel()->property("notice").toString(); }

    // Saves a picture of the window as <case>-<step>.png when
    // ROOST_TEST_SNAPSHOTS names a directory, for a person to look at.
    void Snapshot(const QString& step) {
        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (directory.isEmpty()) {
            return;
        }
        QVERIFY(QDir().mkpath(directory));
        const QString name =
            QStringLiteral("%1-%2.png")
                .arg(QString::fromLatin1(QTest::currentTestFunction()), step);
        QSharedPointer<QQuickItemGrabResult> result =
            Window()->contentItem()->grabToImage();
        QVERIFY(!result.isNull());
        QSignalSpy ready(result.data(), &QQuickItemGrabResult::ready);
        QVERIFY(ready.wait(TIMEOUT_MS) || !ready.isEmpty());
        QVERIFY(result->saveToFile(QDir(directory).filePath(name)));
    }

    // The line of a failure under the list, "" when there is none.
    QString Failure() {
        const QQuickItem* line =
            Panel()->findChild<QQuickItem*>("sessionsError");
        return line != nullptr && line->isVisible()
                   ? line->property("text").toString()
                   : QString();
    }

    // As a plugin asks: a refresh of the list from roostd, which resets the
    // model of the sessions.
    void RefreshTheList() {
        QQmlExpression refresh(QQmlEngine::contextForObject(Panel()), Panel(),
                               "Roost.sessions.refresh()");
        refresh.evaluate();
        QVERIFY2(!refresh.hasError(), qPrintable(refresh.error().toString()));
    }

    // The category of a session changed by something else than the drag.
    void SetCategoryFromOutside(const QString& id, const QString& category) {
        QQmlExpression set(
            QQmlEngine::contextForObject(Panel()), Panel(),
            QStringLiteral("sessionsList.setCategory({\"agent\": \"claude\", "
                           "\"id\": \"%1\"}, \"%2\")")
                .arg(id, category));
        set.evaluate();
        QVERIFY2(!set.hasError(), qPrintable(set.error().toString()));
    }

    // Nothing was written and nothing was said: the end of a drag that was
    // cut short.
    void VerifyNothingMoved() {
        WAIT_FOR_EFFECTS();
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        QVERIFY(!HasDrop());
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
        QCOMPARE(CategoryOf(BETA), QString("Ops"));
        QCOMPARE(CategoryOf(GAMMA), QString("Ops"));
        QCOMPARE(CategoryOf(DELTA), QString());
        QCOMPARE(Notice(), QString());
        QCOMPARE(Failure(), QString());
    }

private slots:
    void init() { Prepare(); }

    void cleanup() { Teardown(); }

    // Down on a card, over the header of another category: the copy of the
    // card follows the pointer, the source row is dimmed, the category under
    // the pointer is tinted (header and rows) and the own one is not; up: the
    // category is stored, the notice says where the card went and is
    // announced.
    void ACardDroppedOnAHeaderMovesToItsCategory() {
        const roost::testing::Announcements announced;
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString title = TitleOf(ALPHA);

        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_VERIFY_WITH_TIMEOUT(GhostShown(), TIMEOUT_MS);
        QCOMPARE(Ghost()
                     ->findChild<QQuickItem*>("dragGhostTitle")
                     ->property("text")
                     .toString(),
                 title);
        VerifyTheGhostLeavesTheHeaderInSight("Ops");
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(HasDrop());
        QCOMPARE(DropCategory(), QString("Ops"));
        QCOMPARE(RowItem(0)->opacity(), 0.4);
        QVERIFY(Shown(HeaderRow("Ops"), "dropTint"));
        QVERIFY(ViewItem(HeaderRow("Ops"))
                    ->findChild<QQuickItem*>("dropTint")
                    ->opacity() < 1);
        QVERIFY(Shown(HeaderRow("Ops"), "dropRing"));
        QVERIFY(Shown(ViewRow(1), "dropTint"));
        QVERIFY(Shown(ViewRow(2), "dropTint"));
        QVERIFY(!Shown(HeaderRow("Dev"), "dropTint"));
        QVERIFY(!Shown(ViewRow(0), "dropTint"));
        QVERIFY(!Shown(HeaderRow(""), "dropTint"));
        QCOMPARE(RowItem(1)->opacity(), 1.0);
        Snapshot("1-over-a-header");

        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString("Ops"),
                                  TIMEOUT_MS);
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        QCOMPARE(RowItem(0)->opacity(), 1.0);
        QCOMPARE(CategoryOf(BETA), QString("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Notice(), QStringLiteral("\"%1\" moved to Ops").arg(title),
            TIMEOUT_MS);
        QVERIFY(announced.Texts().contains(Notice()));
        QCOMPARE(announced.PolitenessOf(Notice()),
                 QAccessible::AnnouncementPoliteness::Polite);
        // The Dev category is empty and gone; the list regrouped.
        QTRY_COMPARE_WITH_TIMEOUT(Kinds(),
                                  (QStringList{"header", "session", "session",
                                               "session", "header", "session"}),
                                  TIMEOUT_MS);
    }

    // A row of a category takes the card as its header does.
    void ACardDroppedOnARowOfACategoryMovesToIt() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }

        DRAG_OVER(DELTA, CenterOfSession(GAMMA));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);
        QVERIFY(Shown(HeaderRow("Ops"), "dropTint"));
        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(DELTA), QString("Ops"),
                                  TIMEOUT_MS);
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
    }

    // Uncategorized takes a card as a category does, and the card loses its
    // category.
    void ACardDroppedOnUncategorizedClearsItsCategory() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QCOMPARE(CategoryOf(BETA), QString("Ops"));
        const QString title = TitleOf(BETA);

        DRAG_OVER(BETA, CenterOfHeader(""));
        QTRY_VERIFY_WITH_TIMEOUT(HasDrop() && DropCategory().isEmpty(),
                                 TIMEOUT_MS);
        QVERIFY(Shown(HeaderRow(""), "dropTint"));
        Release();

        QTRY_VERIFY_WITH_TIMEOUT(!StoredDocument()
                                      .value("categories")
                                      .toObject()
                                      .contains(KeyOf(BETA)),
                                 TIMEOUT_MS);
        QCOMPARE(CategoryOf(GAMMA), QString("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Notice(),
            QStringLiteral("\"%1\" moved to Uncategorized").arg(title),
            TIMEOUT_MS);
    }

    // The header of a folded category takes a card, the category stays folded
    // and the notice says where the card went, since its row is not shown.
    void ACardDroppedOnAFoldedHeaderLeavesTheCategoryFolded() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier,
                          CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(
            Kinds(),
            (QStringList{"header", "session", "header", "header", "session"}),
            TIMEOUT_MS);
        QVERIFY(Role(HeaderRow("Ops"), "folded").toBool());
        const QString title = TitleOf(ALPHA);

        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);
        QVERIFY(Shown(HeaderRow("Ops"), "dropRing"));
        VerifyTheGhostLeavesTheHeaderInSight("Ops");
        if (QTest::currentTestFailed()) {
            return;
        }
        Snapshot("1-over-a-folded-header");
        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString("Ops"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(
            Notice(), QStringLiteral("\"%1\" moved to Ops (folded)").arg(title),
            TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Role(HeaderRow("Ops"), "count").toInt(), 3,
                                  TIMEOUT_MS);
        QVERIFY(Role(HeaderRow("Ops"), "folded").toBool());
        QCOMPARE(Kinds(), (QStringList{"header", "header", "session"}));
    }

    // Esc during the drag ends it with nothing written, whatever is under the
    // pointer when the button goes up.
    void EscCancelsTheDrag() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }

        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        QTest::keyClick(Window(), Qt::Key_Escape);

        QVERIFY(!DraggingNow());
        QVERIFY(!HasDrop());
        QVERIFY(!GhostShown());
        QVERIFY(!Shown(HeaderRow("Ops"), "dropTint"));
        QCOMPARE(RowItem(0)->opacity(), 1.0);
        // Moved on and let go over the header: still nothing.
        MoveTo(CenterOfSession(GAMMA));
        Release();
        WAIT_FOR_EFFECTS();
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
        QCOMPARE(Notice(), QString());
        QVERIFY(!DraggingNow());
    }

    // Dropped on the own category, or outside the rows, nothing is written
    // and nothing is tinted.
    void ACardDroppedOnItsOwnCategoryOrOutsideWritesNothing() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }

        // Over the other card of its own category.
        DRAG_OVER(BETA, CenterOfSession(GAMMA));
        QVERIFY(GhostShown());
        QVERIFY(!HasDrop());
        QVERIFY(!Shown(HeaderRow("Ops"), "dropTint"));
        Release();
        WAIT_FOR_EFFECTS();
        QCOMPARE(CategoryOf(BETA), QString("Ops"));
        QCOMPARE(Notice(), QString());

        // Over its own header, and then outside the list (the head).
        DRAG_OVER(BETA, CenterOfHeader("Ops"));
        QVERIFY(!HasDrop());
        MoveTo(CenterOfHeader("Dev"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Dev"), TIMEOUT_MS);
        const QPoint head = PanelOf(LIST)
                                ->findChild<QQuickItem*>("sessionsHead")
                                ->mapToScene(QPointF(10, 10))
                                .toPoint();
        MoveTo(head);
        QTRY_VERIFY_WITH_TIMEOUT(!HasDrop(), TIMEOUT_MS);
        QVERIFY(GhostShown());
        Release();
        WAIT_FOR_EFFECTS();
        QCOMPARE(CategoryOf(BETA), QString("Ops"));
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
        QCOMPARE(Notice(), QString());
        QVERIFY(!DraggingNow());
    }

    // A click selects and opens the row as before; a drag does not: the card
    // that was dragged is not the selected session.
    void AClickStillSelectsAndADragDoesNot() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }

        TapRow(2);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), GAMMA, TIMEOUT_MS);
        QVERIFY(!DraggingNow());

        DRAG_OVER(BETA, CenterOfHeader(""));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString(), TIMEOUT_MS);
        QVERIFY(HasDrop());
        Release();
        QTRY_VERIFY_WITH_TIMEOUT(CategoryOf(BETA).isEmpty(), TIMEOUT_MS);
        QCOMPARE(SelectedId(), GAMMA);
    }

    // The archive takes no drag, where the same gesture drags in the list.
    void TheArchiveTakesNoDrag() {
        FailOnWarnings();
        QVERIFY(Seed({{"categories", QJsonObject{{KeyOf(GAMMA), "Ops"},
                                                 {KeyOf(DELTA), "Dev"}}},
                      {"archived", QJsonArray{KeyOf(GAMMA), KeyOf(DELTA)}}}));
        Boot(2);
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForThePanelToStopWriting();
        QCOMPARE(Ids(), (QStringList{ALPHA, BETA}));
        QTRY_VERIFY_WITH_TIMEOUT(ViewItem(0) != nullptr, TIMEOUT_MS);

        // The list: the gesture drags (control).
        DRAG_OVER(ALPHA, CenterOfViewRow(2));
        QVERIFY(GhostShown());
        QTest::keyClick(Window(), Qt::Key_Escape);
        Release();
        QVERIFY(!DraggingNow());

        PressListCommand(Qt::Key_V);
        QTRY_COMPARE_WITH_TIMEOUT(Ids(), (QStringList{DELTA, GAMMA}),
                                  TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            ViewItem(0) != nullptr && ViewItem(2) != nullptr, TIMEOUT_MS);
        QCOMPARE(Kinds(),
                 (QStringList{"header", "session", "header", "session"}));

        Press(CenterOfSession(DELTA));
        MoveTo(CenterOfSession(GAMMA));
        MoveTo(CenterOfViewRow(2));
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        Release();
        WAIT_FOR_EFFECTS();
        QCOMPARE(CategoryOf(DELTA), QString("Dev"));
        QCOMPARE(CategoryOf(GAMMA), QString("Ops"));
        QCOMPARE(Notice(), QString());
    }

    // A flat order has no category to drop on: the card under the pointer
    // would name its own, so the gesture drags nothing.
    void AFlatListTakesNoDrag() {
        FailOnWarnings();
        QVERIFY(
            Seed({{"categories",
                   QJsonObject{{KeyOf(GAMMA), "Ops"}, {KeyOf(DELTA), "Dev"}}},
                  {"view",
                   QJsonObject{{"list", QJsonObject{{"sort", "recent"}}}}}}));
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForThePanelToStopWriting();
        QCOMPARE(Ids(), (QStringList{DELTA, GAMMA, BETA, ALPHA}));
        QTRY_VERIFY_WITH_TIMEOUT(ViewItem(3) != nullptr, TIMEOUT_MS);
        QCOMPARE(Kinds(),
                 (QStringList{"session", "session", "session", "session"}));

        Press(CenterOfSession(ALPHA));
        MoveTo(CenterOfSession(DELTA));
        MoveTo(CenterOfViewRow(0));
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        Release();
        WAIT_FOR_EFFECTS();
        QVERIFY(CategoryOf(ALPHA).isEmpty());
        QCOMPARE(CategoryOf(DELTA), QString("Dev"));
        QCOMPARE(Notice(), QString());
    }

    // A drop while the list is being replaced is refused with a notice, not
    // lost without a word and not written.
    void ADropWhileTheListIsBeingReplacedIsRefused() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }

        const roost::testing::Announcements announced;
        const QString title = TitleOf(ALPHA);
        const QString refusal =
            QStringLiteral("The list is updating: \"%1\" was not moved")
                .arg(title);
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);
        // `resetting` is what the panel sets between the start of a reset of
        // the model and its settle (a reset settles in a deferred call, too
        // soon for a release to meet it): the flag is put by hand, and the
        // reset itself is the case below.
        QVERIFY(Panel()->setProperty("resetting", true));
        QTest::ignoreMessage(
            QtWarningMsg, QString("sessions: " + refusal).toUtf8().constData());
        Release();

        // An error, as the panel says the others: its line, announced at once.
        QCOMPARE(Failure(), refusal);
        QVERIFY(announced.Texts().contains(refusal));
        QCOMPARE(announced.PolitenessOf(refusal),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QCOMPARE(Notice(), QString());
        QVERIFY(Panel()->setProperty("resetting", false));
        WAIT_FOR_EFFECTS();
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
        QVERIFY(!DraggingNow());

        // And a drag does not begin while it is.
        QVERIFY(Panel()->setProperty("resetting", true));
        Press(CenterOfSession(ALPHA));
        MoveTo(CenterOfHeader("Ops"));
        QVERIFY(!DraggingNow());
        Release();
        QVERIFY(Panel()->setProperty("resetting", false));
    }

    // Near the edge of a list that scrolls, the drag scrolls it, and the drop
    // lands on what the pointer is over then, the card's own row long gone
    // from the view.
    void TheListScrollsWhileACardIsDraggedNearItsEdge() {
        FailOnWarnings();
        const QString last =
            QStringLiteral("bg-%1").arg(COUNT_MANY - 1, 8, 16, QChar('0'));
        QVERIFY(Seed({{"categories", QJsonObject{{KeyOf(last), "Ops"}}}}));
        Boot(COUNT_MANY, MANY_CLAUDE.toUtf8().constData());
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForThePanelToStopWriting();
        QQuickItem* list = ListView();
        QTRY_VERIFY_WITH_TIMEOUT(ViewItem(3) != nullptr, TIMEOUT_MS);
        QCOMPARE(Role(0, "category").toString(), QString("Ops"));
        QVERIFY(list->property("contentHeight").toReal() > list->height());
        const auto contentY = [&] {
            return list->property("contentY").toReal();
        };
        const QPointF origin = list->mapToScene(QPointF(0, 0));
        const int x = static_cast<int>(origin.x() + list->width() / 2);

        const QString dragged = Role(3, "id").toString();
        const QString other = Role(4, "id").toString();
        QVERIFY(!dragged.isEmpty() && !other.isEmpty());
        Press(CenterOfViewRow(3));
        MoveTo(QPoint(x, static_cast<int>(origin.y() + list->height() - 2)));
        QTRY_COMPARE_WITH_TIMEOUT(DraggedId(), dragged, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(contentY() > list->height(), TIMEOUT_MS);
        // The source row has scrolled out and its delegate may be gone.
        MoveTo(QPoint(x, static_cast<int>(origin.y() + 2)));
        QTRY_COMPARE_WITH_TIMEOUT(contentY(), 0.0, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);
        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(dragged), QString("Ops"),
                                  TIMEOUT_MS);
        QCOMPARE(CategoryOf(other), QString());
    }

    // A reset of the model of the sessions during the drag (the list asked of
    // roostd again): the drag outlives the rows it was made of, and the drop
    // after it moves the card.
    void ADragSurvivesAResetOfTheList() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        QSignalSpy reset(Singleton_->sessions(),
                         &QAbstractItemModel::modelReset);
        RefreshTheList();
        QTRY_COMPARE_WITH_TIMEOUT(reset.count(), 1, TIMEOUT_MS);
        WaitUntilSettled();
        QVERIFY(DraggingNow());
        QTRY_VERIFY_WITH_TIMEOUT(ViewItem(0) != nullptr, TIMEOUT_MS);
        QCOMPARE(RowItem(0)->opacity(), 0.4);
        QCOMPARE(DropCategory(), QString("Ops"));

        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString("Ops"),
                                  TIMEOUT_MS);
        QCOMPARE(Failure(), QString());
    }

    // The window loses the focus with the button down (another window, the
    // system): the drag is cut short and the release that follows writes
    // nothing.
    void ADeactivatedWindowCutsTheDragShort() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(QTest::qWaitForWindowActive(Window()));
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        QWindow other;
        other.resize(100, 100);
        other.show();
        QVERIFY(QTest::qWaitForWindowExposed(&other));
        other.requestActivate();
        QVERIFY(QTest::qWaitForWindowActive(&other));
        QVERIFY(!Window()->isActive());

        QTRY_VERIFY_WITH_TIMEOUT(!DraggingNow(), TIMEOUT_MS);
        Release();
        VerifyNothingMoved();
    }

    // The grab goes to another item in the middle of the drag (a cancel of the
    // exclusive grab, not a release): the drag is cut short, nothing is
    // written, and the release that follows writes nothing.
    void AGrabTakenByAnotherItemCutsTheDragShort() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        auto* item = new QQuickItem(Window()->contentItem());
        item->setSize(QSizeF(10, 10));
        GrabThief thief(item);
        Window()->installEventFilter(&thief);
        MoveTo(CenterOfSession(GAMMA));
        Window()->removeEventFilter(&thief);
        QVERIFY(thief.Stole());

        QTRY_VERIFY_WITH_TIMEOUT(!DraggingNow(), TIMEOUT_MS);
        Release();
        VerifyNothingMoved();
    }

    // The names of the grab transitions and of the state of a released point
    // resolve in QML, to the numbers of Qt: a name that did not (`undefined`)
    // would match nothing, and a drag would never end.
    void TheGrabNamesOfTheDragResolveInQml() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQmlExpression names(
            QQmlEngine::contextForObject(Panel()), Panel(),
            QStringLiteral("[PointerDevice.UngrabExclusive, "
                           "PointerDevice.CancelGrabExclusive, "
                           "EventPoint.Released]"));
        const QVariantList values = names.evaluate().toList();
        QVERIFY2(!names.hasError(), qPrintable(names.error().toString()));
        QCOMPARE(values,
                 (QVariantList{int(QPointingDevice::UngrabExclusive),
                               int(QPointingDevice::CancelGrabExclusive),
                               int(QEventPoint::State::Released)}));
        QCOMPARE(values, (QVariantList{0x20, 0x30, 0x08}));
    }

    // One big move off the card straight onto another category, and the
    // button up at once: the drop is where the pointer is, not where it
    // went down.
    void AQuickMoveAndReleaseDropsWhereThePointerIs() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        Press(CenterOfSession(ALPHA));
        const QPoint to = CenterOfHeader("Ops");
        Pointer_ = to;
        QTest::mouseMove(Window(), to);
        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString("Ops"),
                                  TIMEOUT_MS);
        QVERIFY(!DraggingNow());
    }

    // The gap between two rows belongs to the row below it: the drop in the
    // gap above the header of Uncategorized goes to Uncategorized.
    void ACardDroppedInTheGapBetweenRowsTakesTheRowBelow() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* above = ViewItem(4);
        QQuickItem* below = ViewItem(5);
        QVERIFY(above != nullptr && below != nullptr);
        const QPointF bottom =
            above->mapToScene(QPointF(above->width() / 2, above->height()));
        const QPoint gap = (bottom + QPointF(0, 1)).toPoint();
        QVERIFY(gap.y() < below->mapToScene(QPointF(0, 0)).y());

        DRAG_OVER(ALPHA, gap);
        QTRY_VERIFY_WITH_TIMEOUT(HasDrop(), TIMEOUT_MS);
        QCOMPARE(DropCategory(), QString());
        Release();

        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString(), TIMEOUT_MS);
        QVERIFY(Notice().contains("Uncategorized"));
    }

    // Help, the prompt or the question opens in the middle of a drag, and the
    // release that follows writes nothing.
    void HelpAQuestionAndThePromptOpenedDuringADragCutItShort() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        struct Opening {
            Qt::Key Key;
            std::function<bool()> Open;
        };
        const std::vector<Opening> openings{
            {Qt::Key_Question,
             [this] { return Panel()->property("helpOpen").toBool(); }},
            {Qt::Key_E,
             [this] {
                 return !Panel()->property("promptKind").toString().isEmpty();
             }},
            {Qt::Key_D, [this] {
                 const auto* dialog =
                     Panel()->findChild<QObject*>("sessionsQuestionDialog");
                 return dialog != nullptr &&
                        dialog->property("visible").toBool();
             }}};
        for (const Opening& opening : openings) {
            WaitUntilSettled();
            WaitForTheFooterToEmpty();
            if (QTest::currentTestFailed()) {
                return;
            }
            QTest::keyClick(Window(), Qt::Key_Down);
            DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
            QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"),
                                      TIMEOUT_MS);
            PressListCommand(opening.Key);
            QTRY_VERIFY_WITH_TIMEOUT(opening.Open(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(!DraggingNow(), TIMEOUT_MS);
            Release();
            WAIT_FOR_EFFECTS();
            QVERIFY(opening.Open());
            QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
            QCOMPARE(Notice(), QString());
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!opening.Open(), TIMEOUT_MS);
        }
        VerifyNothingMoved();
    }

    // A touch screen does not drag a card: the touch keeps flicking the list.
    // The mouse rests on the card first, so that the hover gate of the handler
    // is on: only the devices the handler accepts keep the touch out.
    void ATouchDoesNotDrag() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        QPointingDevice* touch = QTest::createTouchDevice();
        const QPoint from = CenterOfSession(ALPHA);
        QTest::mouseMove(Window(), from);
        QTRY_VERIFY_WITH_TIMEOUT(CardDragEnabled(), TIMEOUT_MS);
        const QPoint to = CenterOfHeader("Ops");
        QTest::touchEvent(Window(), touch).press(0, from, Window());
        for (int step = 1; step <= 10; ++step) {
            QTest::touchEvent(Window(), touch)
                .move(0, from + (to - from) * step / 10, Window());
        }
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        QTest::touchEvent(Window(), touch).release(0, to, Window());
        VerifyNothingMoved();
    }

    // The press on a header or in a gap starts no drag and does not hold the
    // grab: the list scrolls under the mouse as it did.
    void APressOnAHeaderLeavesTheListToScroll() {
        FailOnWarnings();
        const QString last =
            QStringLiteral("bg-%1").arg(COUNT_MANY - 1, 8, 16, QChar('0'));
        QVERIFY(Seed({{"categories", QJsonObject{{KeyOf(last), "Ops"}}}}));
        Boot(COUNT_MANY, MANY_CLAUDE.toUtf8().constData());
        if (QTest::currentTestFailed()) {
            return;
        }
        WaitForThePanelToStopWriting();
        QQuickItem* list = ListView();
        QTRY_VERIFY_WITH_TIMEOUT(ViewItem(0) != nullptr, TIMEOUT_MS);
        QCOMPARE(Role(0, "kind").toString(), QString("header"));
        QCOMPARE(list->property("contentY").toReal(), 0.0);

        Press(CenterOfViewRow(0));
        MoveTo(Pointer_ - QPoint(0, 120));
        QVERIFY(!DraggingNow());
        QVERIFY(!GhostShown());
        QTRY_VERIFY_WITH_TIMEOUT(list->property("contentY").toReal() > 0,
                                 TIMEOUT_MS);
        Release();
        WAIT_FOR_EFFECTS();
        QVERIFY(!DraggingNow());
        QCOMPARE(Notice(), QString());
    }

    // The tint of the target category is faint: the open row and the cursor
    // row of the category keep their ground in sight under it.
    void TheTintLeavesTheGroundOfTheRowsInSight() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        TapRow(2);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), GAMMA, TIMEOUT_MS);

        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        QQuickItem* row = RowItem(2);
        QQuickItem* tint = row->findChild<QQuickItem*>("dropTint");
        QVERIFY(tint != nullptr && tint->isVisible());
        QVERIFY(tint->opacity() < 1);
        QVERIFY(row->findChild<QQuickItem*>("rowBackground")->isVisible());
        Snapshot("1-over-the-open-row");
        QTest::keyClick(Window(), Qt::Key_Escape);
        Release();
    }

    // The session is gone when the button goes up: the drop is refused with a
    // line that says so, not lost.
    void ASessionGoneDuringTheDragIsSaidSo() {
        const roost::testing::Announcements announced;
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        const QString title = TitleOf(ALPHA);
        const QString refusal =
            QStringLiteral("\"%1\" is gone: it was not moved").arg(title);
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        QVERIFY(ListWithout({ALPHA}));
        RefreshTheList();
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 3, TIMEOUT_MS);
        WaitUntilSettled();
        QVERIFY(DraggingNow());
        QTest::ignoreMessage(
            QtWarningMsg, QString("sessions: " + refusal).toUtf8().constData());
        Release();

        QCOMPARE(Failure(), refusal);
        QVERIFY(announced.Texts().contains(refusal));
        QCOMPARE(announced.PolitenessOf(refusal),
                 QAccessible::AnnouncementPoliteness::Assertive);
        QVERIFY(!DraggingNow());
        QCOMPARE(CategoryOf(ALPHA), QString("Dev"));
    }

    // The category of the dragged session changes from outside during the
    // drag, to the one under the pointer: it is its own category now, the
    // drop takes nothing and the notice does not say it moved.
    void ACategoryChangedFromOutsideIsNotATarget() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTRY_COMPARE_WITH_TIMEOUT(DropCategory(), QString("Ops"), TIMEOUT_MS);

        SetCategoryFromOutside(ALPHA, "Ops");
        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(ALPHA), QString("Ops"),
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Kinds(),
                                  (QStringList{"header", "session", "session",
                                               "session", "header", "session"}),
                                  TIMEOUT_MS);
        WaitUntilSettled();
        Release();

        WAIT_FOR_EFFECTS();
        QCOMPARE(Notice(), QString());
        QCOMPARE(Failure(), QString());
        QCOMPARE(CategoryOf(ALPHA), QString("Ops"));
        QVERIFY(!DraggingNow());
    }

    // What takes the keyboard (help, a question, the prompt) takes no drag.
    void HelpAQuestionAndThePromptTakeNoDrag() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        struct Opening {
            Qt::Key Key;
            std::function<bool()> Open;
        };
        const std::vector<Opening> openings{
            {Qt::Key_Question,
             [this] { return Panel()->property("helpOpen").toBool(); }},
            {Qt::Key_E,
             [this] {
                 return !Panel()->property("promptKind").toString().isEmpty();
             }},
            {Qt::Key_D, [this] {
                 const auto* dialog =
                     Panel()->findChild<QObject*>("sessionsQuestionDialog");
                 return dialog != nullptr &&
                        dialog->property("visible").toBool();
             }}};
        for (const Opening& opening : openings) {
            QTest::keyClick(Window(), Qt::Key_Down);
            PressListCommand(opening.Key);
            QTRY_VERIFY_WITH_TIMEOUT(opening.Open(), TIMEOUT_MS);
            Press(CenterOfSession(ALPHA));
            MoveTo(CenterOfHeader("Ops"));
            QVERIFY(!DraggingNow());
            Release();
            QTest::keyClick(Window(), Qt::Key_Escape);
            QTRY_VERIFY_WITH_TIMEOUT(!opening.Open(), TIMEOUT_MS);
        }
        VerifyNothingMoved();
    }

    // The keyboard and the double click work as before right after a drag,
    // dropped or cut short.
    void KeysAndADoubleClickWorkAfterADrag() {
        BootGrouped();
        if (QTest::currentTestFailed()) {
            return;
        }
        DRAG_OVER(ALPHA, CenterOfHeader("Ops"));
        QTest::keyClick(Window(), Qt::Key_Escape);
        Release();
        VerifyNothingMoved();

        const int before = Cursor();
        Press(Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), before + 1, TIMEOUT_MS);

        DRAG_OVER(DELTA, CenterOfHeader("Ops"));
        Release();
        QTRY_COMPARE_WITH_TIMEOUT(CategoryOf(DELTA), QString("Ops"),
                                  TIMEOUT_MS);
        const int after = Cursor();
        Press(Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(Cursor(), after - 1, TIMEOUT_MS);

        const QPoint at = CenterOfSession(BETA);
        QTest::mouseDClick(Window(), Qt::LeftButton, Qt::NoModifier, at);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QVERIFY(!DraggingNow());
    }
};

QTEST_MAIN(SessionsDragTest)
#include "sessions_drag_test.moc"
