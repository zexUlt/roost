// The Qt Quick Controls style of the window is Fusion, and the palette of the
// window comes from Roost.theme: a Button, the buttons of the connection
// banner (FormButton, Main.qml), the tooltips and the scroll bars take their
// colours from the tokens, and a token that changes recolours them, painted.
// The window is the real Main.qml, offscreen; no roostd is started
// (ROOST_SOCKET and ROOST_CONFIG are temporary).

#include <QColor>
#include <QDir>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlExtensionPlugin>
#include <QQmlProperty>
#include <QQuickItem>
#include <QQuickStyle>
#include <QQuickWindow>
#include <QTemporaryDir>
#include <QTest>

#include <memory>

#include "helpers/scoped_env.hpp"
#include "helpers/snapshot.hpp"
#include "qml_api/roost_singleton.hpp"
#include "qml_api/theme.hpp"
#include "roost/controls_style.hpp"

using namespace roost;

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)
Q_IMPORT_QML_PLUGIN(Roost_ShellPlugin)

class ControlsStyleTest : public QObject {
    Q_OBJECT

private:
    // The palette of a Control or a Popup is a QPalette; that of a Window is a
    // QQuickPalette (read through the QML property).
    static QColor PaletteOf(QObject* object, QPalette::ColorRole role) {
        static const QHash<QPalette::ColorRole, const char*> NAMES{
            {QPalette::Window, "window"},
            {QPalette::WindowText, "windowText"},
            {QPalette::Base, "base"},
            {QPalette::Button, "button"},
            {QPalette::ButtonText, "buttonText"},
            {QPalette::Highlight, "highlight"},
            {QPalette::HighlightedText, "highlightedText"},
        };
        return QQmlProperty(object, QStringLiteral("palette.") +
                                        QLatin1String(NAMES.value(role)))
            .read()
            .value<QColor>();
    }

    QQuickItem* Item(const char* name) {
        return Window_->findChild<QQuickItem*>(name);
    }

    // A plain Button of Qt Quick Controls in the window: no control of the
    // shell is one any more (they are FormButton), so the style and the
    // palette are read on this one.
    QQuickItem* PlainButton() {
        QQmlComponent component(Engine_.get());
        component.setData(
            "import QtQuick\nimport QtQuick.Controls\n"
            "Button { objectName: \"plainButton\"; text: \"Plain\" }",
            QUrl());
        auto* button =
            qobject_cast<QQuickItem*>(component.create(Engine_->rootContext()));
        if (button != nullptr) {
            button->setParentItem(Window_->contentItem());
        }
        return button;
    }

    // Tab with the real key until the keyboard is on `target`; bounded.
    void TabTo(QQuickItem* target) {
        QVERIFY(target != nullptr);
        for (int step = 0; step < 300 && !target->hasActiveFocus(); ++step) {
            QTest::keyClick(Window_, Qt::Key_Tab);
        }
        QTRY_VERIFY_WITH_TIMEOUT(target->hasActiveFocus(), 10000);
    }

    // The ring of the focus of `control` is drawn: visible, `cursorRingWidth`
    // wide, in the colour of `focus`.
    void VerifyRing(QQuickItem* control) {
        QVERIFY(control != nullptr);
        auto* ring = control->findChild<QQuickItem*>("focusRing");
        QVERIFY2(ring != nullptr, qPrintable(control->objectName()));
        QTRY_VERIFY_WITH_TIMEOUT(ring->isVisible(), 10000);
        QCOMPARE(QQmlProperty(ring, "border.width").read().toInt(),
                 Theme_->cursorRingWidth());
        QCOMPARE(QQmlProperty(ring, "border.color").read().value<QColor>(),
                 Theme_->focus());
    }

    QTemporaryDir Dir_;
    std::unique_ptr<testing::ScopedEnv> Socket_;
    std::unique_ptr<testing::ScopedEnv> Config_;
    std::unique_ptr<testing::ScopedEnv> Style_;
    std::unique_ptr<QQmlApplicationEngine> Engine_;
    QQuickWindow* Window_ = nullptr;
    Theme* Theme_ = nullptr;

private slots:
    void initTestCase() {
        // A style asked for by the user's environment does not replace it.
        Style_ = std::make_unique<testing::ScopedEnv>("QT_QUICK_CONTROLS_STYLE",
                                                      "Basic");
        SelectControlsStyle();
    }

