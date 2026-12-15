// The shared buttons of Roost.Api (src/qml_api/RoostButton.qml and
// RoostIconButton.qml): what the assistive technology sees (role, name, the
// press action), the tooltip of a button with no text, the pointer (the arrow
// over a button, the hand over a link only) and the keyboard. The real types
// in a plain window, offscreen, without roostd.

#include <QAccessible>
#include <QGuiApplication>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <memory>

#include "roost/controls_style.hpp"

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

constexpr int TIMEOUT_MS = 10000;

}  // namespace

class SharedButtonTest : public QObject {
    Q_OBJECT

private:
    QQuickWindow* Window_ = nullptr;
    QQmlEngine* Engine_ = nullptr;
    std::unique_ptr<QObject> Created_;

    QQuickItem* Find(const char* name) {
        return Created_->findChild<QQuickItem*>(name);
    }

    int Clicks() { return Created_->property("clicks").toInt(); }

    // The hand is asked for by the item itself or by a handler or an area in
    // it.
    static bool AsksForTheHand(QQuickItem* item) {
        if (item->cursor().shape() == Qt::PointingHandCursor) {
            return true;
        }
        const auto objects = item->findChildren<QObject*>();
        for (QObject* object : objects) {
            const QVariant shape = object->property("cursorShape");
            if (shape.isValid() && shape.toInt() == Qt::PointingHandCursor &&
                object->property("enabled").toBool()) {
                return true;
            }
        }
        return false;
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
                property int clicks: 0
                readonly property color errorToken: Roost.theme.error
                readonly property color errorHoverToken: Roost.theme.errorHover
                readonly property color errorPressedToken: Roost.theme.errorPressed
                readonly property color primaryTextToken: Roost.theme.primaryText
                readonly property color disabledToken: Roost.theme.controlBackground
                readonly property color lineToken: Roost.theme.line
                width: 400
                height: 200
                RoostButton {
                    objectName: "plain"; x: 0; y: 0; text: "Go"
                    onClicked: parent.clicks++
                }
                RoostButton {
                    objectName: "link"; variant: "link"; x: 100; y: 0
                    text: "Back"
                }
                RoostButton {
                    objectName: "off"; x: 200; y: 0; text: "Off"
                    enabled: false
                    onClicked: parent.clicks += 100
                }
                RoostButton {
                    objectName: "quietOff"; variant: "quiet"; boxWhenOff: true; x: 200; y: 100
                    text: "Off"; enabled: false
                }
                RoostButton {
                    objectName: "danger"; variant: "destructive"; x: 300; y: 0; hoverEnabled: true
                    text: "Delete"
                    onClicked: parent.clicks += 1000
                }
                RoostButton {
                    objectName: "dangerOff"; variant: "destructive"; x: 300; y: 100
                    text: "Delete"; enabled: false
                }
                RoostIconButton {
                    objectName: "icon"; x: 0; y: 60; hoverEnabled: true; tip: "Hide the shell"
                    key: "T"
                    paths: '<path d="M6 9l6 6l6 -6"/>'
                    onClicked: parent.clicks += 10
                }
                RoostIconButton {
                    objectName: "iconNoKey"; x: 60; y: 60; tip: "Kill"
                    paths: '<path d="M6 9l6 6l6 -6"/>'
                }
            }
        )",
                          QUrl());
        Created_.reset(component.create());
        QVERIFY2(Created_ != nullptr, qPrintable(component.errorString()));
        auto* const root = qobject_cast<QQuickItem*>(Created_.get());
        Window_->resize(400, 200);
        root->setParentItem(Window_->contentItem());
        Window_->show();
        QVERIFY(QTest::qWaitForWindowExposed(Window_));
    }

    void cleanup() {
        Created_.reset();
        delete Engine_;
        delete Window_;
    }

    // Role, name and the press action of every shape of the button.
    void TheAccessibilityTreeHasTheRoleTheNameAndThePressAction() {
        const std::pair<const char*, QString> expected[] = {
            {"plain", "Go"},
            {"link", "Back"},
            {"icon", "Hide the shell"},
            {"iconNoKey", "Kill"}};
        for (const auto& [name, text] : expected) {
            QQuickItem* const item = Find(name);
            QVERIFY2(item != nullptr, name);
            QAccessibleInterface* const accessible =
                QAccessible::queryAccessibleInterface(item);
            QVERIFY2(accessible != nullptr, name);
            QCOMPARE(accessible->role(), QAccessible::Button);
            QCOMPARE(accessible->text(QAccessible::Name), text);
            QAccessibleActionInterface* const actions =
                accessible->actionInterface();
            QVERIFY2(actions != nullptr, name);
            QVERIFY2(actions->actionNames().contains(
                         QAccessibleActionInterface::pressAction()),
                     name);
        }
        QAccessibleInterface* const icon =
            QAccessible::queryAccessibleInterface(Find("icon"));
        icon->actionInterface()->doAction(
            QAccessibleActionInterface::pressAction());
        QCOMPARE(Clicks(), 10);
    }

    // A button of a picture only has its tooltip: the name, and the key of its
    // command when it has one, after 600 ms; a button with text has none.
    void ThePictureButtonHasATooltipWithTheNameAndTheKey() {
        QQuickItem* const icon = Find("icon");
        QCOMPARE(QQmlProperty(icon, "ToolTip.text", qmlContext(icon))
                     .read()
                     .toString(),
                 QString("Hide the shell · T"));
        QCOMPARE(QQmlProperty(icon, "ToolTip.delay", qmlContext(icon))
                     .read()
                     .toInt(),
                 600);
        QQuickItem* const noKey = Find("iconNoKey");
        QCOMPARE(QQmlProperty(noKey, "ToolTip.text", qmlContext(noKey))
                     .read()
                     .toString(),
                 QString("Kill"));
        QQuickItem* const plain = Find("plain");
        QCOMPARE(QQmlProperty(plain, "ToolTip.text", qmlContext(plain))
                     .read()
                     .toString(),
                 QString());
        // Under the mouse the tooltip is asked for, away from it it is not.
        const QPoint over = icon->mapToScene(QPointF(8, 8)).toPoint();
        QTest::mouseMove(Window_, QPoint(300, 150));
        QTest::mouseMove(Window_, over);
        QTRY_VERIFY_WITH_TIMEOUT(icon->property("hovered").toBool(),
                                 TIMEOUT_MS);
        QTRY_VERIFY_WITH_TIMEOUT(
            QQmlProperty(icon, "ToolTip.visible", qmlContext(icon))
                .read()
                .toBool(),
            TIMEOUT_MS);
        QTest::mouseMove(Window_, QPoint(300, 150));
        QTRY_VERIFY_WITH_TIMEOUT(!icon->property("hovered").toBool(),
                                 TIMEOUT_MS);
    }

    // The arrow over a button of any shape, the hand over a link only.
    void TheHandIsOverTheLinkAndTheArrowOverTheButtons() {
        QVERIFY(AsksForTheHand(Find("link")));
        for (const char* name : {"plain", "icon", "iconNoKey", "off"}) {
            QVERIFY2(!AsksForTheHand(Find(name)), name);
        }
    }

    QColor ColorOf(const char* name, const char* part) {
        QQuickItem* const button = Find(name);
        auto* const item = button->property(part).value<QQuickItem*>();
        return item->property("color").value<QColor>();
    }

    QColor Token(const char* name) {
        return Created_->property(name).value<QColor>();
    }

    // The destructive variant is the error colour at rest, under the mouse
    // and pressed, with the text of the primary button and a border of its
    // own colour.
    void TheDestructiveVariantHasTheErrorColours() {
        QCOMPARE(ColorOf("danger", "background"), Token("errorToken"));
        QCOMPARE(ColorOf("danger", "contentItem"), Token("primaryTextToken"));
        QQuickItem* const danger = Find("danger");
        const QPoint over = danger->mapToScene(QPointF(8, 8)).toPoint();
        QTest::mouseMove(Window_, QPoint(300, 150));
        QTest::mouseMove(Window_, over);
        QTRY_COMPARE_WITH_TIMEOUT(ColorOf("danger", "background"),
                                  Token("errorHoverToken"), TIMEOUT_MS);
        QTest::mousePress(Window_, Qt::LeftButton, Qt::NoModifier, over);
        QTRY_COMPARE_WITH_TIMEOUT(ColorOf("danger", "background"),
                                  Token("errorPressedToken"), TIMEOUT_MS);
        QTest::mouseRelease(Window_, Qt::LeftButton, Qt::NoModifier, over);
        QCOMPARE(Clicks(), 1000);
    }

    // A button that is off is drawn with `controlBackground` and the frame of
    // `line`, whichever its variant; one that is on keeps its own colour.
    void AButtonThatIsOffUsesTheDisabledToken() {
        for (const char* name : {"off", "dangerOff", "quietOff"}) {
            QCOMPARE(ColorOf(name, "background"), Token("disabledToken"));
            auto* const background =
                Find(name)->property("background").value<QQuickItem*>();
            QCOMPARE(background->property("border")
                         .value<QObject*>()
                         ->property("color")
                         .value<QColor>(),
                     Token("lineToken"));
            QCOMPARE(background->property("border")
                         .value<QObject*>()
                         ->property("width")
                         .toInt(),
                     1);
        }
    }

    // A held Return or Enter (auto-repeat) clicks once.
    void AHeldKeyClicksOnce() {
        QQuickItem* const plain = Find("plain");
        plain->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(plain->hasActiveFocus(), TIMEOUT_MS);
        for (const Qt::Key key : {Qt::Key_Return, Qt::Key_Enter}) {
            const int before = Clicks();
            for (int i = 0; i < 4; ++i) {
                QKeyEvent press(QEvent::KeyPress, key, Qt::NoModifier,
                                QString(), i > 0);
                QCoreApplication::sendEvent(Window_, &press);
            }
            QKeyEvent release(QEvent::KeyRelease, key, Qt::NoModifier);
            QCoreApplication::sendEvent(Window_, &release);
            QCOMPARE(Clicks(), before + 1);
        }
    }

    // Return, Enter and Space press a button that has the keyboard; one that
    // is off does not click.
    void TheKeyboardPressesAButton() {
        QQuickItem* const plain = Find("plain");
        plain->forceActiveFocus(Qt::TabFocusReason);
        QTRY_VERIFY_WITH_TIMEOUT(plain->hasActiveFocus(), TIMEOUT_MS);
        QTest::keyClick(Window_, Qt::Key_Return);
        QCOMPARE(Clicks(), 1);
        QTest::keyClick(Window_, Qt::Key_Enter);
        QCOMPARE(Clicks(), 2);
        QTest::keyClick(Window_, Qt::Key_Space);
        QTRY_COMPARE_WITH_TIMEOUT(Clicks(), 3, TIMEOUT_MS);
        QQuickItem* const off = Find("off");
        off->forceActiveFocus(Qt::TabFocusReason);
        QVERIFY(!off->hasActiveFocus());
        QTest::keyClick(Window_, Qt::Key_Return);
        QCOMPARE(Clicks(), 3);
    }
};

int main(int argc, char** argv) {
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    roost::SelectControlsStyle();
    SharedButtonTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "shared_button_test.moc"
