// The field of the palette in the top strip of the window (CommandCenter.qml)
// and the palette it opens (CommandPalette.qml): the real window with the
// built-in plugins `sessions` and `terminal`, the real roostd and the real
// Claude plugin behind a fake `claude` (four sessions). The field is clicked
// with the mouse and the key of shell.palette is pressed through the window;
// the text is typed through the window too. A session that Enter opens is
// seen where it lands: the output `selected` of the list and the status of the
// terminal. HOME, ROOST_SOCKET and ROOST_CONFIG are temporary.

#include <QAccessible>
#include <QDir>
#include <QFontMetricsF>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QSignalSpy>
#include <QTest>

#include <algorithm>
#include <cmath>
#include <optional>

#include "helpers/layout_window.hpp"
#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"
#include "roost/title_bar.hpp"

using namespace roost;
using namespace roost::testing;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

namespace {

// Qt's Control is Command on macOS, so the same two modifiers are the key of
// the palette on both platforms: Cmd+Shift+P and Ctrl+Shift+P.
constexpr Qt::KeyboardModifiers PALETTE_MODIFIERS =
    Qt::ControlModifier | Qt::ShiftModifier;

}  // namespace

class CommandCenterTest : public LayoutWindow {
    Q_OBJECT

private:
    QObject* Palette() { return Root()->findChild<QObject*>("commandPalette"); }

    bool IsOpen() { return Palette()->property("visible").toBool(); }

    QQuickItem* Field() {
        return Palette()->findChild<QQuickItem*>("paletteField");
    }

    QString FieldText() { return Field()->property("text").toString(); }

    // The field of the top strip.
    QQuickItem* Strip() {
        return Root()->findChild<QQuickItem*>("commandCenter");
    }

    // The item with the objectName among the visual descendants of `item`.
    static QQuickItem* Descendant(QQuickItem* item, const QString& name) {
        for (QQuickItem* child : item->childItems()) {
            if (child->objectName() == name) {
                return child;
            }
            if (QQuickItem* found = Descendant(child, name)) {
                return found;
            }
        }
        return nullptr;
    }

    QQuickItem* PaletteItem(const QString& name) {
        return Descendant(
            Palette()->property("contentItem").value<QQuickItem*>(), name);
    }

    // Saves a picture of the window as <case>-<step>.png when asked to
    // (ROOST_TEST_SNAPSHOTS), as palette_test does.
    void Snapshot(const QString& step) {
        const QString directory = qEnvironmentVariable("ROOST_TEST_SNAPSHOTS");
        if (directory.isEmpty()) {
            return;
        }
        QVERIFY(QDir().mkpath(directory));
        const QString name =
            QStringLiteral("%1-%2.png")
                .arg(QString::fromLatin1(QTest::currentTestFunction()), step);
        // The content item, not the window: grabWindow distorts the terminal
        // in the offscreen platform.
        QSharedPointer<QQuickItemGrabResult> result =
            Window()->contentItem()->grabToImage();
        QVERIFY(!result.isNull());
        QSignalSpy ready(result.data(), &QQuickItemGrabResult::ready);
        QVERIFY(ready.wait(TIMEOUT_MS) || !ready.isEmpty());
        QVERIFY(result->saveToFile(QDir(directory).filePath(name)));
    }