    void cleanupTestCase() { Style_.reset(); }

    void init() {
        QVERIFY(Dir_.isValid());
        QVERIFY(QDir().mkpath(Dir_.filePath("run")));
        QVERIFY(QDir().mkpath(Dir_.filePath("config")));
        Socket_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_SOCKET", Dir_.filePath("run/roostd.sock").toUtf8());
        Config_ = std::make_unique<testing::ScopedEnv>(
            "ROOST_CONFIG", Dir_.filePath("config").toUtf8());
        Engine_ = std::make_unique<QQmlApplicationEngine>();
        Engine_->loadFromModule("Roost.Shell", "Main");
        QVERIFY(!Engine_->rootObjects().isEmpty());
        Window_ = qobject_cast<QQuickWindow*>(Engine_->rootObjects().first());
        QVERIFY(Window_ != nullptr);
        auto* singleton =
            Engine_->singletonInstance<RoostSingleton*>("Roost.Api", "Roost");
        QVERIFY(singleton != nullptr);
        Theme_ = singleton->theme();
        // The banner and its Retry button show on a refusal.
        Window_->setProperty("connection", "refused");
        QVERIFY(QTest::qWaitForWindowExposed(Window_));
    }

    void cleanup() {
        Engine_.reset();
        Window_ = nullptr;
        Theme_ = nullptr;
        Config_.reset();
        Socket_.reset();
    }

    void TheStyleInEffectIsFusion() {
        QCOMPARE(QQuickStyle::name(), QStringLiteral("Fusion"));
        // The Button really is the Fusion one: its background is the
        // ButtonPanel of QtQuick.Controls.Fusion.impl, which Basic has not.
        QQuickItem* button = PlainButton();
        QVERIFY(button != nullptr);
        const auto* background =
            button->property("background").value<QObject*>();
        QVERIFY(background != nullptr);
        QVERIFY2(QByteArray(background->metaObject()->className())
                     .contains("ButtonPanel"),
                 background->metaObject()->className());
    }

    void TheWindowPaletteIsTheTokens() {
        QCOMPARE(PaletteOf(Window_, QPalette::Window),
                 Theme_->windowBackground());
        QCOMPARE(PaletteOf(Window_, QPalette::WindowText),
                 Theme_->windowText());
        QCOMPARE(PaletteOf(Window_, QPalette::Base), Theme_->inputBackground());
        QCOMPARE(PaletteOf(Window_, QPalette::Button),
                 Theme_->controlBackground());
        QCOMPARE(PaletteOf(Window_, QPalette::ButtonText),
                 Theme_->windowText());
        QCOMPARE(PaletteOf(Window_, QPalette::Highlight), Theme_->selection());
        QCOMPARE(PaletteOf(Window_, QPalette::HighlightedText),
                 Theme_->textStrong());
    }

    // The parts that Fusion paints from roles that no token was set for (the
    // tooltip, the handle of a scroll bar) take their colours from tokens, in
    // the palette of each window.
    void TheWindowPaletteHasTheTooltipAndTheScrollBarRoles() {
        QQuickWindow* windows[] = {
            Window_, Window_->findChild<QQuickWindow*>("aboutWindow"),
            Window_->findChild<QQuickWindow*>("settingsWindow")};
        for (QQuickWindow* window : windows) {
            QVERIFY(window != nullptr);
            const auto role = [&](const char* name) {
                return QQmlProperty(window, QStringLiteral("palette.") +
                                                QLatin1String(name))
                    .read()
                    .value<QColor>();
            };
            QCOMPARE(role("toolTipBase"), Theme_->surface());
            QCOMPARE(role("toolTipText"), Theme_->text());
            QCOMPARE(role("mid"), Theme_->textMuted());
            QCOMPARE(role("dark"), Theme_->textSecondary());
        }
    }

