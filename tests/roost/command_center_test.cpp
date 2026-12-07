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
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickItemGrabResult>
#include <QSignalSpy>
#include <QTest>

#include <cmath>
#include <optional>

#include "helpers/scoped_env.hpp"
#include "helpers/sessions_window.hpp"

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

class CommandCenterTest : public SessionsWindow {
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
        strip->forceActiveFocus(Qt::TabFocusReason);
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
        QVERIFY(terminal->findChild<QQuickItem*>("terminalHead") != nullptr);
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
};

QTEST_MAIN(CommandCenterTest)
#include "command_center_test.moc"
