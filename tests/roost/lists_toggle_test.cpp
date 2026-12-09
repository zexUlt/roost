// The icon of the button that hides and shows the session lists
// (src/qml_api/ListsToggle.qml) is as sharp as the screen: the SVG is
// rasterised with a pixel for every device pixel, not for every logical one.
// The window is made at a device pixel ratio of 2 (QT_SCALE_FACTOR, set before
// the application exists, so this file has its own main), offscreen and
// without roostd. The button is drawn next to a reference: an Image of the same
// source with a raster of exactly 16 x ratio pixels; the two must look the
// same.

#include <QGuiApplication>
#include <QImage>
#include <QQmlComponent>
#include <QQmlEngine>
#include <QQmlExtensionPlugin>
#include <QQuickItem>
#include <QQuickWindow>
#include <QTest>

#include <memory>

#include "roost/controls_style.hpp"

Q_IMPORT_QML_PLUGIN(Roost_ApiPlugin)

namespace {

constexpr int TIMEOUT_MS = 10000;
// Image.Ready of QtQuick, whose enum is in a private header.
constexpr int IMAGE_READY = 1;
constexpr int LOGICAL_SIZE = 16;

}  // namespace

class ListsToggleTest : public QObject {
    Q_OBJECT

private slots:
    void TheIconIsRasterisedWithAPixelForEveryDevicePixel() {
        // Declared first, so it is deleted after the item.
        QQuickWindow window;
        QQmlEngine engine;
        QQmlComponent component(&engine);
        component.setData(R"(
            import QtQuick
            import Roost.Api
            Item {
                width: 100
                height: 40
                ListsToggle { id: toggle; objectName: "toggle"; x: 0; y: 0 }
                Image {
                    objectName: "reference"
                    x: 50
                    y: 8
                    width: 16
                    height: 16
                    source: toggle.iconSource
                    sourceSize: Qt.size(16 * Screen.devicePixelRatio, 16 * Screen.devicePixelRatio)
                    fillMode: Image.PreserveAspectFit
                }
            }
        )",
                          QUrl());
        std::unique_ptr<QObject> created(component.create());
        QVERIFY2(created != nullptr, qPrintable(component.errorString()));
        auto* const root = qobject_cast<QQuickItem*>(created.get());
        window.resize(100, 40);
        root->setParentItem(window.contentItem());
        window.show();
        QVERIFY(QTest::qWaitForWindowExposed(&window));
        const qreal ratio = window.effectiveDevicePixelRatio();
        QCOMPARE(ratio, 2.0);

        auto* const icon = root->findChild<QQuickItem*>("listsToggleIcon");
        auto* const reference = root->findChild<QQuickItem*>("reference");
        QVERIFY(icon != nullptr && reference != nullptr);
        const auto ready = [](const QQuickItem* image) {
            return image->property("status").toInt() == IMAGE_READY;
        };
        QVERIFY(QTest::qWaitFor([&] { return ready(icon) && ready(reference); },
                                TIMEOUT_MS));

        // The raster asked for is at least a pixel per device pixel.
        const QSize asked = icon->property("sourceSize").toSize();
        QVERIFY2(asked.width() >= LOGICAL_SIZE * ratio &&
                     asked.height() >= LOGICAL_SIZE * ratio,
                 qPrintable(
                     QString("%1x%2").arg(asked.width()).arg(asked.height())));

        // And it is what is drawn: the same pixels as the reference.
        QImage shot = window.grabWindow();
        QVERIFY(!shot.isNull());
        const auto cropOf = [&](const QQuickItem* item) {
            const QPointF at = item->mapToScene(QPointF(0, 0));
            return shot.copy(QRect(at.toPoint() * ratio,
                                   QSize(LOGICAL_SIZE, LOGICAL_SIZE) * ratio));
        };
        QCOMPARE(cropOf(icon), cropOf(reference));
    }
};

int main(int argc, char** argv) {
    qputenv("QT_SCALE_FACTOR", "2");
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QGuiApplication app(argc, argv);
    roost::SelectControlsStyle();
    ListsToggleTest test;
    return QTest::qExec(&test, argc, argv);
}

#include "lists_toggle_test.moc"