    // The mouse on the field of the strip.
    void ClickTheField() {
        QQuickItem* const strip = Strip();
        QVERIFY(strip != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(strip->isVisible() && strip->width() > 0,
                                 TIMEOUT_MS);
        QTest::mouseClick(
            Window(), Qt::LeftButton, Qt::NoModifier,
            strip->mapToScene(QPointF(strip->width() / 2, strip->height() / 2))
                .toPoint());
    }

    // Typed through the window, as a user does; the field has the keyboard.
    void Type(const QString& text) {
        const QString before = FieldText();
        for (const QChar letter : text) {
            QTest::keyClick(Window(), letter.toLatin1());
        }
        QCOMPARE(FieldText(), before + text);
    }

    // The titles of the rows in view, as the delegates show them.
    QStringList RowTitles() {
        QStringList titles;
        QQuickItem* const list = PaletteItem("paletteList");
        if (list == nullptr) {
            return titles;
        }
        const auto* view = list->property("contentItem").value<QQuickItem*>();
        for (QQuickItem* delegate : view->childItems()) {
            if (delegate->objectName() != "paletteRow") {
                continue;
            }
            const QQuickItem* title = Descendant(delegate, "paletteTitle");
            titles.append(title == nullptr
                              ? QString()
                              : title->property("text").toString());
        }
        return titles;
    }

    int RowCount() {
        return PaletteItem("paletteList")->property("count").toInt();
    }

    // The delegates of the rows in view, in order.
    QList<QQuickItem*> RowItems() {
        QList<QQuickItem*> rows;
        QQuickItem* const list = PaletteItem("paletteList");
        if (list == nullptr) {
            return rows;
        }
        const auto* view = list->property("contentItem").value<QQuickItem*>();
        for (QQuickItem* delegate : view->childItems()) {
            if (delegate->objectName() == "paletteRow") {
                rows.append(delegate);
            }
        }
        return rows;
    }

    // The text of the part of each row in view (paletteTitle, paletteKey, ...).
    QStringList RowTexts(const QString& part) {
        QStringList texts;
        for (QQuickItem* row : RowItems()) {
            const QQuickItem* label = Descendant(row, part);
            texts.append(label == nullptr ? QString()
                                          : label->property("text").toString());
        }
        return texts;
    }

    // The titles of all the rows of the sessions, in view or not, sorted: the
    // list groups its sessions, the palette keeps the order of the source.
    QStringList SortedTitles() {
        QStringList titles;
        const auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteSessions");
        if (model == nullptr) {
            return titles;
        }
        const int role = model->roleNames().key("title", -1);
        for (int row = 0; row < model->rowCount(); ++row) {
            titles.append(model->data(model->index(row, 0), role).toString());
        }
        titles.sort();
        return titles;
    }

    // What the user does to a session in the list: its name, its archive.
    void Rename(const QString& id, const QString& name) {
        QVERIFY(QMetaObject::invokeMethod(
            List(), "rename",
            Q_ARG(QVariant,
                  QVariant(QVariantMap{{"agent", "claude"}, {"id", id}})),
            Q_ARG(QString, name)));
    }

    void Archive(const QString& id, bool archived) {
        QVERIFY(QMetaObject::invokeMethod(
            List(), "setArchived",
            Q_ARG(QVariant,
                  QVariant(QVariantMap{{"agent", "claude"}, {"id", id}})),
            Q_ARG(bool, archived)));
    }

    // The titles of the sessions that the list shows now, in its order.
    QStringList ListTitles() {
        QStringList titles;
        for (const int row : SessionRows()) {
            titles.append(Role(row, "title").toString());
        }
        return titles;
    }

    // The palette opened by a click on the field, with `text` typed.
    void OpenWith(const QString& text) {
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        if (!text.isEmpty()) {
            Type(text);
        }
    }

    void Close() {
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
    }

    QQuickItem* Bar() { return Root()->findChild<QQuickItem*>("toolBar"); }

    QQuickItem* Buttons() {
        return Root()->findChild<QQuickItem*>("toolButtons");
    }

    static QRectF SceneRect(const QQuickItem* item) {
        return item->mapRectToScene(
            QRectF(0, 0, item->width(), item->height()));
    }

    // The window `width` wide, and the strip laid out for it.
    void ResizeTo(int width) {
        Window()->resize(width, Window()->height());
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Bar()->width()), width,
                                  TIMEOUT_MS);
        // The strip follows the width in the same pass: its row is laid out
        // when the bar has its width, so one turn of the loop settles it.
        QTest::qWait(0);
    }

    // The least width of the window, once it holds. The minimum is a binding
    // to the layout, and the layout answers to the width it is given (the
    // metrics of a platform put the panels a few px wider when the window is
    // narrow: 426 became 430 on Linux), so a minimum read before the window
    // went down to it is not the least. Narrows the window to the minimum it
    // reports until the strip has that width and the minimum has stopped.
    int SettleLeastWidth() {
        int least = Window()->minimumWidth();
        const bool settled = QTest::qWaitFor(
            [&] {
                Window()->resize(Window()->minimumWidth(), Window()->height());
                least = Window()->minimumWidth();
                return static_cast<int>(Bar()->width()) == least;
            },
            TIMEOUT_MS);
        return settled ? least : -1;
    }

    // A layout of terminals only, side by side (`count` of them, 1 or 2).
    static Layout TerminalsOnly(int count = 2) {
        Layout layout;
        layout.Root.Kind = ELayoutNodeKind::Split;
        layout.Root.Horizontal = true;
        for (const QString& instance : QStringList{"t1", "t2"}.mid(0, count)) {
            LayoutNode leaf;
            leaf.Instance = instance;
            leaf.Panel = TERMINAL;
            layout.Root.Children.push_back(std::move(leaf));
            layout.Root.Sizes.push_back(LayoutSize::Rest());
        }
        return layout;
    }

    // Two lists, each with the terminal it feeds, one above the other.
    static Layout TwoPairs() {
        return Stacked({Pair("list", "terminal"), Pair("list2", "terminal2")});
    }

    std::optional<ScopedEnv> Home_;
    std::optional<ScopedEnv> Socket_;
    std::optional<ScopedEnv> Config_;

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

    // The field is in the middle of the top strip, a control of the window
    // that has a name for the reader of the screen and takes the keyboard by
    // Tab and wears the ring then, and not by a click.
    void TheFieldIsInTheMiddleOfTheTopStripWithAName() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const strip = Strip();
        QVERIFY(strip != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(strip->isVisible() && strip->width() > 0,
                                 TIMEOUT_MS);
        const QQuickItem* const bar = Root()->findChild<QQuickItem*>("toolBar");
        QVERIFY(bar != nullptr && bar->isVisible());
        const QRectF field = strip->mapRectToScene(
            QRectF(0, 0, strip->width(), strip->height()));
        const QRectF top =
            bar->mapRectToScene(QRectF(0, 0, bar->width(), bar->height()));
        QVERIFY(top.contains(field));
        QVERIFY2(std::abs(field.center().x() - top.center().x()) <= 1,
                 qPrintable(QStringLiteral("field %1 bar %2")
                                .arg(field.center().x())
                                .arg(top.center().x())));
        QCOMPARE(strip->property("text").toString(), "Search sessions");
        QCOMPARE(strip->property("focusPolicy").toInt(),
                 static_cast<int>(Qt::TabFocus));
        QAccessibleInterface* const accessible =
            QAccessible::queryAccessibleInterface(strip);
        QVERIFY(accessible != nullptr);
        QCOMPARE(accessible->text(QAccessible::Name),
                 "Search sessions and commands");
        QCOMPARE(accessible->role(), QAccessible::Button);

        auto* const ring = strip->findChild<QQuickItem*>("focusRing");
        if (ring == nullptr) {
            QFAIL("the field has no focus ring");
        }
        QVERIFY(!ring->isVisible());
        Snapshot("window");
        // Tab reaches it: the strip is the first stop of the window, above the
        // panels (the keyboard starts on no item of the window).
        Window()->contentItem()->forceActiveFocus();
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(strip->hasActiveFocus(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible() && ring->width() > 0,
                                 TIMEOUT_MS);
        Snapshot("ring");
    }

    // The head of the terminal has no button for the palette any more.
    void TheHeadOfTheTerminalHasNoCommandsButton() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const terminal = PanelOf(TERMINAL);
        QVERIFY(terminal != nullptr);
        // The head is the header of the layout, on the slot of the panel.
        QVERIFY(Slot(TERMINAL)->findChild<QQuickItem*>("panelHeader") !=
                nullptr);
        QVERIFY(terminal->findChild<QQuickItem*>("terminalHead") == nullptr);
        QVERIFY(terminal->findChild<QQuickItem*>("commandsButton") == nullptr);
        QVERIFY(Strip() != nullptr);
    }

    // A click on the field and the key of the palette open the same palette:
    // the click with nothing typed (the sessions), the key with ">" (the
    // commands); both leave the keyboard in the same field.
    void AClickAndTheKeyOpenTheSamePalette() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const palette = Palette();
        QVERIFY(palette != nullptr);
        QVERIFY(!IsOpen());

        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(FieldText(), "");
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Sessions");
        QQuickItem* const field = Field();
        Snapshot("sessions");
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);

        Press(Qt::Key_P, PALETTE_MODIFIERS);
        QTRY_VERIFY_WITH_TIMEOUT(IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        QCOMPARE(Palette(), palette);
        QCOMPARE(Field(), field);
        QCOMPARE(FieldText(), ">");
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Commands");
        Snapshot("commands");
    }

    // The palette opens from the field: its input lies over the field of the
    // strip, same rect (+-1 px), at the default width of the window. At the
    // least width the field (144) is narrower than the least card (320), and
    // the window (284) narrower still: the card then takes the window less its
    // margins, and its input is the field's height at the field's top and
    // covers the field.
    void ThePaletteInputLiesOverTheField() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        const int wide = Window()->width();
        const int least = SettleLeastWidth();
        QVERIFY2(least > 0, "the window does not hold its least width");
        for (const int width : {wide, least}) {
            ResizeTo(width);
            if (QTest::currentTestFailed()) {
                return;
            }
            const QString at = QStringLiteral("window %1").arg(width);
            OpenWith("");
            if (QTest::currentTestFailed()) {
                return;
            }
            const QRectF strip = SceneRect(Strip());
            const bool exact = width != least;
            QTRY_VERIFY2_WITH_TIMEOUT(
                [&] {
                    const QRectF input = SceneRect(Field());
                    const bool sameRow =
                        std::abs(input.y() - strip.y()) <= 1 &&
                        std::abs(input.height() - strip.height()) <= 1;
                    if (exact) {
                        return sameRow &&
                               std::abs(input.x() - strip.x()) <= 1 &&
                               std::abs(input.width() - strip.width()) <= 1;
                    }
                    return sameRow && std::abs(input.x() - strip.x()) <= 1 &&
                           input.right() >= strip.right() - 1;
                }(),
                qPrintable(at + QStringLiteral(": the input is not over the "
                                               "field (%1x%2 at %3,%4)")
                                    .arg(Field()->width())
                                    .arg(Field()->height())
                                    .arg(SceneRect(Field()).x())
                                    .arg(SceneRect(Field()).y())),
                TIMEOUT_MS);
            if (exact) {
                // Wider than the card was.
                QVERIFY2(strip.width() > 320, qPrintable(at));
            }
            Snapshot(QStringLiteral("over-w%1").arg(width));
            Close();
        }
    }

    // ">" switches the rows of the sessions to the commands, and taking it
    // away switches them back; the text after ">" filters the commands.
    void AGreaterThanSwitchesToTheCommands() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), Count(), TIMEOUT_MS);
        QVERIFY(RowTitles().contains("Fix the flaky test"));

        Type(">");
        QVERIFY(Palette()->property("commandMode").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(!RowTitles().contains("Fix the flaky test"),
                                 TIMEOUT_MS);
        auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteModel");
        if (model == nullptr) {
            QFAIL("the palette has no model");
        }
        QVERIFY(model->rowCount() > 1);
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), model->rowCount(), TIMEOUT_MS);

        Type("shell.focusList");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 1, TIMEOUT_MS);
        QCOMPARE(model->data(model->index(0, 0), Qt::UserRole + 1).toString(),
                 "shell.focusList");

        for (int i = 0; i < 16; ++i) {
            Press(Qt::Key_Backspace);
        }
        QCOMPARE(FieldText(), "");
        QVERIFY(!Palette()->property("commandMode").toBool());
        QTRY_VERIFY_WITH_TIMEOUT(RowTitles().contains("Fix the flaky test"),
                                 TIMEOUT_MS);
    }

    // A session is found by a part of its title, and Enter opens it: the list
    // selects it and the terminal shows it, with the keyboard in the terminal.
    void ASessionIsFoundByPartOfItsTitleAndOpened() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(SelectedId().isEmpty());
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        Type("review");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Review the PR"},
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Status(), QString("open"), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
    }

    // A text that no session has: no rows, and Enter opens nothing.
    void ATextThatNoSessionHasListsNothing() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        Type("zzz");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 0, TIMEOUT_MS);
        QVERIFY(PaletteItem("paletteEmpty")->isVisible());
        Press(Qt::Key_Return);
        QTest::qWait(100);
        QVERIFY(IsOpen());
        QVERIFY(SelectedId().isEmpty());
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
    }

    // Escape gives the keyboard back to where it was: the terminal, or the
    // list; a click on the field takes none of it away.
    void EscapeReturnsTheKeyboardToWhereItWas() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenRow(1);
        QVERIFY(Terminal()->hasActiveFocus());
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!Terminal()->hasActiveFocus());
        Type("flaky");
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(Terminal()->hasActiveFocus(), TIMEOUT_MS);
        QVERIFY(!ListView()->hasActiveFocus());

        ListView()->forceActiveFocus();
        QVERIFY(ListView()->hasActiveFocus());
        ClickTheField();
        QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
        Press(Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
    }

    // A press outside the card closes the palette, as Escape does, and gives
    // the keyboard back; the press does not reach what lies under the card (a
    // row of the list is not opened by it).
    void APressOutsideTheCardClosesItAndActsOnNothing() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        ListView()->forceActiveFocus();
        QVERIFY(ListView()->hasActiveFocus());
        const QString before = SelectedId();
        OpenWith("");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 4, TIMEOUT_MS);
        const QQuickItem* const row = RowItem(1);
        QVERIFY(row != nullptr);
        const QPoint outside =
            row->mapToScene(QPointF(row->width() / 2, row->height() / 2))
                .toPoint();
        const QQuickItem* const card =
            Palette()->property("contentItem").value<QQuickItem*>();
        QVERIFY(!SceneRect(card).contains(outside));
        QTest::mouseClick(Window(), Qt::LeftButton, Qt::NoModifier, outside);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(ListView()->hasActiveFocus(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(SelectedId(), before);
    }

    // A press the title bar takes from Qt (macOS: the empty part of the strip
    // drags the window) is no press Qt sees, so the palette would stay open on
    // it: the window closes it as it does on a press outside. Offscreen the
    // press cannot be made, so the signal of the bar stands for it.
    void APressTakenByTheTitleBarClosesThePalette() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QObject* const bar = Root()->findChild<QObject*>("titleBar");
        QVERIFY(bar != nullptr);
        OpenWith("");
        QVERIFY(IsOpen());
        QVERIFY(QMetaObject::invokeMethod(bar, "pressed"));
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        // With nothing open the signal is no harm.
        QVERIFY(QMetaObject::invokeMethod(bar, "pressed"));
        QVERIFY(!IsOpen());
    }

    // In a window so narrow that the card is wider than the field, the input
    // row lies over the strip right of the field: that part is the card's, not
    // the empty strip, so a press there neither closes the palette nor drags
    // the window.
    void TheInputRowOverTheStripIsNoEmptyPartOfTheBar() {
#ifndef Q_OS_MACOS
        QSKIP("the title bar strip is macOS only");
#endif
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        auto* const bar = Root()->findChild<TitleBar*>("titleBar");
        QVERIFY(bar != nullptr);
        // The window is 400 wide in a layout of one terminal, whose least
        // width is below that whatever the panels of a list need: the strip
        // is then narrower than the least card (320), and the card (as wide
        // as the window lets it) reaches right of the strip.
        Shell_->SetLayout(TerminalsOnly(1));
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("t1") != nullptr, TIMEOUT_MS);
        if (PanelByInstance("t1") == nullptr) {
            return;
        }
        constexpr int narrow = 400;
        QTRY_VERIFY_WITH_TIMEOUT(Window()->minimumWidth() <= narrow,
                                 TIMEOUT_MS);
        ResizeTo(narrow);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(SceneRect(Strip()).width() < 320, TIMEOUT_MS);
        OpenWith("");
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(
            SceneRect(Field()).right() >= SceneRect(Strip()).right() + 8 &&
                SceneRect(Field()).height() > 20,
            TIMEOUT_MS);
        const QRectF input = SceneRect(Field());
        const QRectF strip = SceneRect(Strip());
        const QRectF toolBar = SceneRect(Bar());
        const qreal y = input.center().y();
        const qreal to = std::min(input.right(), toolBar.right()) - 1;
        // Points of the strip right of the field, inside the input row, that
        // are the bar's when the palette is closed.
        QList<QPointF> points;
        Close();
        for (int x = static_cast<int>(strip.right()) + 1; x < to; ++x) {
            if (bar->PartAt(QPointF(x, y), {}) == StripPart::Empty) {
                points.append(QPointF(x, y));
            }
        }
        QVERIFY(!points.isEmpty());
        OpenWith("");
        if (QTest::currentTestFailed()) {
            return;
        }
        for (const QPointF& point : points) {
            QVERIFY2(bar->PartAt(point, {}) == StripPart::Control,
                     qPrintable(QString::number(point.x())));
        }
    }

    // The palette shows what the list shows: the name the user gave to a
    // session (not the title of the agent), the state word of the list
    // ("waiting" where the session is blocked), and it finds the session by
    // that name and not by the title of the agent.
    void TheNameAndTheStateWordAreThoseOfTheList() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Rename(BETA, "Zebra task");
        QTRY_VERIFY_WITH_TIMEOUT(ListTitles().contains("Zebra task"),
                                 TIMEOUT_MS);
        OpenWith("");
        QTRY_VERIFY_WITH_TIMEOUT(RowTitles().contains("Zebra task"),
                                 TIMEOUT_MS);
        QVERIFY(!RowTitles().contains("Review the PR"));
        const int row = static_cast<int>(RowTitles().indexOf("Zebra task"));
        QCOMPARE(RowTexts("paletteKey").value(row), "waiting");
        Type("zebra");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Zebra task"},
                                  TIMEOUT_MS);
        QCOMPARE(RowTexts("paletteKey"), QStringList{"waiting"});
        Snapshot("renamed");
        // A rename while the palette is open shows at once.
        Rename(BETA, "Yak task");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{}, TIMEOUT_MS);
        for (int i = 0; i < 5; ++i) {
            Press(Qt::Key_Backspace);
        }
        Type("yak");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Yak task"},
                                  TIMEOUT_MS);
        // The title of the agent finds nothing: the list does not search it.
        for (int i = 0; i < 3; ++i) {
            Press(Qt::Key_Backspace);
        }
        Type("review");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 0, TIMEOUT_MS);
        for (int i = 0; i < 6; ++i) {
            Press(Qt::Key_Backspace);
        }
        Type("yak");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Yak task"},
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedId(), BETA, TIMEOUT_MS);
    }

    // For any text, the palette lists the sessions that the search of the list
    // keeps with that text typed in it: the same words in the same haystack
    // (title, state as the daemon says it, category).
    void ThePaletteFindsWhatTheSearchOfTheListFinds() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Rename(ALPHA, "Zebra task");
        QTRY_VERIFY_WITH_TIMEOUT(ListTitles().contains("Zebra task"),
                                 TIMEOUT_MS);
        for (const QString& text :
             {QString("blocked"), QString("waiting"), QString("work zebra"),
              QString("done"), QString("uncategorized"), QString("a")}) {
            QVERIFY(List()->setProperty("query", text));
            QTRY_VERIFY_WITH_TIMEOUT(
                SessionRows().size() == 0 || !ListTitles().isEmpty(),
                TIMEOUT_MS);
            QStringList expected = ListTitles();
            expected.sort();
            // The state word the row shows finds the blocked session, as its
            // raw state does.
            if (text == "blocked" || text == "waiting") {
                QCOMPARE(expected, QStringList{"Review the PR"});
            }
            QVERIFY(List()->setProperty("query", QString()));
            QTRY_COMPARE_WITH_TIMEOUT(Count(), 4, TIMEOUT_MS);
            OpenWith(text);
            QTRY_COMPARE_WITH_TIMEOUT(SortedTitles(), expected, TIMEOUT_MS);
            if (text == "waiting") {
                Snapshot("waiting");
            }
            Close();
        }
    }

    // The sessions of the list's view of the archive: an archived session is
    // not in the palette, as it is not in the list, until the list shows the
    // archive; then it is the only one there.
    void AnArchivedSessionIsNotListedAsItIsNotInTheList() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Archive(DELTA, true);
        QTRY_COMPARE_WITH_TIMEOUT(Count(), 3, TIMEOUT_MS);
        QVERIFY(!ListTitles().contains("Answer a question"));
        OpenWith("");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 3, TIMEOUT_MS);
        QVERIFY(!RowTitles().contains("Answer a question"));
        Type("answer");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 0, TIMEOUT_MS);
        Close();

        QVERIFY(List()->setProperty("viewArchive", true));
        QTRY_COMPARE_WITH_TIMEOUT(ListTitles(),
                                  QStringList{"Answer a question"}, TIMEOUT_MS);
        OpenWith("");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Answer a question"},
                                  TIMEOUT_MS);
    }

    // The rows are plain text, one line each, and a folder is cut in the
    // middle (as in the list and in the head of the terminal): a name that is
    // markup shows as it is, a break in it is a space.
    void TheRowsArePlainOneLineTextWithTheFolderCutInTheMiddle() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Rename(BETA, "<b>Bold</b>\nsecond");
        QTRY_VERIFY_WITH_TIMEOUT(ListTitles().contains("<b>Bold</b>\nsecond"),
                                 TIMEOUT_MS);
        OpenWith("bold");
        QTRY_COMPARE_WITH_TIMEOUT(
            RowTitles(), QStringList{"<b>Bold</b> second"}, TIMEOUT_MS);
        QQuickItem* const row = RowItems().value(0);
        QVERIFY(row != nullptr);
        for (const char* part :
             {"paletteTitle", "paletteKey", "paletteSource"}) {
            const QQuickItem* const label = Descendant(row, part);
            QVERIFY2(label != nullptr, part);
            QCOMPARE(label->property("textFormat").toInt(),
                     static_cast<int>(Qt::PlainText));
        }
        QCOMPARE(Descendant(row, "paletteSource")->property("elide").toInt(),
                 static_cast<int>(Qt::ElideMiddle));
        QCOMPARE(Descendant(row, "paletteSource")->property("text").toString(),
                 "claude · /work/beta");
        Snapshot("plain");
        // The id of a command is cut on the right.
        Type("x");
        for (int i = 0; i < 5; ++i) {
            Press(Qt::Key_Backspace);
        }
        QCOMPARE(FieldText(), "");
        Type(">");
        QTRY_VERIFY_WITH_TIMEOUT(
            Descendant(RowItems().value(0), "paletteSource") != nullptr,
            TIMEOUT_MS);
        QCOMPARE(Descendant(RowItems().value(0), "paletteSource")
                     ->property("elide")
                     .toInt(),
                 static_cast<int>(Qt::ElideRight));
    }

    // Where no list can open a session (the window has none, or the lists are
    // hidden) the palette is for the commands: no sessions mode, plain text
    // filters the commands, and the field says so.
    void WithoutAListThePaletteIsForTheCommandsOnly() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(TerminalsOnly());
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("t1") != nullptr &&
                                     PanelByInstance("t2") != nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance(LIST) == nullptr, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(Strip()->property("text").toString(),
                                  QString("Search commands"), TIMEOUT_MS);
        OpenWith("");
        QVERIFY(Palette()->property("commandMode").toBool());
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Commands");
        QCOMPARE(Field()->property("placeholderText").toString(), "Commands");
        auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteModel");
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), model->rowCount(), TIMEOUT_MS);
        QVERIFY(RowCount() > 1);
        Type("focuslist");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 1, TIMEOUT_MS);
        QCOMPARE(model->data(model->index(0, 0), Qt::UserRole + 1).toString(),
                 "shell.focusList");
        Snapshot("no-list");
        Close();

        // A window with a list whose lists are hidden is the same.
        Layout hidden = TwoPairs();
        hidden.ListsHidden = true;
        Shell_->SetLayout(hidden);
        QTRY_COMPARE_WITH_TIMEOUT(Strip()->property("text").toString(),
                                  QString("Search commands"), TIMEOUT_MS);
        OpenWith("");
        QVERIFY(Palette()->property("commandMode").toBool());
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Commands");
        Close();

        // With a list the field says sessions again.
        Shell_->SetLayout(TwoPairs());
        QTRY_COMPARE_WITH_TIMEOUT(Strip()->property("text").toString(),
                                  QString("Search sessions"), TIMEOUT_MS);
    }

    // With two lists, each with its terminal, a session is opened by the list
    // that feeds the terminal the keyboard was in, and shown there.
    void ASessionIsOpenedByTheListOfTheTerminalTheKeyboardWasIn() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(TwoPairs());
        WaitForLayout({{"list", "terminal"}, {"list2", "terminal2"}}, false);
        if (QTest::currentTestFailed()) {
            return;
        }
        struct Round {
            QString Terminal;
            QString List;
            QString Other;
            QString Text;
            QString Title;
            QString Id;
            QString OtherSelected;
        };
        // The keyboard in the terminal of the second pair, then of the first:
        // the other list keeps what it had.
        const QList<Round> rounds{{"terminal2", "list2", "list", "review",
                                   "Review the PR", BETA, QString()},
                                  {"terminal", "list", "list2", "flaky",
                                   "Fix the flaky test", ALPHA, BETA}};
        for (const Round& round : rounds) {
            QQuickItem* const slot = SlotByInstance(round.Terminal);
            QVERIFY(slot != nullptr);
            slot->forceActiveFocus();
            QTRY_VERIFY_WITH_TIMEOUT(slot->hasActiveFocus(), TIMEOUT_MS);
            OpenWith(round.Text);
            QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{round.Title},
                                      TIMEOUT_MS);
            Press(Qt::Key_Return);
            QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(SelectedOf(round.List), round.Id,
                                      TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(TerminalOf(round.Terminal)
                                          ->property("session")
                                          .toMap()
                                          .value("id"),
                                      QVariant(round.Id), TIMEOUT_MS);
            QTRY_COMPARE_WITH_TIMEOUT(TerminalOf(round.Terminal)->status(),
                                      QString("open"), TIMEOUT_MS);
            WAIT_FOR_EFFECTS();
            QCOMPARE(SelectedOf(round.Other), round.OtherSelected);
        }
    }

    // Enter on the field opens the palette, as Space does and as a click.
    void EnterOnTheFieldOpensThePalette() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const strip = Strip();
        QVERIFY(strip != nullptr);
        Window()->contentItem()->forceActiveFocus();
        Press(Qt::Key_Tab);
        QTRY_VERIFY_WITH_TIMEOUT(strip->hasActiveFocus(), TIMEOUT_MS);
        for (const Qt::Key key :
             {Qt::Key_Return, Qt::Key_Enter, Qt::Key_Space}) {
            // The palette gives the keyboard back to the field when it closes.
            QTRY_VERIFY_WITH_TIMEOUT(strip->hasActiveFocus(), TIMEOUT_MS);
            Press(key);
            QTRY_VERIFY_WITH_TIMEOUT(IsOpen(), TIMEOUT_MS);
            QTRY_VERIFY_WITH_TIMEOUT(Field()->hasActiveFocus(), TIMEOUT_MS);
            QCOMPARE(FieldText(), QString());
            Close();
        }
    }

    // The lists are hidden while the palette is open: it is for the commands
    // from then on, and Enter runs the command, it does not open a session
    // through the hidden list.
    void TheListsAreHiddenWhileThePaletteIsOpen() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(TwoPairs());
        WaitForLayout({{"list", "terminal"}, {"list2", "terminal2"}}, false);
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenWith("");
        QVERIFY(!Palette()->property("commandMode").toBool());
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Sessions");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 4, TIMEOUT_MS);
        Layout hidden = TwoPairs();
        hidden.ListsHidden = true;
        Shell_->SetLayout(hidden);
        QTRY_VERIFY_WITH_TIMEOUT(Palette()->property("commandMode").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(Palette()->property("sessionPanel").value<QObject*>() ==
                nullptr);
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Commands");
        QCOMPARE(PaletteItem("paletteFooterKeys")->property("text").toString(),
                 "↑↓ select · Enter run");
        Type("focuslist");
        auto* const model =
            Root()->findChild<QAbstractItemModel*>("paletteModel");
        QVERIFY(model != nullptr);
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 1, TIMEOUT_MS);
        QCOMPARE(model->data(model->index(0, 0), Qt::UserRole + 1).toString(),
                 "shell.focusList");
        Snapshot("hidden");
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(SelectedOf("list"), QString());
        QCOMPARE(SelectedOf("list2"), QString());
    }

    // The list is replaced by another while the palette is open: the palette
    // takes the new list, and Enter opens the session through it.
    void TheListIsReplacedWhileThePaletteIsOpen() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        Shell_->SetLayout(TwoPairs());
        WaitForLayout({{"list", "terminal"}, {"list2", "terminal2"}}, false);
        if (QTest::currentTestFailed()) {
            return;
        }
        OpenWith("");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 4, TIMEOUT_MS);
        Shell_->SetLayout(Stacked({Pair("listB", "terminalB")}));
        WaitForLayout({{"listB", "terminalB"}}, false);
        if (QTest::currentTestFailed()) {
            return;
        }
        QTRY_VERIFY_WITH_TIMEOUT(PanelByInstance("list") == nullptr,
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            Palette()->property("sessionPanel").value<QObject*>() ==
                PanelByInstance("listB"),
            TIMEOUT_MS);
        QVERIFY(!Palette()->property("commandMode").toBool());
        QCOMPARE(PaletteItem("paletteHeading")->property("text").toString(),
                 "Sessions");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 4, TIMEOUT_MS);
        Type("review");
        QTRY_COMPARE_WITH_TIMEOUT(RowTitles(), QStringList{"Review the PR"},
                                  TIMEOUT_MS);
        Press(Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!IsOpen(), TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(SelectedOf("listB"), BETA, TIMEOUT_MS);
    }

    // A live session changes while the palette is open: the rows are rebuilt
    // and the view stays where the person had it, with the same session
    // chosen (by its id).
    void ARebuildKeepsTheViewAndTheChosenSession() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        // A window low enough for the card to show fewer rows than there are.
        Window()->resize(Window()->width(), 420);
        QTRY_COMPARE_WITH_TIMEOUT(static_cast<int>(Window()->height()), 420,
                                  TIMEOUT_MS);
        OpenWith("");
        QTRY_COMPARE_WITH_TIMEOUT(RowCount(), 4, TIMEOUT_MS);
        QQuickItem* const view = PaletteItem("paletteList");
        QVERIFY(view != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(view->property("contentHeight").toDouble() >
                                     view->property("height").toDouble() + 1,
                                 TIMEOUT_MS);
        for (int i = 0; i < 3; ++i) {
            Press(Qt::Key_Down);
        }
        QTRY_COMPARE_WITH_TIMEOUT(Palette()->property("currentRow").toInt(), 3,
                                  TIMEOUT_MS);
        const QString chosen = Palette()->property("chosenCommand").toString();
        QVERIFY(!chosen.isEmpty());
        // The person scrolls back to the top; the chosen row is out of view.
        const double top = view->property("originY").toDouble();
        QVERIFY(view->setProperty("contentY", top));
        QTRY_COMPARE_WITH_TIMEOUT(view->property("contentY").toDouble(), top,
                                  TIMEOUT_MS);
        Rename(ALPHA, "Zed task");
        QTRY_VERIFY_WITH_TIMEOUT(SortedTitles().contains("Zed task"),
                                 TIMEOUT_MS);
        WAIT_FOR_EFFECTS();
        QCOMPARE(view->property("contentY").toDouble(), top);
        QCOMPARE(Palette()->property("chosenCommand").toString(), chosen);
        QCOMPARE(Palette()->property("currentRow").toInt(), 3);
        Snapshot("rebuilt");
    }

    // The top strip is a thin one: the field is as high as its text and the
    // padding of a row, and the strip no higher than its tallest child and
    // the room of the focus ring and the hairline: the field alone where the
    // buttons are not shown (macOS), the buttons where they are (Linux, 34).
    void TheStripIsThin() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QQuickItem* const field = Strip();
        QQuickItem* const bar = Bar();
        QVERIFY(field != nullptr && bar != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(field->height() > 0, TIMEOUT_MS);
        // As high as a line of the row font (or the 16 px icon, if higher)
        // and the padding of a row.
        const double line = std::max(
            16.0, QFontMetricsF(Singleton_->theme()->rowFont()).height());
        const double pad = 2 * (Singleton_->theme()->rowGap() + 2);
        QVERIFY2(std::abs(field->height() - (line + pad)) <= 1,
                 qPrintable(QString::number(field->height())));
        QVERIFY2(field->height() < 34,
                 qPrintable(QString::number(field->height())));
        // As the platform has it: the buttons are shown on Linux only.
        const bool buttons = Buttons()->isVisible();
        QCOMPARE(buttons, Root()->property("toolButtons").toBool());
        const double tallest =
            buttons ? std::max(field->height(), Buttons()->height())
                    : field->height();
        // The room of the ring above and below it, and the hairline.
        const double ring = 2 + Singleton_->theme()->cursorRingWidth();
        QCOMPARE(bar->height(), tallest + 2 * ring + 1);
        Snapshot("strip");
    }

    // The field and the buttons of the strip, at every width of the window
    // from its least: they never lie over one another; the field is in the
    // middle of the window while it fits there between the traffic lights (the
    // room the window reserves for them, macOS) and the buttons, else it is
    // against the buttons or against the room; its width shrinks evenly (no
    // step as the window narrows) down to 144 and no further. The buttons are
    // shown here on every platform (macOS hides them, its menu bar holds them).
    void TheFieldAndTheButtonsNeverOverlapAndTheFieldDoesNotJump() {
        Boot();
        if (QTest::currentTestFailed()) {
            return;
        }
        QVERIFY(Root()->setProperty("toolButtons", true));
        QQuickItem* const field = Strip();
        QQuickItem* const buttons = Buttons();
        QQuickItem* const settings =
            Root()->findChild<QQuickItem*>("settingsButton");
        QVERIFY(field != nullptr && buttons != nullptr && settings != nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(buttons->isVisible() && buttons->width() > 0,
                                 TIMEOUT_MS);
        // The room the window keeps at the left of the strip for the traffic
        // lights (macOS, where the strip is the title bar; 0 elsewhere): the
        // field starts after it at every width, and "against the edge" is
        // against that.
        const double reserved =
            Root()->property("trafficLightsRoom").toDouble();
#ifdef Q_OS_MACOS
        QVERIFY(reserved > 0);
#else
        QCOMPARE(reserved, 0.0);
#endif
        constexpr int stepWidth = 5;
        // The buttons are in the least width of the window once the layout
        // has taken them in.
        QTRY_VERIFY_WITH_TIMEOUT(Window()->minimumWidth() >=
                                     Bar()->property("leastWidth").toDouble(),
                                 TIMEOUT_MS);
        const int least = SettleLeastWidth();
        QVERIFY2(least > 0, "the window does not hold its least width");
        double lastWidth = -1;
        for (int width = least; width <= 1300; width += stepWidth) {
            ResizeTo(width);
            if (QTest::currentTestFailed()) {
                return;
            }
            const QString at = QStringLiteral("window %1").arg(width);
            const QRectF bar = SceneRect(Bar());
            const QRectF f = SceneRect(field);
            const QRectF b = SceneRect(settings);
            QVERIFY2(f.right() <= b.left() + 0.5, qPrintable(at + ": over"));
            QVERIFY2(f.left() >= bar.left() + reserved - 0.5,
                     qPrintable(at + ": left"));
            QVERIFY2(f.width() >= 143.5 && f.width() <= 600.5,
                     qPrintable(at + ": width"));
            if (lastWidth >= 0) {
                QVERIFY2(std::abs(f.width() - lastWidth) <= stepWidth + 1,
                         qPrintable(at + QStringLiteral(": width %1 after %2")
                                             .arg(f.width())
                                             .arg(lastWidth)));
            }
            lastWidth = f.width();
            // The text of the field is whole at every width, the least too.
            const QQuickItem* const text =
                field->findChild<QQuickItem*>("commandCenterText");
            QVERIFY(text != nullptr);
            QVERIFY2(!text->property("truncated").toBool(),
                     qPrintable(at + ": the text is elided"));
            // In the middle of the window when it fits there, else against
            // the buttons (or against the edge when even that is too wide).
            const double middle = bar.center().x();
            // (Between the traffic lights and the buttons: where the middle
            // would put the field over the traffic lights it keeps clear.)
            const bool fitsInTheMiddle =
                middle + f.width() / 2 + 8 <= b.left() + 0.5 &&
                middle - f.width() / 2 >= bar.left() + reserved - 0.5;
            const bool inTheMiddle = std::abs(f.center().x() - middle) <= 1;
            if (fitsInTheMiddle) {
                QVERIFY2(inTheMiddle,
                         qPrintable(at + QStringLiteral(": at %1, not %2")
                                             .arg(f.center().x())
                                             .arg(middle)));
            } else {
                QVERIFY2(
                    std::abs(f.right() + 8 - b.left()) <= 1 ||
                        std::abs(f.left() -
                                 (bar.left() + std::max(4.0, reserved))) <= 1,
                    qPrintable(at + ": neither against the buttons nor "
                                    "against the edge"));
            }
            // The picture at the least width, and where the field started to
            // shrink and a step later (740 and 760).
            if (width == least || (width >= 740 && width < 740 + stepWidth) ||
                (width >= 760 && width < 760 + stepWidth)) {
                Snapshot(QStringLiteral("w%1").arg(width));
            }
        }
        // The window least wide has the field at its least, and the widest
        // has it at its widest, in the middle.
        QCOMPARE(lastWidth, 600.0);
    }
};

QTEST_MAIN(CommandCenterTest)
#include "command_center_test.moc"
