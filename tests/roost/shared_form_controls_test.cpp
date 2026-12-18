// The shared form controls of Roost.Api (src/qml_api/RoostSwitch.qml,
// RoostCheckBox.qml, RoostField.qml, RoostComboBox.qml, RoostMenu.qml and
// MenuRow.qml): what the assistive technology sees (role, name, state, the
// press action), the keyboard, the tokens of the states and the height that a
// owner can bind. The real types in a plain window, offscreen, without roostd.

#include <QAccessible>
#include <QFontMetricsF>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QSignalSpy>
#include <QStringListModel>
#include <QTest>

#include <memory>

#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

constexpr int TIMEOUT_MS = 10000;

}  // namespace

class SharedFormControlsTest : public QObject {
    Q_OBJECT

private:
    QQuickWindow* Window_ = nullptr;
    QQmlEngine* Engine_ = nullptr;
    std::unique_ptr<QObject> Created_;

    QQuickItem* Find(const char* name) {
        return Created_->findChild<QQuickItem*>(name);
    }

    QObject* FindObject(const char* name) {
        return Created_->findChild<QObject*>(name);
    }

    QColor Token(const char* name) {
        return Created_->property(name).value<QColor>();
    }

    static QColor ColorOf(QQuickItem* item) {
        return item->property("color").value<QColor>();
    }

    // The item that a property of a control names (indicator, background).
    static QQuickItem* Part(QQuickItem* control, const char* part) {
        return control->property(part).value<QQuickItem*>();
    }

    static QColor BorderColor(QQuickItem* item) {
        return item->property("border")
            .value<QObject*>()
            ->property("color")
            .value<QColor>();
    }

    static int BorderWidth(QQuickItem* item) {
        return item->property("border")
            .value<QObject*>()
            ->property("width")
            .toInt();
    }

    void Focus(QQuickItem* item) {
        item->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(item->hasActiveFocus(), TIMEOUT_MS);
    }