    // The buttons of the banner are FormButton: the keyboard on one draws the
    // ring of `focus` outside it, not the outline of the palette.
    void TheBannerButtonsHaveTheRingOfTheFocus() {
        Window_->setProperty("restartOffered", true);
        for (const char* name : {"retryButton", "restartButton"}) {
            QQuickItem* button = Item(name);
            QVERIFY(button != nullptr);
            QTRY_VERIFY_WITH_TIMEOUT(button->isVisible(), 10000);
            QVERIFY2(QByteArray(button->metaObject()->className())
                         .contains("FormButton"),
                     button->metaObject()->className());
            TabTo(button);
            VerifyRing(button);
        }
    }

    // A tooltip is drawn from the tokens of the window: `surface` and `text`.
    void ATooltipIsPaintedWithTheTokens() {
        QQuickItem* bar = Item("toolBar");
        QVERIFY(bar != nullptr);
        bar->setVisible(true);
        QQuickItem* button = Item("commandCenter");
        QVERIFY(button != nullptr);
        QVERIFY(button->setProperty("key", "Ctrl+K"));
        // The offscreen platform does not ask for hover effects.
        QVERIFY(button->setProperty("hoverEnabled", true));
        QObject* tip = nullptr;
        QPoint last(-1, -1);
        // The bar is laid out by the next frames: the pointer follows the
        // button until the tooltip comes (it has a delay).
        QTRY_VERIFY_WITH_TIMEOUT(
            [&] {
                const QPoint at =
                    button
                        ->mapToScene(
                            QPointF(button->width() / 2, button->height() / 2))
                        .toPoint();
                if (button->width() > 0 && button->isVisible() && at != last) {
                    last = at;
                    QTest::mouseMove(Window_, at + QPoint(-5, 0));
                    QTest::mouseMove(Window_, at);
                }
                tip =
                    QQmlProperty(button, "ToolTip.toolTip", qmlContext(button))
                        .read()
                        .value<QObject*>();
                return tip != nullptr && tip->property("visible").toBool();
            }(),
            10000);
        QCOMPARE(QQmlProperty(tip, "background.color").read().value<QColor>(),
                 Theme_->surface());
        QCOMPARE(QQmlProperty(tip, "contentItem.color").read().value<QColor>(),
                 Theme_->text());
    }

    // The Retry button, the dialog and the dialog's own button inherit the
    // palette of the window; a token that changes changes them.
    void AControlTakesThePaletteOfTheTokens() {
        QQuickItem* button = Item("retryButton");
        QObject* dialog = Window_->findChild<QObject*>("bugReportDialog");
        QObject* create = Window_->findChild<QObject*>("createButton");
        QVERIFY(button != nullptr && dialog != nullptr && create != nullptr);
        QCOMPARE(PaletteOf(button, QPalette::Button),
                 Theme_->controlBackground());
        QCOMPARE(PaletteOf(button, QPalette::ButtonText), Theme_->windowText());
        QCOMPARE(PaletteOf(dialog, QPalette::Window),
                 Theme_->windowBackground());
        QCOMPARE(PaletteOf(create, QPalette::Button),
                 Theme_->controlBackground());

        // A popup takes the palette of the window while it is open.
        QVERIFY(QMetaObject::invokeMethod(dialog, "open"));
        QTRY_VERIFY(dialog->property("visible").toBool());
        QJsonObject changed;
        changed.insert("controlBackground", "#336699");
        changed.insert("windowText", "#996633");
        changed.insert("windowBackground", "#669933");
        QVERIFY(Theme_->load(changed));
        QCOMPARE(PaletteOf(button, QPalette::Button), QColor("#336699"));
        QCOMPARE(PaletteOf(button, QPalette::ButtonText), QColor("#996633"));
        QCOMPARE(PaletteOf(dialog, QPalette::Window), QColor("#669933"));
        QCOMPARE(PaletteOf(dialog, QPalette::WindowText), QColor("#996633"));
        QCOMPARE(PaletteOf(create, QPalette::Button), QColor("#336699"));
    }