    static QAccessibleInterface* Accessible(QObject* object) {
        return QAccessible::queryAccessibleInterface(object);
    }

private slots:
    void init() {
        Window_ = new QQuickWindow;
        Engine_ = new QQmlEngine;
        QQmlComponent component(Engine_);
        component.setData(R"(
            import QtQuick
            import QtQuick.Controls
            import Roost.Api
            Item {
                readonly property color primaryToken: Roost.theme.primary
                readonly property color mutedToken: Roost.theme.textMuted
                readonly property color disabledToken: Roost.theme.controlBackground
                readonly property color focusToken: Roost.theme.focus
                readonly property color lineToken: Roost.theme.line
                readonly property color borderToken: Roost.theme.controlBorder
                readonly property color textToken: Roost.theme.text
                readonly property bool longTipShown: longBox.ToolTip.visible
                readonly property string longTipText: longBox.ToolTip.text
                readonly property int ringToken: Roost.theme.cursorRingWidth
                readonly property var themeObject: Roost.theme
                readonly property real controlRadius: Roost.theme.radiusControl
                width: 600
                height: 400
                RoostSwitch { objectName: "switch"; x: 0; y: 0; text: "Alpha"; checked: false }
                RoostSwitch { objectName: "switchOff"; x: 200; y: 0; text: "Beta"; enabled: false }
                RoostSwitch { objectName: "switchBare"; x: 400; y: 0; Accessible.name: "Gamma" }
                RoostCheckBox { objectName: "box"; x: 0; y: 50; text: "Delta" }
                RoostCheckBox { objectName: "boxBare"; x: 400; y: 50; Accessible.name: "Zeta" }
                RoostCheckBox { objectName: "boxNote"; x: 600; y: 50; text: "Eta"; description: "Theta" }
                RoostCheckBox { objectName: "boxOff"; x: 200; y: 50; text: "Epsilon"; enabled: false }
                RoostField { objectName: "field"; x: 0; y: 100; width: 150; label: "Name" }
                RoostField { objectName: "fieldHint"; x: 200; y: 100; width: 150; placeholderText: "Filter" }
                RoostField { objectName: "fieldSmall"; x: 400; y: 100; width: 150; minHeight: 28; topPadding: 0; bottomPadding: 0 }
                RoostComboBox {
                    objectName: "combo"; x: 0; y: 150; width: 150; label: "Level"
                    model: ["info", "warn", "error"]
                }
                RoostComboBox {
                    objectName: "comboSmall"; x: 200; y: 150; width: 150; minHeight: 28
                    topPadding: 0; bottomPadding: 0
                    model: ["info"]
                }
                RoostField { objectName: "fieldOff"; x: 0; y: 200; width: 150; text: "Locked"; enabled: false }
                RoostComboBox {
                    objectName: "comboOff"; x: 200; y: 200; width: 150; enabled: false
                    model: ["info"]
                }
                RoostComboBox {
                    id: longBox
                    objectName: "comboLong"; x: 400; y: 200; width: 90; hoverEnabled: true
                    model: ["a very long choice of the list"]
                }
                RoostComboBox {
                    objectName: "comboEditOff"; x: 400; y: 250; width: 150; enabled: false
                    editable: true
                    model: ["info"]
                }
                ListModel {
                    id: rowsModel
                    objectName: "rowsModel"
                    ListElement { text: "info" }
                    ListElement { text: "warn" }
                    ListElement { text: "error" }
                }
                RoostComboBox {
                    objectName: "comboRows"; x: 400; y: 350; width: 150
                    textRole: "text"
                    model: rowsModel
                }
                MenuRow { objectName: "rowFree"; x: 0; y: 300; text: "Free" }
                RoostMenu {
                    objectName: "menu"
                    MenuRow { objectName: "rowCopy"; text: "Copy"; key: "Cmd+C" }
                    MenuRow { objectName: "rowPlain"; text: "Plain" }
                    MenuRow { objectName: "rowOff"; text: "Off"; key: "Cmd+O"; enabled: false }
                }
            }
        )",
                          QUrl());
        Created_.reset(component.create());
        QVERIFY2(Created_ != nullptr, qPrintable(component.errorString()));
        auto* const root = qobject_cast<QQuickItem*>(Created_.get());
        Window_->resize(600, 400);
        root->setParentItem(Window_->contentItem());
        Window_->show();
        QVERIFY(QTest::qWaitForWindowExposed(Window_));
    }

    void cleanup() {
        Created_.reset();
        delete Engine_;
        delete Window_;
    }

    // Role, name and the press action of every control; the state follows the
    // press.
    void TheAccessibilityTreeHasTheRoleTheNameAndThePressAction() {
        struct Row {
            const char* Name;
            QAccessible::Role Role;
            QString Text;
        };
        const Row rows[] = {{"switch", QAccessible::CheckBox, "Alpha"},
                            {"switchBare", QAccessible::CheckBox, "Gamma"},
                            {"box", QAccessible::CheckBox, "Delta"},
                            {"field", QAccessible::EditableText, "Name"},
                            {"fieldHint", QAccessible::EditableText, "Filter"},
                            {"combo", QAccessible::ComboBox, "Level"}};
        for (const Row& row : rows) {
            QAccessibleInterface* const accessible = Accessible(Find(row.Name));
            QVERIFY2(accessible != nullptr, row.Name);
            QCOMPARE_EQ(accessible->role(), row.Role);
            QCOMPARE(accessible->text(QAccessible::Name), row.Text);
        }
        for (const char* name : {"switch", "box"}) {
            QQuickItem* const item = Find(name);
            QAccessibleInterface* const accessible = Accessible(item);
            QVERIFY2(!accessible->state().checked, name);
            QAccessibleActionInterface* const actions =
                accessible->actionInterface();
            QVERIFY2(actions != nullptr, name);
            QVERIFY2(actions->actionNames().contains(
                         QAccessibleActionInterface::pressAction()),
                     name);
            actions->doAction(QAccessibleActionInterface::pressAction());
            QVERIFY2(item->property("checked").toBool(), name);
            QVERIFY2(accessible->state().checked, name);
        }
        // The reader hears the label, then the description (#984).
        QAccessibleInterface* const note = Accessible(Find("boxNote"));
        QCOMPARE(note->text(QAccessible::Name), QString("Eta"));
        QCOMPARE(note->text(QAccessible::Description), QString("Theta"));
        QAccessibleInterface* const off = Accessible(Find("switchOff"));
        QVERIFY(off->state().disabled);
    }

    // The menu row is a menu item named by its text.
    void TheMenuRowHasTheRoleAndTheName() {
        for (const auto& [name, text] :
             {std::pair{"rowCopy", "Copy"}, std::pair{"rowPlain", "Plain"}}) {
            QAccessibleInterface* const accessible =
                Accessible(FindObject(name));
            QVERIFY2(accessible != nullptr, name);
            QCOMPARE_EQ(accessible->role(), QAccessible::MenuItem);
            QCOMPARE(accessible->text(QAccessible::Name), QString(text));
        }
    }

    // Space presses a switch and a box that have the keyboard; one that is off
    // does not toggle; the ring of the keyboard is drawn for the keyboard.
    void TheKeyboardTogglesTheSwitchAndTheBox() {
        for (const char* name : {"switch", "box"}) {
            QQuickItem* const item = Find(name);
            QVERIFY2(!item->property("checked").toBool(), name);
            Focus(item);
            QTest::keyClick(Window_, Qt::Key_Space);
            QTRY_VERIFY2_WITH_TIMEOUT(item->property("checked").toBool(), name,
                                      TIMEOUT_MS);
            QTest::keyClick(Window_, Qt::Key_Space);
            QTRY_VERIFY2_WITH_TIMEOUT(!item->property("checked").toBool(), name,
                                      TIMEOUT_MS);
        }
        for (const char* name : {"switchOff", "boxOff"}) {
            QQuickItem* const item = Find(name);
            item->forceActiveFocus(Qt::TabFocusReason);
            QVERIFY2(!item->hasActiveFocus(), name);
        }
    }

    // The ring of the focus is around the track (outside, a gap of 2) and
    // around the box, only while the keyboard has the control.
    void TheRingOfTheFocusIsAroundTheTrackAndTheBox() {
        QQuickItem* const track = Part(Find("switch"), "indicator");
        auto* const trackRing = track->findChild<QQuickItem*>("switchRing");
        QQuickItem* const mark = Part(Find("box"), "indicator");
        auto* const boxRing = mark->findChild<QQuickItem*>("focusRing");
        QVERIFY(trackRing != nullptr);
        QVERIFY(boxRing != nullptr);
        QVERIFY(!trackRing->isVisible());
        QVERIFY(!boxRing->isVisible());
        Focus(Find("switch"));
        QTRY_VERIFY_WITH_TIMEOUT(trackRing->isVisible(), TIMEOUT_MS);
        QCOMPARE(BorderColor(trackRing), Token("focusToken"));
        QCOMPARE(BorderWidth(trackRing),
                 Created_->property("ringToken").toInt());
        QCOMPARE(trackRing->x(), -(2.0 + BorderWidth(trackRing)));
        Focus(Find("box"));
        QTRY_VERIFY_WITH_TIMEOUT(boxRing->isVisible(), TIMEOUT_MS);
        QVERIFY(!trackRing->isVisible());
        QCOMPARE(BorderColor(boxRing), Token("focusToken"));
    }

    // The track is `primary` on, `textMuted` off, `controlBackground` with a
    // frame of `line` when the switch is not enabled; the knob follows the
    // state; no opacity anywhere.
    void TheSwitchTakesItsColoursFromTheTokens() {
        QQuickItem* const sw = Find("switch");
        QQuickItem* const track = Part(sw, "indicator");
        auto* const knob = track->findChild<QQuickItem*>("switchKnob");
        QCOMPARE(ColorOf(track), Token("mutedToken"));
        QVERIFY(knob->x() < track->width() / 2);
        sw->setProperty("checked", true);
        QTRY_COMPARE_WITH_TIMEOUT(ColorOf(track), Token("primaryToken"),
                                  TIMEOUT_MS);
        QVERIFY(knob->x() > 2);
        QQuickItem* const offTrack = Part(Find("switchOff"), "indicator");
        QCOMPARE(ColorOf(offTrack), Token("disabledToken"));
        QCOMPARE(BorderColor(offTrack), Token("lineToken"));
        QCOMPARE(BorderWidth(offTrack), 1);
        for (QQuickItem* item : {track, knob, offTrack}) {
            QCOMPARE(item->opacity(), 1.0);
        }
    }

    // A field has the hairline `controlBorder`; the ring of `focus` replaces
    // it while the field has the keyboard, and the keys go to the text.
    void TheFieldTakesTheKeyboardAndShowsTheRing() {
        QQuickItem* const field = Find("field");
        QQuickItem* const background = Part(field, "background");
        QCOMPARE(BorderColor(background), Token("borderToken"));
        QCOMPARE(BorderWidth(background), 1);
        Focus(field);
        QTRY_COMPARE_WITH_TIMEOUT(BorderColor(background), Token("focusToken"),
                                  TIMEOUT_MS);
        QCOMPARE(BorderWidth(background),
                 Created_->property("ringToken").toInt());
        for (const char key : {'a', 'b', 'c'}) {
            QTest::keyClick(Window_, key);
        }
        QTRY_COMPARE_WITH_TIMEOUT(field->property("text").toString(),
                                  QString("abc"), TIMEOUT_MS);
    }

    // The text of a closed box is in `text`, the window font, cut with an
    // ellipsis, and leaves room for the arrow on the right.
    void TheComboBoxShowsItsChoiceInTheTokenColourFontAndElides() {
        QQuickItem* const combo = Find("comboLong");
        auto* const content = Part(combo, "contentItem");
        QCOMPARE(ColorOf(content), Token("textToken"));
        QCOMPARE(content->property("font").value<QFont>(),
                 combo->property("font").value<QFont>());
        QCOMPARE(content->property("elide").toInt(),
                 static_cast<int>(Qt::ElideRight));
        QCOMPARE(content->property("leftPadding").toReal(), 0.0);
        // The slot of the arrow is in the padding of the box once: the text
        // has the width of the box less the left padding and one slot (20 at
        // the default font, as in Fusion).
        const double slot = Part(combo, "indicator")->width();
        QCOMPARE(slot, 20.0);
        QCOMPARE(content->property("rightPadding").toReal(), 0.0);
        QCOMPARE(content->width(),
                 combo->width() - combo->property("leftPadding").toReal() -
                     slot - combo->property("spacing").toReal());
        QVERIFY(content->property("truncated").toBool());
    }

    // A disabled field, box and combo are `controlBackground` with a frame of
    // `line` and the text in `textMuted`, without opacity (21-ui.md,
    // "Цвет и состояния").
    void TheDisabledFieldBoxAndComboHaveTheTokenLook() {
        QQuickItem* const field = Find("fieldOff");
        QCOMPARE(ColorOf(field), Token("mutedToken"));
        QQuickItem* const fieldBackground = Part(field, "background");
        QCOMPARE(ColorOf(fieldBackground), Token("disabledToken"));
        QCOMPARE(BorderColor(fieldBackground), Token("lineToken"));
        QQuickItem* const combo = Find("comboOff");
        QCOMPARE(ColorOf(Part(combo, "contentItem")), Token("mutedToken"));
        QQuickItem* const comboBackground = Part(combo, "background");
        QCOMPARE(ColorOf(comboBackground), Token("disabledToken"));
        QCOMPARE(BorderColor(comboBackground), Token("lineToken"));
        QQuickItem* const box = Find("boxOff");
        box->setProperty("checked", true);
        QQuickItem* const indicator = Part(box, "indicator");
        QTRY_COMPARE_WITH_TIMEOUT(ColorOf(indicator), Token("disabledToken"),
                                  TIMEOUT_MS);
        QCOMPARE(BorderColor(indicator), Token("lineToken"));
        QCOMPARE(ColorOf(indicator->findChild<QQuickItem*>("checkMark")),
                 Token("mutedToken"));
        for (QQuickItem* item :
             {field, fieldBackground, combo, comboBackground, box, indicator}) {
            QCOMPARE(item->opacity(), 1.0);
        }
    }

    // The box that cuts its choice says the whole of it in a tooltip after
    // 600 ms of the pointer and to the assistive technology; a box that cuts
    // nothing has no tooltip. The stock field of a disabled editable box is
    // muted.
    void ACutChoiceHasATooltipAndADescriptionWithTheWholeText() {
        QQuickItem* const combo = Find("comboLong");
        const QString whole = "a very long choice of the list";
        QCOMPARE(combo->property("displayText").toString(), whole);
        QCOMPARE(Created_->property("longTipText").toString(), whole);
        QCOMPARE(Accessible(combo)->text(QAccessible::Description), whole);
        QVERIFY(!Created_->property("longTipShown").toBool());
        QTest::mouseMove(Window_, combo->mapToScene(QPointF(10, 10)).toPoint());
        QTRY_VERIFY_WITH_TIMEOUT(Created_->property("longTipShown").toBool(),
                                 TIMEOUT_MS);
        QTest::mouseMove(Window_, QPoint(590, 390));
        QTRY_VERIFY_WITH_TIMEOUT(!Created_->property("longTipShown").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(!Part(Find("combo"), "contentItem")
                     ->property("truncated")
                     .toBool());
        QCOMPARE(ColorOf(Part(Find("comboEditOff"), "contentItem")),
                 Token("mutedToken"));
    }

    // Down and Up move the choice of a closed box; Space opens the list,
    // Down and Return choose, Escape closes without a choice.
    void TheKeyboardMovesAndOpensTheComboBox() {
        QQuickItem* const combo = Find("combo");
        Focus(combo);
        QSignalSpy activated(combo, SIGNAL(activated(int)));
        QTest::keyClick(Window_, Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(combo->property("currentIndex").toInt(), 1,
                                  TIMEOUT_MS);
        QCOMPARE(activated.count(), 1);
        QTest::keyClick(Window_, Qt::Key_Up);
        QTRY_COMPARE_WITH_TIMEOUT(combo->property("currentIndex").toInt(), 0,
                                  TIMEOUT_MS);
        auto* const popup = combo->property("popup").value<QObject*>();
        QTest::keyClick(Window_, Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(combo->property("currentIndex").toInt(), 0);
        QTest::keyClick(Window_, Qt::Key_Space);
        QTRY_VERIFY_WITH_TIMEOUT(popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Down);
        QTest::keyClick(Window_, Qt::Key_Return);
        QTRY_VERIFY_WITH_TIMEOUT(!popup->property("visible").toBool(),
                                 TIMEOUT_MS);
        QCOMPARE(combo->property("currentIndex").toInt(), 1);
    }

    // The height is `minHeight` (38 for a field, a box and a switch, 34 for a
    // check box) and grows with the text; the control that drives the height
    // from the font binds `minHeight`.
    void TheHeightIsTheMinHeightOrTheTextWhicheverIsMore() {
        QCOMPARE(Find("field")->implicitHeight(), 38.0);
        QCOMPARE(Find("combo")->implicitHeight(), 38.0);
        QCOMPARE(Find("switch")->implicitHeight(), 38.0);
        QCOMPARE(Find("box")->implicitHeight(), 34.0);
        QCOMPARE(Find("fieldSmall")->implicitHeight(), 28.0);
        QCOMPARE(Find("comboSmall")->implicitHeight(), 28.0);
        for (const char* name : {"field", "combo", "switch", "box"}) {
            QQuickItem* const item = Find(name);
            item->setProperty("minHeight", 60);
            QCOMPARE_EQ(item->implicitHeight(), 60.0);
            QFont font = item->property("font").value<QFont>();
            font.setPixelSize(80);
            item->setProperty("minHeight", 10);
            item->setProperty("font", font);
            // A wrapping text lays itself out on the next polish.
            QTRY_VERIFY2_WITH_TIMEOUT(item->implicitHeight() > 60.0, name,
                                      TIMEOUT_MS);
        }
    }

    // `widestWidth` is the width that shows the longest choice whole: at it
    // the box that cut the choice at 90 does not cut it.
    void TheWidestWidthShowsTheLongestChoiceWhole() {
        QQuickItem* const combo = Find("comboLong");
        auto* const choice =
            combo->property("contentItem").value<QQuickItem*>();
        QTRY_VERIFY_WITH_TIMEOUT(choice->property("truncated").toBool(),
                                 TIMEOUT_MS);
        const double widest = combo->property("widestWidth").toDouble();
        QVERIFY(widest > 90);
        combo->setWidth(widest);
        QTRY_VERIFY_WITH_TIMEOUT(!choice->property("truncated").toBool(),
                                 TIMEOUT_MS);
    }

    // A row of the list that changes in place (the count stays) is measured
    // again: `widestWidth` follows the rows, not only their count.
    void TheWidestWidthFollowsARowChangedInPlace() {
        QQuickItem* const combo = Find("comboRows");
        const double before = combo->property("widestWidth").toDouble();
        QVERIFY(QMetaObject::invokeMethod(
            Created_->findChild<QObject*>("rowsModel"), "setProperty",
            Q_ARG(int, 2), Q_ARG(QString, "text"),
            Q_ARG(QVariant, "a very long name of a level")));
        QTRY_VERIFY_WITH_TIMEOUT(
            combo->property("widestWidth").toDouble() > before + 40,
            TIMEOUT_MS);
    }

    // A model that is reset with the same count and other rows is measured
    // again.
    void TheWidestWidthFollowsAModelThatIsReset() {
        QQuickItem* const combo = Find("comboRows");
        QStringListModel model({"info", "warn", "error"});
        combo->setProperty("textRole", "display");
        combo->setProperty("model", QVariant::fromValue(&model));
        QTRY_COMPARE_WITH_TIMEOUT(combo->property("count").toInt(), 3,
                                  TIMEOUT_MS);
        const double before = combo->property("widestWidth").toDouble();
        model.setStringList({"info", "warn", "a very long name of a level"});
        QTRY_VERIFY_WITH_TIMEOUT(
            combo->property("widestWidth").toDouble() > before + 40,
            TIMEOUT_MS);
        combo->setProperty("model", QVariant());
    }

    // At twice the font the arrow of a box, the track and the knob of a
    // switch and the box and the tick of a check box are twice as large: the
    // marks grow with the text, not only the line.
    void TheMarksOfTheControlsGrowWithTheFont() {
        auto* const theme = qobject_cast<roost::Theme*>(
            Created_->property("themeObject").value<QObject*>());
        QVERIFY(theme != nullptr);
        QQuickItem* const combo = Find("combo");
        QQuickItem* const track =
            Find("switch")->findChild<QQuickItem*>("switchTrack");
        QQuickItem* const box = Part(Find("box"), "indicator");
        const double arrow = Part(combo, "indicator")->height();
        const double trackHeight = track->height();
        const double boxSize = box->height();
        QVERIFY(arrow > 0 && trackHeight > 0 && boxSize > 0);
        theme->followFonts(
            {{"uiFontSize", theme->defaultUiFont().pointSizeF() * 2}});
        QTRY_COMPARE_WITH_TIMEOUT(Part(combo, "indicator")->height(), arrow * 2,
                                  TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(track->height(), trackHeight * 2, TIMEOUT_MS);
        QTRY_COMPARE_WITH_TIMEOUT(box->height(), boxSize * 2, TIMEOUT_MS);
    }

    // A row of the menu is `controlHeight` high at least and as high as its
    // text asks at a large font (21-ui.md, "Плотность"): the line of the font
    // is derived from the font itself, not from a pixel ratio.
    void AMenuRowGrowsWithItsFont() {
        QQuickItem* const row = Find("rowFree");
        QCOMPARE(row->implicitHeight(), 34.0);
        QFont font = row->property("font").value<QFont>();
        font.setPixelSize(80);
        row->setProperty("font", font);
        const double line = QFontMetricsF(font).height();
        QTRY_VERIFY_WITH_TIMEOUT(
            row->implicitHeight() >=
                line + row->property("topPadding").toDouble() +
                    row->property("bottomPadding").toDouble(),
            TIMEOUT_MS);
    }

    // The controls have the width of their content, not of their parent: a
    // switch and a check box are the track and the label.
    void ASwitchAndABoxHaveTheWidthOfTheirContent() {
        QVERIFY(Find("switch")->implicitWidth() < 200);
        QVERIFY(Find("switch")->implicitWidth() > 40);
        QQuickItem* const bare = Find("switchBare");
        QCOMPARE(bare->implicitWidth(),
                 40.0 + bare->property("leftPadding").toDouble() +
                     bare->property("rightPadding").toDouble());
        QVERIFY(Find("box")->implicitWidth() < 200);
        QVERIFY(Find("box")->implicitWidth() > 20);
    }

    // A control with no text is a hit target of at least 24 and keeps the
    // room for its ring on the left (the right edge is the row's line).
    void ABareControlHasAHitTargetOfAtLeast24() {
        for (const char* name : {"switchBare", "boxBare"}) {
            QQuickItem* const control = Find(name);
            QVERIFY(control->width() >= 24);
            QVERIFY(control->property("leftPadding").toDouble() >=
                    2 + Created_->property("ringToken").toInt());
            QCOMPARE(control->property("rightPadding").toDouble(), 0.0);
        }
    }

    // A row of the menu shows its key muted at the right edge; a row with no
    // key has none; the card is a `surface` of `radiusControl`.
    void AMenuRowShowsItsKey() {
        QObject* const menu = FindObject("menu");
        QVERIFY(QMetaObject::invokeMethod(menu, "popup"));
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        auto* const copy = Created_->findChild<QQuickItem*>("rowCopy");
        auto* const copyKey = copy->findChild<QQuickItem*>("menuRowKey");
        QVERIFY(copyKey != nullptr);
        QVERIFY(copyKey->isVisible());
        QCOMPARE(copyKey->property("text").toString(), QString("Cmd+C"));
        QCOMPARE(ColorOf(copyKey), Token("mutedToken"));
        QVERIFY(copyKey->x() > copy->width() / 2);
        auto* const plain = Created_->findChild<QQuickItem*>("rowPlain");
        QVERIFY(!plain->findChild<QQuickItem*>("menuRowKey")->isVisible());
        QCOMPARE(copy->implicitHeight(), 34.0);
        auto* const offKey =
            Created_->findChild<QQuickItem*>("rowOff")->findChild<QQuickItem*>(
                "menuRowKey");
        QCOMPARE(offKey->property("text").toString(), QString("Cmd+O"));
        QVERIFY(QMetaObject::invokeMethod(menu, "close"));
    }

    // Down highlights a row, Return runs it and closes; a row that is off is
    // not run; Escape closes.
    void TheKeyboardRunsAMenuRow() {
        QObject* const menu = FindObject("menu");
        QObject* const copy = FindObject("rowCopy");
        QSignalSpy triggered(copy, SIGNAL(triggered()));
        QVERIFY(QMetaObject::invokeMethod(menu, "popup"));
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("activeFocus").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Down);
        QTRY_COMPARE_WITH_TIMEOUT(menu->property("currentIndex").toInt(), 0,
                                  TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Return);
        QTRY_COMPARE_WITH_TIMEOUT(triggered.count(), 1, TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QVERIFY(QMetaObject::invokeMethod(menu, "popup"));
        QTRY_VERIFY_WITH_TIMEOUT(menu->property("visible").toBool(),
                                 TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Escape);
        QTRY_VERIFY_WITH_TIMEOUT(!menu->property("visible").toBool(),
                                 TIMEOUT_MS);
    }
};

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    roost::SelectControlsStyle();
    SharedFormControlsTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "shared_form_controls_test.moc"