    // The palette is painted, not only set: the middle of the button is the
    // colour of the token, whichever the token is (the native style of macOS
    // would draw nothing there).
    void TheButtonIsPaintedWithTheToken() {
        QQuickItem* button = PlainButton();
        QVERIFY(button != nullptr);
        const auto middleOfButton = [&] {
            const QPointF at = button->mapToScene(
                QPointF(button->width() / 2, button->height() / 2));
            QTest::qWait(100);
            const QImage frame = Window_->grabWindow();
            // Left of the label: the face of the button, free of the text.
            return frame.pixelColor(
                QPoint(static_cast<int>(button->mapToScene(QPointF(8, 0)).x()),
                       static_cast<int>(at.y())));
        };
        QJsonObject red;
        red.insert("controlBackground", "#ff0000");
        QVERIFY(Theme_->load(red));
        const QColor redFace = middleOfButton();
        QVERIFY2(redFace.red() > 200 && redFace.green() < 120 &&
                     redFace.blue() < 120,
                 qPrintable(redFace.name()));
        QJsonObject blue;
        blue.insert("controlBackground", "#0000ff");
        QVERIFY(Theme_->load(blue));
        const QColor blueFace = middleOfButton();
        QVERIFY2(blueFace.blue() > 200 && blueFace.red() < 150 &&
                     blueFace.green() < 150,
                 qPrintable(blueFace.name()));
    }

    // A press shows its own colour, not the one of the hover: the primary and
    // the quiet FormButton under a real mouse press.
    void APressedFormButtonIsNotDrawnAsHovered() {
        QQmlComponent component(Engine_.get());
        component.setData(
            "import QtQuick\nimport Roost.Shell\n"
            "Item { x: 20; y: 20; width: 420; height: 60\n"
            "  Rectangle { anchors.fill: parent; color: \"white\" }\n"
            "  FormButton { objectName: \"pressPrimary\"; text: \"Primary\";"
            " primary: true; x: 10; y: 10; width: 120 }\n"
            "  FormButton { objectName: \"pressQuiet\"; text: \"Quiet\";"
            " x: 150; y: 10; width: 120 }\n"
            "  FormButton { objectName: \"pressDestructive\"; text: \"Kill\";"
            " destructive: true; x: 290; y: 10; width: 120 } }",
            QUrl());
        auto* holder =
            qobject_cast<QQuickItem*>(component.create(Engine_->rootContext()));
        QVERIFY2(holder != nullptr, qPrintable(component.errorString()));
        holder->setParentItem(Window_->contentItem());
        Window_->show();
        QVERIFY(QTest::qWaitForWindowExposed(Window_));

        const auto face = [](QQuickItem* button) {
            return QQmlProperty(button, "background.color")
                .read()
                .value<QColor>();
        };
        const struct {
            const char* Name;
            QColor Idle;
            QColor Pressed;
        } cases[] = {
            {"pressPrimary", Theme_->primary(), Theme_->primaryPressed()},
            {"pressQuiet", Theme_->surface(), Theme_->pressedBackground()},
            {"pressDestructive", Theme_->error(), Theme_->errorPressed()},
        };
        for (const auto& item : cases) {
            auto* button = holder->findChild<QQuickItem*>(item.Name);
            QVERIFY(button != nullptr);
            QCOMPARE(face(button), item.Idle);
            const QPoint at =
                button->mapToScene(QPointF(button->width() / 2, 10)).toPoint();
            QTest::mousePress(Window_, Qt::LeftButton, Qt::NoModifier, at);
            QVERIFY(testing::SaveSnapshot(Window_, item.Name));
            QTRY_COMPARE_WITH_TIMEOUT(face(button), item.Pressed, 10000);
            QCOMPARE(button->property("down").toBool(), true);
            QTest::mouseRelease(Window_, Qt::LeftButton, Qt::NoModifier, at);
        }
        QVERIFY(Theme_->primaryPressed() != Theme_->primaryHover());
        QVERIFY(Theme_->pressedBackground() != Theme_->hoverBackground());
        QVERIFY(Theme_->errorPressed() != Theme_->errorHover());
    }
};

QTEST_MAIN(ControlsStyleTest)
#include "controls_style_test.moc"
